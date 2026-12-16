#include <sodium.h>
#include <stdlib.h>
#include <string.h>

#include "transport/http.h"


/* =========================================================
 * s3: an S3-compatible storage, SigV4 signed by libcurl
 *
 * Objects are <base>/<prefix><path>; LIST is ListObjectsV2 with the delimiter '/'. create_only
 * is a PUT with If-None-Match: * (AWS, R2, MinIO, rclone); a storage that answers it with
 * 501 or 400 is remembered and gets a HEAD and a plain PUT instead, which is not atomic.
 * ========================================================= */

struct brs_s3_t {
	struct brs_net_t net;
	char *root;	  // scheme://host/bucket (path-style) or scheme://bucket.host, no trailing '/'
	char *prefix; // "" or "prefix/"
	bool virtual_host;
	char *sigv4;
	char *access, *secret;
	bool no_cond_put;
	unsigned max_keys;
	brs_buf_t url;
	brs_buf_t scratch;	   // list pages
	brs_buf_t list_prefix; // the key prefix of the listed directory
	brs_buf_t token, prev_token;
};

// SHA-256 of the empty payload, for the requests without a body
#define EMPTY_SHA256 "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"


static int object_url(struct brs_s3_t *s, const char *path) {
	brs_buf_reset(&s->url);
	BRS_TRY(brs_buf_printf(&s->url, "%s/%s%s", s->root, s->prefix, path));
	return brs_buf_cstr(&s->url);
}

// x-amz-content-sha256 of a body: its hash if in memory (the storage checks it), else
// UNSIGNED-PAYLOAD, as a file would have to be read twice. Given here, libcurl signs with it
static int content_sha(struct curl_slist **h, const struct brs_req_t *req) {
	if (req && !req->body_path) {
		unsigned char hash[crypto_hash_sha256_BYTES];
		char hex[2 * crypto_hash_sha256_BYTES + 1];
		crypto_hash_sha256(hash, req->body, req->body_len);
		sodium_bin2hex(hex, sizeof hex, hash, sizeof hash);
		return brs_http_header(h, "x-amz-content-sha256: %s", hex);
	}
	return brs_http_header(h, "x-amz-content-sha256: %s", req ? "UNSIGNED-PAYLOAD" : EMPTY_SHA256);
}

static int s3_get(struct brs_s3_t *s, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(object_url(s, req->path));
	struct brs_http_call_t c = {
			.method	   = "GET",
			.url	   = (const char *)s->url.data,
			.out	   = &s->net.base.body,
			.save_path = req->save_path,
			.max_len   = req->max_len,
			.retry	   = true,
	};
	int rc = content_sha(&c.headers, NULL);
	if (rc == BRS_OK && req->if_none_match) {
		brs_buf_reset(&s->scratch);
		rc = brs_etag_header(&s->scratch, req->if_none_match);
		if (rc == BRS_OK)
			rc = brs_http_header(&c.headers, "If-None-Match: %s", (const char *)s->scratch.data);
	}
	if (rc == BRS_OK)
		rc = brs_http_perform(&s->net.http, &c);
	if (rc == BRS_OK) {
		if (c.status == 200 || c.status == 304 || c.status == 404)
			resp->status = (int)c.status;
		else
			rc = BRS_ERR_NET;
	}
	if (rc == BRS_OK && resp->status != 404 && c.etag.len)
		rc = brs_tr_etag(&s->net.base, (const char *)c.etag.data, c.etag.len);
	if (rc == BRS_OK && resp->status != 200)
		brs_buf_reset(&s->net.base.body);
	brs_http_call_free(&c);
	return rc;
}

