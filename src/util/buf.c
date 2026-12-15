#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/buf.h"


/* =========================================================
 * growable byte buffer
 * ========================================================= */

void brs_buf_init(brs_buf_t *b) { *b = (brs_buf_t)BRS_BUF_INIT; }

void brs_buf_free(brs_buf_t *b) {
	free(b->data);
	*b = (brs_buf_t)BRS_BUF_INIT;
}

int brs_buf_reserve(brs_buf_t *b, size_t extra) {
	if (extra > SIZE_MAX - b->len - 1)
		return BRS_ERR_NOMEM;
	// one spare byte, so brs_buf_cstr() never reallocates after a reserve
	const size_t need = b->len + extra + 1;
	if (need <= b->cap)
		return BRS_OK;
	size_t cap = b->cap ? b->cap : 64;
	while (cap < need)
		cap = cap > SIZE_MAX / 2 ? need : cap * 2;
	uint8_t *data = realloc(b->data, cap);
	if (!data)
		return BRS_ERR_NOMEM;
	b->data = data;
	b->cap	= cap;
	return BRS_OK;
}

int brs_buf_append(brs_buf_t *b, const void *data, size_t len) {
	BRS_TRY(brs_buf_reserve(b, len));
	if (len)
		memcpy(b->data + b->len, data, len);
	b->len += len;
	return BRS_OK;
}

int brs_buf_put_u8(brs_buf_t *b, uint8_t v) { return brs_buf_append(b, &v, 1); }

int brs_buf_put_u32le(brs_buf_t *b, uint32_t v) {
	uint8_t x[4];
	for (int i = 0; i < 4; i++)
		x[i] = (uint8_t)(v >> (8 * i));
	return brs_buf_append(b, x, sizeof x);
}

int brs_buf_put_u64le(brs_buf_t *b, uint64_t v) {
	uint8_t x[8];
	for (int i = 0; i < 8; i++)
		x[i] = (uint8_t)(v >> (8 * i));
	return brs_buf_append(b, x, sizeof x);
}

int brs_buf_put_varint(brs_buf_t *b, uint64_t v) {
	uint8_t x[10];
	size_t n = 0;
	do {
		uint8_t byte = v & 0x7f;
		v >>= 7;
		x[n++] = byte | (v ? 0x80 : 0);
	} while (v);
	return brs_buf_append(b, x, n);
}

int brs_buf_put_svarint(brs_buf_t *b, int64_t v) { return brs_buf_put_varint(b, ((uint64_t)v << 1) ^ (uint64_t)(v >> 63)); }

int brs_buf_put_bytes(brs_buf_t *b, const void *data, size_t len) {
	BRS_TRY(brs_buf_put_varint(b, len));
	return brs_buf_append(b, data, len);
}

int brs_buf_cstr(brs_buf_t *b) {
	BRS_TRY(brs_buf_reserve(b, 0));
	b->data[b->len] = 0;
	return BRS_OK;
}

int brs_buf_printf(brs_buf_t *b, const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	const int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n < 0)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_buf_reserve(b, (size_t)n));
	va_start(ap, fmt);
	vsnprintf((char *)b->data + b->len, (size_t)n + 1, fmt, ap);
	va_end(ap);
	b->len += (size_t)n;
	return BRS_OK;
}


/* =========================================================
 * reader of encoded data
 * ========================================================= */

void brs_reader_init(brs_reader_t *r, const void *data, size_t len) {
	r->p   = data;
	r->end = r->p + len;
	r->err = BRS_OK;
}

int brs_reader_finish(const brs_reader_t *r) { return r->err == BRS_OK && r->p == r->end ? BRS_OK : BRS_ERR_CORRUPT; }

static inline bool take(brs_reader_t *r, size_t len) {
	if (r->err != BRS_OK || brs_reader_left(r) < len) {
		r->err = BRS_ERR_CORRUPT;
		return false;
	}
	return true;
}

uint8_t brs_get_u8(brs_reader_t *r) { return take(r, 1) ? *r->p++ : 0; }

uint32_t brs_get_u32le(brs_reader_t *r) {
	if (!take(r, 4))
		return 0;
	uint32_t v = 0;
	for (int i = 0; i < 4; i++)
		v |= (uint32_t)r->p[i] << (8 * i);
	r->p += 4;
	return v;
}

uint64_t brs_get_u64le(brs_reader_t *r) {
	if (!take(r, 8))
		return 0;
	uint64_t v = 0;
	for (int i = 0; i < 8; i++)
		v |= (uint64_t)r->p[i] << (8 * i);
	r->p += 8;
	return v;
}

uint64_t brs_get_varint(brs_reader_t *r) {
	uint64_t v = 0;
	for (int shift = 0; shift < 64; shift += 7) {
		if (!take(r, 1))
			return 0;
		const uint8_t byte = *r->p++;
		// the 10th byte may carry only the top bit of a 64-bit value
		if (shift == 63 && byte > 1) {
			r->err = BRS_ERR_CORRUPT;
			return 0;
		}
		v |= (uint64_t)(byte & 0x7f) << shift;
		if (!(byte & 0x80))
			return v;
	}
	r->err = BRS_ERR_CORRUPT;
	return 0;
}

int64_t brs_get_svarint(brs_reader_t *r) {
	const uint64_t v = brs_get_varint(r);
	return (int64_t)(v >> 1) ^ -(int64_t)(v & 1);
}

const uint8_t *brs_get_raw(brs_reader_t *r, size_t len) {
	if (!take(r, len))
		return NULL;
	const uint8_t *p = r->p;
	r->p += len;
	return p;
}

const uint8_t *brs_get_bytes(brs_reader_t *r, size_t *len) {
	const uint64_t n = brs_get_varint(r);
	if (r->err != BRS_OK || n > brs_reader_left(r)) {
		r->err = BRS_ERR_CORRUPT;
		*len   = 0;
		return NULL;
	}
	*len = (size_t)n;
	return brs_get_raw(r, (size_t)n);
}
