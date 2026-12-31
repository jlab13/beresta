#include <curl/curl.h>

#include "mock.h"
#include "suite.h"
#include "transport/http.h"


/* =========================================================
 * the relay storage against a mock of the Worker (docs/relay.md) in a thread
 * ========================================================= */

#define SECRET "test-secret-0123456789"

struct obj_t {
	char path[600];
	uint8_t *data;
	size_t len;
	char etag[40];
};

struct relay_mock_t {
	pthread_mutex_t mu;
	struct obj_t objs[512];
	int n;
	unsigned etag_seq;
	int ws_fds[16];
	int n_ws;
	int ws_connects;
	char last_from[128];
	int notifies;
	int list_requests;
	// failure modes
	volatile int fail_status; // answer everything with this
	volatile bool hang;		  // answer nothing
	volatile bool trickle;	  // answer a byte at a time, forever
	volatile bool no_length;  // objects without a Content-Length (the end is the close)
	volatile bool no_pong;
	volatile int bad_cursors; // refuse this many cursors
};

static struct relay_mock_t g_relay;
static struct mock_t g_mock;

static struct obj_t *find_obj(struct relay_mock_t *r, const char *path) {
	for (int i = 0; i < r->n; i++)
		if (strcmp(r->objs[i].path, path) == 0)
			return &r->objs[i];
	return NULL;
}

static bool etag_eq(const char *a, const char *b) {
	brs_buf_t x = BRS_BUF_INIT, y = BRS_BUF_INIT;
	brs_etag_norm(&x, a, strlen(a));
	brs_etag_norm(&y, b, strlen(b));
	const bool eq = x.len == y.len && memcmp(x.data, y.data, x.len) == 0;
	brs_buf_free(&x);
	brs_buf_free(&y);
	return eq;
}

static void handle_obj(struct relay_mock_t *r, int fd, const struct mock_req_t *rq) {
	const char *path = rq->path + 6;
	if (!brs_path_valid(path, false)) {
		mock_reply(fd, 400, NULL, "bad path");
		return;
	}
	char hdr[128];
	pthread_mutex_lock(&r->mu);
	struct obj_t *o = find_obj(r, path);
	if (strcmp(rq->method, "GET") == 0) {
		const char *inm = mock_hdr(rq, "If-None-Match");
		if (!o)
			mock_reply(fd, 404, NULL, "none");
		else if (inm && etag_eq(inm, o->etag)) {
			snprintf(hdr, sizeof hdr, "ETag: %s\r\n", o->etag);
			mock_reply(fd, 304, hdr, NULL);
		} else if (r->no_length) {
			char h[256];
			const int n = snprintf(h, sizeof h, "HTTP/1.1 200 OK\r\nETag: %s\r\nConnection: close\r\n\r\n", o->etag);
			send_all(fd, h, (size_t)n);
			send_all(fd, o->data, o->len);
		} else {
			snprintf(hdr, sizeof hdr, "ETag: %s\r\nContent-Type: application/octet-stream\r\n", o->etag);
			mock_reply_ex(fd, 200, hdr, o->data, o->len, false);
		}
	} else if (strcmp(rq->method, "PUT") == 0) {
		const char *inm = mock_hdr(rq, "If-None-Match");
		if (!rq->has_length)
			mock_reply(fd, 411, NULL, "length");
		else if (inm && strcmp(inm, "*") != 0)
			mock_reply(fd, 400, NULL, "condition");
		else if (inm && o)
			mock_reply(fd, 412, NULL, "exists");
		else {
			if (!o) {
				o = &r->objs[r->n++];
				memset(o, 0, sizeof *o);
				snprintf(o->path, sizeof o->path, "%s", path);
			}
			free(o->data);
			o->data = malloc(rq->body_len + 1);
			memcpy(o->data, rq->body, rq->body_len);
			o->len = rq->body_len;
			snprintf(o->etag, sizeof o->etag, "\"%032x\"", ++r->etag_seq);
			snprintf(hdr, sizeof hdr, "ETag: %s\r\n", o->etag);
			mock_reply(fd, 200, hdr, NULL);
		}
	} else if (strcmp(rq->method, "DELETE") == 0) {
		if (o) {
			free(o->data);
			*o = r->objs[--r->n];
			memset(&r->objs[r->n], 0, sizeof r->objs[0]);
		}
		mock_reply(fd, 204, NULL, NULL);
	} else
		mock_reply(fd, 405, "Allow: GET, PUT, DELETE\r\n", "method");
	pthread_mutex_unlock(&r->mu);
}