// HEAD: whether the object exists (*exists), for create_only without conditional PUTs
static int s3_head(struct brs_s3_t *s, const char *path, bool *exists) {
	BRS_TRY(object_url(s, path));
	struct brs_http_call_t c = {.method = "HEAD", .url = (const char *)s->url.data, .retry = true};
	int rc					 = content_sha(&c.headers, NULL);
	if (rc == BRS_OK)
		rc = brs_http_perform(&s->net.http, &c);
	if (rc == BRS_OK) {
		if (c.status == 200)
			*exists = true;
		else if (c.status == 404)
			*exists = false;
		else
			rc = BRS_ERR_NET;
	}
	brs_http_call_free(&c);
	return rc;
}

static int s3_put_once(struct brs_s3_t *s, const struct brs_req_t *req, bool cond, long *status, struct brs_resp_t *resp) {
	BRS_TRY(object_url(s, req->path));
	struct brs_http_call_t c = {
			.method	   = "PUT",
			.url	   = (const char *)s->url.data,
			.has_body  = true,
			.body	   = req->body,
			.body_len  = req->body_len,
			.body_path = req->body_path,
			.out	   = &s->scratch,
			// a lost answer to a conditional PUT would turn its retry into a false 412
			.retry = !cond,
	};
	int rc = content_sha(&c.headers, req);
	if (rc == BRS_OK)
		rc = brs_http_header(&c.headers, "Content-Type: application/octet-stream");
	if (rc == BRS_OK && cond)
		rc = brs_http_header(&c.headers, "If-None-Match: *");
	if (rc == BRS_OK)
		rc = brs_http_perform(&s->net.http, &c);
	if (rc == BRS_OK) {
		*status = c.status;
		if (brs_http_ok(c.status)) {
			resp->status = 200;
			if (c.etag.len)
				rc = brs_tr_etag(&s->net.base, (const char *)c.etag.data, c.etag.len);
		} else if (c.status == 412)
			resp->status = 412;
	}
	brs_http_call_free(&c);
	return rc;
}

static int s3_put(struct brs_s3_t *s, const struct brs_req_t *req, struct brs_resp_t *resp) {
	long status = 0;
	if (req->create_only && !s->no_cond_put) {
		BRS_TRY(s3_put_once(s, req, true, &status, resp));
		if (resp->status)
			return BRS_OK;
		if (status != 501 && status != 400)
			return BRS_ERR_NET;
		// the storage does not do conditional writes: check first from now on
		s->no_cond_put = true;
	}
	if (req->create_only) {
		bool exists = false;
		BRS_TRY(s3_head(s, req->path, &exists));
		if (exists) {
			resp->status = 412;
			return BRS_OK;
		}
	}
	BRS_TRY(s3_put_once(s, req, false, &status, resp));
	// a 412 without a condition is nonsense
	return resp->status == 200 ? BRS_OK : BRS_ERR_NET;
}

static int s3_delete(struct brs_s3_t *s, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(object_url(s, req->path));
	struct brs_http_call_t c = {.method = "DELETE", .url = (const char *)s->url.data, .out = &s->scratch, .retry = true};
	int rc					 = content_sha(&c.headers, NULL);
	if (rc == BRS_OK)
		rc = brs_http_perform(&s->net.http, &c);
	if (rc == BRS_OK) {
		if (brs_http_ok(c.status) || c.status == 404)
			resp->status = 204;
		else
			rc = BRS_ERR_NET;
	}
	brs_http_call_free(&c);
	return rc;
}

static int list_entry(void *arg, const char *name, size_t len, bool dir, uint64_t size, const char *etag, size_t etag_len) {
	struct brs_s3_t *s = arg;
	const size_t pl	   = s->list_prefix.len;
	if (len < pl || memcmp(name, s->list_prefix.data, pl) != 0)
		return BRS_OK;
	name += pl;
	len -= pl;
	if (dir && len && name[len - 1] == '/')
		len--;
	// the directory's own marker object ("a/" in "a/"), and anything deeper
	if (len == 0 || memchr(name, '/', len))
		return BRS_OK;
	return brs_tr_list_add(&s->net.base, name, len, dir, size, etag, etag_len);
}

