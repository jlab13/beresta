#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blob/blob.h"
#include "crypto/crypto.h"
#include "sync/obj.h"
#include "sync/sync.h"
#include "test.h"
#include "util/buf.h"
#include "util/id.h"
#include "util/vv.h"


#define DAY_MS ((uint64_t)24 * 3600 * 1000)
#define MAX_DEV 6
#define MAX_BLOBS 4

static uint64_t rng;
static uint64_t rnd(void) { return test_rand(&rng); }
static uint64_t rnd_n(uint64_t n) { return n ? rnd() % n : 0; }

static char tmp_dir[256];

static int read_file(const char *path, brs_buf_t *out) {
	FILE *f = fopen(path, "rb");
	if (!f)
		return BRS_ERR_IO;
	uint8_t chunk[4096];
	size_t n;
	while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
		brs_buf_append(out, chunk, n);
	fclose(f);
	return BRS_OK;
}

static int write_file(const char *path, const void *data, size_t len) {
	FILE *f = fopen(path, "wb");
	if (!f)
		return BRS_ERR_IO;
	const size_t n = fwrite(data, 1, len, f);
	fclose(f);
	return n == len ? BRS_OK : BRS_ERR_IO;
}


/* =========================================================
 * fake storage: path -> bytes and an ETag
 * ========================================================= */

struct sobj_t {
	char *path;
	brs_buf_t data;
	uint64_t etag;
};

struct store_t {
	struct sobj_t *o;
	size_t n, cap;
	uint64_t etag_ctr;
	// per mille: status 0 before acting, status 500, status 0 after acting (a lost response),
	// 404 to a GET of an object that is there (an eventually consistent storage)
	unsigned p_net, p_500, p_lost, p_404;
	unsigned notifies;
	// GETs and LISTs without max_len (the engine must bound them all), and the last bound of a
	// blob GET
	unsigned unbounded;
	uint64_t blob_max_len;
	// GETs and LISTs of paths under this prefix fail as too long
	const char *too_long;
	// requests under this prefix are done but their answers lost
	const char *lost_prefix;
};

static struct sobj_t *store_find(struct store_t *st, const char *path) {
	for (size_t i = 0; i < st->n; i++)
		if (strcmp(st->o[i].path, path) == 0)
			return &st->o[i];
	return NULL;
}

static void store_put(struct store_t *st, const char *path, const void *data, size_t len) {
	struct sobj_t *o = store_find(st, path);
	if (!o) {
		if (st->n == st->cap) {
			st->cap = st->cap ? st->cap * 2 : 64;
			st->o	= realloc(st->o, st->cap * sizeof *st->o);
		}
		o		= &st->o[st->n++];
		o->path = strdup(path);
		brs_buf_init(&o->data);
	}
	brs_buf_reset(&o->data);
	brs_buf_append(&o->data, data, len);
	o->etag = ++st->etag_ctr;
}

static void store_del(struct store_t *st, const char *path) {
	struct sobj_t *o = store_find(st, path);
	if (!o)
		return;
	free(o->path);
	brs_buf_free(&o->data);
	*o = st->o[--st->n];
}

static void store_free(struct store_t *st) {
	while (st->n)
		store_del(st, st->o[0].path);
	free(st->o);
	memset(st, 0, sizeof *st);
}

static size_t store_count(struct store_t *st, const char *prefix) {
	size_t n = 0;
	for (size_t i = 0; i < st->n; i++)
		n += strncmp(st->o[i].path, prefix, strlen(prefix)) == 0;
	return n;
}

// a response and what it points to, until it is completed
struct held_t {
	struct brs_resp_t resp;
	struct brs_list_entry_t *entries;
	char etag[32];
};

static void held_free(struct held_t *h) {
	for (size_t i = 0; i < h->resp.n_entries; i++)
		free((char *)h->entries[i].name);
	free(h->entries);
}

// a listing's body: about the size of an S3 entry per name
static uint64_t list_len(const struct held_t *h) {
	uint64_t len = 0;
	for (size_t i = 0; i < h->resp.n_entries; i++)
		len += strlen(h->entries[i].name) + 300;
	return len;
}

static void store_list(struct store_t *st, const char *dir, struct held_t *h) {
	const size_t dl = strlen(dir);
	h->entries		= calloc(st->n + 1, sizeof *h->entries);
	size_t n		= 0;
	for (size_t i = 0; i < st->n; i++) {
		if (strncmp(st->o[i].path, dir, dl) != 0)
			continue;
		const char *rest  = st->o[i].path + dl;
		const char *slash = strchr(rest, '/');
		char *name		  = slash ? strndup(rest, (size_t)(slash - rest + 1)) : strdup(rest);
		bool dup		  = false;
		for (size_t j = 0; j < n && !dup; j++)
			dup = strcmp(h->entries[j].name, name) == 0;
		if (dup) {
			free(name);
			continue;
		}
		h->entries[n++] = (struct brs_list_entry_t){name, slash ? 0 : st->o[i].data.len, NULL};
	}
	h->resp.entries	  = h->entries;
	h->resp.n_entries = n;
}

static void store_exec(struct store_t *st, const struct brs_req_t *req, struct held_t *h) {
	memset(h, 0, sizeof *h);
	if (rnd_n(1000) < st->p_net) {
		h->resp.err = BRS_ERR_NET;
		return;
	}
	if (rnd_n(1000) < st->p_500) {
		h->resp.status = 500;
		return;
	}
	const bool lost = rnd_n(1000) < st->p_lost || (st->lost_prefix && strncmp(req->path, st->lost_prefix, strlen(st->lost_prefix)) == 0);
	struct sobj_t *o;
	brs_buf_t file = BRS_BUF_INIT;
	if (req->kind == BRS_REQ_GET || req->kind == BRS_REQ_LIST) {
		st->unbounded += req->max_len == 0;
		if (req->kind == BRS_REQ_GET && strncmp(req->path, "v1/b/", 5) == 0)
			st->blob_max_len = req->max_len;
		if (st->too_long && strncmp(req->path, st->too_long, strlen(st->too_long)) == 0) {
			h->resp.err = BRS_ERR_RANGE;
			return;
		}
	}
	switch (req->kind) {
	case BRS_REQ_GET:
		o = store_find(st, req->path);
		if (!o || rnd_n(1000) < st->p_404)
			h->resp.status = 404;
		else if (req->max_len && o->data.len > req->max_len)
			h->resp.err = BRS_ERR_RANGE; // the transport stops reading
		else {
			snprintf(h->etag, sizeof h->etag, "e%llu", (unsigned long long)o->etag);
			h->resp.etag = h->etag;
			if (req->if_none_match && strcmp(req->if_none_match, h->etag) == 0)
				h->resp.status = 304;
			else if (req->save_path)
				h->resp.status = write_file(req->save_path, o->data.data, o->data.len) == BRS_OK ? 200 : 0;
			else {
				h->resp.status	 = 200;
				h->resp.body	 = o->data.data;
				h->resp.body_len = o->data.len;
			}
		}
		break;
	case BRS_REQ_PUT:
		if (req->create_only && store_find(st, req->path)) {
			h->resp.status = 412;
			break;
		}
		if (req->body_path)
			read_file(req->body_path, &file);
		else
			brs_buf_append(&file, req->body, req->body_len);
		store_put(st, req->path, file.data, file.len);
		snprintf(h->etag, sizeof h->etag, "e%llu", (unsigned long long)st->etag_ctr);
		h->resp.etag   = h->etag;
		h->resp.status = 200;
		break;
	case BRS_REQ_DELETE:
		store_del(st, req->path);
		h->resp.status = 204;
		break;
	case BRS_REQ_LIST:
		store_list(st, req->path, h);
		h->resp.status = 200;
		if (req->max_len && list_len(h) > req->max_len) {
			held_free(h);
			memset(h, 0, sizeof *h);
			h->resp.err = BRS_ERR_RANGE;
		}
		break;
	case BRS_REQ_NOTIFY:
		st->notifies++;
		h->resp.status = 204;
		break;
	}
	brs_buf_free(&file);
	if (lost) {
		held_free(h);
		memset(&h->resp, 0, sizeof h->resp);
		h->entries	= NULL;
		h->resp.err = BRS_ERR_NET;
	}
}


/* =========================================================
 * fake host: an in-memory op log per device. An op's data is its device, its seq and the
 * applied vector at its creation; apply checks that this vector is covered and that every
 * device's seqs come without gaps
 * ========================================================= */

struct oprec_t {
	uint64_t seq, span;
	brs_buf_t data;
};

struct dlog_t {
	uint64_t device;
	struct oprec_t *ops;
	size_t n, cap;
};

struct host_t {
	uint64_t device;
	struct dlog_t logs[MAX_DEV + 1];
	size_t n_logs;
	brs_vv_t applied;
	brs_buf_t state;
	bool has_state;
	uint64_t *clock;
	unsigned bad;
	char why[256];
	unsigned imports;
	uint64_t applied_ops;
	// own ops known to be the storage's (handed out, or compared): as the store keeps it
	uint64_t own_sent;
	unsigned conflicts; // own ops from the storage that differed
	// blobs: to upload (file paths), wanted, downloaded
	brs_id_t up[MAX_BLOBS];
	char up_path[MAX_BLOBS][300];
	bool up_done[MAX_BLOBS];
	size_t n_up;
	brs_id_t want[MAX_BLOBS];
	uint64_t want_size[MAX_BLOBS]; // the plaintext size from the metadata, 0 = unknown
	bool got[MAX_BLOBS];
	brs_buf_t got_data[MAX_BLOBS];
	size_t n_want;
	unsigned tmp_ctr;
};

