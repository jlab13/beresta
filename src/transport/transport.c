#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "transport/transport_int.h"


/* =========================================================
 * paths and ETags
 * ========================================================= */

bool brs_seg_valid(const char *s, size_t len) {
	// a leading '.' rules out "." and ".." and keeps the names of temporary and hidden files
	// (ours, Syncthing's, iCloud's placeholders, .DS_Store) apart from objects
	if (len == 0 || s[0] == '.')
		return false;
	for (size_t i = 0; i < len; i++) {
		const char c = s[i];
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
			return false;
	}
	return true;
}

bool brs_path_valid(const char *path, bool dir) {
	if (!path)
		return false;
	size_t n = strnlen(path, BRS_PATH_MAX + 1);
	if (n > BRS_PATH_MAX)
		return false;
	if (dir) {
		if (n == 0)
			return true;
		if (path[n - 1] != '/')
			return false;
		n--;
	} else if (n == 0 || path[n - 1] == '/')
		return false;
	size_t start = 0;
	for (size_t i = 0; i <= n; i++) {
		if (i == n || path[i] == '/') {
			if (!brs_seg_valid(path + start, i - start))
				return false;
			start = i + 1;
		}
	}
	return true;
}

// the tag of an ETag without spaces, the weak mark and quotes
static void etag_core(const char **s, size_t *len, bool *weak) {
	const char *p = *s;
	size_t n	  = *len;
	while (n && (*p == ' ' || *p == '\t')) {
		p++;
		n--;
	}
	while (n && (p[n - 1] == ' ' || p[n - 1] == '\t' || p[n - 1] == '\r' || p[n - 1] == '\n'))
		n--;
	*weak = n >= 2 && p[0] == 'W' && p[1] == '/';
	if (*weak) {
		p += 2;
		n -= 2;
	}
	if (n >= 2 && p[0] == '"' && p[n - 1] == '"') {
		p++;
		n -= 2;
	}
	*s	 = p;
	*len = n;
}

int brs_etag_norm(brs_buf_t *out, const char *raw, size_t len) {
	bool weak;
	etag_core(&raw, &len, &weak);
	if (weak)
		BRS_TRY(brs_buf_append(out, "W/", 2));
	BRS_TRY(brs_buf_append(out, raw, len));
	return brs_buf_cstr(out);
}

bool brs_etag_match(const char *a, const char *b) {
	if (!a || !b)
		return false;
	size_t la = strlen(a), lb = strlen(b);
	bool wa, wb;
	etag_core(&a, &la, &wa);
	etag_core(&b, &lb, &wb);
	return la > 0 && la == lb && memcmp(a, b, la) == 0;
}

int brs_etag_header(brs_buf_t *out, const char *etag) {
	size_t len = strlen(etag);
	bool weak;
	etag_core(&etag, &len, &weak);
	BRS_TRY(brs_buf_printf(out, "%s\"%.*s\"", weak ? "W/" : "", (int)len, etag));
	return brs_buf_cstr(out);
}


/* =========================================================
 * the response of a request
 * ========================================================= */

void brs_tr_init(brs_transport_t *t, const struct brs_transport_ops_t *ops) {
	memset(t, 0, sizeof *t);
	t->ops	= ops;
	t->etag = SIZE_MAX;
}

void brs_tr_release(brs_transport_t *t) {
	brs_buf_free(&t->body);
	brs_buf_free(&t->arena);
	free(t->slots);
	free(t->entries);
}

static void tr_reset(brs_transport_t *t) {
	brs_buf_reset(&t->body);
	brs_buf_reset(&t->arena);
	t->etag	   = SIZE_MAX;
	t->n_slots = 0;
}

int brs_tr_etag(brs_transport_t *t, const char *raw, size_t len) {
	const size_t off = t->arena.len;
	BRS_TRY(brs_etag_norm(&t->arena, raw, len));
	// a NUL is not part of len, so step over the one of the string
	t->arena.len++;
	t->etag = off;
	return BRS_OK;
}

