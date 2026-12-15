#include <stdlib.h>
#include <string.h>

#include "util/vv.h"


void brs_vv_init(brs_vv_t *v) { *v = (brs_vv_t)BRS_VV_INIT; }

void brs_vv_free(brs_vv_t *v) {
	free(v->e);
	*v = (brs_vv_t)BRS_VV_INIT;
}

static int reserve(brs_vv_t *v, size_t n) {
	if (n <= v->cap)
		return BRS_OK;
	size_t cap = v->cap ? v->cap * 2 : 4;
	while (cap < n)
		cap *= 2;
	struct brs_vv_entry_t *e = realloc(v->e, cap * sizeof *e);
	if (!e)
		return BRS_ERR_NOMEM;
	v->e   = e;
	v->cap = cap;
	return BRS_OK;
}

int brs_vv_copy(brs_vv_t *dst, const brs_vv_t *src) {
	BRS_TRY(reserve(dst, src->n));
	if (src->n)
		memcpy(dst->e, src->e, src->n * sizeof *src->e);
	dst->n = src->n;
	return BRS_OK;
}

// index of device, or of the place it would go
static size_t find(const brs_vv_t *v, uint64_t device, bool *found) {
	size_t lo = 0, hi = v->n;
	while (lo < hi) {
		const size_t mid = (lo + hi) / 2;
		if (v->e[mid].device < device)
			lo = mid + 1;
		else
			hi = mid;
	}
	*found = lo < v->n && v->e[lo].device == device;
	return lo;
}

uint64_t brs_vv_get(const brs_vv_t *v, uint64_t device) {
	bool found;
	const size_t i = find(v, device, &found);
	return found ? v->e[i].seq : 0;
}

int brs_vv_set(brs_vv_t *v, uint64_t device, uint64_t seq) {
	bool found;
	const size_t i = find(v, device, &found);
	if (found) {
		if (seq)
			v->e[i].seq = seq;
		else {
			memmove(v->e + i, v->e + i + 1, (v->n - i - 1) * sizeof *v->e);
			v->n--;
		}
		return BRS_OK;
	}
	if (!seq)
		return BRS_OK;
	BRS_TRY(reserve(v, v->n + 1));
	memmove(v->e + i + 1, v->e + i, (v->n - i) * sizeof *v->e);
	v->e[i] = (struct brs_vv_entry_t){device, seq};
	v->n++;
	return BRS_OK;
}

int brs_vv_raise(brs_vv_t *v, uint64_t device, uint64_t seq) { return seq > brs_vv_get(v, device) ? brs_vv_set(v, device, seq) : BRS_OK; }

int brs_vv_merge(brs_vv_t *dst, const brs_vv_t *src) {
	for (size_t i = 0; i < src->n; i++)
		BRS_TRY(brs_vv_raise(dst, src->e[i].device, src->e[i].seq));
	return BRS_OK;
}

bool brs_vv_covers(const brs_vv_t *a, const brs_vv_t *b) {
	for (size_t i = 0; i < b->n; i++)
		if (brs_vv_get(a, b->e[i].device) < b->e[i].seq)
			return false;
	return true;
}

int brs_vv_encode(const brs_vv_t *v, brs_buf_t *out) {
	BRS_TRY(brs_buf_put_varint(out, v->n));
	for (size_t i = 0; i < v->n; i++) {
		BRS_TRY(brs_buf_put_u64le(out, v->e[i].device));
		BRS_TRY(brs_buf_put_varint(out, v->e[i].seq));
	}
	return BRS_OK;
}

int brs_vv_decode(brs_vv_t *v, brs_reader_t *r) {
	v->n			 = 0;
	const uint64_t n = brs_get_varint(r);
	// each entry takes at least 9 bytes: a count beyond that is corrupt, not a reason to allocate
	if (!brs_reader_ok(r) || n > brs_reader_left(r) / 9)
		return BRS_ERR_CORRUPT;
	BRS_TRY(reserve(v, (size_t)n));
	uint64_t prev = 0;
	for (uint64_t i = 0; i < n; i++) {
		const uint64_t device = brs_get_u64le(r);
		const uint64_t seq	  = brs_get_varint(r);
		if (!brs_reader_ok(r) || (i > 0 && device <= prev) || seq == 0)
			return BRS_ERR_CORRUPT;
		v->e[v->n++] = (struct brs_vv_entry_t){device, seq};
		prev		 = device;
	}
	return BRS_OK;
}