// the ListObjectsV2 URL of a page: its query in the canonical order of SigV4 (sorted, fully
// encoded), so the signature does not depend on how libcurl canonicalizes it
static int list_url(struct brs_s3_t *s) {
	brs_buf_reset(&s->url);
	BRS_TRY(brs_buf_printf(&s->url, "%s%s?", s->root, s->virtual_host ? "/" : ""));
	if (s->token.len) {
		BRS_TRY(brs_buf_printf(&s->url, "continuation-token="));
		BRS_TRY(brs_http_qenc(&s->url, (const char *)s->token.data, s->token.len));
		BRS_TRY(brs_buf_printf(&s->url, "&"));
	}
	BRS_TRY(brs_buf_printf(&s->url, "delimiter=%%2F&list-type=2"));
	if (s->max_keys)
		BRS_TRY(brs_buf_printf(&s->url, "&max-keys=%u", s->max_keys));
	BRS_TRY(brs_buf_printf(&s->url, "&prefix="));
	BRS_TRY(brs_http_qenc(&s->url, (const char *)s->list_prefix.data, s->list_prefix.len));
	return brs_buf_cstr(&s->url);
}

static int s3_list(struct brs_s3_t *s, const struct brs_req_t *req, struct brs_resp_t *resp) {
	brs_buf_reset(&s->list_prefix);
	BRS_TRY(brs_buf_printf(&s->list_prefix, "%s%s", s->prefix, req->path));
	brs_buf_reset(&s->token);
	brs_buf_reset(&s->prev_token);
	uint64_t used = 0;
	for (unsigned page = 0; page < BRS_LIST_PAGES_MAX; page++) {
		BRS_TRY(list_url(s));
		const uint64_t cap = brs_list_cap(BRS_LIST_PAGE_MAX, req->max_len, used);
		if (!cap)
			return BRS_ERR_RANGE;
		struct brs_http_call_t c = {.method = "GET", .url = (const char *)s->url.data, .out = &s->scratch, .max_len = cap, .retry = true};
		int rc					 = content_sha(&c.headers, NULL);
		if (rc == BRS_OK)
			rc = brs_http_perform(&s->net.http, &c);
		const long status = c.status;
		brs_http_call_free(&c);
		BRS_TRY(rc);
		// only a missing bucket answers 404 here: that is a configuration to fix, not a list
		if (status == 404)
			return BRS_ERR_NOTFOUND;
		if (status != 200)
			return BRS_ERR_NET;
		used += s->scratch.len;
		BRS_TRY(brs_buf_append(&s->prev_token, s->token.data, s->token.len));
		bool truncated = false;
		BRS_TRY(brs_s3_list_parse((const char *)s->scratch.data, s->scratch.len, list_entry, s, &truncated, &s->token));
		if (!truncated) {
			resp->status = 200;
			return BRS_OK;
		}
		// a server that pages without moving on would loop forever
		if (s->token.len == 0 || (s->token.len == s->prev_token.len && memcmp(s->token.data, s->prev_token.data, s->token.len) == 0))
			return BRS_ERR_CORRUPT;
		brs_buf_reset(&s->prev_token);
	}
	return BRS_ERR_RANGE;
}

static int s3_exec(brs_transport_t *t, const struct brs_req_t *req, struct brs_resp_t *resp) {
	struct brs_s3_t *s = (struct brs_s3_t *)t;
	switch (req->kind) {
	case BRS_REQ_GET:
		return s3_get(s, req, resp);
	case BRS_REQ_PUT:
		return s3_put(s, req, resp);
	case BRS_REQ_DELETE:
		return s3_delete(s, req, resp);
	case BRS_REQ_LIST:
		return s3_list(s, req, resp);
	case BRS_REQ_NOTIFY:
		resp->status = 204;
		return BRS_OK;
	}
	return BRS_ERR_INVALID;
}

