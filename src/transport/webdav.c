#include <stdlib.h>
#include <string.h>

#include "transport/http.h"


/* =========================================================
 * webdav: a WebDAV server (Nextcloud, Synology, Koofr, rclone)
 *
 * PUT into a missing collection fails (409 by RFC 4918, 404 on some servers): the parents are
 * made with MKCOL and the PUT is sent again. create_only checks with HEAD first and then sends
 * If-None-Match: *, which makes it atomic on the servers that honor it (Apache, sabre/dav of
 * Nextcloud) and a check-then-write on those that ignore it (rclone, golang.org/x/net/webdav).
 * ========================================================= */

struct brs_dav_t {
	struct brs_net_t net;
	char *root; // the root URL with a trailing '/'
	char *user, *password;
	brs_buf_t url;
	brs_buf_t scratch;
	// LIST: the self entry (the shortest href path) of the response, without trailing '/'
	brs_buf_t self;
	bool self_set;
};

static const char propfind_body[] = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
									"<D:propfind xmlns:D=\"DAV:\"><D:prop>"
									"<D:resourcetype/><D:getcontentlength/><D:getetag/>"
									"</D:prop></D:propfind>\n";


static int dav_url(struct brs_dav_t *d, const char *path, size_t len) {
	brs_buf_reset(&d->url);
	BRS_TRY(brs_buf_printf(&d->url, "%s%.*s", d->root, (int)len, path));
	return brs_buf_cstr(&d->url);
}

static int dav_get(struct brs_dav_t *d, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(dav_url(d, req->path, strlen(req->path)));
	struct brs_http_call_t c = {
			.method	   = "GET",
			.url	   = (const char *)d->url.data,
			.out	   = &d->net.base.body,
			.save_path = req->save_path,
			.max_len   = req->max_len,
			.retry	   = true,
	};
	int rc = BRS_OK;
	if (req->if_none_match) {
		brs_buf_reset(&d->scratch);
		rc = brs_etag_header(&d->scratch, req->if_none_match);
		if (rc == BRS_OK)
			rc = brs_http_header(&c.headers, "If-None-Match: %s", (const char *)d->scratch.data);
	}
	if (rc == BRS_OK)
		rc = brs_http_perform(&d->net.http, &c);
	if (rc == BRS_OK) {
		if (c.status == 200 || c.status == 304 || c.status == 404)
			resp->status = (int)c.status;
		else
			rc = BRS_ERR_NET;
	}
	if (rc == BRS_OK && resp->status != 404 && c.etag.len)
		rc = brs_tr_etag(&d->net.base, (const char *)c.etag.data, c.etag.len);
	if (rc == BRS_OK && resp->status != 200)
		brs_buf_reset(&d->net.base.body);
	brs_http_call_free(&c);
	return rc;
}

static int dav_simple(struct brs_dav_t *d, const char *method, long *status) {
	struct brs_http_call_t c = {.method = method, .url = (const char *)d->url.data, .out = &d->scratch, .retry = true};
	const int rc			 = brs_http_perform(&d->net.http, &c);
	*status					 = c.status;
	brs_http_call_free(&c);
	return rc;
}

// one MKCOL: BRS_OK for made, there already, or 409 (its parent is missing)
static int mkcol(struct brs_dav_t *d, const char *path, size_t len, long *status) {
	BRS_TRY(dav_url(d, path, len));
	BRS_TRY(dav_simple(d, "MKCOL", status));
	// 405: it exists; 301: it exists and wants a trailing slash (we send one)
	return brs_http_ok(*status) || *status == 405 || *status == 301 || *status == 409 ? BRS_OK : BRS_ERR_NET;
}