static int str_cmp(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

static void handle_list(struct relay_mock_t *r, int fd, const struct mock_req_t *rq) {
	const char *dir = rq->path + 6;
	if (!brs_path_valid(dir, true)) {
		mock_reply(fd, 400, NULL, "bad dir");
		return;
	}
	unsigned limit = 1000, from = 0;
	const char *l = strstr(rq->query, "limit="), *c = strstr(rq->query, "cursor=");
	if (l)
		limit = (unsigned)atoi(l + 6);
	pthread_mutex_lock(&r->mu);
	r->list_requests++;
	if (c) {
		if (r->bad_cursors > 0 || c[7] != 'c') {
			if (r->bad_cursors > 0)
				r->bad_cursors--;
			pthread_mutex_unlock(&r->mu);
			mock_reply(fd, 400, NULL, "cursor");
			return;
		}
		from = (unsigned)atoi(c + 8);
	}
	// the lines of the children, sorted and unique
	const size_t dl = strlen(dir);
	char **lines	= calloc((size_t)r->n + 1, sizeof *lines);
	size_t n		= 0;
	for (int i = 0; i < r->n; i++) {
		const struct obj_t *o = &r->objs[i];
		if (strncmp(o->path, dir, dl) != 0)
			continue;
		const char *rest  = o->path + dl;
		const char *slash = strchr(rest, '/');
		char line[700];
		if (slash)
			snprintf(line, sizeof line, "%.*s/\t0\t-\n", (int)(slash - rest), rest);
		else
			snprintf(line, sizeof line, "%s\t%zu\t%s\n", rest, o->len, o->etag);
		lines[n++] = strdup(line);
	}
	pthread_mutex_unlock(&r->mu);
	qsort(lines, n, sizeof *lines, str_cmp);
	brs_buf_t body = BRS_BUF_INIT;
	size_t shown   = 0;
	for (size_t i = 0; i < n; i++) {
		if (i && strcmp(lines[i], lines[i - 1]) == 0)
			continue;
		if (shown >= from && shown < from + limit)
			brs_buf_append(&body, lines[i], strlen(lines[i]));
		shown++;
	}
	char hdr[128] = "Content-Type: text/plain; charset=utf-8\r\n";
	if (from + limit < shown)
		snprintf(hdr + strlen(hdr), sizeof hdr - strlen(hdr), "Relay-Cursor: c%u\r\n", from + limit);
	mock_reply_ex(fd, 200, hdr, body.data, body.len, false);
	for (size_t i = 0; i < n; i++)
		free(lines[i]);
	free(lines);
	brs_buf_free(&body);
}

static void handle_notify(struct relay_mock_t *r, int fd, const struct mock_req_t *rq) {
	const char *f = strstr((const char *)rq->body, "\"from\":\"");
	char tag[80]  = "";
	if (f)
		sscanf(f + 8, "%64[a-z0-9._-]", tag);
	if (!*tag || f[8 + strlen(tag)] != '"') {
		mock_reply(fd, 400, NULL, "from");
		return;
	}
	char poke[160];
	snprintf(poke, sizeof poke, "{\"type\":\"poke\",\"from\":\"%s\"}", tag);
	pthread_mutex_lock(&r->mu);
	snprintf(r->last_from, sizeof r->last_from, "%s", tag);
	r->notifies++;
	for (int i = 0; i < r->n_ws; i++)
		ws_send(r->ws_fds[i], 1, poke, strlen(poke));
	pthread_mutex_unlock(&r->mu);
	mock_reply(fd, 204, NULL, NULL);
}

static void handle_ws(struct mock_t *m, struct relay_mock_t *r, int fd, const struct mock_req_t *rq) {
	if (!ws_accept(fd, rq)) {
		mock_reply(fd, 426, NULL, "upgrade");
		return;
	}
	pthread_mutex_lock(&r->mu);
	r->ws_fds[r->n_ws++] = fd;
	r->ws_connects++;
	pthread_mutex_unlock(&r->mu);
	char buf[256];
	size_t len;
	for (;;) {
		const int op = ws_recv(m, fd, buf, sizeof buf, &len);
		if (op < 0 || op == 8)
			break;
		pthread_mutex_lock(&r->mu);
		if (op == 1 && len == 4 && memcmp(buf, "ping", 4) == 0 && !r->no_pong)
			ws_send(fd, 1, "pong", 4);
		pthread_mutex_unlock(&r->mu);
	}
	pthread_mutex_lock(&r->mu);
	for (int i = 0; i < r->n_ws; i++)
		if (r->ws_fds[i] == fd)
			r->ws_fds[i] = r->ws_fds[--r->n_ws];
	pthread_mutex_unlock(&r->mu);
}

// drop every WebSocket connection, as a Worker deploy would
static void kick_ws(struct relay_mock_t *r) {
	pthread_mutex_lock(&r->mu);
	for (int i = 0; i < r->n_ws; i++)
		shutdown(r->ws_fds[i], SHUT_RDWR);
	pthread_mutex_unlock(&r->mu);
}

static void relay_handler(struct mock_t *m, int fd, const struct mock_req_t *rq) {
	struct relay_mock_t *r = m->arg;
	if (r->hang) {
		while (!m->stop && r->hang)
			sleep_ms(20);
		return;
	}
	if (r->fail_status) {
		mock_reply(fd, r->fail_status, NULL, "failure");
		return;
	}
	if (r->trickle) {
		static const char h[] = "HTTP/1.1 200 OK\r\nContent-Length: 1000000\r\n\r\n";
		bool ok				  = send_all(fd, h, sizeof h - 1);
		while (ok && !m->stop && r->trickle) {
			ok = send_all(fd, "t", 1);
			sleep_ms(200);
		}
		return;
	}
	const char *auth = mock_hdr(rq, "Authorization");
	if (!auth || strcmp(auth, "Bearer " SECRET) != 0)
		mock_reply(fd, 401, "WWW-Authenticate: Bearer\r\n", "secret");
	else if (strncmp(rq->path, "/v1/o/", 6) == 0)
		handle_obj(r, fd, rq);
	else if (strncmp(rq->path, "/v1/l/", 6) == 0 && strcmp(rq->method, "GET") == 0)
		handle_list(r, fd, rq);
	else if (strcmp(rq->path, "/v1/notify") == 0 && strcmp(rq->method, "POST") == 0)
		handle_notify(r, fd, rq);
	else if (strcmp(rq->path, "/v1/ws") == 0)
		handle_ws(m, r, fd, rq);
	else
		mock_reply(fd, 404, NULL, "route");
}

static int relay_open(brs_transport_t **t, const char *secret) {
	char url[128];
	snprintf(url, sizeof url, "http://127.0.0.1:%d/", g_mock.port);
	const struct brs_relay_cfg_t cfg = {.url = url, .secret = secret};
	return brs_transport_relay(t, &cfg);
}


/* =========================================================
 * the relay's own behavior
 * ========================================================= */

TEST(relay_notify_sends_the_tag) {
	struct brs_resp_t resp;
	struct brs_req_t r = notify_req("{\"from\":\"00aa11bb22cc33dd\"}");
	const int before   = g_relay.notifies;
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 204);
	CHECK_EQ_INT(g_relay.notifies, before + 1);
	CHECK_EQ_STR(g_relay.last_from, "00aa11bb22cc33dd");
	// a body the relay refuses
	r = notify_req("{\"from\":\"Not A Tag\"}");
	CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
}