#define VIOLATION(h, ...)                                                                                                                  \
	do {                                                                                                                                   \
		if (!(h)->bad)                                                                                                                     \
			snprintf((h)->why, sizeof(h)->why, __VA_ARGS__);                                                                               \
		(h)->bad++;                                                                                                                        \
	} while (0)

static struct dlog_t *host_log(struct host_t *h, uint64_t device) {
	for (size_t i = 0; i < h->n_logs; i++)
		if (h->logs[i].device == device)
			return &h->logs[i];
	struct dlog_t *l = &h->logs[h->n_logs++];
	memset(l, 0, sizeof *l);
	l->device = device;
	return l;
}

static void log_append(struct dlog_t *l, uint64_t seq, uint64_t span, const void *data, size_t len) {
	if (l->n == l->cap) {
		l->cap = l->cap ? l->cap * 2 : 16;
		l->ops = realloc(l->ops, l->cap * sizeof *l->ops);
	}
	struct oprec_t *o = &l->ops[l->n++];
	o->seq			  = seq;
	o->span			  = span;
	brs_buf_init(&o->data);
	brs_buf_append(&o->data, data, len);
}

static void host_free(struct host_t *h) {
	for (size_t i = 0; i < h->n_logs; i++) {
		for (size_t j = 0; j < h->logs[i].n; j++)
			brs_buf_free(&h->logs[i].ops[j].data);
		free(h->logs[i].ops);
	}
	brs_vv_free(&h->applied);
	brs_buf_free(&h->state);
	for (size_t i = 0; i < MAX_BLOBS; i++)
		brs_buf_free(&h->got_data[i]);
}

// new own ops: pad bytes of padding, or exactly size bytes of data (zero: compressible)
static void host_new_ops(struct host_t *h, unsigned count, size_t pad, size_t size, bool zeros) {
	struct dlog_t *l = host_log(h, h->device);
	for (unsigned i = 0; i < count; i++) {
		const uint64_t seq	= brs_vv_get(&h->applied, h->device) + 1;
		const uint64_t span = 1 + rnd_n(3);
		brs_buf_t d			= BRS_BUF_INIT;
		brs_buf_put_u64le(&d, h->device);
		brs_buf_put_varint(&d, seq);
		brs_vv_encode(&h->applied, &d);
		const size_t extra = size ? size - MIN(size, d.len) : rnd_n(pad + 1);
		brs_buf_reserve(&d, extra);
		for (size_t k = 0; k < extra; k++)
			d.data[d.len++] = zeros ? 0 : (uint8_t)rnd();
		log_append(l, seq, span, d.data, d.len);
		brs_vv_set(&h->applied, h->device, seq + span - 1);
		brs_buf_free(&d);
	}
}

// the creation vector of an op, or false if its data is not one of ours
static bool op_creation(const uint8_t *data, size_t len, uint64_t *device, uint64_t *seq, brs_vv_t *vv) {
	brs_reader_t r;
	brs_reader_init(&r, data, len);
	*device = brs_get_u64le(&r);
	*seq	= brs_get_varint(&r);
	return brs_reader_ok(&r) && brs_vv_decode(vv, &r) == BRS_OK;
}

// what the database of a device held at one moment, with the engine's state
struct backup_t {
	size_t n_logs;
	uint64_t device[MAX_DEV + 1];
	size_t n[MAX_DEV + 1];
	brs_vv_t applied;
	uint64_t own_sent;
	brs_buf_t state;
	bool has_state;
};

static void host_backup(const struct host_t *h, struct backup_t *b) {
	memset(b, 0, sizeof *b);
	b->n_logs = h->n_logs;
	for (size_t i = 0; i < h->n_logs; i++) {
		b->device[i] = h->logs[i].device;
		b->n[i]		 = h->logs[i].n;
	}
	brs_vv_copy(&b->applied, &h->applied);
	b->own_sent = h->own_sent;
	brs_buf_append(&b->state, h->state.data, h->state.len);
	b->has_state = h->has_state;
}

// back to the backup: every op since is gone; the engine's state too unless keep_state (it
// lives elsewhere)
static void host_restore(struct host_t *h, const struct backup_t *b, bool keep_state) {
	for (size_t i = 0; i < h->n_logs; i++) {
		struct dlog_t *l = &h->logs[i];
		size_t keep		 = 0;
		for (size_t j = 0; j < b->n_logs; j++)
			if (b->device[j] == l->device)
				keep = b->n[j];
		while (l->n > keep)
			brs_buf_free(&l->ops[--l->n].data);
	}
	brs_vv_copy(&h->applied, &b->applied);
	h->own_sent = b->own_sent;
	if (!keep_state) {
		brs_buf_reset(&h->state);
		brs_buf_append(&h->state, b->state.data, b->state.len);
		h->has_state = b->has_state;
	}
}

static void backup_free(struct backup_t *b) {
	brs_vv_free(&b->applied);
	brs_buf_free(&b->state);
}

static int h_own_ops(void *ctx, uint64_t after, brs_op_emit_cb emit, void *arg) {
	struct host_t *h = ctx;
	struct dlog_t *l = host_log(h, h->device);
	for (size_t i = 0; i < l->n; i++) {
		if (l->ops[i].seq <= after)
			continue;
		const struct brs_op_t op = {h->device, l->ops[i].seq, l->ops[i].span, l->ops[i].data.data, l->ops[i].data.len};
		h->own_sent				 = MAX(h->own_sent, op.seq + op.span - 1);
		const int rc			 = emit(arg, &op);
		if (rc)
			return rc;
	}
	return BRS_OK;
}

// an own op from the storage that the host has: the same seq, span and bytes, or a conflict
static bool own_op_same(struct host_t *h, uint64_t seq, uint64_t span, const uint8_t *data, size_t len) {
	const struct dlog_t *l = host_log(h, h->device);
	for (size_t i = 0; i < l->n; i++)
		if (l->ops[i].seq == seq)
			return l->ops[i].span == span && l->ops[i].data.len == len && !memcmp(l->ops[i].data.data, data, len);
	return false;
}

static int h_apply(void *ctx, const struct brs_op_t *ops, size_t n) {
	struct host_t *h = ctx;
	brs_vv_t tmp = BRS_VV_INIT, cv = BRS_VV_INIT;
	brs_vv_copy(&tmp, &h->applied);
	if (!n)
		VIOLATION(h, "apply of no ops");
	for (size_t i = 0; i < n && !h->bad; i++) {
		const struct brs_op_t *op = &ops[i];
		uint64_t dev, seq;
		if (op->device == h->device && op->seq <= brs_vv_get(&h->applied, op->device)) {
			// own ops it has: compared, never before what it knows
			if (op->seq <= h->own_sent)
				VIOLATION(h, "own op %llu compared again", (unsigned long long)op->seq);
			else if (!own_op_same(h, op->seq, op->span, op->data, op->len)) {
				brs_vv_free(&tmp);
				brs_vv_free(&cv);
				h->conflicts++;
				return BRS_ERR_CONFLICT;
			}
			continue;
		}
		// own ops too: after the database lost its last ones
		if (op->seq != brs_vv_get(&tmp, op->device) + 1)
			VIOLATION(h, "gap: op %llu after %llu", (unsigned long long)op->seq, (unsigned long long)brs_vv_get(&tmp, op->device));
		else if (!op_creation(op->data, op->len, &dev, &seq, &cv) || dev != op->device || seq != op->seq)
			VIOLATION(h, "op data does not match");
		else if (!brs_vv_covers(&tmp, &cv))
			VIOLATION(h, "causality: op %llu applied before its dependencies", (unsigned long long)op->seq);
		else
			brs_vv_set(&tmp, op->device, op->seq + op->span - 1);
	}
	brs_vv_free(&cv);
	if (h->bad) {
		brs_vv_free(&tmp);
		return BRS_ERR_INVALID;
	}
	for (size_t i = 0; i < n; i++) {
		if (ops[i].seq > brs_vv_get(&h->applied, ops[i].device))
			log_append(host_log(h, ops[i].device), ops[i].seq, ops[i].span, ops[i].data, ops[i].len);
		if (ops[i].device == h->device)
			h->own_sent = MAX(h->own_sent, ops[i].seq + ops[i].span - 1);
	}
	brs_vv_free(&h->applied);
	h->applied = tmp;
	h->applied_ops += n;
	return BRS_OK;
}

static int h_applied(void *ctx, brs_vv_t *out) {
	struct host_t *h = ctx;
	return brs_vv_copy(out, &h->applied);
}

static int h_own_sent(void *ctx, uint64_t *seq) {
	struct host_t *h = ctx;
	*seq			 = h->own_sent;
	return BRS_OK;
}

static int h_snapshot_export(void *ctx, brs_buf_t *out, brs_vv_t *covers) {
	struct host_t *h = ctx;
	brs_buf_put_varint(out, h->n_logs);
	for (size_t i = 0; i < h->n_logs; i++) {
		const struct dlog_t *l = &h->logs[i];
		brs_buf_put_u64le(out, l->device);
		brs_buf_put_varint(out, l->n);
		for (size_t j = 0; j < l->n; j++) {
			brs_buf_put_varint(out, l->ops[j].seq);
			brs_buf_put_varint(out, l->ops[j].span);
			brs_buf_put_bytes(out, l->ops[j].data.data, l->ops[j].data.len);
		}
	}
	return brs_vv_copy(covers, &h->applied);
}

