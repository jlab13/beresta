#ifndef BRS_TRANSPORT_HTTP_H
#define BRS_TRANSPORT_HTTP_H

#include <curl/curl.h>

#include "transport/transport_int.h"


/* =========================================================
 * HTTP over libcurl for the network storages
 *
 * One easy handle per transport, reset before every request, so connections are reused. Only
 * http and https, no redirects, TLS verified, timeouts on connecting and on a stalled transfer,
 * and a deadline for a whole request (all its calls) that grows with the size of its body, as
 * blobs may be large on a slow line, but a server trickling a byte a second must not hold a
 * request forever.
 * ========================================================= */

// the deadline of a request without a body, in seconds; a body adds a second per 64 KiB
#define BRS_HTTP_DEADLINE_S 600
// the most bytes of one page of a list: S3 and the relay send at most 1000 entries a page
// (a few hundred KiB); a PROPFIND answers a whole directory at once, with verbose XML
#define BRS_LIST_PAGE_MAX ((uint64_t)8 << 20)
#define BRS_DAV_LIST_MAX ((uint64_t)64 << 20)
// the most pages of a list: BRS_LIST_ENTRIES_MAX at 100 entries a page, more than any
// storage needs, so a server paging without end is stopped
#define BRS_LIST_PAGES_MAX 1000

struct brs_http_t {
	CURL *curl;
	long connect_timeout; // seconds
	long idle_timeout;	  // seconds without a byte moving
	long total_timeout;	  // seconds: BRS_HTTP_DEADLINE_S
	uint64_t deadline;	  // of the current request, CLOCK_MONOTONIC in ms; 0: none
	// a request in flight fails (BRS_ERR_NET) within about a second once *stop is non-zero: who
	// performs it is going away (brs_transport_set_stop); NULL: never
	volatile int *stop;
	// the authentication of every request: SigV4 (sigv4 + user / password as the keys), Basic
	// (basic + user / password) or none (a bearer token is a header of the storage's own)
	const char *sigv4;
	const char *user, *password;
	bool basic;
	char errbuf[CURL_ERROR_SIZE];
};

// the start of every network storage
struct brs_net_t {
	brs_transport_t base;
	struct brs_http_t http;
};

struct brs_http_call_t {
	const char *method; // GET, HEAD, PUT, POST, DELETE, MKCOL, PROPFIND
	const char *url;
	struct curl_slist *headers; // freed by brs_http_call_free()
	// the request body, if has_body: body / body_len in memory, or the file body_path
	bool has_body;
	const uint8_t *body;
	size_t body_len;
	const char *body_path;
	// the response body goes into out (the start of a non-2xx one, for its error code), or a
	// 2xx one into the file save_path (created only then, removed if the transfer fails)
	brs_buf_t *out;
	const char *save_path;
	// the most bytes of a 2xx body (0: no limit): more is BRS_ERR_RANGE, found from the
	// Content-Length before any of it is read if the server sends one
	uint64_t max_len;
	bool retry; // idempotent: performed once more after a network error or a 5xx

	// another response header to keep ("Relay-Cursor"), into captured with a NUL
	const char *capture;

	// the result
	long status;
	brs_buf_t etag;		// the raw ETag header, empty if none
	brs_buf_t captured; // the value of the capture header, trimmed, empty if none
};

int brs_http_init(struct brs_http_t *h);
void brs_http_free(struct brs_http_t *h);
// start the deadline of a request (brs_transport_exec calls it for every network storage)
void brs_http_begin(struct brs_http_t *h, const struct brs_req_t *req);
// a header line ("Name: value") at the end of a list
int brs_http_header(struct curl_slist **list, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void brs_http_call_free(struct brs_http_call_t *c);
// perform a call: BRS_OK with c->status for an answer the storage may interpret,
// BRS_ERR_AUTH for 401 / 403, BRS_ERR_RANGE for 413 or a body over max_len, BRS_ERR_NET for a
// failed connection, a timeout, the deadline passed or a 5xx (but 501, which says what the
// server cannot do), BRS_ERR_IO for a local file
int brs_http_perform(struct brs_http_t *h, struct brs_http_call_t *c);
// whether a status is 2xx
static inline bool brs_http_ok(long status) { return status >= 200 && status < 300; }
// the max_len of the call for a list page: page_max, and what is left of the request's
// max_len (0: none) after used bytes of earlier pages; 0 if nothing is left (BRS_ERR_RANGE)
static inline uint64_t brs_list_cap(uint64_t page_max, uint64_t max_len, uint64_t used) {
	if (!max_len)
		return page_max;
	return used >= max_len ? 0 : MIN(page_max, max_len - used);
}

// percent-encode s for a query value (RFC 3986 unreserved characters stay), with no NUL
int brs_http_qenc(brs_buf_t *out, const char *s, size_t len);
// a formatted copy (malloc), NULL if out of memory
char *brs_http_strf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// the page sizes of the storages' lists (brs_transport_set_page_size)
void brs_s3_set_page_size(brs_transport_t *t, unsigned n);
void brs_relay_set_page_size(brs_transport_t *t, unsigned n);
// whether a URL starts with http:// or https://
bool brs_http_url_ok(const char *url);
// whether credentials may go to a URL in the clear: https, a loopback host over http
// (localhost, 127.0.0.0/8, [::1]: tests, a local proxy), or any if insecure (asked for)
bool brs_http_url_safe(const char *url, bool insecure);

#endif // BRS_TRANSPORT_HTTP_H
