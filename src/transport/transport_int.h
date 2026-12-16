#ifndef BRS_TRANSPORT_TRANSPORT_INT_H
#define BRS_TRANSPORT_TRANSPORT_INT_H

#include "transport/transport.h"
#include "util/buf.h"


/* =========================================================
 * internals shared by the storages (and the tests)
 * ========================================================= */

#define BRS_PATH_MAX 512
// the most entries a LIST may have (all pages together): a storage that sends more is
// BRS_ERR_RANGE, so a hostile one cannot exhaust memory
#define BRS_LIST_ENTRIES_MAX 100000

struct brs_transport_ops_t {
	// perform a request whose path the common code has checked: BRS_OK with resp->status set,
	// or a negative error. Bodies, ETags and list entries go into the transport through the
	// brs_tr_* helpers below, which the common code turns into resp fields
	int (*exec)(brs_transport_t *t, const struct brs_req_t *req, struct brs_resp_t *resp);
	void (*free)(brs_transport_t *t);
	// the realtime listener (brs_transport_listen), NULL for storages without one
	int (*listen)(brs_transport_t *t, int (*on_poke)(void *arg, const char *from), void *arg, volatile int *stop);
	bool net; // a network storage: starts with struct brs_net_t (http.h)
};

// a list entry while the list is built: offsets into the arena, as it may move
struct brs_tr_slot_t {
	size_t name;
	size_t etag; // SIZE_MAX: none
	uint64_t size;
};

// every storage embeds this as its first member
struct brs_transport_t {
	const struct brs_transport_ops_t *ops;

	// the response of the last request
	brs_buf_t body;	 // GET into memory
	brs_buf_t arena; // NUL-terminated strings: the ETag, list names and ETags
	size_t etag;	 // offset of the ETag in the arena, SIZE_MAX: none
	struct brs_tr_slot_t *slots;
	size_t n_slots, cap_slots;
	struct brs_list_entry_t *entries;
	size_t cap_entries;
	size_t list_max; // BRS_LIST_ENTRIES_MAX (tests lower it)
};

void brs_tr_init(brs_transport_t *t, const struct brs_transport_ops_t *ops);
// free the common part (the storage frees its own and then calls this)
void brs_tr_release(brs_transport_t *t);

// a path of req.h: dir selects a directory path ("" or ending in '/')
bool brs_path_valid(const char *path, bool dir);
// one segment of a path (a name in a list)
bool brs_seg_valid(const char *s, size_t len);
// the longest body of a NOTIFY (the relay's limit)
#define BRS_NOTIFY_MAX 1024

// the ETag of the response from its raw form (HTTP quotes are dropped)
int brs_tr_etag(brs_transport_t *t, const char *raw, size_t len);
// add a list entry from its raw name (without a trailing '/'); names that are not valid
// segments are skipped. A directory gets size 0 and no ETag. BRS_ERR_RANGE past list_max
int brs_tr_list_add(brs_transport_t *t, const char *name, size_t len, bool dir, uint64_t size, const char *etag, size_t etag_len);


/* =========================================================
 * ETags
 * ========================================================= */

// the normalized form of a raw ETag: surrounding spaces and quotes dropped, a weak one kept as
// W/<tag>; appended to out with a NUL (not counted)
int brs_etag_norm(brs_buf_t *out, const char *raw, size_t len);
// whether two ETags (raw or normalized) match by the weak comparison of If-None-Match
bool brs_etag_match(const char *a, const char *b);
// the value of an If-None-Match header for a normalized ETag ("tag" or W/"tag"), with a NUL
int brs_etag_header(brs_buf_t *out, const char *etag);


/* =========================================================
 * the storages
 * ========================================================= */

// the most entries of a LIST (BRS_LIST_ENTRIES_MAX; tests lower it)
void brs_transport_set_list_max(brs_transport_t *t, size_t n);

#ifdef BRS_TRANSPORT_CURL
// timeouts of the network storages in seconds (tests shorten them): connecting, and a transfer
// that moved no byte for that long
void brs_transport_set_timeouts(brs_transport_t *t, long connect_s, long idle_s);
// the time a whole request may take, in seconds, before the time its body needs at the
// slowest rate we wait for (BRS_HTTP_DEADLINE_S, plus a second for every 64 KiB)
void brs_transport_set_deadline(brs_transport_t *t, long total_s);
// S3, relay: the entries of a list page (0: the server's default), so tests reach the next pages
void brs_transport_set_page_size(brs_transport_t *t, unsigned n);
// relay: how often the listener pings and how long it waits for the pong (30 s and 10 s)
void brs_transport_relay_set_ping(brs_transport_t *t, long every_s, long wait_s);
// S3: whether conditional PUTs were found unsupported, so create_only checks with HEAD first
bool brs_transport_s3_no_cond_put(const brs_transport_t *t);
#endif


/* =========================================================
 * XML of the list responses (S3 ListObjectsV2, WebDAV PROPFIND)
 * ========================================================= */

// a pull tokenizer for the small, namespace-agnostic subset these responses use: elements
// (names without their prefix), attributes skipped, text, CDATA; comments, processing
// instructions and the XML declaration skipped; a DOCTYPE, unbalanced or unknown markup is
// BRS_ERR_CORRUPT
enum brs_xml_tok_t {
	BRS_XML_EOF = 0,
	BRS_XML_START,
	BRS_XML_END, // also right after the START of an empty element (<a/>)
	BRS_XML_TEXT,
	BRS_XML_CDATA, // text taken as is (no entities)
};

#define BRS_XML_DEPTH 32

struct brs_xml_t {
	const char *p, *end;
	int err;
	bool pending_end; // an empty element: its END comes next
	unsigned depth;
	struct {
		const char *name;
		size_t len;
	} stack[BRS_XML_DEPTH];
	// the current token: the local name of START / END, the raw text of TEXT / CDATA
	const char *s;
	size_t len;
};

void brs_xml_init(struct brs_xml_t *x, const char *data, size_t len);
// the next token (enum brs_xml_tok_t) or BRS_ERR_CORRUPT; the end of the input with open
// elements is BRS_ERR_CORRUPT
int brs_xml_next(struct brs_xml_t *x);
// whether the current START / END token has this local name
bool brs_xml_is(const struct brs_xml_t *x, const char *name);
// append text with its entities decoded (&lt; &gt; &amp; &quot; &apos; &#n; &#xh;) to out
int brs_xml_decode(brs_buf_t *out, const char *s, size_t len);

// one list entry of a response, raw: name as found (decoded), etag as found
typedef int (*brs_list_cb)(void *arg, const char *name, size_t len, bool dir, uint64_t size, const char *etag, size_t etag_len);

// a ListObjectsV2 page: Contents (Key, Size, ETag) and CommonPrefixes (Prefix) through fn with
// the whole keys; *truncated and the next continuation token (into token, with a NUL)
int brs_s3_list_parse(const char *xml, size_t len, brs_list_cb fn, void *arg, bool *truncated, brs_buf_t *token);
// a PROPFIND multistatus: each response through fn with the percent-decoded path of its href
// (scheme and host dropped), dir from resourcetype/collection or a trailing '/'
int brs_dav_list_parse(const char *xml, size_t len, brs_list_cb fn, void *arg);
// percent-decode s into out (with a NUL); BRS_ERR_CORRUPT on a bad escape
int brs_pct_decode(brs_buf_t *out, const char *s, size_t len);

#endif // BRS_TRANSPORT_TRANSPORT_INT_H