// merge: the ops not here yet, then everything must hang together
static int h_snapshot_import(void *ctx, const uint8_t *data, size_t len, const brs_vv_t *covers) {
	struct host_t *h = ctx;
	brs_reader_t r;
	brs_reader_init(&r, data, len);
	const uint64_t nl = brs_get_varint(&r);
	for (uint64_t i = 0; i < nl && brs_reader_ok(&r); i++) {
		const uint64_t dev = brs_get_u64le(&r);
		const uint64_t n   = brs_get_varint(&r);
		for (uint64_t j = 0; j < n && brs_reader_ok(&r); j++) {
			const uint64_t seq	= brs_get_varint(&r);
			const uint64_t span = brs_get_varint(&r);
			size_t dlen;
			const uint8_t *d = brs_get_bytes(&r, &dlen);
			if (!brs_reader_ok(&r))
				break;
			const uint64_t have = brs_vv_get(&h->applied, dev);
			if (dev == h->device && seq <= have && !own_op_same(h, seq, span, d, dlen)) {
				h->conflicts++;
				return BRS_ERR_CONFLICT;
			}
			if (seq + span - 1 <= have)
				continue;
			if (seq != have + 1) {
				VIOLATION(h, "snapshot import: op %llu after %llu", (unsigned long long)seq, (unsigned long long)have);
				return BRS_ERR_INVALID;
			}
			log_append(host_log(h, dev), seq, span, d, dlen);
			brs_vv_set(&h->applied, dev, seq + span - 1);
		}
	}
	if (brs_reader_finish(&r) < 0)
		return BRS_ERR_CORRUPT;
	if (!brs_vv_covers(&h->applied, covers))
		VIOLATION(h, "snapshot import: covers not reached");
	brs_vv_t cv = BRS_VV_INIT;
	for (size_t i = 0; i < h->n_logs; i++)
		for (size_t j = 0; j < h->logs[i].n; j++) {
			uint64_t dev, seq;
			op_creation(h->logs[i].ops[j].data.data, h->logs[i].ops[j].data.len, &dev, &seq, &cv);
			if (!brs_vv_covers(&h->applied, &cv))
				VIOLATION(h, "snapshot import: causality");
		}
	brs_vv_free(&cv);
	h->imports++;
	h->own_sent = MAX(h->own_sent, MIN(brs_vv_get(covers, h->device), brs_vv_get(&h->applied, h->device)));
	return h->bad ? BRS_ERR_INVALID : BRS_OK;
}

static int h_blobs_to_upload(void *ctx, void (*fn)(void *arg, const brs_id_t *id), void *arg) {
	struct host_t *h = ctx;
	for (size_t i = 0; i < h->n_up; i++)
		if (!h->up_done[i])
			fn(arg, &h->up[i]);
	return BRS_OK;
}

static int h_blob_path(void *ctx, const brs_id_t *id, brs_buf_t *path) {
	struct host_t *h = ctx;
	for (size_t i = 0; i < h->n_up; i++)
		if (brs_id_eq(&h->up[i], id))
			return brs_buf_append(path, h->up_path[i], strlen(h->up_path[i]));
	return BRS_ERR_NOTFOUND;
}

static int h_blob_uploaded(void *ctx, const brs_id_t *id) {
	struct host_t *h = ctx;
	for (size_t i = 0; i < h->n_up; i++)
		if (brs_id_eq(&h->up[i], id))
			h->up_done[i] = true;
	return BRS_OK;
}

static int h_blobs_wanted(void *ctx, void (*fn)(void *arg, const brs_id_t *id), void *arg) {
	struct host_t *h = ctx;
	for (size_t i = 0; i < h->n_want; i++)
		if (!h->got[i])
			fn(arg, &h->want[i]);
	return BRS_OK;
}

static int h_blob_downloaded(void *ctx, const brs_id_t *id, const char *path) {
	struct host_t *h = ctx;
	for (size_t i = 0; i < h->n_want; i++)
		if (brs_id_eq(&h->want[i], id)) {
			brs_buf_reset(&h->got_data[i]);
			read_file(path, &h->got_data[i]);
			h->got[i] = true;
		}
	unlink(path);
	return BRS_OK;
}

static int h_blob_size(void *ctx, const brs_id_t *id, uint64_t *size) {
	struct host_t *h = ctx;
	for (size_t i = 0; i < h->n_want; i++)
		if (brs_id_eq(&h->want[i], id) && h->want_size[i]) {
			*size = h->want_size[i];
			return BRS_OK;
		}
	return BRS_ERR_NOTFOUND;
}

static int h_temp_path(void *ctx, brs_buf_t *path) {
	struct host_t *h = ctx;
	return brs_buf_printf(path, "%s/t%llx-%u", tmp_dir, (unsigned long long)h->device, h->tmp_ctr++);
}

static int h_state_load(void *ctx, brs_buf_t *out) {
	struct host_t *h = ctx;
	if (!h->has_state)
		return BRS_ERR_NOTFOUND;
	return brs_buf_append(out, h->state.data, h->state.len);
}

static int h_state_save(void *ctx, const uint8_t *data, size_t len) {
	struct host_t *h = ctx;
	brs_buf_reset(&h->state);
	h->has_state = true;
	return brs_buf_append(&h->state, data, len);
}

static uint64_t h_now(void *ctx) { return *((struct host_t *)ctx)->clock; }

static const struct brs_sync_host_t host_cb = {
		.own_ops		 = h_own_ops,
		.apply			 = h_apply,
		.own_sent		 = h_own_sent,
		.applied		 = h_applied,
		.snapshot_export = h_snapshot_export,
		.snapshot_import = h_snapshot_import,
		.blobs_to_upload = h_blobs_to_upload,
		.blob_path		 = h_blob_path,
		.blob_uploaded	 = h_blob_uploaded,
		.blobs_wanted	 = h_blobs_wanted,
		.blob_downloaded = h_blob_downloaded,
		.blob_size		 = h_blob_size,
		.temp_path		 = h_temp_path,
		.state_load		 = h_state_load,
		.state_save		 = h_state_save,
		.now_ms			 = h_now,
};

static bool hosts_equal(const struct host_t *a, const struct host_t *b) {
	if (!brs_vv_covers(&a->applied, &b->applied) || !brs_vv_covers(&b->applied, &a->applied))
		return false;
	size_t na = 0, nb = 0;
	for (size_t i = 0; i < a->n_logs; i++)
		na += a->logs[i].n > 0;
	for (size_t i = 0; i < b->n_logs; i++)
		nb += b->logs[i].n > 0;
	if (na != nb)
		return false;
	for (size_t i = 0; i < a->n_logs; i++) {
		const struct dlog_t *la = &a->logs[i], *lb = NULL;
		if (!la->n)
			continue;
		for (size_t j = 0; j < b->n_logs; j++)
			if (b->logs[j].device == la->device)
				lb = &b->logs[j];
		if (!lb || lb->n != la->n) {
			if (getenv("BRS_TEST_VERBOSE")) {
				fprintf(stderr, "  log of %016llx: %zu ops and %zu\n", (unsigned long long)la->device, la->n, lb ? lb->n : 0);
				for (size_t j = 0; lb && j < la->n && j < lb->n; j++)
					if (la->ops[j].seq != lb->ops[j].seq || la->ops[j].span != lb->ops[j].span) {
						fprintf(stderr, "  first difference at op %zu: seq %llu+%llu and %llu+%llu\n", j,
								(unsigned long long)la->ops[j].seq, (unsigned long long)la->ops[j].span, (unsigned long long)lb->ops[j].seq,
								(unsigned long long)lb->ops[j].span);
						break;
					}
			}
			return false;
		}
		for (size_t j = 0; j < la->n; j++) {
			const struct oprec_t *x = &la->ops[j], *y = &lb->ops[j];
			if (x->seq != y->seq || x->span != y->span || x->data.len != y->data.len ||
					memcmp(x->data.data, y->data.data, x->data.len) != 0) {
				if (getenv("BRS_TEST_VERBOSE"))
					fprintf(stderr, "  log of %016llx differs at op %zu: seq %llu+%llu and %llu+%llu\n", (unsigned long long)la->device, j,
							(unsigned long long)x->seq, (unsigned long long)x->span, (unsigned long long)y->seq,
							(unsigned long long)y->span);
				return false;
			}
		}
	}
	return true;
}


/* =========================================================
 * devices and the driver of a round
 * ========================================================= */

struct dev_t {
	struct host_t h;
	struct brs_sync_host_t cb;
	brs_sync_t *s;
	uint8_t key[BRS_KEY_BYTES];
	unsigned max_inflight;
	// a backup of its database, and after one came back, the own seq on the storage: the store
	// makes no new ops before it has caught up (the store's part, done by the test here)
	struct backup_t bk;
	bool has_bk;
	uint64_t catchup_to;
};

struct world_t;
typedef void (*hook_fn)(struct world_t *w, struct dev_t *d, const struct brs_req_t *req);

// how the driver hands requests to the storage and completes them
enum order_t {
	ORDER_SHUFFLED, // takes some, completes any of them
	ORDER_ONE,		// one request at a time
	ORDER_BATCH,	// takes all it can, completes them in order (as brs_transport_sync)
	ORDER_COUNT,
};

static const char *const order_names[ORDER_COUNT] = {"shuffled", "one at a time", "in order"};

struct world_t {
	struct store_t st;
	uint64_t clock;
	struct dev_t dev[MAX_DEV];
	size_t n_dev;
	enum order_t order;
	hook_fn hook;
	int hook_state;
};

static int dev_open(struct dev_t *d) {
	// the callbacks get the host as their ctx
	d->cb							= host_cb;
	d->cb.ctx						= &d->h;
	const struct brs_sync_cfg_t cfg = {d->key, d->h.device, "test device", &d->cb, d->max_inflight};
	return brs_sync_new(&d->s, &cfg);
}

static void dev_init(struct world_t *w, struct dev_t *d, const uint8_t key[BRS_KEY_BYTES]) {
	memset(d, 0, sizeof *d);
	memcpy(d->key, key, BRS_KEY_BYTES);
	d->h.device		= rnd() | 1;
	d->h.clock		= &w->clock;
	d->max_inflight = 1 + (unsigned)rnd_n(6);
	dev_open(d);
}