TEST(relay_etags_are_the_relays) {
	struct brs_resp_t resp;
	CHECK_OK(put_str("rt/obj", "x", false, &resp));
	CHECK_EQ_INT(strlen(resp.etag), 32); // "<32 hex>" without the quotes
	pthread_mutex_lock(&g_relay.mu);
	char want[40];
	snprintf(want, sizeof want, "%s", find_obj(&g_relay, "rt/obj")->etag);
	pthread_mutex_unlock(&g_relay.mu);
	CHECK(etag_eq(resp.etag, want));
}

TEST(relay_list_pages) {
	struct brs_resp_t resp;
	static const char *const names[] = {"pages/e", "pages/a", "pages/d/1", "pages/c", "pages/b", "pages/d/2", "pages/f/x", NULL};
	for (size_t i = 0; names[i]; i++)
		CHECK_OK(put_str(names[i], "v", false, &resp));
	brs_transport_set_page_size(g_t, 2);
	int before = g_relay.list_requests;
	CHECK_OK(list_dir("pages/", &resp));
	CHECK_EQ_INT(resp.n_entries, 6);
	CHECK_EQ_STR(resp.entries[0].name, "a");
	CHECK_EQ_STR(resp.entries[3].name, "d/");
	CHECK_EQ_STR(resp.entries[5].name, "f/");
	CHECK_EQ_INT(g_relay.list_requests - before, 3);

	// a cursor R2 does not take: the list starts over
	g_relay.bad_cursors = 1;
	before				= g_relay.list_requests;
	CHECK_OK(list_dir("pages/", &resp));
	CHECK_EQ_INT(resp.n_entries, 6);
	CHECK_EQ_INT(g_relay.list_requests - before, 5);
	// and gives up when that does not end
	g_relay.bad_cursors = 100;
	CHECK_EQ_INT(list_dir("pages/", &resp), BRS_ERR_INVALID);
	g_relay.bad_cursors = 0;
	brs_transport_set_page_size(g_t, 0);
}

