#include <sodium.h>

#include "crypto/crypto.h"


_Static_assert(BRS_KEY_BYTES == crypto_aead_xchacha20poly1305_ietf_KEYBYTES, "key size");
_Static_assert(BRS_NONCE_BYTES == crypto_aead_xchacha20poly1305_ietf_NPUBBYTES, "nonce size");
_Static_assert(BRS_TAG_BYTES == crypto_aead_xchacha20poly1305_ietf_ABYTES, "tag size");
_Static_assert(BRS_KEY_BYTES == crypto_kdf_KEYBYTES, "kdf key size");

static const char KDF_CONTEXT[crypto_kdf_CONTEXTBYTES] = {'b', 'e', 'r', 'e', 's', 't', 'a', '1'};


int brs_crypto_init(void) { return sodium_init() < 0 ? BRS_ERR_CRYPTO : BRS_OK; }

void brs_random(void *buf, size_t len) {
	brs_crypto_init();
	randombytes_buf(buf, len);
}

void brs_key_new(uint8_t key[BRS_KEY_BYTES]) { brs_random(key, BRS_KEY_BYTES); }

int brs_subkey(const uint8_t master[BRS_KEY_BYTES], enum brs_subkey_t id, uint8_t out[BRS_KEY_BYTES]) {
	BRS_TRY(brs_crypto_init());
	return crypto_kdf_derive_from_key(out, BRS_KEY_BYTES, (uint64_t)id, KDF_CONTEXT, master) == 0 ? BRS_OK : BRS_ERR_CRYPTO;
}

int brs_seal(const uint8_t key[BRS_KEY_BYTES], const void *ad, size_t adlen, const void *pt, size_t ptlen, brs_buf_t *out) {
	BRS_TRY(brs_crypto_init());
	if (ptlen > SIZE_MAX - BRS_SEAL_OVERHEAD)
		return BRS_ERR_RANGE;
	BRS_TRY(brs_buf_reserve(out, ptlen + BRS_SEAL_OVERHEAD));
	uint8_t *nonce = out->data + out->len;
	randombytes_buf(nonce, BRS_NONCE_BYTES);
	unsigned long long clen = 0;
	crypto_aead_xchacha20poly1305_ietf_encrypt(nonce + BRS_NONCE_BYTES, &clen, pt, ptlen, ad, adlen, NULL, nonce, key);
	out->len += BRS_NONCE_BYTES + (size_t)clen;
	return BRS_OK;
}

int brs_open(const uint8_t key[BRS_KEY_BYTES], const void *ad, size_t adlen, const void *in, size_t inlen, brs_buf_t *out) {
	BRS_TRY(brs_crypto_init());
	if (inlen < BRS_SEAL_OVERHEAD)
		return BRS_ERR_CRYPTO;
	const uint8_t *nonce = in;
	const size_t clen	 = inlen - BRS_NONCE_BYTES;
	BRS_TRY(brs_buf_reserve(out, clen - BRS_TAG_BYTES));
	unsigned long long mlen = 0;
	if (crypto_aead_xchacha20poly1305_ietf_decrypt(out->data + out->len, &mlen, NULL, nonce + BRS_NONCE_BYTES, clen, ad, adlen, nonce,
				key) != 0)
		return BRS_ERR_CRYPTO;
	out->len += (size_t)mlen;
	return BRS_OK;
}

int brs_keyed_hash(const uint8_t key[BRS_KEY_BYTES], const void *data, size_t len, uint8_t *out, size_t outlen) {
	BRS_TRY(brs_crypto_init());
	if (outlen < crypto_generichash_BYTES_MIN || outlen > crypto_generichash_BYTES_MAX)
		return BRS_ERR_INVALID;
	return crypto_generichash(out, outlen, data, len, key, BRS_KEY_BYTES) == 0 ? BRS_OK : BRS_ERR_CRYPTO;
}

void brs_wipe(void *p, size_t len) { sodium_memzero(p, len); }
