#include <stdlib.h>
#include <string.h>
#include <zstd.h>

#include "sync/obj.h"


/* =========================================================
 * sealed objects
 * ========================================================= */

#define ZSTD_LEVEL 3
// below this a zstd frame never pays for its own header
#define ZSTD_MIN_INPUT 64

static int make_ad(const uint8_t header[BRS_OBJ_HEADER_LEN], const char *path, brs_buf_t *ad) {
	BRS_TRY(brs_buf_append(ad, header, BRS_OBJ_HEADER_LEN));
	return brs_buf_append(ad, path, strlen(path));
}

int brs_sync_seal(const uint8_t key[BRS_KEY_BYTES], enum brs_obj_kind_t kind, const char *path, const void *payload, size_t len,
		brs_buf_t *out) {
	if (len > BRS_OBJ_MAX_PAYLOAD)
		return BRS_ERR_RANGE;
	brs_buf_t z = BRS_BUF_INIT, ad = BRS_BUF_INIT;
	const void *pt = payload;
	size_t ptlen   = len;
	uint8_t flags  = 0;
	int rc		   = BRS_OK;
	if (len >= ZSTD_MIN_INPUT) {
		const size_t bound = ZSTD_compressBound(len);
		rc				   = brs_buf_reserve(&z, bound);
		if (rc == BRS_OK) {
			const size_t zlen = ZSTD_compress(z.data, bound, payload, len, ZSTD_LEVEL);
			// only when it helps: incompressible payloads (or a zstd failure) go as they are
			if (!ZSTD_isError(zlen) && zlen < len) {
				z.len = zlen;
				pt	  = z.data;
				ptlen = zlen;
				flags |= BRS_OBJ_FLAG_ZSTD;
			}
		}
	}
	const uint8_t header[BRS_OBJ_HEADER_LEN] = {'B', 'R', BRS_OBJ_VERSION, (uint8_t)kind, flags};
	const size_t start						 = out->len;
	if (rc == BRS_OK)
		rc = make_ad(header, path, &ad);
	if (rc == BRS_OK)
		rc = brs_buf_append(out, header, sizeof header);
	if (rc == BRS_OK)
		rc = brs_seal(key, ad.data, ad.len, pt, ptlen, out);
	if (rc < 0)
		out->len = start;
	brs_buf_free(&z);
	brs_buf_free(&ad);
	return rc;
}

// one complete zstd frame of at most BRS_OBJ_MAX_PAYLOAD bytes, nothing after it
static int decompress(const uint8_t *src, size_t len, brs_buf_t *out) {
	const unsigned long long n = ZSTD_getFrameContentSize(src, len);
	if (n == ZSTD_CONTENTSIZE_UNKNOWN || n == ZSTD_CONTENTSIZE_ERROR || n > BRS_OBJ_MAX_PAYLOAD)
		return BRS_ERR_CORRUPT;
	const size_t flen = ZSTD_findFrameCompressedSize(src, len);
	if (ZSTD_isError(flen) || flen != len)
		return BRS_ERR_CORRUPT;
	BRS_TRY(brs_buf_reserve(out, (size_t)n));
	const size_t got = ZSTD_decompress(out->data + out->len, (size_t)n, src, len);
	if (ZSTD_isError(got) || got != n)
		return BRS_ERR_CORRUPT;
	out->len += got;
	return BRS_OK;
}

int brs_sync_open(const uint8_t key[BRS_KEY_BYTES], enum brs_obj_kind_t kind, const char *path, const void *data, size_t len,
		brs_buf_t *out) {
	const uint8_t *p = data;
	if (!p || len < BRS_OBJ_HEADER_LEN + BRS_SEAL_OVERHEAD || p[0] != 'B' || p[1] != 'R')
		return BRS_ERR_CORRUPT;
	if (p[2] != BRS_OBJ_VERSION || (p[4] & ~BRS_OBJ_FLAG_ZSTD))
		return BRS_ERR_VERSION;
	if (p[3] != kind)
		return BRS_ERR_CORRUPT;
	if (len - BRS_OBJ_HEADER_LEN - BRS_SEAL_OVERHEAD > BRS_OBJ_MAX_PAYLOAD)
		return BRS_ERR_CORRUPT;
	brs_buf_t ad = BRS_BUF_INIT, plain = BRS_BUF_INIT;
	const bool zstd	   = p[4] & BRS_OBJ_FLAG_ZSTD;
	const size_t start = out->len;
	int rc			   = make_ad(p, path, &ad);
	if (rc == BRS_OK)
		rc = brs_open(key, ad.data, ad.len, p + BRS_OBJ_HEADER_LEN, len - BRS_OBJ_HEADER_LEN, zstd ? &plain : out);
	if (rc == BRS_OK && zstd)
		rc = decompress(plain.data, plain.len, out);
	if (rc < 0)
		out->len = start;
	brs_buf_free(&ad);
	brs_buf_free(&plain);
	return rc;
}


