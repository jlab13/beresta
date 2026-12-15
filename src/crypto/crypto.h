#ifndef BRS_CRYPTO_H
#define BRS_CRYPTO_H

#include "util/buf.h"


/* =========================================================
 * keys and authenticated encryption (libsodium)
 *
 * One random 32-byte master key per library: it never leaves the devices (the platform keeps
 * it in the Keychain / libsecret). Every purpose gets its own subkey from it.
 * Encryption is XChaCha20-Poly1305 (IETF) with a random 192-bit nonce.
 * ========================================================= */

#define BRS_KEY_BYTES 32
#define BRS_NONCE_BYTES 24
#define BRS_TAG_BYTES 16
// what brs_seal() adds to the plaintext: the nonce in front, the tag behind
#define BRS_SEAL_OVERHEAD (BRS_NONCE_BYTES + BRS_TAG_BYTES)

// subkey ids for brs_subkey(); never reuse or renumber one
enum brs_subkey_t {
	BRS_SUBKEY_SEGMENT	= 1, // segments, manifests, snapshots of the sync log
	BRS_SUBKEY_BLOB_ID	= 2, // keyed hash that names a blob by its plaintext
	BRS_SUBKEY_BLOB		= 3, // secretstream encryption of blobs
	BRS_SUBKEY_PATH		= 4, // keyed hash that names objects in the storage (device directories)
	BRS_SUBKEY_RELAY	= 5, // authentication to the realtime relay
	BRS_SUBKEY_KEYCHECK = 6, // the key check object of the storage
};

// sodium_init(); every function below calls it as well
int brs_crypto_init(void);
void brs_random(void *buf, size_t len);
// a new random master key
void brs_key_new(uint8_t key[BRS_KEY_BYTES]);
// subkey of the master key: crypto_kdf_derive_from_key, context "beresta1"
int brs_subkey(const uint8_t master[BRS_KEY_BYTES], enum brs_subkey_t id, uint8_t out[BRS_KEY_BYTES]);
// append nonce || ciphertext || tag of pt to out; ad is authenticated, not encrypted
int brs_seal(const uint8_t key[BRS_KEY_BYTES], const void *ad, size_t adlen, const void *pt, size_t ptlen, brs_buf_t *out);
// append the plaintext of in (nonce || ciphertext || tag) to out; BRS_ERR_CRYPTO if the key
// is wrong or anything of in or ad changed
int brs_open(const uint8_t key[BRS_KEY_BYTES], const void *ad, size_t adlen, const void *in, size_t inlen, brs_buf_t *out);
// keyed BLAKE2b of data, outlen 16..64 bytes
int brs_keyed_hash(const uint8_t key[BRS_KEY_BYTES], const void *data, size_t len, uint8_t *out, size_t outlen);
// zero memory that held a secret
void brs_wipe(void *p, size_t len);

#endif // BRS_CRYPTO_H