int brs_tr_list_add(brs_transport_t *t, const char *name, size_t len, bool dir, uint64_t size, const char *etag, size_t etag_len) {
	if (!brs_seg_valid(name, len))
		return BRS_OK;
	if (t->n_slots == t->cap_slots) {
		const size_t cap			= t->cap_slots ? t->cap_slots * 2 : 64;
		struct brs_tr_slot_t *slots = realloc(t->slots, cap * sizeof *slots);
		if (!slots)
			return BRS_ERR_NOMEM;
		t->slots	 = slots;
		t->cap_slots = cap;
	}
	struct brs_tr_slot_t *slot = &t->slots[t->n_slots];
	slot->name				   = t->arena.len;
	slot->etag				   = SIZE_MAX;
	slot->size				   = dir ? 0 : size;
	BRS_TRY(brs_buf_append(&t->arena, name, len));
	if (dir)
		BRS_TRY(brs_buf_put_u8(&t->arena, '/'));
	BRS_TRY(brs_buf_put_u8(&t->arena, 0));
	if (!dir && etag && etag_len) {
		slot->etag = t->arena.len;
		BRS_TRY(brs_etag_norm(&t->arena, etag, etag_len));
		t->arena.len++;
	}
	t->n_slots++;
	return BRS_OK;
}

static int entry_cmp(const void *a, const void *b) {
	return strcmp(((const struct brs_list_entry_t *)a)->name, ((const struct brs_list_entry_t *)b)->name);
}

static int tr_finish_list(brs_transport_t *t, struct brs_resp_t *resp) {
	if (t->n_slots > t->cap_entries) {
		struct brs_list_entry_t *e = realloc(t->entries, t->n_slots * sizeof *e);
		if (!e)
			return BRS_ERR_NOMEM;
		t->entries	   = e;
		t->cap_entries = t->n_slots;
	}
	const char *arena = (const char *)t->arena.data;
	for (size_t i = 0; i < t->n_slots; i++) {
		t->entries[i].name = arena + t->slots[i].name;
		t->entries[i].size = t->slots[i].size;
		t->entries[i].etag = t->slots[i].etag == SIZE_MAX ? NULL : arena + t->slots[i].etag;
	}
	if (t->n_slots > 1)
		qsort(t->entries, t->n_slots, sizeof *t->entries, entry_cmp);
	// S3 may list a key twice (as an object and a common prefix of a "folder" marker)
	size_t n = 0;
	for (size_t i = 0; i < t->n_slots; i++)
		if (n == 0 || strcmp(t->entries[n - 1].name, t->entries[i].name) != 0)
			t->entries[n++] = t->entries[i];
	resp->entries	= n ? t->entries : NULL;
	resp->n_entries = n;
	return BRS_OK;
}

static int req_check(const struct brs_req_t *req) {
	switch (req->kind) {
	case BRS_REQ_GET:
	case BRS_REQ_DELETE:
		return brs_path_valid(req->path, false) ? BRS_OK : BRS_ERR_INVALID;
	case BRS_REQ_PUT:
		if (!req->body_path && req->body_len && !req->body)
			return BRS_ERR_INVALID;
		return brs_path_valid(req->path, false) ? BRS_OK : BRS_ERR_INVALID;
	case BRS_REQ_LIST:
		return brs_path_valid(req->path, true) ? BRS_OK : BRS_ERR_INVALID;
	case BRS_REQ_NOTIFY:
		return !req->path || brs_path_valid(req->path, false) || brs_path_valid(req->path, true) ? BRS_OK : BRS_ERR_INVALID;
	}
	return BRS_ERR_INVALID;
}