// MKCOL every directory of path, from the top: one that exists answers 405 (or 201 again).
// A 409 for the first one means the root itself is missing: it is made once too, as a folder
// named in the URI may well not exist yet (its own parent must)
static int make_parents(struct brs_dav_t *d, const char *path) {
	long status;
	bool root_made = false;
	for (size_t i = 0; path[i]; i++) {
		if (path[i] != '/')
			continue;
		BRS_TRY(mkcol(d, path, i + 1, &status));
		if (status != 409)
			continue;
		// only the first directory can miss its parent: the root
		if (root_made || strchr(path, '/') != path + i)
			return BRS_ERR_NET;
		root_made = true;
		BRS_TRY(mkcol(d, "", 0, &status));
		if (status == 409)
			return BRS_ERR_NET;
		BRS_TRY(mkcol(d, path, i + 1, &status));
		if (status == 409)
			return BRS_ERR_NET;
	}
	if (!strchr(path, '/')) {
		BRS_TRY(mkcol(d, "", 0, &status));
		if (status == 409)
			return BRS_ERR_NET;
	}
	return BRS_OK;
}

static int dav_put(struct brs_dav_t *d, const struct brs_req_t *req, struct brs_resp_t *resp) {
	long status;
	if (req->create_only) {
		BRS_TRY(dav_url(d, req->path, strlen(req->path)));
		BRS_TRY(dav_simple(d, "HEAD", &status));
		if (brs_http_ok(status)) {
			resp->status = 412;
			return BRS_OK;
		}
		if (status != 404)
			return BRS_ERR_NET;
	}
	for (int attempt = 0;; attempt++) {
		BRS_TRY(dav_url(d, req->path, strlen(req->path)));
		struct brs_http_call_t c = {
				.method	   = "PUT",
				.url	   = (const char *)d->url.data,
				.has_body  = true,
				.body	   = req->body,
				.body_len  = req->body_len,
				.body_path = req->body_path,
				.out	   = &d->scratch,
				.retry	   = !req->create_only,
		};
		int rc = brs_http_header(&c.headers, "Content-Type: application/octet-stream");
		if (rc == BRS_OK && req->create_only)
			rc = brs_http_header(&c.headers, "If-None-Match: *");
		if (rc == BRS_OK)
			rc = brs_http_perform(&d->net.http, &c);
		status = c.status;
		if (rc == BRS_OK && brs_http_ok(status) && c.etag.len)
			rc = brs_tr_etag(&d->net.base, (const char *)c.etag.data, c.etag.len);
		brs_http_call_free(&c);
		BRS_TRY(rc);
		if ((status == 409 || status == 404) && attempt == 0) {
			BRS_TRY(make_parents(d, req->path));
			continue;
		}
		break;
	}
	if (brs_http_ok(status))
		resp->status = 200;
	else if (status == 412)
		resp->status = 412;
	else
		return BRS_ERR_NET;
	return BRS_OK;
}

static int dav_delete(struct brs_dav_t *d, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(dav_url(d, req->path, strlen(req->path)));
	long status;
	BRS_TRY(dav_simple(d, "DELETE", &status));
	if (!brs_http_ok(status) && status != 404)
		return BRS_ERR_NET;
	resp->status = 204;
	return BRS_OK;
}

static size_t trim_slash(const char *p, size_t len) {
	while (len && p[len - 1] == '/')
		len--;
	return len;
}

// the first pass: the shortest path is the listed collection itself. Servers behind a
// rewriting proxy may answer with other paths than were asked for, so it is not compared
// with the request
static int find_self(void *arg, const char *name, size_t len, bool dir, uint64_t size, const char *etag, size_t etag_len) {
	struct brs_dav_t *d = arg;
	len					= trim_slash(name, len);
	if (!d->self_set || len < d->self.len) {
		brs_buf_reset(&d->self);
		BRS_TRY(brs_buf_append(&d->self, name, len));
		d->self_set = true;
	}
	return BRS_OK;
}

// the second pass: the children of the self entry
static int add_child(void *arg, const char *name, size_t len, bool dir, uint64_t size, const char *etag, size_t etag_len) {
	struct brs_dav_t *d = arg;
	len					= trim_slash(name, len);
	const size_t sl		= d->self.len;
	if (len <= sl + 1 || memcmp(name, d->self.data, sl) != 0 || name[sl] != '/')
		return BRS_OK;
	name += sl + 1;
	len -= sl + 1;
	if (memchr(name, '/', len))
		return BRS_OK;
	return brs_tr_list_add(&d->net.base, name, len, dir, size, etag, etag_len);
}