static void dev_restart(struct dev_t *d) {
	brs_sync_free(d->s);
	d->s = NULL;
	dev_open(d);
}

static void dev_free(struct dev_t *d) {
	brs_sync_free(d->s);
	host_free(&d->h);
	if (d->has_bk)
		backup_free(&d->bk);
}

static void world_init(struct world_t *w, size_t n_dev) {
	memset(w, 0, sizeof *w);
	w->clock = 1700000000000ull;
	w->order = ORDER_SHUFFLED;
	uint8_t key[BRS_KEY_BYTES];
	for (size_t i = 0; i < sizeof key; i++)
		key[i] = (uint8_t)rnd();
	w->n_dev = n_dev;
	for (size_t i = 0; i < n_dev; i++)
		dev_init(w, &w->dev[i], key);
}

static void world_free(struct world_t *w) {
	for (size_t i = 0; i < w->n_dev; i++)
		dev_free(&w->dev[i]);
	store_free(&w->st);
}

// errors of the driver itself (engine misbehaving)
#define DRV_TOO_MANY -1000
#define DRV_DONE_BUSY -1001
#define DRV_BUSY_IDLE -1002

// one round to the end, the responses in random order
static int drive(struct world_t *w, struct dev_t *d, unsigned flags, struct brs_sync_stats_t *stats) {
	struct brs_sync_stats_t dummy;
	if (!stats)
		stats = &dummy;
	int rc = brs_sync_begin(d->s, flags);
	if (rc < 0)
		return rc;
	struct brs_req_t pend[16];
	size_t np = 0;
	for (;;) {
		struct brs_req_t req;
		rc = brs_sync_next(d->s, &req);
		if (rc == BRS_OK) {
			if (np >= d->max_inflight)
				return DRV_TOO_MANY;
			pend[np++] = req;
			if ((w->order == ORDER_SHUFFLED && rnd_n(2)) || w->order == ORDER_BATCH)
				continue;
		} else if (rc == BRS_DONE) {
			const int res = brs_sync_result(d->s, stats);
			return np ? DRV_DONE_BUSY : res;
		} else if (rc != BRS_ERR_BUSY) {
			brs_sync_result(d->s, stats);
			return rc;
		} else if (!np)
			return DRV_BUSY_IDLE;
		const size_t i			 = w->order == ORDER_SHUFFLED ? rnd_n(np) : 0;
		const struct brs_req_t r = pend[i];
		memmove(pend + i, pend + i + 1, (np - i - 1) * sizeof *pend);
		np--;
		if (w->hook)
			w->hook(w, d, &r);
		struct held_t h;
		store_exec(&w->st, &r, &h);
		if (getenv("BRS_TEST_TRACE"))
			fprintf(stderr, "    dev %d: %s %s%s -> %d\n", (int)(d - w->dev),
					(const char *[]){"", "GET", "PUT", "DELETE", "LIST", "NOTIFY"}[r.kind], r.path, r.create_only ? " (create)" : "",
					h.resp.status);
		brs_sync_complete(d->s, r.id, &h.resp);
		held_free(&h);
	}
}

static void dev_tag(struct dev_t *d, char *prefix, size_t len) {
	char tag[BRS_SYNC_TAG_LEN + 1];
	brs_sync_tag(d->s, tag);
	snprintf(prefix, len, "v1/d/%s/", tag);
}

static bool check_host(struct dev_t *d) {
	if (d->h.bad)
		fprintf(stderr, "  host %llx: %s\n", (unsigned long long)d->h.device, d->h.why);
	return d->h.bad == 0;
}


/* =========================================================
 * scenarios
 * ========================================================= */

static uint64_t seed;

// what the storage holds for each device (BRS_TEST_VERBOSE)
static void dump_storage(struct world_t *w) {
	uint8_t key[BRS_KEY_BYTES];
	brs_subkey(w->dev[0].key, BRS_SUBKEY_SEGMENT, key);
	for (size_t i = 0; i < w->n_dev; i++) {
		char prefix[64], path[96];
		dev_tag(&w->dev[i], prefix, sizeof prefix);
		snprintf(path, sizeof path, "%smanifest", prefix);
		struct sobj_t *o = store_find(&w->st, path);
		fprintf(stderr, "  dev %zu %s objects %zu:", i, prefix, store_count(&w->st, prefix));
		for (size_t k = 0; k < w->st.n; k++)
			if (strncmp(w->st.o[k].path, prefix, strlen(prefix)) == 0)
				fprintf(stderr, " %s", w->st.o[k].path + strlen(prefix));
		fputc('\n', stderr);
		if (!o)
			continue;
		brs_buf_t pt = BRS_BUF_INIT;
		struct brs_sync_manifest_t m;
		brs_sync_manifest_init(&m);
		if (brs_sync_open(key, BRS_OBJ_MANIFEST, path, o->data.data, o->data.len, &pt) == BRS_OK &&
				brs_sync_manifest_decode(&m, pt.data, pt.len) == BRS_OK) {
			fprintf(stderr, "    gen %llu segs:", (unsigned long long)m.gen);
			for (size_t k = 0; k < m.n_segs; k++)
				fprintf(stderr, " %llu[%llu-%llu]", (unsigned long long)m.segs[k].n, (unsigned long long)m.segs[k].first,
						(unsigned long long)m.segs[k].last);
			fprintf(stderr, " snap %llu\n", (unsigned long long)m.snap.n);
		}
		brs_sync_manifest_free(&m);
		brs_buf_free(&pt);
	}
}

// 2-5 devices, random ops and random rounds (with failures) in random order; then clean rounds:
// everything converges
// the last seq of d in its manifest on the storage, 0 if none
static uint64_t stored_upto(struct world_t *w, struct dev_t *d) {
	char prefix[64], path[96];
	dev_tag(d, prefix, sizeof prefix);
	snprintf(path, sizeof path, "%smanifest", prefix);
	struct sobj_t *o = store_find(&w->st, path);
	if (!o)
		return 0;
	uint8_t key[BRS_KEY_BYTES];
	brs_subkey(d->key, BRS_SUBKEY_SEGMENT, key);
	brs_buf_t pt = BRS_BUF_INIT;
	struct brs_sync_manifest_t m;
	brs_sync_manifest_init(&m);
	uint64_t upto = 0;
	if (brs_sync_open(key, BRS_OBJ_MANIFEST, path, o->data.data, o->data.len, &pt) == BRS_OK &&
			brs_sync_manifest_decode(&m, pt.data, pt.len) == BRS_OK && m.n_segs)
		upto = m.segs[m.n_segs - 1].last;
	brs_sync_manifest_free(&m);
	brs_buf_free(&pt);
	return upto;
}

static bool converge_run(uint64_t s, int steps, enum order_t order) {
	rng				  = s ? s : 1;
	struct world_t *w = malloc(sizeof *w);
	world_init(w, 2 + rnd_n(4));
	w->order = order;
	// BRS_TEST_NOFAIL: a storage that never fails
	if (!getenv("BRS_TEST_NOFAIL")) {
		w->st.p_net	 = 15;
		w->st.p_500	 = 5;
		w->st.p_lost = 10;
		w->st.p_404	 = 10;
	}
	static const unsigned flag_choices[] = {BRS_SYNC_PULL, BRS_SYNC_PUSH, BRS_SYNC_PULL | BRS_SYNC_PUSH, BRS_SYNC_ALL,
			BRS_SYNC_PULL | BRS_SYNC_COMPACT, BRS_SYNC_PUSH | BRS_SYNC_COMPACT, BRS_SYNC_COMPACT};
	bool ok								 = true;
	for (int step = 0; step < steps && ok; step++) {
		struct dev_t *d	 = &w->dev[rnd_n(w->n_dev)];
		const uint64_t a = rnd_n(14);
		if (a < 5) {
			if (brs_vv_get(&d->h.applied, d->h.device) >= d->catchup_to) {
				host_new_ops(&d->h, 1 + (unsigned)rnd_n(4), 40, 0, false);
				if (getenv("BRS_TEST_TRACE"))
					fprintf(stderr, "    dev %d: own ops to %llu\n", (int)(d - w->dev),
							(unsigned long long)brs_vv_get(&d->h.applied, d->h.device));
			}
		} else if (a < 11) {
			const unsigned flags = flag_choices[rnd_n(BRS_ARRAY_SIZE(flag_choices))];
			if (getenv("BRS_TEST_TRACE"))
				fprintf(stderr, "  dev %d: round %x at day %llu\n", (int)(d - w->dev), flags,
						(unsigned long long)((w->clock - 1700000000000ull) / DAY_MS));
			const int rc = drive(w, d, flags, NULL);
			if (rc < 0 && rc != BRS_ERR_NET) {
				fprintf(stderr, "  step %d: round failed: %d (%s)\n", step, rc, brs_strerror(rc));
				check_host(d);
				ok = false;
			}
		} else if (a < 13)
			w->clock += rnd_n(3 * DAY_MS);
		else if (rnd_n(8) == 0) {
			if (getenv("BRS_TEST_TRACE"))
				fprintf(stderr, "    dev %d: state lost\n", (int)(d - w->dev));
			d->h.has_state = false, dev_restart(d);
		} else if (rnd_n(6) == 0) {
			if (d->has_bk)
				backup_free(&d->bk);
			host_backup(&d->h, &d->bk);
			d->has_bk = true;
		} else if (d->has_bk && rnd_n(6) == 0) {
			// the database comes back from the backup, with the engine's state in it (so the own
			// manifest on the storage says how far the store must catch up before it makes ops)
			if (getenv("BRS_TEST_TRACE"))
				fprintf(stderr, "    dev %d: backup restored\n", (int)(d - w->dev));
			host_restore(&d->h, &d->bk, false);
			d->catchup_to = stored_upto(w, d);
			if (getenv("BRS_TEST_TRACE"))
				fprintf(stderr, "    dev %d: own ops %llu, on the storage %llu\n", (int)(d - w->dev),
						(unsigned long long)brs_vv_get(&d->h.applied, d->h.device), (unsigned long long)d->catchup_to);
			dev_restart(d);
		} else
			dev_restart(d);
		ok = ok && check_host(d);
	}
	w->st.p_net = w->st.p_500 = w->st.p_lost = w->st.p_404 = 0;
	for (int pass = 0; pass < 3 && ok; pass++)
		for (size_t i = 0; i < w->n_dev && ok; i++) {
			const int rc = drive(w, &w->dev[i], BRS_SYNC_ALL, NULL);
			if (rc < 0) {
				fprintf(stderr, "  final pass %d: round failed: %d (%s)\n", pass, rc, brs_strerror(rc));
				ok = false;
			}
			ok = ok && check_host(&w->dev[i]);
		}
	for (size_t i = 1; i < w->n_dev && ok; i++)
		if (!hosts_equal(&w->dev[0].h, &w->dev[i].h)) {
			fprintf(stderr, "  device %zu differs from device 0\n", i);
			ok = false;
		}
	if (ok && w->st.unbounded) {
		fprintf(stderr, "  %u GETs or LISTs without max_len\n", w->st.unbounded);
		ok = false;
	}
	if (!ok)
		for (size_t i = 0; i < w->n_dev; i++) {
			struct brs_sync_stats_t st;
			brs_sync_result(w->dev[i].s, &st);
			fprintf(stderr, "  dev %zu %016llx pending %u skipped %u imports %u applied:", i, (unsigned long long)w->dev[i].h.device,
					st.pending, st.skipped, w->dev[i].h.imports);
			for (size_t k = 0; k < w->dev[i].h.applied.n; k++)
				fprintf(stderr, " %016llx=%llu", (unsigned long long)w->dev[i].h.applied.e[k].device,
						(unsigned long long)w->dev[i].h.applied.e[k].seq);
			fputc('\n', stderr);
		}
	if (getenv("BRS_TEST_VERBOSE"))
		dump_storage(w);
	if (getenv("BRS_TEST_VERBOSE"))
		for (size_t i = 0; i < w->n_dev; i++)
			fprintf(stderr, "  dev %zu: ops %zu applied %llu imports %u objects %zu\n", i, w->dev[i].h.applied.n,
					(unsigned long long)w->dev[i].h.applied_ops, w->dev[i].h.imports, w->st.n);
	world_free(w);
	free(w);
	return ok;
}