int brs_transport_exec(brs_transport_t *t, const struct brs_req_t *req, struct brs_resp_t *resp) {
	if (!resp)
		return BRS_ERR_INVALID;
	memset(resp, 0, sizeof *resp);
	if (!t || !req) {
		resp->err = BRS_ERR_INVALID;
		return BRS_ERR_INVALID;
	}
	tr_reset(t);
	int rc = req_check(req);
	if (rc == BRS_OK)
		rc = t->ops->exec(t, req, resp);
	if (rc == BRS_OK && resp->status == 0)
		rc = BRS_ERR_NET;
	if (rc == BRS_OK && req->kind == BRS_REQ_LIST && resp->status == 200)
		rc = tr_finish_list(t, resp);
	if (rc < 0) {
		tr_reset(t);
		memset(resp, 0, sizeof *resp);
		resp->err = rc;
		return rc;
	}
	if (req->kind == BRS_REQ_GET && resp->status == 200 && !req->save_path) {
		// an empty body is still a body: never NULL with status 200
		resp->body	   = t->body.data ? t->body.data : (const uint8_t *)"";
		resp->body_len = t->body.len;
	}
	resp->etag = t->etag == SIZE_MAX ? NULL : (const char *)t->arena.data + t->etag;
	return BRS_OK;
}

void brs_transport_free(brs_transport_t *t) {
	if (t)
		t->ops->free(t);
}

int brs_transport_listen(brs_transport_t *t, int (*on_poke)(void *arg, const char *from), void *arg, volatile int *stop) {
	if (!t || !on_poke || !stop)
		return BRS_ERR_INVALID;
	if (!t->ops->listen)
		return BRS_ERR_STATE;
	return t->ops->listen(t, on_poke, arg, stop);
}


/* =========================================================
 * a sync round
 * ========================================================= */

// requests taken from the engine before they are performed; the engine stops at its
// max_inflight long before this
#define SYNC_BATCH_MAX 256

int brs_transport_sync(brs_transport_t *t, brs_sync_t *s, unsigned flags) {
	if (!t || !s)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_sync_begin(s, flags));
	struct brs_req_t *batch = NULL;
	size_t cap = 0, n = 0;
	int rc;
	for (;;) {
		// take what the engine hands out at once (it may come from parallel transfers one day)
		rc = BRS_OK;
		n  = 0;
		while (n < SYNC_BATCH_MAX) {
			if (n == cap) {
				const size_t ncap		 = cap ? cap * 2 : 8;
				struct brs_req_t *nbatch = realloc(batch, ncap * sizeof *nbatch);
				if (!nbatch) {
					rc = BRS_ERR_NOMEM;
					break;
				}
				batch = nbatch;
				cap	  = ncap;
			}
			rc = brs_sync_next(s, &batch[n]);
			if (rc != BRS_OK)
				break;
			n++;
		}
		if (rc == BRS_ERR_NOMEM) {
			brs_sync_cancel(s);
			break;
		}
		if (rc < 0 && rc != BRS_ERR_BUSY)
			break; // the engine ended the round
		if (n == 0) {
			if (rc == BRS_DONE) {
				struct brs_sync_stats_t stats;
				rc = brs_sync_result(s, &stats);
			} else {
				// busy with nothing outstanding: it waits for something we cannot give
				brs_sync_cancel(s);
				rc = BRS_ERR_STATE;
			}
			break;
		}
		// perform and complete one by one: a response lives until the next exec
		for (size_t i = 0; i < n; i++) {
			struct brs_resp_t resp;
			brs_transport_exec(t, &batch[i], &resp);
			rc = brs_sync_complete(s, batch[i].id, &resp);
			if (rc < 0)
				break;
		}
		if (rc < 0) {
			brs_sync_cancel(s);
			break;
		}
	}
	free(batch);
	return rc;
}


/* =========================================================
 * URIs
 * ========================================================= */

struct uri_t {
	const char *user, *pass, *host, *path, *query; // not NUL-terminated: lengths below
	size_t user_len, pass_len, host_len, path_len, query_len;
	bool has_user, has_pass;
};