static int dav_list(struct brs_dav_t *d, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(dav_url(d, req->path, strlen(req->path)));
	struct brs_http_call_t c = {
			.method	  = "PROPFIND",
			.url	  = (const char *)d->url.data,
			.has_body = true,
			.body	  = (const uint8_t *)propfind_body,
			.body_len = sizeof propfind_body - 1,
			.out	  = &d->scratch,
			.max_len  = brs_list_cap(BRS_DAV_LIST_MAX, req->max_len, 0),
			.retry	  = true,
	};
	int rc = brs_http_header(&c.headers, "Depth: 1");
	if (rc == BRS_OK)
		rc = brs_http_header(&c.headers, "Content-Type: application/xml; charset=utf-8");
	if (rc == BRS_OK)
		rc = brs_http_perform(&d->net.http, &c);
	const long status = c.status;
	brs_http_call_free(&c);
	BRS_TRY(rc);
	if (status == 404) {
		resp->status = 200;
		return BRS_OK;
	}
	if (status != 207 && status != 200)
		return BRS_ERR_NET;
	d->self_set		= false;
	const char *xml = (const char *)d->scratch.data;
	BRS_TRY(brs_dav_list_parse(xml, d->scratch.len, find_self, d));
	if (d->self_set)
		BRS_TRY(brs_dav_list_parse(xml, d->scratch.len, add_child, d));
	resp->status = 200;
	return BRS_OK;
}

static int dav_exec(brs_transport_t *t, const struct brs_req_t *req, struct brs_resp_t *resp) {
	struct brs_dav_t *d = (struct brs_dav_t *)t;
	switch (req->kind) {
	case BRS_REQ_GET:
		return dav_get(d, req, resp);
	case BRS_REQ_PUT:
		return dav_put(d, req, resp);
	case BRS_REQ_DELETE:
		return dav_delete(d, req, resp);
	case BRS_REQ_LIST:
		return dav_list(d, req, resp);
	case BRS_REQ_NOTIFY:
		resp->status = 204;
		return BRS_OK;
	}
	return BRS_ERR_INVALID;
}

static void dav_free(brs_transport_t *t) {
	struct brs_dav_t *d = (struct brs_dav_t *)t;
	brs_http_free(&d->net.http);
	free(d->root);
	free(d->user);
	if (d->password)
		memset(d->password, 0, strlen(d->password));
	free(d->password);
	brs_buf_free(&d->url);
	brs_buf_free(&d->scratch);
	brs_buf_free(&d->self);
	brs_tr_release(t);
	free(d);
}

static const struct brs_transport_ops_t dav_ops = {.exec = dav_exec, .free = dav_free, .net = true};

int brs_transport_webdav(brs_transport_t **t, const struct brs_webdav_cfg_t *cfg) {
	if (!t || !cfg)
		return BRS_ERR_INVALID;
	*t = NULL;
	if (!brs_http_url_ok(cfg->url) || strchr(cfg->url, '?') || strchr(cfg->url, '#') || !brs_http_url_safe(cfg->url, cfg->insecure))
		return BRS_ERR_INVALID;
	struct brs_dav_t *d = calloc(1, sizeof *d);
	if (!d)
		return BRS_ERR_NOMEM;
	brs_tr_init(&d->net.base, &dav_ops);
	int rc = brs_http_init(&d->net.http);
	if (rc < 0) {
		free(d);
		return rc;
	}
	const size_t ul = strlen(cfg->url);
	d->root			= brs_http_strf("%s%s", cfg->url, cfg->url[ul - 1] == '/' ? "" : "/");
	if (cfg->user) {
		d->user		= strdup(cfg->user);
		d->password = strdup(cfg->password ? cfg->password : "");
	}
	if (!d->root || (cfg->user && (!d->user || !d->password))) {
		dav_free(&d->net.base);
		return BRS_ERR_NOMEM;
	}
	d->net.http.basic	 = d->user != NULL;
	d->net.http.user	 = d->user;
	d->net.http.password = d->password;
	*t					 = &d->net.base;
	return BRS_OK;
}