// every seed in every order: a synchronous transport completes the responses in the order of
// the requests
TEST(converge_random) {
	const int runs	  = getenv("BRS_TEST_SEED") ? 1 : 24;
	const char *steps = getenv("BRS_TEST_STEPS");
	for (int i = 0; i < runs; i++)
		for (int order = 0; order < ORDER_COUNT; order++) {
			const uint64_t s = seed + (uint64_t)i;
			if (!converge_run(s, steps ? atoi(steps) : 400, (enum order_t)order)) {
				fprintf(stderr, "  BRS_TEST_SEED=%llu, %s\n", (unsigned long long)s, order_names[order]);
				CHECK(false);
			}
		}
}

TEST(wrong_key) {
	rng = seed;
	struct world_t w;
	world_init(&w, 2);
	host_new_ops(&w.dev[0].h, 3, 10, 0, false);
	CHECK_EQ_INT(drive(&w, &w.dev[0], BRS_SYNC_ALL, NULL), BRS_OK);
	// the second device has another master key
	w.dev[1].key[0] ^= 1;
	dev_restart(&w.dev[1]);
	CHECK_EQ_INT(drive(&w, &w.dev[1], BRS_SYNC_PULL, NULL), BRS_ERR_CRYPTO);
	CHECK_EQ_INT(brs_sync_result(w.dev[1].s, NULL), BRS_ERR_CRYPTO);
	CHECK_EQ_INT(drive(&w, &w.dev[1], BRS_SYNC_PUSH, NULL), BRS_ERR_CRYPTO);
	CHECK_EQ_U64(brs_vv_get(&w.dev[1].h.applied, w.dev[0].h.device), 0);
	// nothing written by it
	char prefix[64];
	dev_tag(&w.dev[1], prefix, sizeof prefix);
	CHECK_EQ_INT(store_count(&w.st, prefix), 0);
	world_free(&w);
}

TEST(tampered_object_skipped) {
	rng = seed;
	struct world_t w;
	world_init(&w, 3);
	struct dev_t *a = &w.dev[0], *b = &w.dev[1], *c = &w.dev[2];
	host_new_ops(&a->h, 4, 10, 0, false);
	host_new_ops(&b->h, 4, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PUSH, NULL), BRS_OK);
	// a byte of a's segment flipped
	char prefix[64], path[96];
	dev_tag(a, prefix, sizeof prefix);
	snprintf(path, sizeof path, "%ss/1", prefix);
	struct sobj_t *o = store_find(&w.st, path);
	CHECK(o != NULL);
	o->data.data[o->data.len / 2] ^= 1;
	struct brs_sync_stats_t st;
	CHECK_EQ_INT(drive(&w, c, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK(st.skipped >= 1);
	CHECK_EQ_INT(st.devices, 2);
	CHECK_EQ_U64(brs_vv_get(&c->h.applied, a->h.device), 0);
	CHECK_EQ_U64(brs_vv_get(&c->h.applied, b->h.device), brs_vv_get(&b->h.applied, b->h.device));
	o->data.data[o->data.len / 2] ^= 1;

	// a manifest moved to another device's path does not open
	char bprefix[64], bpath[96];
	dev_tag(b, bprefix, sizeof bprefix);
	snprintf(path, sizeof path, "%smanifest", prefix);
	snprintf(bpath, sizeof bpath, "%smanifest", bprefix);
	brs_buf_t saved = BRS_BUF_INIT;
	o				= store_find(&w.st, path);
	brs_buf_append(&saved, o->data.data, o->data.len);
	struct sobj_t *bo = store_find(&w.st, bpath);
	store_put(&w.st, path, bo->data.data, bo->data.len);
	CHECK_EQ_INT(drive(&w, c, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK_EQ_INT(st.skipped, 1);
	// garbage in a manifest
	store_put(&w.st, path, "BR\x01\x02\x00garbage-garbage-garbage-garbage-garbage-garbage", 48);
	CHECK_EQ_INT(drive(&w, c, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK_EQ_INT(st.skipped, 1);
	CHECK_EQ_U64(brs_vv_get(&c->h.applied, a->h.device), 0);

	store_put(&w.st, path, saved.data, saved.len);
	CHECK_EQ_INT(drive(&w, c, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK_EQ_INT(st.skipped, 0);
	CHECK_EQ_U64(brs_vv_get(&c->h.applied, a->h.device), brs_vv_get(&a->h.applied, a->h.device));
	CHECK(check_host(c));
	brs_buf_free(&saved);
	world_free(&w);
}

// a reader holds a manifest whose segments get compacted away before it fetches them
static void compact_hook(struct world_t *w, struct dev_t *d, const struct brs_req_t *req) {
	if (w->hook_state || d != &w->dev[1] || req->kind != BRS_REQ_GET || !strstr(req->path, "/s/"))
		return;
	w->hook_state = 1;
	w->hook		  = NULL;
	w->hook_state = drive(w, &w->dev[0], BRS_SYNC_COMPACT, NULL) == BRS_OK ? 2 : 3;
	w->hook		  = compact_hook;
}

TEST(compaction_reader_sees_404) {
	rng = seed;
	struct world_t w;
	world_init(&w, 2);
	struct dev_t *a = &w.dev[0], *b = &w.dev[1];
	for (int i = 0; i < 70; i++) {
		host_new_ops(&a->h, 1, 10, 0, false);
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	}
	char prefix[64], dir[80];
	dev_tag(a, prefix, sizeof prefix);
	snprintf(dir, sizeof dir, "%ss/", prefix);
	CHECK_EQ_INT(store_count(&w.st, dir), 70);
	w.hook = compact_hook;
	struct brs_sync_stats_t st;
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK_EQ_INT(w.hook_state, 2);
	// all 70 merged into one (equal deps), the old ones deleted
	CHECK_EQ_INT(store_count(&w.st, dir), 1);
	CHECK_EQ_U64(brs_vv_get(&b->h.applied, a->h.device), brs_vv_get(&a->h.applied, a->h.device));
	CHECK_EQ_INT(st.pending, 0);
	CHECK(check_host(b));

	// a merged run must not join segments with different deps
	w.hook = NULL;
	host_new_ops(&b->h, 2, 10, 0, false);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PUSH, NULL), BRS_OK);
	for (int i = 0; i < 100; i++) {
		host_new_ops(&a->h, 1, 10, 0, false);
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
		if (i == 5)
			CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PULL, NULL), BRS_OK);
	}
	// two runs: the merged one and 6 more before a applied b's ops, 94 after
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_COMPACT, NULL), BRS_OK);
	CHECK_EQ_INT(store_count(&w.st, dir), 2);
	struct dev_t *c = &w.dev[1];
	host_free(&c->h);
	memset(&c->h, 0, sizeof c->h);
	c->h.device = rnd() | 1;
	c->h.clock	= &w.clock;
	dev_restart(c);
	CHECK_EQ_INT(drive(&w, c, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK(hosts_equal(&c->h, &a->h));
	CHECK(check_host(c));
	world_free(&w);
}

TEST(snapshot_bootstrap_after_gc) {
	rng = seed;
	struct world_t w;
	world_init(&w, 3);
	struct dev_t *a = &w.dev[0], *b = &w.dev[1], *c = &w.dev[2];
	for (int i = 0; i < 10; i++) {
		host_new_ops(&a->h, 10, 30, 0, false);
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	}
	host_new_ops(&b->h, 5, 30, 0, false);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL | BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK_EQ_U64(brs_vv_get(&b->h.applied, a->h.device), brs_vv_get(&a->h.applied, a->h.device));
	char prefix[64], dir[80];
	dev_tag(a, prefix, sizeof prefix);
	snprintf(dir, sizeof dir, "%ss/", prefix);
	CHECK_EQ_INT(store_count(&w.st, dir), 10);

	// a week later: a snapshot, and the segments b has applied go (the newest stays)
	w.clock += 8 * DAY_MS;
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_ALL, NULL), BRS_OK);
	snprintf(dir, sizeof dir, "%sp/", prefix);
	CHECK_EQ_INT(store_count(&w.st, dir), 1);
	snprintf(dir, sizeof dir, "%ss/", prefix);
	CHECK_EQ_INT(store_count(&w.st, dir), 1);

	// a new device: the snapshot, then the rest
	host_new_ops(&a->h, 3, 30, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	struct brs_sync_stats_t st;
	CHECK_EQ_INT(drive(&w, c, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK_EQ_INT(c->h.imports, 1);
	CHECK_EQ_INT(st.pending, 0);
	CHECK(check_host(c));
	CHECK_EQ_U64(brs_vv_get(&c->h.applied, a->h.device), brs_vv_get(&a->h.applied, a->h.device));
	CHECK_EQ_U64(brs_vv_get(&c->h.applied, b->h.device), brs_vv_get(&b->h.applied, b->h.device));
	CHECK(hosts_equal(&c->h, &a->h));

	// b, inactive for more than 90 days, is not waited for: a's segments go, b bootstraps
	for (int i = 0; i < 4; i++) {
		w.clock += 30 * DAY_MS;
		host_new_ops(&a->h, 5, 30, 0, false);
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_ALL, NULL), BRS_OK);
		CHECK_EQ_INT(drive(&w, c, BRS_SYNC_ALL, NULL), BRS_OK);
	}
	CHECK_EQ_INT(store_count(&w.st, dir), 1);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_ALL, NULL), BRS_OK);
	CHECK(b->h.imports >= 1);
	CHECK(check_host(b));
	CHECK(hosts_equal(&b->h, &a->h));
	world_free(&w);
}