// a status for every request, and how many requests it took
static int with_status(int status, struct brs_req_t *r, struct brs_resp_t *resp, int *requests) {
	g_relay.fail_status = status;
	const int before	= mock_requests(&g_mock);
	const int rc		= brs_transport_exec(g_t, r, resp);
	*requests			= mock_requests(&g_mock) - before;
	g_relay.fail_status = 0;
	return rc;
}

TEST(relay_failures) {
	struct brs_resp_t resp;
	int n;
	struct brs_req_t get = rq(BRS_REQ_GET, "f/x");
	struct brs_req_t put = rq(BRS_REQ_PUT, "f/x");
	put.body			 = (const uint8_t *)"b";
	put.body_len		 = 1;

	CHECK_EQ_INT(with_status(500, &get, &resp, &n), BRS_ERR_NET);
	CHECK_EQ_INT(resp.status, 0);
	CHECK_EQ_INT(resp.err, BRS_ERR_NET);
	CHECK_EQ_INT(n, 2); // retried once
	CHECK_EQ_INT(with_status(503, &put, &resp, &n), BRS_ERR_NET);
	CHECK_EQ_INT(n, 2);
	put.create_only = true; // not idempotent: not retried
	CHECK_EQ_INT(with_status(502, &put, &resp, &n), BRS_ERR_NET);
	CHECK_EQ_INT(n, 1);
	put.create_only		   = false;
	struct brs_req_t notif = notify_req("{\"from\":\"abc\"}");
	CHECK_EQ_INT(with_status(500, &notif, &resp, &n), BRS_ERR_NET);
	CHECK_EQ_INT(n, 1);

	CHECK_EQ_INT(with_status(401, &get, &resp, &n), BRS_ERR_AUTH);
	CHECK_EQ_INT(resp.status, 0);
	CHECK_EQ_INT(resp.err, BRS_ERR_AUTH);
	CHECK_EQ_INT(n, 1);
	CHECK_EQ_INT(with_status(403, &put, &resp, &n), BRS_ERR_AUTH);
	CHECK_EQ_INT(with_status(413, &put, &resp, &n), BRS_ERR_RANGE);
	CHECK_EQ_INT(resp.err, BRS_ERR_RANGE);
	CHECK_EQ_INT(with_status(400, &get, &resp, &n), BRS_ERR_INVALID);
	CHECK_EQ_INT(with_status(405, &get, &resp, &n), BRS_ERR_NET);
	CHECK_EQ_INT(with_status(411, &put, &resp, &n), BRS_ERR_NET);

	// the wrong secret
	brs_transport_t *bad = NULL;
	CHECK_OK(relay_open(&bad, "wrong-secret-0123456789"));
	CHECK_EQ_INT(brs_transport_exec(bad, &get, &resp), BRS_ERR_AUTH);
	brs_transport_free(bad);
}