static void s3_free(brs_transport_t *t) {
	struct brs_s3_t *s = (struct brs_s3_t *)t;
	brs_http_free(&s->net.http);
	free(s->root);
	free(s->prefix);
	free(s->sigv4);
	if (s->secret)
		sodium_memzero(s->secret, strlen(s->secret));
	free(s->access);
	free(s->secret);
	brs_buf_free(&s->url);
	brs_buf_free(&s->scratch);
	brs_buf_free(&s->list_prefix);
	brs_buf_free(&s->token);
	brs_buf_free(&s->prev_token);
	brs_tr_release(t);
	free(s);
}

static const struct brs_transport_ops_t s3_ops = {.exec = s3_exec, .free = s3_free, .net = true};

// characters that need no escaping in a URL path (bucket, prefix): we never encode them, so
// the path we send is the canonical one SigV4 signs
static bool url_safe(const char *s, bool slash) {
	for (; *s; s++) {
		const char c = *s;
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~' ||
					(slash && c == '/')))
			return false;
	}
	return true;
}

int brs_transport_s3(brs_transport_t **t, const struct brs_s3_cfg_t *cfg) {
	if (!t || !cfg)
		return BRS_ERR_INVALID;
	*t = NULL;
	if (!brs_http_url_ok(cfg->endpoint) || !cfg->bucket || !*cfg->bucket || !url_safe(cfg->bucket, false) || !cfg->region ||
			!*cfg->region || strchr(cfg->region, ':') || !cfg->access_key || !*cfg->access_key || !cfg->secret_key || !*cfg->secret_key)
		return BRS_ERR_INVALID;
	const char *prefix = cfg->prefix ? cfg->prefix : "";
	const size_t pl	   = strlen(prefix);
	if (!url_safe(prefix, true) || (pl && (prefix[0] == '/' || prefix[pl - 1] == '/' || strstr(prefix, "//"))))
		return BRS_ERR_INVALID;
	BRS_TRY(brs_util_init());

	struct brs_s3_t *s = calloc(1, sizeof *s);
	if (!s)
		return BRS_ERR_NOMEM;
	brs_tr_init(&s->net.base, &s3_ops);
	int rc = brs_http_init(&s->net.http);
	if (rc < 0) {
		free(s);
		return rc;
	}
	// the endpoint without its trailing slashes; a virtual host goes before its host name
	const char *ep = cfg->endpoint;
	size_t el	   = strlen(ep);
	while (el && ep[el - 1] == '/')
		el--;
	const char *host	 = strstr(ep, "://") + 3;
	const int scheme_len = (int)(host - ep);
	s->virtual_host		 = cfg->virtual_host;
	if (cfg->virtual_host)
		s->root = brs_http_strf("%.*s%s.%.*s", scheme_len, ep, cfg->bucket, (int)(el - (size_t)scheme_len), host);
	else
		s->root = brs_http_strf("%.*s/%s", (int)el, ep, cfg->bucket);
	s->prefix = pl ? brs_http_strf("%s/", prefix) : strdup("");
	s->sigv4  = brs_http_strf("aws:amz:%s:s3", cfg->region);
	s->access = strdup(cfg->access_key);
	s->secret = strdup(cfg->secret_key);
	if (!s->root || !s->prefix || !s->sigv4 || !s->access || !s->secret) {
		s3_free(&s->net.base);
		return BRS_ERR_NOMEM;
	}
	s->net.http.sigv4	 = s->sigv4;
	s->net.http.user	 = s->access;
	s->net.http.password = s->secret;
	*t					 = &s->net.base;
	return BRS_OK;
}

void brs_s3_set_page_size(brs_transport_t *t, unsigned n) {
	if (t->ops == &s3_ops)
		((struct brs_s3_t *)t)->max_keys = n;
}

bool brs_transport_s3_no_cond_put(const brs_transport_t *t) { return t && t->ops == &s3_ops && ((const struct brs_s3_t *)t)->no_cond_put; }
