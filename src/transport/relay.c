#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "transport/http.h"


/* =========================================================
 * relay: the Beresta relay Worker (docs/relay.md)
 *
 * Objects under /v1/o/, lists under /v1/l/ as text lines, pokes through POST /v1/notify and a
 * WebSocket at /v1/ws; every request carries the bearer secret.
 * ========================================================= */

struct brs_relay_t {
	struct brs_net_t net;
	char *url;			// without a trailing '/'
	char *auth;			// "Authorization: Bearer <secret>"
	unsigned page_size; // LIST limit, 0: the relay's default (1000)
	// the listener sends "ping" this often, so idle connections are not dropped on the way, and
	// takes a connection without "pong" that long after as dead (docs/relay.md)
	long ping_every_s, pong_wait_s;
	brs_buf_t urlbuf;
	brs_buf_t scratch;
};

#define LIST_PAGES_MAX 100000
#define LIST_RESTARTS 3

static int relay_url(struct brs_relay_t *r, const char *kind, const char *path) {
	brs_buf_reset(&r->urlbuf);
	BRS_TRY(brs_buf_printf(&r->urlbuf, "%s/v1/%s%s", r->url, kind, path));
	return brs_buf_cstr(&r->urlbuf);
}

static int relay_get(struct brs_relay_t *r, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(relay_url(r, "o/", req->path));
	struct brs_http_call_t c = {
			.method	   = "GET",
			.url	   = (const char *)r->urlbuf.data,
			.out	   = &r->net.base.body,
			.save_path = req->save_path,
			.retry	   = true,
	};
	int rc = brs_http_header(&c.headers, "%s", r->auth);
	if (rc == BRS_OK && req->if_none_match) {
		brs_buf_reset(&r->scratch);
		rc = brs_etag_header(&r->scratch, req->if_none_match);
		if (rc == BRS_OK)
			rc = brs_http_header(&c.headers, "If-None-Match: %s", (const char *)r->scratch.data);
	}
	if (rc == BRS_OK)
		rc = brs_http_perform(&r->net.http, &c);
	if (rc == BRS_OK) {
		if (c.status == 200 || c.status == 304 || c.status == 404)
			resp->status = (int)c.status;
		else
			rc = c.status == 400 ? BRS_ERR_INVALID : BRS_ERR_NET;
	}
	if (rc == BRS_OK && resp->status != 404 && c.etag.len)
		rc = brs_tr_etag(&r->net.base, (const char *)c.etag.data, c.etag.len);
	if (rc == BRS_OK && resp->status != 200)
		brs_buf_reset(&r->net.base.body);
	brs_http_call_free(&c);
	return rc;
}

static int relay_put(struct brs_relay_t *r, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(relay_url(r, "o/", req->path));
	struct brs_http_call_t c = {
			.method	   = "PUT",
			.url	   = (const char *)r->urlbuf.data,
			.has_body  = true,
			.body	   = req->body,
			.body_len  = req->body_len,
			.body_path = req->body_path,
			.out	   = &r->scratch,
			.retry	   = !req->create_only,
	};
	int rc = brs_http_header(&c.headers, "%s", r->auth);
	if (rc == BRS_OK)
		rc = brs_http_header(&c.headers, "Content-Type: application/octet-stream");
	if (rc == BRS_OK && req->create_only)
		rc = brs_http_header(&c.headers, "If-None-Match: *");
	if (rc == BRS_OK)
		rc = brs_http_perform(&r->net.http, &c);
	if (rc == BRS_OK) {
		if (brs_http_ok(c.status)) {
			resp->status = 200;
			if (c.etag.len)
				rc = brs_tr_etag(&r->net.base, (const char *)c.etag.data, c.etag.len);
		} else if (c.status == 412)
			resp->status = 412;
		else
			rc = c.status == 400 ? BRS_ERR_INVALID : BRS_ERR_NET;
	}
	brs_http_call_free(&c);
	return rc;
}

static int relay_simple(struct brs_relay_t *r, const char *method, long *status, brs_buf_t *out) {
	struct brs_http_call_t c = {.method = method, .url = (const char *)r->urlbuf.data, .out = out, .retry = true};
	int rc					 = brs_http_header(&c.headers, "%s", r->auth);
	if (rc == BRS_OK)
		rc = brs_http_perform(&r->net.http, &c);
	*status = c.status;
	brs_http_call_free(&c);
	return rc;
}

static int relay_delete(struct brs_relay_t *r, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(relay_url(r, "o/", req->path));
	long status;
	BRS_TRY(relay_simple(r, "DELETE", &status, &r->scratch));
	if (!brs_http_ok(status) && status != 404)
		return status == 400 ? BRS_ERR_INVALID : BRS_ERR_NET;
	resp->status = 204;
	return BRS_OK;
}