/* =========================================================
 * manifest
 * ========================================================= */

void brs_sync_manifest_init(struct brs_sync_manifest_t *m) { memset(m, 0, sizeof *m); }

void brs_sync_manifest_free(struct brs_sync_manifest_t *m) {
	for (size_t i = 0; i < m->n_segs; i++)
		brs_vv_free(&m->segs[i].deps);
	free(m->segs);
	brs_buf_free(&m->name);
	brs_vv_free(&m->applied);
	brs_vv_free(&m->snap.covers);
	brs_sync_manifest_init(m);
}

int brs_sync_manifest_insert(struct brs_sync_manifest_t *m, size_t at, uint64_t n, uint64_t first, uint64_t last, uint64_t size,
		const brs_vv_t *deps) {
	if (at > m->n_segs)
		return BRS_ERR_INVALID;
	if (m->n_segs == m->cap_segs) {
		const size_t cap			= m->cap_segs ? m->cap_segs * 2 : 8;
		struct brs_sync_seg_t *segs = realloc(m->segs, cap * sizeof *segs);
		if (!segs)
			return BRS_ERR_NOMEM;
		m->segs		= segs;
		m->cap_segs = cap;
	}
	struct brs_sync_seg_t seg = {n, first, last, size, BRS_VV_INIT};
	if (deps)
		BRS_TRY(brs_vv_copy(&seg.deps, deps));
	memmove(m->segs + at + 1, m->segs + at, (m->n_segs - at) * sizeof *m->segs);
	m->segs[at] = seg;
	m->n_segs++;
	return BRS_OK;
}

void brs_sync_manifest_remove(struct brs_sync_manifest_t *m, size_t at, size_t count) {
	if (at >= m->n_segs)
		return;
	count = MIN(count, m->n_segs - at);
	for (size_t i = at; i < at + count; i++)
		brs_vv_free(&m->segs[i].deps);
	memmove(m->segs + at, m->segs + at + count, (m->n_segs - at - count) * sizeof *m->segs);
	m->n_segs -= count;
}

int brs_sync_manifest_copy(struct brs_sync_manifest_t *dst, const struct brs_sync_manifest_t *src) {
	struct brs_sync_manifest_t m;
	brs_sync_manifest_init(&m);
	m.device	= src->device;
	m.gen		= src->gen;
	m.time		= src->time;
	m.snap.n	= src->snap.n;
	m.snap.size = src->snap.size;
	m.snap.time = src->snap.time;
	int rc		= brs_buf_append(&m.name, src->name.data, src->name.len);
	if (rc == BRS_OK)
		rc = brs_vv_copy(&m.applied, &src->applied);
	if (rc == BRS_OK)
		rc = brs_vv_copy(&m.snap.covers, &src->snap.covers);
	for (size_t i = 0; rc == BRS_OK && i < src->n_segs; i++) {
		const struct brs_sync_seg_t *g = &src->segs[i];
		rc							   = brs_sync_manifest_insert(&m, m.n_segs, g->n, g->first, g->last, g->size, &g->deps);
	}
	if (rc < 0) {
		brs_sync_manifest_free(&m);
		return rc;
	}
	brs_sync_manifest_free(dst);
	*dst = m;
	return BRS_OK;
}