TEST(blobs_up_and_down) {
	rng = seed;
	struct world_t w;
	world_init(&w, 2);
	struct dev_t *a = &w.dev[0], *b = &w.dev[1];
	struct brs_sync_stats_t st;
	// the fake host does not encrypt: the file is as long as the blob of 4000 bytes would be
	uint8_t content[8192];
	const size_t len = (size_t)brs_blob_encrypted_size(4000);
	CHECK(len <= sizeof content);
	for (size_t i = 0; i < len; i++)
		content[i] = (uint8_t)rnd();
	brs_id_new(&a->h.up[0]);
	snprintf(a->h.up_path[0], sizeof a->h.up_path[0], "%s/blob-a", tmp_dir);
	CHECK_OK(write_file(a->h.up_path[0], content, len));
	a->h.n_up		  = 1;
	b->h.want[0]	  = a->h.up[0];
	b->h.want_size[0] = 4000;
	b->h.n_want		  = 1;

	// not uploaded yet: 404, nothing breaks; the GET is bounded by the size of the blob
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_BLOBS, NULL), BRS_OK);
	CHECK(!b->h.got[0]);
	CHECK_EQ_U64(w.st.blob_max_len, len);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK(a->h.up_done[0]);
	CHECK_EQ_INT(store_count(&w.st, "v1/b/"), 1);
	// uploaded twice (another device had it): 412 is fine
	a->h.up_done[0] = false;
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK(a->h.up_done[0]);
	// longer than its metadata says: skipped, the round goes on
	char path[64];
	brs_id_hex(&a->h.up[0], path + 5);
	memcpy(path, "v1/b/", 5);
	struct sobj_t *o = store_find(&w.st, path);
	CHECK(o);
	brs_buf_put_u8(&o->data, 0);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_BLOBS, &st), BRS_OK);
	CHECK(!b->h.got[0]);
	CHECK_EQ_INT(st.skipped, 1);
	o->data.len--;
	// size unknown here: a generous bound
	b->h.want_size[0] = 0;
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_BLOBS, NULL), BRS_OK);
	CHECK_EQ_U64(w.st.blob_max_len, BRS_SYNC_BLOB_MAX_LEN);
	CHECK(b->h.got[0]);
	CHECK(b->h.got_data[0].len == len && memcmp(b->h.got_data[0].data, content, len) == 0);
	CHECK_EQ_INT(w.st.unbounded, 0);
	unlink(a->h.up_path[0]);
	world_free(&w);
}

TEST(state_lost_and_recovered) {
	rng = seed;
	struct world_t w;
	world_init(&w, 2);
	struct dev_t *a = &w.dev[0], *b = &w.dev[1];
	struct brs_sync_stats_t st;
	host_new_ops(&a->h, 3, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	brs_buf_t old = BRS_BUF_INIT;
	brs_buf_append(&old, a->h.state.data, a->h.state.len);
	host_new_ops(&a->h, 3, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);

	// lost: the own manifest is read first, nothing goes up twice
	a->h.has_state = false;
	dev_restart(a);
	host_new_ops(&a->h, 2, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, &st), BRS_OK);
	CHECK_EQ_U64(st.ops_sent, 2);

	// stale (an old copy): the numbers are taken, 412, the manifest is read again
	brs_buf_reset(&a->h.state);
	brs_buf_append(&a->h.state, old.data, old.len);
	dev_restart(a);
	host_new_ops(&a->h, 2, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, &st), BRS_OK);
	CHECK_EQ_U64(st.ops_sent, 2);

	// a PUT that landed but whose answer was lost leaves an orphan; compaction removes it
	host_new_ops(&a->h, 2, 10, 0, false);
	char prefix[64], dir[80];
	dev_tag(a, prefix, sizeof prefix);
	snprintf(dir, sizeof dir, "%ss/", prefix);
	w.st.lost_prefix = dir;
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_ERR_NET);
	w.st.lost_prefix		 = NULL;
	const size_t with_orphan = store_count(&w.st, dir);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, &st), BRS_OK);
	CHECK_EQ_U64(st.ops_sent, 2);
	CHECK_EQ_INT(store_count(&w.st, dir), with_orphan + 1);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_COMPACT, NULL), BRS_OK);
	CHECK_EQ_INT(store_count(&w.st, dir), with_orphan);

	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	CHECK(check_host(b));
	CHECK(hosts_equal(&a->h, &b->h));
	brs_buf_free(&old);
	world_free(&w);
}

TEST(large_ops_and_bounded_queue) {
	rng = seed;
	struct world_t w;
	world_init(&w, 3);
	struct dev_t *a = &w.dev[0], *b = &w.dev[1], *c = &w.dev[2];
	struct brs_sync_stats_t st;
	// incompressible ops of 600 KB: one per segment
	host_new_ops(&b->h, 3, 0, 600000, false);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PUSH, &st), BRS_OK);
	CHECK_EQ_INT(st.ops_sent, 3);
	char prefix[64], dir[80];
	dev_tag(b, prefix, sizeof prefix);
	snprintf(dir, sizeof dir, "%ss/", prefix);
	CHECK_EQ_INT(store_count(&w.st, dir), 3);

	// a depends on b; 40 segments of 1 MiB of zeros (small on the storage, large in memory)
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PULL, NULL), BRS_OK);
	for (int i = 0; i < 40; i++) {
		host_new_ops(&a->h, 1, 0, 1 << 20, true);
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	}
	// c cannot read b's first segment: a's wait, in bounded memory
	char path[96];
	snprintf(path, sizeof path, "%s1", dir);
	struct sobj_t *o = store_find(&w.st, path);
	o->data.data[o->data.len - 1] ^= 1;
	CHECK_EQ_INT(drive(&w, c, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK(st.pending > 0 && st.pending <= 33);
	CHECK_EQ_U64(brs_vv_get(&c->h.applied, a->h.device), 0);
	o->data.data[o->data.len - 1] ^= 1;
	CHECK_EQ_INT(drive(&w, c, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK_EQ_INT(st.pending, 0);
	CHECK(check_host(c));
	CHECK(hosts_equal(&c->h, &a->h));
	world_free(&w);
}

TEST(transport_errors) {
	rng = seed;
	struct world_t w;
	world_init(&w, 2);
	struct dev_t *a = &w.dev[0], *b = &w.dev[1];
	host_new_ops(&a->h, 5, 10, 0, false);
	w.st.p_net = 1000;
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_ALL, NULL), BRS_ERR_NET);
	w.st.p_net = 0;
	w.st.p_500 = 1000;
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_ALL, NULL), BRS_ERR_NET);
	w.st.p_500 = 0;
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_ALL, NULL), BRS_OK);
	// cancelled mid-round
	CHECK_OK(brs_sync_begin(b->s, BRS_SYNC_PULL));
	struct brs_req_t req;
	CHECK_EQ_INT(brs_sync_next(b->s, &req), BRS_OK);
	CHECK_EQ_INT(brs_sync_begin(b->s, BRS_SYNC_PULL), BRS_ERR_STATE);
	brs_sync_cancel(b->s);
	CHECK_EQ_INT(brs_sync_result(b->s, NULL), BRS_ERR_STATE);
	// its late answer is taken and dropped
	struct brs_resp_t resp = {.status = 404};
	CHECK_EQ_INT(brs_sync_complete(b->s, req.id, &resp), BRS_OK);
	CHECK(brs_sync_complete(b->s, req.id, &resp) < 0);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	CHECK(hosts_equal(&a->h, &b->h));
	CHECK_EQ_INT(w.st.notifies, 1);
	world_free(&w);
}