// the list: a line "<name>\t<size>\t<etag>\n" per child, directories as "<name>/\t0\t-"
static int parse_list(struct brs_relay_t *r, const char *p, size_t len) {
	const char *end = p + len;
	while (p < end) {
		const char *nl	 = memchr(p, '\n', (size_t)(end - p));
		const char *eol	 = nl ? nl : end;
		const char *tab1 = memchr(p, '\t', (size_t)(eol - p));
		const char *tab2 = tab1 ? memchr(tab1 + 1, '\t', (size_t)(eol - tab1 - 1)) : NULL;
		if (!tab2 || tab1 == p || tab2 == tab1 + 1)
			return BRS_ERR_CORRUPT;
		uint64_t size = 0;
		for (const char *s = tab1 + 1; s < tab2; s++) {
			if (*s < '0' || *s > '9' || size > (UINT64_MAX - 9) / 10)
				return BRS_ERR_CORRUPT;
			size = size * 10 + (uint64_t)(*s - '0');
		}
		size_t nlen	   = (size_t)(tab1 - p);
		const bool dir = p[nlen - 1] == '/';
		if (dir)
			nlen--;
		const char *etag = tab2 + 1;
		size_t elen		 = (size_t)(eol - etag);
		if (elen && etag[elen - 1] == '\r')
			elen--;
		if (elen == 1 && etag[0] == '-')
			elen = 0;
		BRS_TRY(brs_tr_list_add(&r->net.base, p, nlen, dir, size, etag, elen));
		p = nl ? nl + 1 : end;
	}
	return BRS_OK;
}

// LIST: page after page while the relay answers with a Relay-Cursor. A cursor R2 no longer
// takes is a 400: the listing starts over (a few times, the entries gathered so far dropped)
static int relay_list(struct brs_relay_t *r, const struct brs_req_t *req, struct brs_resp_t *resp) {
	brs_buf_t cursor  = BRS_BUF_INIT;
	int rc			  = BRS_OK;
	unsigned restarts = 0, pages = 0;
	for (;;) {
		brs_buf_reset(&r->urlbuf);
		rc				= brs_buf_printf(&r->urlbuf, "%s/v1/l/%s", r->url, req->path);
		const char *sep = "?";
		if (rc == BRS_OK && r->page_size) {
			rc	= brs_buf_printf(&r->urlbuf, "%slimit=%u", sep, r->page_size);
			sep = "&";
		}
		if (rc == BRS_OK && cursor.len) {
			// base64url: the encoding leaves it as it is
			rc = brs_buf_printf(&r->urlbuf, "%scursor=", sep);
			if (rc == BRS_OK)
				rc = brs_http_qenc(&r->urlbuf, (const char *)cursor.data, cursor.len);
		}
		if (rc == BRS_OK)
			rc = brs_buf_cstr(&r->urlbuf);
		if (rc < 0)
			break;
		struct brs_http_call_t c = {
				.method	 = "GET",
				.url	 = (const char *)r->urlbuf.data,
				.out	 = &r->scratch,
				.retry	 = true,
				.capture = "Relay-Cursor",
		};
		rc = brs_http_header(&c.headers, "%s", r->auth);
		if (rc == BRS_OK)
			rc = brs_http_perform(&r->net.http, &c);
		const long status = c.status;
		brs_buf_reset(&cursor);
		if (rc == BRS_OK)
			rc = brs_buf_append(&cursor, c.captured.data, c.captured.len);
		brs_http_call_free(&c);
		if (rc < 0)
			break;
		if (status == 400 && pages > 0 && restarts < LIST_RESTARTS) {
			restarts++;
			pages				= 0;
			r->net.base.n_slots = 0;
			brs_buf_reset(&r->net.base.arena);
			brs_buf_reset(&cursor);
			continue;
		}
		if (status != 200) {
			rc = status == 400 ? BRS_ERR_INVALID : BRS_ERR_NET;
			break;
		}
		if ((rc = parse_list(r, (const char *)r->scratch.data, r->scratch.len)) < 0)
			break;
		// repeated subdirectories of neighboring pages are merged when the list is sorted
		if (!cursor.len) {
			resp->status = 200;
			break;
		}
		if (++pages >= LIST_PAGES_MAX) {
			rc = BRS_ERR_CORRUPT;
			break;
		}
	}
	brs_buf_free(&cursor);
	return rc;
}

