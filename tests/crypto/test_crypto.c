#include "crypto/crypto.h"
#include "test.h"


TEST(seal_open) {
	uint8_t key[BRS_KEY_BYTES], seg[BRS_KEY_BYTES], other[BRS_KEY_BYTES];
	brs_key_new(key);
	CHECK_OK(brs_subkey(key, BRS_SUBKEY_SEGMENT, seg));
	CHECK_OK(brs_subkey(key, BRS_SUBKEY_BLOB, other));
	CHECK(memcmp(seg, other, sizeof seg) != 0);

	brs_buf_t ct = BRS_BUF_INIT, pt = BRS_BUF_INIT;
	CHECK_OK(brs_seal(seg, "hdr", 3, "привіт", strlen("привіт"), &ct));
	CHECK_EQ_INT(ct.len, strlen("привіт") + BRS_SEAL_OVERHEAD);
	CHECK_OK(brs_open(seg, "hdr", 3, ct.data, ct.len, &pt));
	CHECK_EQ_MEM(pt.data, pt.len, "привіт");

	brs_buf_reset(&pt);
	CHECK_EQ_INT(brs_open(other, "hdr", 3, ct.data, ct.len, &pt), BRS_ERR_CRYPTO);
	CHECK_EQ_INT(brs_open(seg, "hdX", 3, ct.data, ct.len, &pt), BRS_ERR_CRYPTO);
	ct.data[ct.len - 1] ^= 1;
	CHECK_EQ_INT(brs_open(seg, "hdr", 3, ct.data, ct.len, &pt), BRS_ERR_CRYPTO);
	CHECK_EQ_INT(brs_open(seg, "hdr", 3, ct.data, 10, &pt), BRS_ERR_CRYPTO);
	brs_buf_free(&ct);
	brs_buf_free(&pt);
}

TEST(subkey_is_stable) {
	// a fixed master key must always give the same subkey: data on the storage depends on it
	uint8_t master[BRS_KEY_BYTES], sub[BRS_KEY_BYTES];
	for (size_t i = 0; i < sizeof master; i++)
		master[i] = (uint8_t)i;
	CHECK_OK(brs_subkey(master, BRS_SUBKEY_SEGMENT, sub));
	uint8_t again[BRS_KEY_BYTES];
	CHECK_OK(brs_subkey(master, BRS_SUBKEY_SEGMENT, again));
	CHECK(memcmp(sub, again, sizeof sub) == 0);
}

TEST(keyed_hash) {
	uint8_t key[BRS_KEY_BYTES] = {1}, h1[16], h2[16];
	CHECK_OK(brs_keyed_hash(key, "abc", 3, h1, sizeof h1));
	key[0] = 2;
	CHECK_OK(brs_keyed_hash(key, "abc", 3, h2, sizeof h2));
	CHECK(memcmp(h1, h2, sizeof h1) != 0);
	CHECK_EQ_INT(brs_keyed_hash(key, "abc", 3, h1, 8), BRS_ERR_INVALID);
}

int main(void) {
	RUN(seal_open);
	RUN(subkey_is_stable);
	RUN(keyed_hash);
	return test_summary();
}
