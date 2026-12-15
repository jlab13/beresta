#include <sodium.h>
#include <string.h>

#include "util/id.h"


void brs_id_new(brs_id_t *id) {
	brs_util_init();
	do
		randombytes_buf(id->b, sizeof id->b);
	while (brs_id_is_zero(id));
}

bool brs_id_is_zero(const brs_id_t *id) {
	uint8_t acc = 0;
	for (size_t i = 0; i < sizeof id->b; i++)
		acc |= id->b[i];
	return acc == 0;
}

int brs_id_cmp(const brs_id_t *a, const brs_id_t *b) { return memcmp(a->b, b->b, sizeof a->b); }

void brs_id_hex(const brs_id_t *id, char out[BRS_ID_HEX_LEN + 1]) { brs_hex(id->b, sizeof id->b, out); }

int brs_id_from_hex(brs_id_t *id, const char *hex) {
	if (!hex || strlen(hex) != BRS_ID_HEX_LEN)
		return BRS_ERR_INVALID;
	return brs_unhex(hex, id->b, sizeof id->b);
}

uint64_t brs_device_new(void) {
	brs_util_init();
	uint64_t d;
	do
		randombytes_buf(&d, sizeof d);
	while (d == 0);
	return d;
}

void brs_hex(const uint8_t *in, size_t n, char *out) {
	static const char digits[] = "0123456789abcdef";
	for (size_t i = 0; i < n; i++) {
		out[2 * i]	   = digits[in[i] >> 4];
		out[2 * i + 1] = digits[in[i] & 15];
	}
	out[2 * n] = 0;
}

static int nibble(char c) {
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

int brs_unhex(const char *hex, uint8_t *out, size_t n) {
	for (size_t i = 0; i < n; i++) {
		const int hi = nibble(hex[2 * i]);
		const int lo = hi < 0 ? -1 : nibble(hex[2 * i + 1]);
		if (lo < 0)
			return BRS_ERR_INVALID;
		out[i] = (uint8_t)(hi << 4 | lo);
	}
	return BRS_OK;
}
