#ifndef BRS_TRANSPORT_HTTP_H
#define BRS_TRANSPORT_HTTP_H

#include <curl/curl.h>

#include "transport/transport_int.h"


/* =========================================================
 * HTTP over libcurl for the network storages
 *
 * One easy handle per transport, reset before every request, so connections are reused. Only
 * http and https, no redirects, TLS verified, timeouts on connecting and on a stalled transfer
 * (not on the whole one: blobs may be large on a slow line).
 * ========================================================= */

struct brs_http_t {
	CURL *curl;
	long connect_timeout; // seconds
	long idle_timeout;	  // seconds without a byte moving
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
// a header line ("Name: value") at the end of a list
int brs_http_header(struct curl_slist **list, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void brs_http_call_free(struct brs_http_call_t *c);
// perform a call: BRS_OK with c->status for an answer the storage may interpret,
// BRS_ERR_AUTH for 401 / 403, BRS_ERR_RANGE for 413, BRS_ERR_NET for a failed connection, a
// timeout or a 5xx (but 501, which says what the server cannot do), BRS_ERR_IO for a local file
int brs_http_perform(struct brs_http_t *h, struct brs_http_call_t *c);
// whether a status is 2xx
static inline bool brs_http_ok(long status) { return status >= 200 && status < 300; }

// percent-encode s for a query value (RFC 3986 unreserved characters stay), with no NUL
int brs_http_qenc(brs_buf_t *out, const char *s, size_t len);
// a formatted copy (malloc), NULL if out of memory
char *brs_http_strf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// the page sizes of the storages' lists (brs_transport_set_page_size)
void brs_s3_set_page_size(brs_transport_t *t, unsigned n);
void brs_relay_set_page_size(brs_transport_t *t, unsigned n);
// whether a URL starts with http:// or https://
bool brs_http_url_ok(const char *url);

#endif // BRS_TRANSPORT_HTTP_H