int brs_sync_manifest_encode(const struct brs_sync_manifest_t *m, brs_buf_t *out) {
	BRS_TRY(brs_buf_put_u64le(out, m->device));
	BRS_TRY(brs_buf_put_varint(out, m->gen));
	BRS_TRY(brs_buf_put_varint(out, m->time));
	BRS_TRY(brs_buf_put_bytes(out, m->name.data, m->name.len));
	BRS_TRY(brs_vv_encode(&m->applied, out));
	BRS_TRY(brs_buf_put_varint(out, m->n_segs));
	for (size_t i = 0; i < m->n_segs; i++) {
		const struct brs_sync_seg_t *g = &m->segs[i];
		BRS_TRY(brs_buf_put_varint(out, g->n));
		BRS_TRY(brs_buf_put_varint(out, g->first));
		BRS_TRY(brs_buf_put_varint(out, g->last));
		BRS_TRY(brs_buf_put_varint(out, g->size));
		BRS_TRY(brs_vv_encode(&g->deps, out));
	}
	BRS_TRY(brs_buf_put_varint(out, m->snap.n));
	if (m->snap.n) {
		BRS_TRY(brs_buf_put_varint(out, m->snap.size));
		BRS_TRY(brs_buf_put_varint(out, m->snap.time));
		BRS_TRY(brs_vv_encode(&m->snap.covers, out));
	}
	return BRS_OK;
}

static int manifest_decode(struct brs_sync_manifest_t *m, brs_reader_t *r) {
	m->device = brs_get_u64le(r);
	m->gen	  = brs_get_varint(r);
	m->time	  = brs_get_varint(r);
	size_t name_len;
	const uint8_t *name = brs_get_bytes(r, &name_len);
	if (!brs_reader_ok(r) || m->device == 0)
		return BRS_ERR_CORRUPT;
	BRS_TRY(brs_buf_append(&m->name, name, name_len));
	BRS_TRY(brs_vv_decode(&m->applied, r));
	const uint64_t n = brs_get_varint(r);
	// a segment entry takes at least 5 bytes
	if (!brs_reader_ok(r) || n > brs_reader_left(r) / 5)
		return BRS_ERR_CORRUPT;
	for (uint64_t i = 0; i < n; i++) {
		const uint64_t sn	 = brs_get_varint(r);
		const uint64_t first = brs_get_varint(r);
		const uint64_t last	 = brs_get_varint(r);
		const uint64_t size	 = brs_get_varint(r);
		if (!brs_reader_ok(r) || sn == 0 || sn > BRS_OBJ_MAX_NUM || first == 0 || last < first || last == UINT64_MAX)
			return BRS_ERR_CORRUPT;
		// contiguous: readers walk them as one chain of seqs
		if (m->n_segs && first != m->segs[m->n_segs - 1].last + 1)
			return BRS_ERR_CORRUPT;
		for (size_t j = 0; j < m->n_segs; j++)
			if (m->segs[j].n == sn)
				return BRS_ERR_CORRUPT;
		BRS_TRY(brs_sync_manifest_insert(m, m->n_segs, sn, first, last, size, NULL));
		BRS_TRY(brs_vv_decode(&m->segs[m->n_segs - 1].deps, r));
		if (brs_vv_get(&m->segs[m->n_segs - 1].deps, m->device))
			return BRS_ERR_CORRUPT;
	}
	m->snap.n = brs_get_varint(r);
	if (m->snap.n > BRS_OBJ_MAX_NUM)
		return BRS_ERR_CORRUPT;
	if (m->snap.n) {
		m->snap.size = brs_get_varint(r);
		m->snap.time = brs_get_varint(r);
		BRS_TRY(brs_vv_decode(&m->snap.covers, r));
	}
	return brs_reader_finish(r);
}

int brs_sync_manifest_decode(struct brs_sync_manifest_t *m, const void *data, size_t len) {
	brs_sync_manifest_free(m);
	brs_reader_t r;
	brs_reader_init(&r, data, len);
	const int rc = manifest_decode(m, &r);
	if (rc < 0) {
		brs_sync_manifest_free(m);
		return rc == BRS_ERR_NOMEM ? rc : BRS_ERR_CORRUPT;
	}
	return BRS_OK;
}


/* =========================================================
 * segment
 * ========================================================= */

int brs_sync_segment_put_op(brs_buf_t *ops, uint64_t span, const void *data, size_t len) {
	BRS_TRY(brs_buf_put_varint(ops, span));
	return brs_buf_put_bytes(ops, data, len);
}