// split scheme://[user[:pass]@]host[/path][?query]: p points after "://"
static void uri_split(const char *p, struct uri_t *u) {
	memset(u, 0, sizeof *u);
	size_t auth = strcspn(p, "/?#");
	// the last '@' of the authority ends the user part (a password may hold an '@' unescaped)
	const char *at = NULL;
	for (size_t i = 0; i < auth; i++)
		if (p[i] == '@')
			at = p + i;
	if (at) {
		u->has_user		= true;
		u->user			= p;
		const char *col = memchr(p, ':', (size_t)(at - p));
		if (col) {
			u->user_len = (size_t)(col - p);
			u->has_pass = true;
			u->pass		= col + 1;
			u->pass_len = (size_t)(at - col - 1);
		} else
			u->user_len = (size_t)(at - p);
		u->host		= at + 1;
		u->host_len = auth - (size_t)(at + 1 - p);
	} else {
		u->host		= p;
		u->host_len = auth;
	}
	p += auth;
	u->path		= p;
	u->path_len = strcspn(p, "?#");
	p += u->path_len;
	if (*p == '?') {
		u->query	 = p + 1;
		u->query_len = strcspn(p + 1, "#");
	}
}

// a percent-decoded copy, or NULL
static char *dup_dec(const char *s, size_t len, int *rc) {
	brs_buf_t b = BRS_BUF_INIT;
	*rc			= brs_pct_decode(&b, s, len);
	if (*rc < 0) {
		brs_buf_free(&b);
		return NULL;
	}
	if (!b.data) {
		*rc = brs_buf_cstr(&b);
		if (*rc < 0)
			return NULL;
	}
	return (char *)b.data;
}

// the decoded value of a query parameter, NULL if absent (*rc stays BRS_OK) or on an error
static char *query_get(const struct uri_t *u, const char *key, int *rc) {
	*rc				  = BRS_OK;
	const size_t klen = strlen(key);
	const char *p = u->query, *end = u->query + u->query_len;
	while (p && p < end) {
		const char *amp	  = memchr(p, '&', (size_t)(end - p));
		const char *e	  = amp ? amp : end;
		const char *eq	  = memchr(p, '=', (size_t)(e - p));
		const char *k_end = eq ? eq : e;
		if ((size_t)(k_end - p) == klen && memcmp(p, key, klen) == 0)
			return eq ? dup_dec(eq + 1, (size_t)(e - eq - 1), rc) : dup_dec("", 0, rc);
		p = amp ? amp + 1 : end;
	}
	return NULL;
}

static char *env_or(char *given, const char *env) {
	if (given)
		return given;
	const char *v = getenv(env);
	return v ? strdup(v) : NULL;
}

static int open_dir(brs_transport_t **t, const char *p) {
	// dir:///abs and dir:/abs are the same
	if (p[0] == '/' && p[1] == '/')
		p += 2;
	if (!*p)
		return BRS_ERR_INVALID;
	return brs_transport_dir(t, p);
}

static int open_s3(brs_transport_t **t, const struct uri_t *u) {
	int rc		 = BRS_OK;
	char *bucket = NULL, *prefix = NULL, *endpoint = NULL, *region = NULL, *style = NULL, *access = NULL, *secret = NULL;
	if (u->host_len == 0) {
		rc = BRS_ERR_INVALID;
		goto out;
	}
	if (!(bucket = dup_dec(u->host, u->host_len, &rc)))
		goto out;
	// the prefix without its slashes at either end
	const char *pp = u->path;
	size_t pl	   = u->path_len;
	while (pl && *pp == '/') {
		pp++;
		pl--;
	}
	while (pl && pp[pl - 1] == '/')
		pl--;
	if (!(prefix = dup_dec(pp, pl, &rc)))
		goto out;
	endpoint = query_get(u, "endpoint", &rc);
	if (rc < 0)
		goto out;
	region = query_get(u, "region", &rc);
	if (rc < 0)
		goto out;
	style = query_get(u, "style", &rc);
	if (rc < 0)
		goto out;
	if (u->has_user && !(access = dup_dec(u->user, u->user_len, &rc)))
		goto out;
	if (u->has_pass && !(secret = dup_dec(u->pass, u->pass_len, &rc)))
		goto out;
	access = env_or(access, "BERESTA_S3_ACCESS_KEY");
	secret = env_or(secret, "BERESTA_S3_SECRET_KEY");

	struct brs_s3_cfg_t cfg = {
			.region		= region && *region ? region : "us-east-1",
			.bucket		= bucket,
			.prefix		= prefix,
			.access_key = access,
			.secret_key = secret,
	};
	char aws[128];
	if (endpoint && *endpoint) {
		cfg.endpoint	 = endpoint;
		cfg.virtual_host = false;
	} else {
		// AWS itself: regional endpoints, where path-style is deprecated
		snprintf(aws, sizeof aws, "https://s3.%s.amazonaws.com", cfg.region);
		cfg.endpoint	 = aws;
		cfg.virtual_host = true;
	}
	if (style) {
		if (strcmp(style, "path") == 0)
			cfg.virtual_host = false;
		else if (strcmp(style, "virtual") == 0)
			cfg.virtual_host = true;
		else {
			rc = BRS_ERR_INVALID;
			goto out;
		}
	}
	rc = brs_transport_s3(t, &cfg);
out:
	free(bucket);
	free(prefix);
	free(endpoint);
	free(region);
	free(style);
	free(access);
	free(secret);
	return rc;
}

