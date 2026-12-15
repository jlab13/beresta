#ifndef BRS_UTIL_VV_H
#define BRS_UTIL_VV_H

#include "util/buf.h"


// version vector: for each device, the greatest op seq applied from it (0 = none). Entries are
// kept sorted by device
struct brs_vv_entry_t {
	uint64_t device;
	uint64_t seq;
};

typedef struct brs_vv_t {
	struct brs_vv_entry_t *e;
	size_t n;
	size_t cap;
} brs_vv_t;

#define BRS_VV_INIT {NULL, 0, 0}

void brs_vv_init(brs_vv_t *v);
void brs_vv_free(brs_vv_t *v);
int brs_vv_copy(brs_vv_t *dst, const brs_vv_t *src);
uint64_t brs_vv_get(const brs_vv_t *v, uint64_t device);
// set the entry of device to seq (0 removes it)
int brs_vv_set(brs_vv_t *v, uint64_t device, uint64_t seq);
// raise the entry of device to seq if it is below
int brs_vv_raise(brs_vv_t *v, uint64_t device, uint64_t seq);
// dst = max(dst, src) entrywise
int brs_vv_merge(brs_vv_t *dst, const brs_vv_t *src);
// a >= b entrywise: everything b has seen, a has seen
bool brs_vv_covers(const brs_vv_t *a, const brs_vv_t *b);
// varint count, then (device u64le, seq varint) per entry, sorted
int brs_vv_encode(const brs_vv_t *v, brs_buf_t *out);
int brs_vv_decode(brs_vv_t *v, brs_reader_t *r);

#endif // BRS_UTIL_VV_H
