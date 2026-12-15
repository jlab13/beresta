#ifndef BRS_UTIL_ID_H
#define BRS_UTIL_ID_H

#include "util/common.h"


// 128-bit random identifier of a note, a folder or a blob; all zero means none
typedef struct brs_id_t {
	uint8_t b[16];
} brs_id_t;

#define BRS_ID_HEX_LEN 32

// a new random id, never all zero
void brs_id_new(brs_id_t *id);
bool brs_id_is_zero(const brs_id_t *id);
int brs_id_cmp(const brs_id_t *a, const brs_id_t *b);
static inline bool brs_id_eq(const brs_id_t *a, const brs_id_t *b) { return brs_id_cmp(a, b) == 0; }
// 32 lowercase hex digits and a NUL
void brs_id_hex(const brs_id_t *id, char out[BRS_ID_HEX_LEN + 1]);
// exactly 32 hex digits (either case); BRS_ERR_INVALID otherwise
int brs_id_from_hex(brs_id_t *id, const char *hex);

// a new random 64-bit device id, never 0
uint64_t brs_device_new(void);

// lowercase hex of n bytes into out[2n + 1]
void brs_hex(const uint8_t *in, size_t n, char *out);
// 2n hex digits into n bytes; BRS_ERR_INVALID on a bad digit
int brs_unhex(const char *hex, uint8_t *out, size_t n);

#endif // BRS_UTIL_ID_H
