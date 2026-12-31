#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "transport/http.h"


/* =========================================================
 * HTTP over libcurl
 * ========================================================= */

// the start of an error body is kept (S3 puts its error code there); the rest is dropped
#define ERR_BODY_MAX (64 * 1024)
#define RETRY_DELAY_MS 300

int brs_http_init(struct brs_http_t *h) {
	memset(h, 0, sizeof *h);
	// reference-counted and thread-safe in the libcurl versions we build with (>= 7.84); the
	// one piece of global state of the network storages
	if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
		return BRS_ERR_NET;
	h->curl = curl_easy_init();
	if (!h->curl) {
		curl_global_cleanup();
		return BRS_ERR_NOMEM;
	}
	h->connect_timeout = 15;
	h->idle_timeout	   = 30;
	h->total_timeout   = BRS_HTTP_DEADLINE_S;
	return BRS_OK;
}

static uint64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

void brs_http_begin(struct brs_http_t *h, const struct brs_req_t *req) {
	uint64_t bytes = 0;
	if (req->kind == BRS_REQ_PUT) {
		struct stat st;
		if (!req->body_path)
			bytes = req->body_len;
		else if (stat(req->body_path, &st) == 0 && st.st_size > 0)
			bytes = (uint64_t)st.st_size;
	} else if (req->kind == BRS_REQ_GET)
		bytes = req->max_len;
	// at least 64 KiB/s for the body: slower than any line we serve, and still an end
	const uint64_t body_s = MIN(bytes >> 16, (uint64_t)30 * 24 * 3600);
	h->deadline			  = now_ms() + ((uint64_t)h->total_timeout + body_s) * 1000;
}

void brs_http_free(struct brs_http_t *h) {
	if (h->curl) {
		curl_easy_cleanup(h->curl);
		curl_global_cleanup();
	}
	h->curl = NULL;
}

int brs_http_header(struct curl_slist **list, const char *fmt, ...) {
	brs_buf_t b = BRS_BUF_INIT;
	va_list ap;
	va_start(ap, fmt);
	char small[256];
	const int n = vsnprintf(small, sizeof small, fmt, ap);
	va_end(ap);
	if (n < 0)
		return BRS_ERR_INVALID;
	const char *line = small;
	if ((size_t)n >= sizeof small) {
		BRS_TRY(brs_buf_reserve(&b, (size_t)n));
		va_start(ap, fmt);
		vsnprintf((char *)b.data, (size_t)n + 1, fmt, ap);
		va_end(ap);
		line = (const char *)b.data;
	}
	struct curl_slist *l = curl_slist_append(*list, line);
	brs_buf_free(&b);
	if (!l)
		return BRS_ERR_NOMEM;
	*list = l;
	return BRS_OK;
}

void brs_http_call_free(struct brs_http_call_t *c) {
	curl_slist_free_all(c->headers);
	c->headers = NULL;
	brs_buf_free(&c->etag);
	brs_buf_free(&c->captured);
}

int brs_http_qenc(brs_buf_t *out, const char *s, size_t len) {
	static const char hex[] = "0123456789ABCDEF";
	for (size_t i = 0; i < len; i++) {
		const unsigned char c = (unsigned char)s[i];
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
			BRS_TRY(brs_buf_put_u8(out, c));
		else {
			const char e[3] = {'%', hex[c >> 4], hex[c & 15]};
			BRS_TRY(brs_buf_append(out, e, 3));
		}
	}
	return BRS_OK;
}

char *brs_http_strf(const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	char tmp[1];
	const int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
	va_end(ap);
	if (n < 0)
		return NULL;
	char *s = malloc((size_t)n + 1);
	if (!s)
		return NULL;
	va_start(ap, fmt);
	vsnprintf(s, (size_t)n + 1, fmt, ap);
	va_end(ap);
	return s;
}

void brs_transport_set_timeouts(brs_transport_t *t, long connect_s, long idle_s) {
	if (!t || !t->ops->net)
		return;
	struct brs_http_t *h = &((struct brs_net_t *)t)->http;
	h->connect_timeout	 = connect_s;
	h->idle_timeout		 = idle_s;
}

void brs_transport_set_deadline(brs_transport_t *t, long total_s) {
	if (t && t->ops->net)
		((struct brs_net_t *)t)->http.total_timeout = total_s;
}

void brs_transport_set_page_size(brs_transport_t *t, unsigned n) {
	if (!t)
		return;
	brs_s3_set_page_size(t, n);
	brs_relay_set_page_size(t, n);
}