// http(s)://host/path of a webdav(s):// or relay(s):// URI, without its user part
static int http_url(brs_buf_t *out, bool tls, const struct uri_t *u) {
	if (u->host_len == 0)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_buf_printf(out, "%s://%.*s%.*s", tls ? "https" : "http", (int)u->host_len, u->host, (int)u->path_len, u->path));
	if (u->query_len)
		BRS_TRY(brs_buf_printf(out, "?%.*s", (int)u->query_len, u->query));
	return brs_buf_cstr(out);
}

static int open_webdav(brs_transport_t **t, const struct uri_t *u, bool tls) {
	brs_buf_t url = BRS_BUF_INIT;
	char *user = NULL, *pass = NULL;
	int rc = http_url(&url, tls, u);
	if (rc < 0)
		goto out;
	if (u->has_user && !(user = dup_dec(u->user, u->user_len, &rc)))
		goto out;
	if (u->has_pass && !(pass = dup_dec(u->pass, u->pass_len, &rc)))
		goto out;
	user						= env_or(user, "BERESTA_WEBDAV_USER");
	pass						= env_or(pass, "BERESTA_WEBDAV_PASSWORD");
	struct brs_webdav_cfg_t cfg = {.url = (const char *)url.data, .user = user, .password = pass};
	rc							= brs_transport_webdav(t, &cfg);
out:
	brs_buf_free(&url);
	free(user);
	free(pass);
	return rc;
}

static int open_relay(brs_transport_t **t, const struct uri_t *u, bool tls) {
	brs_buf_t url = BRS_BUF_INIT;
	char *secret  = NULL;
	int rc		  = http_url(&url, tls, u);
	if (rc < 0)
		goto out;
	if (u->has_pass && !(secret = dup_dec(u->pass, u->pass_len, &rc)))
		goto out;
	if (!secret && u->has_user && !(secret = dup_dec(u->user, u->user_len, &rc)))
		goto out;
	secret					   = env_or(secret, "BERESTA_RELAY_SECRET");
	struct brs_relay_cfg_t cfg = {.url = (const char *)url.data, .secret = secret};
	rc						   = brs_transport_relay(t, &cfg);
out:
	brs_buf_free(&url);
	free(secret);
	return rc;
}

static bool prefix_is(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

int brs_transport_open(brs_transport_t **t, const char *uri) {
	if (!t || !uri)
		return BRS_ERR_INVALID;
	*t = NULL;
	if (prefix_is(uri, "dir:"))
		return open_dir(t, uri + 4);
	struct uri_t u;
	if (prefix_is(uri, "s3://")) {
		uri_split(uri + 5, &u);
		return open_s3(t, &u);
	}
	if (prefix_is(uri, "webdav://") || prefix_is(uri, "webdavs://")) {
		const bool tls = uri[6] == 's';
		uri_split(uri + (tls ? 10 : 9), &u);
		return open_webdav(t, &u, tls);
	}
	if (prefix_is(uri, "relay://") || prefix_is(uri, "relays://")) {
		const bool tls = uri[5] == 's';
		uri_split(uri + (tls ? 9 : 8), &u);
		return open_relay(t, &u, tls);
	}
	return BRS_ERR_INVALID;
}