static void store_copy_obj(struct store_t *st, const char *path, brs_buf_t *out) {
	struct sobj_t *o = store_find(st, path);
	brs_buf_reset(out);
	if (o)
		brs_buf_append(out, o->data.data, o->data.len);
}

// a response over its max_len: the device (or blob) is skipped, the keycheck is foreign, a
// listing ends the round
TEST(oversized_responses) {
	rng = seed;
	struct world_t w;
	world_init(&w, 3);
	struct dev_t *a = &w.dev[0], *b = &w.dev[1], *c = &w.dev[2];
	struct brs_sync_stats_t st;
	char pa[64], path[128];
	dev_tag(a, pa, sizeof pa);
	host_new_ops(&a->h, 3, 10, 0, false);
	host_new_ops(&c->h, 3, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK_EQ_INT(drive(&w, c, BRS_SYNC_PUSH, NULL), BRS_OK);

	// a segment one byte longer than the manifest says
	snprintf(path, sizeof path, "%ss/1", pa);
	struct sobj_t *o = store_find(&w.st, path);
	CHECK(o);
	brs_buf_put_u8(&o->data, 0);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK_EQ_INT(st.skipped, 1);
	CHECK_EQ_U64(brs_vv_get(&b->h.applied, a->h.device), 0);
	CHECK_EQ_U64(brs_vv_get(&b->h.applied, c->h.device), brs_vv_get(&c->h.applied, c->h.device));
	o->data.len--;

	// a manifest longer than any object
	brs_buf_t saved = BRS_BUF_INIT, big = BRS_BUF_INIT;
	snprintf(path, sizeof path, "%smanifest", pa);
	store_copy_obj(&w.st, path, &saved);
	CHECK_OK(brs_buf_reserve(&big, (size_t)BRS_OBJ_MAX_LEN + 1));
	memset(big.data, 0, (size_t)BRS_OBJ_MAX_LEN + 1);
	big.len = (size_t)BRS_OBJ_MAX_LEN + 1;
	store_put(&w.st, path, big.data, big.len);
	brs_buf_free(&big);
	host_new_ops(&c->h, 2, 10, 0, false);
	CHECK_EQ_INT(drive(&w, c, BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK_EQ_INT(st.skipped, 1);
	CHECK_EQ_U64(brs_vv_get(&b->h.applied, c->h.device), brs_vv_get(&c->h.applied, c->h.device));
	store_put(&w.st, path, saved.data, saved.len);
	brs_buf_free(&saved);

	// a keycheck too long is not ours; a listing too long ends the round
	dev_restart(b);
	w.st.too_long = "v1/keycheck";
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_ERR_CRYPTO);
	w.st.too_long = "v1/d/";
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_ERR_RANGE);
	w.st.too_long = NULL;
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK_EQ_INT(st.skipped, 0);
	CHECK_EQ_U64(brs_vv_get(&b->h.applied, a->h.device), brs_vv_get(&a->h.applied, a->h.device));
	CHECK_EQ_U64(brs_vv_get(&b->h.applied, c->h.device), brs_vv_get(&c->h.applied, c->h.device));
	CHECK(check_host(b));
	CHECK_EQ_INT(w.st.unbounded, 0);
	world_free(&w);
}

// names in the own directory that a storage planted: huge numbers must not use the numbers up
TEST(planted_numbers) {
	rng = seed;
	struct world_t w;
	world_init(&w, 2);
	struct dev_t *a = &w.dev[0], *b = &w.dev[1];
	char pa[64], path[160];
	dev_tag(a, pa, sizeof pa);
	host_new_ops(&a->h, 3, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_ALL, NULL), BRS_OK);
	static const char *const planted[] = {"s/18446744073709551614", "s/18446744073709551615", "s/9007199254740993", "s/9007199254740992",
			"s/1099511627776", "p/1099511627776", "s/2"};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(planted); i++) {
		snprintf(path, sizeof path, "%s%s", pa, planted[i]);
		store_put(&w.st, path, "x", 1);
	}
	for (int round = 0; round < 6; round++) {
		if (round == 3) {
			a->h.has_state = false;
			dev_restart(a);
		}
		host_new_ops(&a->h, 2, 10, 0, false);
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_ALL, NULL), BRS_OK);
	}
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	CHECK(hosts_equal(&a->h, &b->h));
	// the planted numbers the engine can name are gone; its own stay small
	const size_t pl = strlen(pa);
	for (size_t i = 0; i < w.st.n; i++) {
		const char *name = w.st.o[i].path;
		if (strncmp(name, pa, pl) != 0 || strcmp(name + pl, "manifest") == 0)
			continue;
		name += pl + 2;
		const bool foreign = strcmp(name, "18446744073709551614") == 0 || strcmp(name, "18446744073709551615") == 0 ||
							 strcmp(name, "9007199254740993") == 0;
		if (!foreign && strtoull(name, NULL, 10) >= 100) {
			fprintf(stderr, "  left: %s\n", w.st.o[i].path);
			CHECK(false);
		}
	}
	world_free(&w);
}

// an older manifest of a device is refused, also after its manifest or its whole directory went
// away in between, and after a restart of the engine
TEST(manifest_rollback_refused) {
	rng = seed;
	struct world_t w;
	world_init(&w, 2);
	struct dev_t *a = &w.dev[0], *b = &w.dev[1];
	struct brs_sync_stats_t st;
	char pa[64], mpath[96], segs[96];
	dev_tag(a, pa, sizeof pa);
	snprintf(mpath, sizeof mpath, "%smanifest", pa);
	snprintf(segs, sizeof segs, "%ss/", pa);
	brs_buf_t old = BRS_BUF_INIT, cur = BRS_BUF_INIT;
	host_new_ops(&a->h, 3, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	store_copy_obj(&w.st, mpath, &old);
	w.clock += 1000;
	host_new_ops(&a->h, 3, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	store_copy_obj(&w.st, mpath, &cur);

	// B reads the new manifest but none of A's segments (they fail as too long)
	w.st.too_long = segs;
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK_EQ_INT(st.skipped, 1);
	w.st.too_long = NULL;
	CHECK_EQ_U64(brs_vv_get(&b->h.applied, a->h.device), 0);

	// the manifest goes away and the old one comes back: B would fetch s/1 with it
	store_del(&w.st, mpath);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	store_put(&w.st, mpath, old.data, old.len);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	CHECK_EQ_U64(brs_vv_get(&b->h.applied, a->h.device), 0);
	dev_restart(b);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	CHECK_EQ_U64(brs_vv_get(&b->h.applied, a->h.device), 0);

	// the whole directory goes away and comes back with the old manifest
	struct store_t away = {0};
	for (size_t i = 0; i < w.st.n;)
		if (strncmp(w.st.o[i].path, pa, strlen(pa)) == 0) {
			store_put(&away, w.st.o[i].path, w.st.o[i].data.data, w.st.o[i].data.len);
			store_del(&w.st, w.st.o[i].path);
		} else
			i++;
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK_EQ_INT(st.devices, 0);
	for (size_t i = 0; i < away.n; i++)
		store_put(&w.st, away.o[i].path, away.o[i].data.data, away.o[i].data.len);
	store_free(&away);
	store_put(&w.st, mpath, old.data, old.len);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, &st), BRS_OK);
	CHECK_EQ_INT(st.devices, 1);
	CHECK_EQ_U64(brs_vv_get(&b->h.applied, a->h.device), 0);

	// the real one again
	store_put(&w.st, mpath, cur.data, cur.len);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	CHECK(hosts_equal(&a->h, &b->h));
	CHECK(check_host(b));
	brs_buf_free(&old);
	brs_buf_free(&cur);
	world_free(&w);
}

// requests still out when their round ends stay valid until they are completed (the platform
// may be performing them on another thread)
TEST(late_requests) {
	rng = seed;
	struct world_t w;
	world_init(&w, 4);
	struct dev_t *b = &w.dev[1];
	b->max_inflight = 4;
	dev_restart(b);
	for (size_t i = 0; i < w.n_dev; i++)
		if (i != 1) {
			host_new_ops(&w.dev[i].h, 3, 10, 0, false);
			CHECK_EQ_INT(drive(&w, &w.dev[i], BRS_SYNC_PUSH, NULL), BRS_OK);
		}

	// cancelled: the request stays readable through another round, then its answer is dropped
	struct brs_req_t req;
	CHECK_OK(brs_sync_begin(b->s, BRS_SYNC_PULL));
	CHECK_EQ_INT(brs_sync_next(b->s, &req), BRS_OK);
	brs_sync_cancel(b->s);
	CHECK_EQ_STR(req.path, "v1/keycheck");
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	CHECK_EQ_STR(req.path, "v1/keycheck");
	struct brs_resp_t resp = {.status = 404};
	CHECK_EQ_INT(brs_sync_complete(b->s, req.id, &resp), BRS_OK);
	CHECK(brs_sync_complete(b->s, req.id, &resp) < 0);

	// an error ends the round while three manifest GETs are out
	for (size_t i = 0; i < w.n_dev; i++)
		if (i != 1) {
			host_new_ops(&w.dev[i].h, 2, 10, 0, false);
			CHECK_EQ_INT(drive(&w, &w.dev[i], BRS_SYNC_PUSH, NULL), BRS_OK);
		}
	struct brs_req_t out[8];
	char paths[8][128];
	size_t n = 0;
	CHECK_OK(brs_sync_begin(b->s, BRS_SYNC_PULL));
	for (int guard = 0; guard < 20; guard++) {
		const int rc = brs_sync_next(b->s, &out[n]);
		if (rc == BRS_OK) {
			n++;
			continue;
		}
		CHECK_EQ_INT(rc, BRS_ERR_BUSY);
		if (n >= 2)
			break;
		struct held_t h;
		store_exec(&w.st, &out[0], &h);
		CHECK_OK(brs_sync_complete(b->s, out[0].id, &h.resp));
		held_free(&h);
		n = 0;
	}
	CHECK_EQ_INT(n, 3);
	for (size_t i = 0; i < n; i++)
		snprintf(paths[i], sizeof paths[i], "%s", out[i].path);
	const struct brs_resp_t failed = {.err = BRS_ERR_NET};
	CHECK_EQ_INT(brs_sync_complete(b->s, out[0].id, &failed), BRS_ERR_NET);
	CHECK_EQ_INT(brs_sync_next(b->s, &req), BRS_ERR_NET);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	for (size_t i = 1; i < n; i++) {
		CHECK_EQ_STR(out[i].path, paths[i]);
		struct held_t h;
		store_exec(&w.st, &out[i], &h);
		CHECK_EQ_INT(brs_sync_complete(b->s, out[i].id, &h.resp), BRS_OK);
		held_free(&h);
	}
	for (size_t i = 0; i < w.n_dev; i++)
		CHECK_EQ_U64(brs_vv_get(&b->h.applied, w.dev[i].h.device), brs_vv_get(&w.dev[i].h.applied, w.dev[i].h.device));
	CHECK(check_host(b));

	// freed with a request out
	CHECK_OK(brs_sync_begin(b->s, BRS_SYNC_PULL));
	CHECK_EQ_INT(brs_sync_next(b->s, &req), BRS_OK);
	dev_restart(b);
	world_free(&w);
}