static int relay_notify(struct brs_relay_t *r, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(relay_url(r, "notify", ""));
	size_t tl		= 0;
	const char *tag = brs_notify_tag(req->path, &tl);
	if (!tag)
		return BRS_ERR_INVALID;
	// the tag is of [a-z0-9._-] (the path was checked): nothing to escape in JSON
	brs_buf_reset(&r->scratch);
	BRS_TRY(brs_buf_printf(&r->scratch, "{\"from\":\"%.*s\"}", (int)tl, tag));
	brs_buf_t out			 = BRS_BUF_INIT;
	struct brs_http_call_t c = {
			.method	  = "POST",
			.url	  = (const char *)r->urlbuf.data,
			.has_body = true,
			.body	  = r->scratch.data,
			.body_len = r->scratch.len,
			.out	  = &out,
	};
	int rc = brs_http_header(&c.headers, "%s", r->auth);
	if (rc == BRS_OK)
		rc = brs_http_header(&c.headers, "Content-Type: application/json");
	if (rc == BRS_OK)
		rc = brs_http_perform(&r->net.http, &c);
	if (rc == BRS_OK) {
		if (brs_http_ok(c.status))
			resp->status = 204;
		else
			rc = c.status == 400 ? BRS_ERR_INVALID : BRS_ERR_NET;
	}
	brs_http_call_free(&c);
	brs_buf_free(&out);
	return rc;
}

static int relay_exec(brs_transport_t *t, const struct brs_req_t *req, struct brs_resp_t *resp) {
	struct brs_relay_t *r = (struct brs_relay_t *)t;
	switch (req->kind) {
	case BRS_REQ_GET:
		return relay_get(r, req, resp);
	case BRS_REQ_PUT:
		return relay_put(r, req, resp);
	case BRS_REQ_DELETE:
		return relay_delete(r, req, resp);
	case BRS_REQ_LIST:
		return relay_list(r, req, resp);
	case BRS_REQ_NOTIFY:
		return relay_notify(r, req, resp);
	}
	return BRS_ERR_INVALID;
}


/* =========================================================
 * the realtime listener
 * ========================================================= */

#if LIBCURL_VERSION_NUM >= 0x075600 && defined(CURLWS_TEXT)
#define HAVE_WS 1
#endif

#ifdef HAVE_WS

#define POLL_MS 500 // how often *stop is checked
#define BACKOFF_MAX_S 60
#define MSG_MAX 4096 // a poke is tiny: longer messages are skipped

static bool curl_has_ws(bool tls) {
	const curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
	for (const char *const *p = v->protocols; p && *p; p++)
		if (strcmp(*p, tls ? "wss" : "ws") == 0)
			return true;
	return false;
}

static int64_t now_s(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec;
}

// the string value of "key" in a flat JSON object, if it has no escapes; NULL otherwise
static const char *json_str(const char *msg, size_t len, const char *key, size_t *vlen) {
	char pat[32];
	const int pl = snprintf(pat, sizeof pat, "\"%s\"", key);
	for (const char *p = msg; (size_t)(msg + len - p) > (size_t)pl; p++) {
		if (memcmp(p, pat, (size_t)pl) != 0)
			continue;
		const char *q = p + pl, *end = msg + len;
		while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n'))
			q++;
		if (q >= end || *q++ != ':')
			continue;
		while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n'))
			q++;
		if (q >= end || *q++ != '"')
			continue;
		const char *e = memchr(q, '"', (size_t)(end - q));
		if (!e || memchr(q, '\\', (size_t)(e - q)))
			return NULL;
		*vlen = (size_t)(e - q);
		return q;
	}
	return NULL;
}

// a whole text message: a poke calls on_poke; anything else ("pong") is ignored
static int on_message(const char *msg, size_t len, int (*on_poke)(void *, const char *), void *arg) {
	size_t tl, fl;
	const char *type = json_str(msg, len, "type", &tl);
	if (!type || tl != 4 || memcmp(type, "poke", 4) != 0)
		return 0;
	const char *from = json_str(msg, len, "from", &fl);
	char tag[128];
	if (!from || fl >= sizeof tag)
		return 0;
	memcpy(tag, from, fl);
	tag[fl] = 0;
	return on_poke(arg, tag);
}

struct ws_t {
	CURL *curl;
	curl_socket_t sock;
	char msg[MSG_MAX];
	size_t msg_len;
	bool msg_skip;	// the message being received is too long
	int64_t pinged; // when the last "ping" went out
	bool pong_due;	// and no "pong" came back yet
};