bool brs_http_url_ok(const char *url) {
	return url && ((strncmp(url, "http://", 7) == 0 && url[7]) || (strncmp(url, "https://", 8) == 0 && url[8]));
}

// a dotted IPv4 address 127.x.y.z, strictly (127.evil.example is a name, not an address)
static bool ipv4_loopback(const char *h, size_t len) {
	unsigned parts = 0, value = 0, digits = 0, first = 0;
	for (size_t i = 0; i <= len; i++) {
		if (i == len || h[i] == '.') {
			if (!digits || value > 255)
				return false;
			if (parts++ == 0)
				first = value;
			value = digits = 0;
		} else if (h[i] >= '0' && h[i] <= '9' && digits < 3) {
			value = value * 10 + (unsigned)(h[i] - '0');
			digits++;
		} else
			return false;
	}
	return parts == 4 && first == 127;
}

bool brs_http_url_safe(const char *url, bool insecure) {
	if (strncmp(url, "https://", 8) == 0 || insecure)
		return true;
	if (strncmp(url, "http://", 7) != 0)
		return false;
	// the host of the authority: after any user part, before the port
	const char *a	  = url + 7;
	const size_t alen = strcspn(a, "/?#");
	for (size_t i = alen; i > 0; i--)
		if (a[i - 1] == '@') {
			a += i;
			break;
		}
	const size_t rest = alen - (size_t)(a - (url + 7));
	if (rest >= 5 && strncmp(a, "[::1]", 5) == 0)
		return rest == 5 || a[5] == ':';
	const size_t hlen = strcspn(a, ":/?#");
	if (hlen > rest)
		return false;
	return (hlen == 9 && strncasecmp(a, "localhost", 9) == 0) || ipv4_loopback(a, hlen);
}


/* =========================================================
 * one request
 * ========================================================= */

struct ctx_t {
	struct brs_http_t *h;
	struct brs_http_call_t *c;
	size_t off;	  // into the body in memory
	FILE *in;	  // the body from a file
	FILE *file;	  // the 2xx body into save_path
	uint64_t got; // bytes of the 2xx body so far
	int rc;		  // a local error that stopped the transfer
};

static size_t on_read(char *buf, size_t size, size_t n, void *arg) {
	struct ctx_t *x	  = arg;
	const size_t want = size * n;
	if (x->in) {
		const size_t got = fread(buf, 1, want, x->in);
		if (got == 0 && ferror(x->in)) {
			x->rc = BRS_ERR_IO;
			return CURL_READFUNC_ABORT;
		}
		return got;
	}
	const size_t m = MIN(x->c->body_len - x->off, want);
	if (m)
		memcpy(buf, x->c->body + x->off, m);
	x->off += m;
	return m;
}

// curl rewinds the body to send it again (a 307, an auth round trip, a reused connection that died)
static int on_seek(void *arg, curl_off_t offset, int origin) {
	struct ctx_t *x = arg;
	if (origin != SEEK_SET || offset < 0)
		return CURL_SEEKFUNC_CANTSEEK;
	if (x->in)
		return fseeko(x->in, (off_t)offset, SEEK_SET) == 0 ? CURL_SEEKFUNC_OK : CURL_SEEKFUNC_FAIL;
	if ((uint64_t)offset > x->c->body_len)
		return CURL_SEEKFUNC_FAIL;
	x->off = (size_t)offset;
	return CURL_SEEKFUNC_OK;
}