TEST(relay_timeouts_and_refusals) {
	struct brs_resp_t resp;
	struct brs_req_t get = rq(BRS_REQ_GET, "f/x");
	brs_transport_set_timeouts(g_t, 1, 1);
	g_relay.hang	   = true;
	const double start = now_sec();
	CHECK_EQ_INT(brs_transport_exec(g_t, &get, &resp), BRS_ERR_NET);
	const double took = now_sec() - start;
	g_relay.hang	  = false;
	CHECK(took >= 1.5 && took < 6); // two attempts of a second
	brs_transport_set_timeouts(g_t, 15, 30);

	// nobody listening
	brs_transport_t *t = NULL;
	char url[64];
	snprintf(url, sizeof url, "http://127.0.0.1:%d", free_port());
	const struct brs_relay_cfg_t cfg = {.url = url, .secret = SECRET};
	CHECK_OK(brs_transport_relay(&t, &cfg));
	CHECK_EQ_INT(brs_transport_exec(t, &get, &resp), BRS_ERR_NET);
	CHECK_EQ_INT(resp.err, BRS_ERR_NET);
	brs_transport_free(t);
}

TEST(relay_limits_while_reading) {
	struct brs_resp_t resp;
	static uint8_t big[200000];
	memset(big, 'b', sizeof big);
	struct brs_req_t put = rq(BRS_REQ_PUT, "lim2/big");
	put.body			 = big;
	put.body_len		 = sizeof big;
	CHECK_OK(brs_transport_exec(g_t, &put, &resp));
	// no Content-Length to judge by: the body is counted as it comes
	g_relay.no_length	 = true;
	struct brs_req_t get = rq(BRS_REQ_GET, "lim2/big");
	get.max_len			 = sizeof big - 1;
	CHECK_EQ_INT(brs_transport_exec(g_t, &get, &resp), BRS_ERR_RANGE);
	get.save_path = tmp_path("lim2.bin");
	CHECK_EQ_INT(brs_transport_exec(g_t, &get, &resp), BRS_ERR_RANGE);
	CHECK(!file_exists(get.save_path));
	get.save_path = NULL;
	get.max_len	  = sizeof big;
	CHECK_OK(brs_transport_exec(g_t, &get, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_EQ_INT(resp.body_len, sizeof big);
	g_relay.no_length = false;
}

static void *stop_soon(void *arg) {
	poll(NULL, 0, 300);
	*(volatile int *)arg = 1;
	return NULL;
}

// who performs the requests goes away (sync turned off, the app quitting): a request the relay
// does not answer ends within about a second, not at its timeouts
TEST(relay_stop) {
	struct brs_resp_t resp;
	struct brs_req_t get = rq(BRS_REQ_GET, "f/x");
	volatile int stop	 = 0;
	brs_transport_set_stop(g_t, &stop);
	g_relay.hang = true;
	pthread_t th;
	CHECK_EQ_INT(pthread_create(&th, NULL, stop_soon, (void *)&stop), 0);
	const double start = now_sec();
	CHECK_EQ_INT(brs_transport_exec(g_t, &get, &resp), BRS_ERR_NET);
	const double took = now_sec() - start;
	pthread_join(th, NULL);
	CHECK(took >= 0.25 && took < 3); // the timeouts are 15 s and 30 s, and it would try twice
	// stopped already: nothing is sent
	const double again = now_sec();
	CHECK_EQ_INT(brs_transport_exec(g_t, &get, &resp), BRS_ERR_NET);
	CHECK(now_sec() - again < 0.5);
	g_relay.hang = false;
	// no stop: as before
	brs_transport_set_stop(g_t, NULL);
	CHECK_OK(brs_transport_exec(g_t, &get, &resp));
}

TEST(relay_deadline) {
	struct brs_resp_t resp;
	struct brs_req_t get = rq(BRS_REQ_GET, "f/x");
	// a byte every 200 ms keeps the transfer from stalling, but not past the deadline
	brs_transport_set_timeouts(g_t, 1, 1);
	brs_transport_set_deadline(g_t, 2);
	g_relay.trickle	   = true;
	const double start = now_sec();
	CHECK_EQ_INT(brs_transport_exec(g_t, &get, &resp), BRS_ERR_NET);
	const double took = now_sec() - start;
	g_relay.trickle	  = false;
	CHECK(took >= 1.8 && took < 5);
	brs_transport_set_timeouts(g_t, 15, 30);
	brs_transport_set_deadline(g_t, BRS_HTTP_DEADLINE_S);
	CHECK_OK(put_str("f/x", "after", false, &resp));
	CHECK_EQ_INT(resp.status, 200);
}

TEST(relay_open_uris) {
	char uri[256];
	brs_transport_t *t = NULL;
	struct brs_resp_t resp;
	struct brs_req_t get = rq(BRS_REQ_GET, "pg/a/b/obj");

	snprintf(uri, sizeof uri, "relay://%s@127.0.0.1:%d", SECRET, g_mock.port);
	CHECK_OK(brs_transport_open(&t, uri));
	CHECK_OK(brs_transport_exec(t, &get, &resp));
	CHECK_EQ_INT(resp.status, 200);
	brs_transport_free(t);

	snprintf(uri, sizeof uri, "relay://:%s@127.0.0.1:%d/", SECRET, g_mock.port);
	CHECK_OK(brs_transport_open(&t, uri));
	CHECK_OK(brs_transport_exec(t, &get, &resp));
	CHECK_EQ_INT(resp.status, 200);
	brs_transport_free(t);

	setenv("BERESTA_RELAY_SECRET", SECRET, 1);
	snprintf(uri, sizeof uri, "relay://127.0.0.1:%d", g_mock.port);
	CHECK_OK(brs_transport_open(&t, uri));
	CHECK_OK(brs_transport_exec(t, &get, &resp));
	CHECK_EQ_INT(resp.status, 200);
	brs_transport_free(t);
	unsetenv("BERESTA_RELAY_SECRET");

	CHECK_EQ_INT(brs_transport_open(&t, "relays://relay.example"), BRS_ERR_INVALID); // no secret
	CHECK_EQ_INT(brs_transport_open(&t, "relays://"), BRS_ERR_INVALID);
	const struct brs_relay_cfg_t bad = {.url = "https://x", .secret = "has space"};
	CHECK_EQ_INT(brs_transport_relay(&t, &bad), BRS_ERR_INVALID);
	const struct brs_relay_cfg_t ftp = {.url = "ftp://x", .secret = SECRET};
	CHECK_EQ_INT(brs_transport_relay(&t, &ftp), BRS_ERR_INVALID);
	// https with a real name: built, not contacted
	snprintf(uri, sizeof uri, "relays://%s@relay.example:8443", SECRET);
	CHECK_OK(brs_transport_open(&t, uri));
	brs_transport_free(t);

	// the secret goes in the clear over http: to a loopback host, or when asked for
	static const char *const refused[] = {"relay.example", "relay.example:80", "127.evil.example", "127.0.0.1.evil.example", "127.0.0.256",
			"128.0.0.1", "[::1]evil", "[::2]", "localhost.evil.example", "relay.example?insecure=2", "relay.example?insecure=1&x=1",
			"relay.example?insecurely=1", "relay.example?insecure", NULL};
	for (size_t i = 0; refused[i]; i++) {
		snprintf(uri, sizeof uri, "relay://%s@%s", SECRET, refused[i]);
		CHECK_EQ_INT(brs_transport_open(&t, uri), BRS_ERR_INVALID);
	}
	static const char *const allowed[] = {"localhost", "LocalHost:8787", "127.0.0.1", "127.1.2.3:9", "[::1]", "[::1]:8787",
			"relay.example?insecure=1", "relay.example:80/?insecure=1", NULL};
	for (size_t i = 0; allowed[i]; i++) {
		snprintf(uri, sizeof uri, "relay://%s@%s", SECRET, allowed[i]);
		CHECK_OK(brs_transport_open(&t, uri));
		brs_transport_free(t);
		t = NULL;
	}
	const struct brs_relay_cfg_t lan = {.url = "http://relay.lan", .secret = SECRET};
	CHECK_EQ_INT(brs_transport_relay(&t, &lan), BRS_ERR_INVALID);
	const struct brs_relay_cfg_t lan_ok = {.url = "http://relay.lan", .secret = SECRET, .insecure = true};
	CHECK_OK(brs_transport_relay(&t, &lan_ok));
	brs_transport_free(t);
	// the parameter is not sent on
	snprintf(uri, sizeof uri, "relay://%s@127.0.0.1:%d?insecure=1", SECRET, g_mock.port);
	CHECK_OK(brs_transport_open(&t, uri));
	CHECK_OK(brs_transport_exec(t, &get, &resp));
	CHECK_EQ_INT(resp.status, 200);
	brs_transport_free(t);
}


/* =========================================================
 * the listener
 * ========================================================= */

struct listen_t {
	brs_transport_t *t;
	volatile int stop;
	int rc;
	pthread_t th;
	pthread_mutex_t mu;
	int connects;
	int pokes;
	char last[80];
};

static int on_poke(void *arg, const char *from) {
	struct listen_t *l = arg;
	pthread_mutex_lock(&l->mu);
	if (!from)
		l->connects++;
	else {
		l->pokes++;
		snprintf(l->last, sizeof l->last, "%s", from);
	}
	pthread_mutex_unlock(&l->mu);
	return from && strcmp(from, "quit") == 0 ? 7 : 0;
}

static void *listen_th(void *arg) {
	struct listen_t *l = arg;
	l->rc			   = brs_transport_listen(l->t, on_poke, l, &l->stop);
	return NULL;
}

static bool wait_for(struct listen_t *l, const int *field, int want, double timeout) {
	const double end = now_sec() + timeout;
	while (now_sec() < end) {
		pthread_mutex_lock(&l->mu);
		const int v = *field;
		pthread_mutex_unlock(&l->mu);
		if (v >= want)
			return true;
		sleep_ms(20);
	}
	return false;
}

static bool curl_ws(void) {
	const curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
	for (const char *const *p = v->protocols; p && *p; p++)
		if (strcmp(*p, "ws") == 0)
			return true;
	return false;
}

TEST(relay_listen) {
	struct listen_t l = {.t = g_t};
	pthread_mutex_init(&l.mu, NULL);
	if (!curl_ws()) {
		fprintf(stderr, "  libcurl %s has no WebSocket support: the listener says so\n", curl_version_info(CURLVERSION_NOW)->version);
		CHECK_EQ_INT(brs_transport_listen(g_t, on_poke, &l, &l.stop), BRS_ERR_STATE);
		pthread_mutex_destroy(&l.mu);
		return;
	}
	// pings every second, so the test sees them
	brs_transport_relay_set_ping(g_t, 1, 1);
	CHECK(pthread_create(&l.th, NULL, listen_th, &l) == 0);
	CHECK(wait_for(&l, &l.connects, 1, 5));

	// a poke reaches the listener while the same transport performs requests
	struct brs_resp_t resp;
	struct brs_req_t r = notify_req("{\"from\":\"0011223344556677\"}");
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 204);
	CHECK(wait_for(&l, &l.pokes, 1, 5));
	CHECK_EQ_STR(l.last, "0011223344556677");

	// a dropped connection is made again (after the backoff of a second)
	kick_ws(&g_relay);
	CHECK(wait_for(&l, &l.connects, 2, 5));
	// so is one whose pings go unanswered
	g_relay.no_pong = true;
	CHECK(wait_for(&l, &l.connects, 3, 8));
	g_relay.no_pong = false;
	CHECK(wait_for(&l, &l.connects, 3, 1));
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK(wait_for(&l, &l.pokes, 2, 5));

	// on_poke ends it with its value
	r = notify_req("{\"from\":\"quit\"}");
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	pthread_join(l.th, NULL);
	CHECK_EQ_INT(l.rc, 7);

	// and *stop
	struct listen_t s = {.t = g_t};
	pthread_mutex_init(&s.mu, NULL);
	CHECK(pthread_create(&s.th, NULL, listen_th, &s) == 0);
	CHECK(wait_for(&s, &s.connects, 1, 5));
	s.stop = 1;
	pthread_join(s.th, NULL);
	CHECK_EQ_INT(s.rc, BRS_OK);
	pthread_mutex_destroy(&s.mu);

	// a wrong secret is not retried
	brs_transport_t *bad = NULL;
	CHECK_OK(relay_open(&bad, "wrong-secret-0123456789"));
	volatile int stop = 0;
	CHECK_EQ_INT(brs_transport_listen(bad, on_poke, &l, &stop), BRS_ERR_AUTH);
	brs_transport_free(bad);
	pthread_mutex_destroy(&l.mu);
	brs_transport_relay_set_ping(g_t, 30, 10);
}

int main(void) {
	pthread_mutex_init(&g_relay.mu, NULL);
	char *tmp = temp_dir("relay");
	g_tmp	  = tmp;
	if (!tmp || mock_start(&g_mock, relay_handler, &g_relay) != 0 || relay_open(&g_t, SECRET) != BRS_OK) {
		fprintf(stderr, "cannot start the mock relay\n");
		return EXIT_FAILURE;
	}
	suite_run();
	RUN(relay_notify_sends_the_tag);
	RUN(relay_etags_are_the_relays);
	RUN(relay_list_pages);
	RUN(relay_failures);
	RUN(relay_timeouts_and_refusals);
	RUN(relay_limits_while_reading);
	RUN(relay_stop);
	RUN(relay_deadline);
	RUN(relay_open_uris);
	RUN(relay_listen);
	brs_transport_free(g_t);
	mock_stop(&g_mock);
	for (int i = 0; i < g_relay.n; i++)
		free(g_relay.objs[i].data);
	pthread_mutex_destroy(&g_relay.mu);
	rm_rf(tmp);
	free(tmp);
	return test_summary();
}