// read what is there: BRS_OK when nothing more is, a non-zero value of on_poke (also in
// *poked), BRS_ERR_NET
static int ws_drain(struct ws_t *w, int (*on_poke)(void *, const char *), void *arg, int *poked) {
	for (;;) {
		char buf[1024];
		size_t n						 = 0;
		const struct curl_ws_frame *meta = NULL;
		const CURLcode e				 = curl_ws_recv(w->curl, buf, sizeof buf, &n, &meta);
		if (e == CURLE_AGAIN)
			return BRS_OK;
		if (e != CURLE_OK || !meta)
			return BRS_ERR_NET;
		if (meta->flags & CURLWS_CLOSE)
			return BRS_ERR_NET;
		if (!(meta->flags & CURLWS_TEXT) && !(meta->flags & CURLWS_CONT))
			continue; // pings are answered by libcurl, binary frames are not ours
		if (!w->msg_skip && w->msg_len + n <= sizeof w->msg) {
			memcpy(w->msg + w->msg_len, buf, n);
			w->msg_len += n;
		} else
			w->msg_skip = true;
		if (meta->bytesleft == 0 && !(meta->flags & CURLWS_CONT)) {
			const bool skip = w->msg_skip;
			const size_t ml = w->msg_len;
			w->msg_len		= 0;
			w->msg_skip		= false;
			if (!skip && ml == 4 && memcmp(w->msg, "pong", 4) == 0)
				w->pong_due = false;
			else if (!skip) {
				const int rc = on_message(w->msg, ml, on_poke, arg);
				if (rc)
					return *poked = rc;
			}
		}
	}
}

// one connection: connect, then read until *stop, an error or a non-zero on_poke (then also in
// *poked, as it may look like any error). *connected tells whether the upgrade went through
static int ws_session(struct brs_relay_t *r, const char *url, int (*on_poke)(void *, const char *), void *arg, volatile int *stop,
		bool *connected, int *poked) {
	struct ws_t w = {.curl = curl_easy_init()};
	*connected	  = false;
	if (!w.curl)
		return BRS_ERR_NOMEM;
	struct curl_slist *headers = NULL;
	int rc					   = brs_http_header(&headers, "%s", r->auth);
	CURLcode e				   = CURLE_OK;
	if (rc == BRS_OK) {
		e = curl_easy_setopt(w.curl, CURLOPT_URL, url);
		if (e == CURLE_OK)
			e = curl_easy_setopt(w.curl, CURLOPT_CONNECT_ONLY, 2L);
		if (e == CURLE_OK)
			e = curl_easy_setopt(w.curl, CURLOPT_HTTPHEADER, headers);
		if (e == CURLE_OK)
			e = curl_easy_setopt(w.curl, CURLOPT_NOSIGNAL, 1L);
		if (e == CURLE_OK)
			e = curl_easy_setopt(w.curl, CURLOPT_CONNECTTIMEOUT, r->net.http.connect_timeout);
		if (e == CURLE_OK)
			e = curl_easy_setopt(w.curl, CURLOPT_USERAGENT, "beresta/0.1");
		if (e != CURLE_OK)
			rc = BRS_ERR_STATE;
	}
	if (rc == BRS_OK) {
		e		  = curl_easy_perform(w.curl);
		long code = 0;
		curl_easy_getinfo(w.curl, CURLINFO_RESPONSE_CODE, &code);
		if (code == 401 || code == 403)
			rc = BRS_ERR_AUTH;
		else if (e != CURLE_OK || code != 101)
			rc = BRS_ERR_NET;
		else if (curl_easy_getinfo(w.curl, CURLINFO_ACTIVESOCKET, &w.sock) != CURLE_OK || w.sock == CURL_SOCKET_BAD)
			rc = BRS_ERR_NET;
	}
	if (rc == BRS_OK) {
		*connected = true;
		w.pinged   = now_s();
		// pokes sent while we were away are lost: let the caller look
		rc = *poked = on_poke(arg, NULL);
	}
	while (rc == BRS_OK && !*stop) {
		// data may already sit in libcurl's buffers (TLS), so drain before waiting as well
		rc = ws_drain(&w, on_poke, arg, poked);
		if (rc != BRS_OK)
			break;
		struct pollfd pfd = {.fd = w.sock, .events = POLLIN};
		const int pr	  = poll(&pfd, 1, POLL_MS);
		if (pr < 0 && errno != EINTR) {
			rc = BRS_ERR_NET;
			break;
		}
		const int64_t now = now_s();
		if (w.pong_due && now - w.pinged >= r->pong_wait_s) {
			rc = BRS_ERR_NET;
			break;
		}
		if (!w.pong_due && now - w.pinged >= r->ping_every_s) {
			size_t sent = 0;
			if (curl_ws_send(w.curl, "ping", 4, &sent, 0, CURLWS_TEXT) != CURLE_OK || sent != 4) {
				rc = BRS_ERR_NET;
				break;
			}
			w.pinged   = now;
			w.pong_due = true;
		}
	}
	if (*connected && *stop && rc == BRS_OK) {
		size_t sent = 0;
		curl_ws_send(w.curl, "", 0, &sent, 0, CURLWS_CLOSE);
	}
	curl_slist_free_all(headers);
	curl_easy_cleanup(w.curl);
	return rc;
}