static size_t on_header(char *buf, size_t size, size_t n, void *arg) {
	struct ctx_t *x	 = arg;
	const size_t len = size * n;
	// a new status line (after a 100 Continue): the headers so far were not the response's
	if (len >= 5 && memcmp(buf, "HTTP/", 5) == 0) {
		brs_buf_reset(&x->c->etag);
		brs_buf_reset(&x->c->captured);
		return len;
	}
	brs_buf_t *into		  = NULL;
	const char *colon	  = memchr(buf, ':', len);
	const size_t name_len = colon ? (size_t)(colon - buf) : 0;
	if (name_len == 4 && strncasecmp(buf, "etag", 4) == 0)
		into = &x->c->etag;
	else if (x->c->capture && name_len == strlen(x->c->capture) && strncasecmp(buf, x->c->capture, name_len) == 0)
		into = &x->c->captured;
	if (into) {
		// the value without the spaces around it and the line end
		const char *v = colon + 1, *end = buf + len;
		while (v < end && (*v == ' ' || *v == '\t'))
			v++;
		while (end > v && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ' || end[-1] == '\t'))
			end--;
		brs_buf_reset(into);
		if (brs_buf_append(into, v, (size_t)(end - v)) < 0 || brs_buf_cstr(into) < 0) {
			x->rc = BRS_ERR_NOMEM;
			return 0;
		}
	}
	return len;
}

static size_t on_write(char *p, size_t size, size_t n, void *arg) {
	struct ctx_t *x	 = arg;
	const size_t len = size * n;
	long code		 = 0;
	curl_easy_getinfo(x->h->curl, CURLINFO_RESPONSE_CODE, &code);
	// the limit is on what the storage answers, not on its error pages (a 404 is the answer)
	if (x->c->max_len && brs_http_ok(code)) {
		curl_off_t announced = -1;
		if (x->got == 0)
			curl_easy_getinfo(x->h->curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &announced);
		x->got += len;
		if (x->got > x->c->max_len || (announced > 0 && (uint64_t)announced > x->c->max_len)) {
			x->rc = BRS_ERR_RANGE;
			return 0;
		}
	}
	if (x->c->save_path && brs_http_ok(code)) {
		if (!x->file) {
			const int fd = open(x->c->save_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
			if (fd < 0 || !(x->file = fdopen(fd, "wb"))) {
				if (fd >= 0) {
					close(fd);
					unlink(x->c->save_path);
				}
				x->rc = BRS_ERR_IO;
				return 0;
			}
		}
		if (fwrite(p, 1, len, x->file) != len) {
			x->rc = BRS_ERR_IO;
			return 0;
		}
		return len;
	}
	if (!x->c->out || (!brs_http_ok(code) && x->c->out->len >= ERR_BODY_MAX))
		return len;
	if (brs_buf_append(x->c->out, p, len) < 0) {
		x->rc = BRS_ERR_NOMEM;
		return 0;
	}
	return len;
}

static bool stopped(const struct brs_http_t *h) { return h->stop && *h->stop; }

// asked by libcurl about once a second and whenever bytes move: non-zero ends the transfer
static int on_progress(void *arg, curl_off_t dl_total, curl_off_t dl_now, curl_off_t ul_total, curl_off_t ul_now) { return stopped(arg); }

static int setup(struct ctx_t *x) {
	struct brs_http_t *h	  = x->h;
	struct brs_http_call_t *c = x->c;
	CURL *curl				  = h->curl;
	curl_easy_reset(curl);
	CURLcode e = CURLE_OK;
#define OPT(o, v)                                                                                                                          \
	do {                                                                                                                                   \
		if (e == CURLE_OK)                                                                                                                 \
			e = curl_easy_setopt(curl, o, v);                                                                                              \
	} while (0)
	OPT(CURLOPT_URL, c->url);
	OPT(CURLOPT_NOSIGNAL, 1L);
	OPT(CURLOPT_ERRORBUFFER, h->errbuf);
	OPT(CURLOPT_USERAGENT, "beresta/0.1");
	OPT(CURLOPT_CONNECTTIMEOUT, h->connect_timeout);
	OPT(CURLOPT_LOW_SPEED_LIMIT, 1L);
	OPT(CURLOPT_LOW_SPEED_TIME, h->idle_timeout);
	if (h->stop) {
		OPT(CURLOPT_NOPROGRESS, 0L);
		OPT(CURLOPT_XFERINFOFUNCTION, on_progress);
		OPT(CURLOPT_XFERINFODATA, h);
	}
	if (h->deadline) {
		const uint64_t now = now_ms();
		OPT(CURLOPT_TIMEOUT_MS, (long)(h->deadline > now ? MIN(h->deadline - now, (uint64_t)LONG_MAX) : 1));
	}
	OPT(CURLOPT_SSL_VERIFYPEER, 1L);
	OPT(CURLOPT_SSL_VERIFYHOST, 2L);
	OPT(CURLOPT_FOLLOWLOCATION, 0L);
#if LIBCURL_VERSION_NUM >= 0x075500
	OPT(CURLOPT_PROTOCOLS_STR, "http,https");
#else
	OPT(CURLOPT_PROTOCOLS, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS));
#endif
	OPT(CURLOPT_HEADERFUNCTION, on_header);
	OPT(CURLOPT_HEADERDATA, x);
	OPT(CURLOPT_WRITEFUNCTION, on_write);
	OPT(CURLOPT_WRITEDATA, x);
	OPT(CURLOPT_HTTPHEADER, c->headers);
	if (h->sigv4) {
		OPT(CURLOPT_AWS_SIGV4, h->sigv4);
		OPT(CURLOPT_USERNAME, h->user);
		OPT(CURLOPT_PASSWORD, h->password);
	} else if (h->basic) {
		OPT(CURLOPT_HTTPAUTH, (long)CURLAUTH_BASIC);
		OPT(CURLOPT_USERNAME, h->user ? h->user : "");
		OPT(CURLOPT_PASSWORD, h->password ? h->password : "");
	}
	if (c->has_body) {
		curl_off_t size = (curl_off_t)c->body_len;
		if (c->body_path) {
			struct stat st;
			if (fstat(fileno(x->in), &st) < 0)
				return BRS_ERR_IO;
			size = (curl_off_t)st.st_size;
		}
		OPT(CURLOPT_UPLOAD, 1L);
		OPT(CURLOPT_READFUNCTION, on_read);
		OPT(CURLOPT_READDATA, x);
		OPT(CURLOPT_SEEKFUNCTION, on_seek);
		OPT(CURLOPT_SEEKDATA, x);
		OPT(CURLOPT_INFILESIZE_LARGE, size);
		if (strcmp(c->method, "PUT") != 0)
			OPT(CURLOPT_CUSTOMREQUEST, c->method);
	} else if (strcmp(c->method, "HEAD") == 0)
		OPT(CURLOPT_NOBODY, 1L);
	else if (strcmp(c->method, "GET") == 0)
		OPT(CURLOPT_HTTPGET, 1L);
	else
		OPT(CURLOPT_CUSTOMREQUEST, c->method);
#undef OPT
	// an option this libcurl lacks is a build problem, not the network's
	return e == CURLE_OK ? BRS_OK : e == CURLE_OUT_OF_MEMORY ? BRS_ERR_NOMEM : BRS_ERR_STATE;
}

static void sleep_ms(long ms) {
	struct timespec ts = {ms / 1000, (ms % 1000) * 1000000};
	while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
	}
}

