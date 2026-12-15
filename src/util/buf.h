#ifndef BRS_UTIL_BUF_H
#define BRS_UTIL_BUF_H

#include "util/common.h"


/* =========================================================
 * growable byte buffer
 * ========================================================= */

// a byte buffer owned by its user: zero-initialized it is empty and valid
typedef struct brs_buf_t {
	uint8_t *data;
	size_t len;
	size_t cap;
} brs_buf_t;

#define BRS_BUF_INIT {NULL, 0, 0}

void brs_buf_init(brs_buf_t *b);
void brs_buf_free(brs_buf_t *b);
// len = 0, the memory stays
static inline void brs_buf_reset(brs_buf_t *b) { b->len = 0; }
// make room for extra more bytes
int brs_buf_reserve(brs_buf_t *b, size_t extra);
int brs_buf_append(brs_buf_t *b, const void *data, size_t len);
int brs_buf_put_u8(brs_buf_t *b, uint8_t v);
int brs_buf_put_u32le(brs_buf_t *b, uint32_t v);
int brs_buf_put_u64le(brs_buf_t *b, uint64_t v);
// unsigned LEB128, at most 10 bytes
int brs_buf_put_varint(brs_buf_t *b, uint64_t v);
// zigzag + LEB128
int brs_buf_put_svarint(brs_buf_t *b, int64_t v);
// varint length, then the bytes
int brs_buf_put_bytes(brs_buf_t *b, const void *data, size_t len);
// a NUL after the data (not counted in len), so data can be read as a C string
int brs_buf_cstr(brs_buf_t *b);
// printf into the end of the buffer (no NUL counted)
int brs_buf_printf(brs_buf_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));


/* =========================================================
 * reader of encoded data
 * ========================================================= */

// errors are sticky: after the first short or malformed read every get returns 0 / NULL and
// err stays BRS_ERR_CORRUPT, so a decoder checks once at the end
typedef struct brs_reader_t {
	const uint8_t *p;
	const uint8_t *end;
	int err;
} brs_reader_t;

void brs_reader_init(brs_reader_t *r, const void *data, size_t len);
static inline size_t brs_reader_left(const brs_reader_t *r) { return (size_t)(r->end - r->p); }
static inline bool brs_reader_ok(const brs_reader_t *r) { return r->err == BRS_OK; }
// BRS_OK if no error and nothing left, else BRS_ERR_CORRUPT
int brs_reader_finish(const brs_reader_t *r);
uint8_t brs_get_u8(brs_reader_t *r);
uint32_t brs_get_u32le(brs_reader_t *r);
uint64_t brs_get_u64le(brs_reader_t *r);
uint64_t brs_get_varint(brs_reader_t *r);
int64_t brs_get_svarint(brs_reader_t *r);
// len raw bytes, NULL if fewer are left
const uint8_t *brs_get_raw(brs_reader_t *r, size_t len);
// varint length, then that many bytes
const uint8_t *brs_get_bytes(brs_reader_t *r, size_t *len);

#endif // BRS_UTIL_BUF_H