static int relay_listen(brs_transport_t *t, int (*on_poke)(void *arg, const char *from), void *arg, volatile int *stop) {
	struct brs_relay_t *r = (struct brs_relay_t *)t;
	const bool tls		  = strncmp(r->url, "https://", 8) == 0;
	if (!curl_has_ws(tls))
		return BRS_ERR_STATE;
	// ws(s)://host/v1/ws
	char *url = brs_http_strf("%s%s/v1/ws", tls ? "wss" : "ws", strchr(r->url, ':'));
	if (!url)
		return BRS_ERR_NOMEM;
	long backoff = 1;
	int rc		 = BRS_OK;
	while (!*stop) {
		bool connected;
		int poked			= 0;
		const int64_t start = now_s();
		rc					= ws_session(r, url, on_poke, arg, stop, &connected, &poked);
		if (poked) {
			rc = poked;
			break;
		}
		if (rc != BRS_ERR_NET)
			break; // stopped, or nothing a reconnect would fix (the secret, memory)
		rc = BRS_OK;
		// a connection that lived a while was fine: start the backoff over
		if (connected && now_s() - start > BACKOFF_MAX_S)
			backoff = 1;
		for (long waited = 0; waited < backoff * 1000 && !*stop; waited += POLL_MS)
			poll(NULL, 0, POLL_MS);
		backoff = MIN(backoff * 2, BACKOFF_MAX_S);
	}
	free(url);
	return rc;
}

#else

static int relay_listen(brs_transport_t *t, int (*on_poke)(void *arg, const char *from), void *arg, volatile int *stop) {
	return BRS_ERR_STATE;
}

#endif


/* =========================================================
 * construction
 * ========================================================= */

static void relay_free(brs_transport_t *t) {
	struct brs_relay_t *r = (struct brs_relay_t *)t;
	brs_http_free(&r->net.http);
	free(r->url);
	if (r->auth)
		memset(r->auth, 0, strlen(r->auth));
	free(r->auth);
	brs_buf_free(&r->urlbuf);
	brs_buf_free(&r->scratch);
	brs_tr_release(t);
	free(r);
}

static const struct brs_transport_ops_t relay_ops = {.exec = relay_exec, .free = relay_free, .listen = relay_listen, .net = true};

void brs_transport_relay_set_ping(brs_transport_t *t, long every_s, long wait_s) {
	if (t && t->ops == &relay_ops) {
		((struct brs_relay_t *)t)->ping_every_s = every_s;
		((struct brs_relay_t *)t)->pong_wait_s	= wait_s;
	}
}

void brs_relay_set_page_size(brs_transport_t *t, unsigned n) {
	if (t->ops == &relay_ops)
		((struct brs_relay_t *)t)->page_size = n;
}

int brs_transport_relay(brs_transport_t **t, const struct brs_relay_cfg_t *cfg) {
	if (!t || !cfg)
		return BRS_ERR_INVALID;
	*t = NULL;
	if (!brs_http_url_ok(cfg->url) || strpbrk(cfg->url, "?#") || !cfg->secret || !*cfg->secret)
		return BRS_ERR_INVALID;
	// the secret goes into a header line: printable ASCII only, so it cannot end it
	for (const char *s = cfg->secret; *s; s++)
		if (*s < 0x21 || *s > 0x7e)
			return BRS_ERR_INVALID;
	struct brs_relay_t *r = calloc(1, sizeof *r);
	if (!r)
		return BRS_ERR_NOMEM;
	brs_tr_init(&r->net.base, &relay_ops);
	int rc = brs_http_init(&r->net.http);
	if (rc < 0) {
		free(r);
		return rc;
	}
	size_t ul = strlen(cfg->url);
	while (ul && cfg->url[ul - 1] == '/')
		ul--;
	r->ping_every_s = 30;
	r->pong_wait_s	= 10;
	r->url			= brs_http_strf("%.*s", (int)ul, cfg->url);
	r->auth			= brs_http_strf("Authorization: Bearer %s", cfg->secret);
	if (!r->url || !r->auth) {
		relay_free(&r->net.base);
		return BRS_ERR_NOMEM;
	}
	*t = &r->net.base;
	return BRS_OK;
}