int brs_http_perform(struct brs_http_t *h, struct brs_http_call_t *c) {
	// no "Expect: 100-continue": our bodies are mostly small, and a server that ignores it
	// would cost a second per request
	BRS_TRY(brs_http_header(&c->headers, "Expect:"));
	for (int attempt = 0;; attempt++) {
		struct ctx_t x = {.h = h, .c = c};
		c->status	   = 0;
		brs_buf_reset(&c->etag);
		brs_buf_reset(&c->captured);
		if (c->out)
			brs_buf_reset(c->out);
		if (c->has_body && c->body_path) {
			const int fd = open(c->body_path, O_RDONLY | O_CLOEXEC);
			if (fd < 0 || !(x.in = fdopen(fd, "rb"))) {
				if (fd >= 0)
					close(fd);
				return BRS_ERR_IO;
			}
		}
		// the deadline of the request may have passed in an earlier call of it
		int rc	  = stopped(h) || (h->deadline && now_ms() >= h->deadline) ? BRS_ERR_NET : setup(&x);
		long code = 0;
		if (rc == BRS_OK) {
			const CURLcode res = curl_easy_perform(h->curl);
			curl_easy_getinfo(h->curl, CURLINFO_RESPONSE_CODE, &code);
			if (x.rc < 0)
				rc = x.rc; // ours, not the network's
			else if (res != CURLE_OK)
				rc = BRS_ERR_NET;
			else if (code == 401 || code == 403)
				rc = BRS_ERR_AUTH;
			else if (code == 413)
				rc = BRS_ERR_RANGE;
			else if (code < 100 || (code >= 500 && code != 501))
				rc = BRS_ERR_NET;
		}
		if (x.in)
			fclose(x.in);
		if (x.file && fclose(x.file) != 0 && rc == BRS_OK)
			rc = BRS_ERR_IO;
		if (c->save_path) {
			if (x.file && (rc < 0 || !brs_http_ok(code)))
				unlink(c->save_path);
			else if (!x.file && rc == BRS_OK && brs_http_ok(code)) {
				// an empty body never reached on_write
				const int fd = open(c->save_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
				if (fd < 0)
					rc = BRS_ERR_IO;
				else
					close(fd);
			}
		}
		if (rc == BRS_ERR_NET && c->retry && attempt == 0 && !stopped(h) && !(h->deadline && now_ms() + RETRY_DELAY_MS >= h->deadline)) {
			sleep_ms(RETRY_DELAY_MS);
			continue;
		}
		c->status = code;
		return rc;
	}
}