// the database of a device loses its last ops (lost commits, a restored backup): the own ops on
// the storage come back before anything new goes up, and no seq is taken twice
TEST(own_ops_rolled_back) {
	rng = seed;
	struct world_t w;
	world_init(&w, 2);
	struct dev_t *a = &w.dev[0], *b = &w.dev[1];
	struct backup_t bk;

	// the last commits are lost, the engine's state is not
	host_new_ops(&a->h, 3, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	host_backup(&a->h, &bk);
	for (int i = 0; i < 2; i++) {
		host_new_ops(&a->h, 3, 10, 0, false);
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	}
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	host_restore(&a->h, &bk, true);
	backup_free(&bk);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PULL | BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK(check_host(a));
	CHECK(hosts_equal(&a->h, &b->h));
	host_new_ops(&a->h, 2, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	CHECK(check_host(b));
	CHECK(hosts_equal(&a->h, &b->h));

	// a backup comes back: the engine's state too, and the other device's ops since
	host_backup(&a->h, &bk);
	for (int i = 0; i < 3; i++) {
		host_new_ops(&a->h, 2, 10, 0, false);
		host_new_ops(&b->h, 2, 10, 0, false);
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PULL | BRS_SYNC_PUSH, NULL), BRS_OK);
		CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL | BRS_SYNC_PUSH, NULL), BRS_OK);
	}
	host_restore(&a->h, &bk, false);
	backup_free(&bk);
	dev_restart(a);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PULL | BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	CHECK(check_host(a));
	CHECK(hosts_equal(&a->h, &b->h));
	host_new_ops(&a->h, 2, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	CHECK(check_host(b));
	CHECK(hosts_equal(&a->h, &b->h));

	// the own segments it lacks were collected: the own snapshot brings their ops back
	host_backup(&a->h, &bk);
	for (int i = 0; i < 3; i++) {
		host_new_ops(&a->h, 3, 10, 0, false);
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	}
	// (a manifest only for a changed applied vector is written at most once an hour)
	w.clock += 2 * 3600 * 1000;
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL | BRS_SYNC_PUSH, NULL), BRS_OK);
	char pa[64], segs[96];
	dev_tag(a, pa, sizeof pa);
	snprintf(segs, sizeof segs, "%ss/", pa);
	const size_t before = store_count(&w.st, segs);
	w.clock += 8 * DAY_MS;
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_ALL, NULL), BRS_OK);
	CHECK(store_count(&w.st, segs) < before);
	host_restore(&a->h, &bk, false);
	backup_free(&bk);
	dev_restart(a);
	const unsigned imports = a->h.imports;
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PULL | BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK(a->h.imports > imports);
	CHECK(check_host(a));
	CHECK(hosts_equal(&a->h, &b->h));
	host_new_ops(&a->h, 2, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	CHECK(check_host(b));
	CHECK(hosts_equal(&a->h, &b->h));
	world_free(&w);
}

// the objects of a device on the storage, concatenated in path order: to see that none changed
static void store_snapshot(struct store_t *st, const char *prefix, brs_buf_t *out) {
	brs_buf_reset(out);
	for (size_t i = 0; i < st->n; i++)
		if (strncmp(st->o[i].path, prefix, strlen(prefix)) == 0) {
			brs_buf_append(out, st->o[i].path, strlen(st->o[i].path) + 1);
			brs_buf_append(out, st->o[i].data.data, st->o[i].data.len);
		}
}

// a database from a backup whose own ops were handed out after it: the engine hands the
// storage's from own_sent + 1 even though the host has them, the host compares
TEST(own_ops_compared) {
	rng = seed;
	struct world_t w;
	world_init(&w, 2);
	struct dev_t *a = &w.dev[0], *b = &w.dev[1];
	struct backup_t bk;
	char pa[64];
	brs_buf_t before = BRS_BUF_INIT, after = BRS_BUF_INIT;
	struct brs_sync_stats_t st;

	// the same ops: they are compared, nothing else happens (with the engine's state of the
	// backup, and with the one written since)
	for (int keep = 0; keep < 2; keep++) {
		host_new_ops(&a->h, 3, 10, 0, false);
		host_backup(&a->h, &bk);
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
		CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
		host_restore(&a->h, &bk, keep);
		backup_free(&bk);
		if (!keep)
			dev_restart(a);
		const uint64_t own = brs_vv_get(&a->h.applied, a->h.device);
		CHECK(a->h.own_sent < own);
		dev_tag(a, pa, sizeof pa);
		store_snapshot(&w.st, pa, &before);
		const uint64_t compared = a->h.applied_ops;
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_ALL, &st), BRS_OK);
		CHECK(a->h.applied_ops > compared);
		CHECK_EQ_INT(a->h.conflicts, 0);
		CHECK_EQ_U64(a->h.own_sent, own);
		CHECK_EQ_U64(brs_vv_get(&a->h.applied, a->h.device), own);
		CHECK_EQ_U64(st.ops_sent, 0);
		store_snapshot(&w.st, pa, &after);
		CHECK(after.len == before.len && !memcmp(after.data, before.data, after.len));
		CHECK(check_host(a));
		CHECK(hosts_equal(&a->h, &b->h));
		host_new_ops(&a->h, 2, 10, 0, false);
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
		CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
		CHECK(check_host(b));
		CHECK(hosts_equal(&a->h, &b->h));
	}

	// the backup has ops not handed out yet, then the database made others in place of those
	// handed out since: the first segment matches, the next differs at its first op
	host_new_ops(&a->h, 3, 10, 0, false);
	host_backup(&a->h, &bk);
	const uint64_t same = brs_vv_get(&a->h.applied, a->h.device);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	host_new_ops(&a->h, 3, 10, 0, false);
	CHECK_EQ_INT(drive(&w, a, BRS_SYNC_PUSH, NULL), BRS_OK);
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	const uint64_t b_has = brs_vv_get(&b->h.applied, a->h.device);
	host_restore(&a->h, &bk, false);
	backup_free(&bk);
	dev_restart(a);
	// more than the storage has, so that the host is not behind it
	host_new_ops(&a->h, 12, 30, 0, false);
	CHECK(brs_vv_get(&a->h.applied, a->h.device) > b_has);
	store_snapshot(&w.st, pa, &before);
	for (int round = 0; round < 2; round++) {
		CHECK_EQ_INT(drive(&w, a, BRS_SYNC_ALL, NULL), BRS_ERR_CONFLICT);
		CHECK_EQ_INT(a->h.conflicts, (unsigned)round + 1);
		CHECK_EQ_U64(a->h.own_sent, same);
		store_snapshot(&w.st, pa, &after);
		CHECK(after.len == before.len && !memcmp(after.data, before.data, after.len));
	}
	CHECK(check_host(a));
	CHECK_EQ_INT(drive(&w, b, BRS_SYNC_PULL, NULL), BRS_OK);
	CHECK_EQ_U64(brs_vv_get(&b->h.applied, a->h.device), b_has);
	CHECK(check_host(b));
	brs_buf_free(&before);
	brs_buf_free(&after);
	world_free(&w);
}

int main(void) {
	seed = test_seed(0xbe7e57aull);
	snprintf(tmp_dir, sizeof tmp_dir, "%s/brs-sync-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	if (!mkdtemp(tmp_dir)) {
		perror("mkdtemp");
		return EXIT_FAILURE;
	}
	// BRS_TEST_SWEEP: only the random convergence, for sweeps over many seeds
	if (!getenv("BRS_TEST_SWEEP")) {
		RUN(wrong_key);
		RUN(tampered_object_skipped);
		RUN(compaction_reader_sees_404);
		RUN(snapshot_bootstrap_after_gc);
		RUN(blobs_up_and_down);
		RUN(state_lost_and_recovered);
		RUN(large_ops_and_bounded_queue);
		RUN(transport_errors);
		RUN(oversized_responses);
		RUN(planted_numbers);
		RUN(manifest_rollback_refused);
		RUN(late_requests);
		RUN(own_ops_rolled_back);
		RUN(own_ops_compared);
	}
	RUN(converge_random);
	rmdir(tmp_dir);
	if (test_failed_)
		fprintf(stderr, "seed: BRS_TEST_SEED=%llu\n", (unsigned long long)seed);
	return test_summary();
}