int brs_sync_segment_encode(uint64_t device, uint64_t first, uint64_t last, const brs_vv_t *deps, size_t n_ops, const brs_buf_t *ops,
		brs_buf_t *out) {
	BRS_TRY(brs_buf_put_u64le(out, device));
	BRS_TRY(brs_buf_put_varint(out, first));
	BRS_TRY(brs_buf_put_varint(out, last));
	BRS_TRY(brs_vv_encode(deps, out));
	BRS_TRY(brs_buf_put_varint(out, n_ops));
	return brs_buf_append(out, ops->data, ops->len);
}

static int segment_decode(struct brs_sync_segment_t *seg, brs_reader_t *r) {
	seg->device = brs_get_u64le(r);
	seg->first	= brs_get_varint(r);
	seg->last	= brs_get_varint(r);
	if (!brs_reader_ok(r) || seg->device == 0 || seg->first == 0 || seg->last < seg->first || seg->last == UINT64_MAX)
		return BRS_ERR_CORRUPT;
	BRS_TRY(brs_vv_decode(&seg->deps, r));
	if (brs_vv_get(&seg->deps, seg->device))
		return BRS_ERR_CORRUPT;
	const uint64_t n = brs_get_varint(r);
	// an op takes at least 2 bytes (span, empty data)
	if (!brs_reader_ok(r) || n == 0 || n > brs_reader_left(r) / 2)
		return BRS_ERR_CORRUPT;
	seg->ops = calloc((size_t)n, sizeof *seg->ops);
	if (!seg->ops)
		return BRS_ERR_NOMEM;
	uint64_t seq = seg->first;
	for (uint64_t i = 0; i < n; i++) {
		const uint64_t span = brs_get_varint(r);
		size_t len;
		const uint8_t *data = brs_get_bytes(r, &len);
		// seq <= last here, and last < UINT64_MAX, so seq + span cannot wrap
		if (!brs_reader_ok(r) || span == 0 || span > seg->last - seq + 1)
			return BRS_ERR_CORRUPT;
		seg->ops[seg->n_ops++] = (struct brs_op_t){seg->device, seq, span, data, len};
		seq += span;
		if (seq > seg->last && i + 1 < n)
			return BRS_ERR_CORRUPT;
	}
	if (seq != seg->last + 1)
		return BRS_ERR_CORRUPT;
	return brs_reader_finish(r);
}

int brs_sync_segment_decode(struct brs_sync_segment_t *seg, const void *data, size_t len) {
	memset(seg, 0, sizeof *seg);
	brs_reader_t r;
	brs_reader_init(&r, data, len);
	const int rc = segment_decode(seg, &r);
	if (rc < 0) {
		brs_sync_segment_free(seg);
		return rc == BRS_ERR_NOMEM ? rc : BRS_ERR_CORRUPT;
	}
	return BRS_OK;
}

void brs_sync_segment_free(struct brs_sync_segment_t *seg) {
	brs_vv_free(&seg->deps);
	free(seg->ops);
	seg->ops   = NULL;
	seg->n_ops = 0;
}


/* =========================================================
 * snapshot
 * ========================================================= */

int brs_sync_snapshot_encode(uint64_t device, const brs_vv_t *covers, const void *data, size_t len, brs_buf_t *out) {
	BRS_TRY(brs_buf_put_u64le(out, device));
	BRS_TRY(brs_vv_encode(covers, out));
	return brs_buf_put_bytes(out, data, len);
}

int brs_sync_snapshot_decode(const void *payload, size_t len, uint64_t *device, brs_vv_t *covers, const uint8_t **state,
		size_t *state_len) {
	brs_reader_t r;
	brs_reader_init(&r, payload, len);
	*device = brs_get_u64le(&r);
	if (!brs_reader_ok(&r) || *device == 0)
		return BRS_ERR_CORRUPT;
	int rc = brs_vv_decode(covers, &r);
	if (rc < 0)
		return rc == BRS_ERR_NOMEM ? rc : BRS_ERR_CORRUPT;
	*state = brs_get_bytes(&r, state_len);
	return brs_reader_finish(&r);
}
