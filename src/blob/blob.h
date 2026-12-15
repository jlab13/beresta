#ifndef BRS_BLOB_BLOB_H
#define BRS_BLOB_BLOB_H

#include "crypto/crypto.h"
#include "util/buf.h"
#include "util/id.h"


/* =========================================================
 * attachments (blobs) and the master key in human hands
 *
 * A blob is named by a keyed hash of its plaintext (BRS_SUBKEY_BLOB_ID, BLAKE2b, 128 bits): the
 * same file added twice is stored once, and the storage cannot test whether a known file is
 * there. It is encrypted with libsodium's secretstream (XChaCha20-Poly1305) in chunks of
 * 64 KiB, the blob id as additional data of every chunk, the last chunk tagged FINAL, so a
 * truncated, reordered or swapped file does not decrypt. Format: docs/format.md.
 * ========================================================= */

// streaming id of a plaintext
struct brs_blob_hasher_t {
	uint8_t state[384]; // crypto_generichash_state, opaque
};

int brs_blob_hasher_init(struct brs_blob_hasher_t *h, const uint8_t master[BRS_KEY_BYTES]);
int brs_blob_hasher_update(struct brs_blob_hasher_t *h, const void *data, size_t len);
int brs_blob_hasher_final(struct brs_blob_hasher_t *h, brs_id_t *id);
int brs_blob_id(const uint8_t master[BRS_KEY_BYTES], const void *data, size_t len, brs_id_t *id);

// in memory: encrypt data (its id computed into *id) and append the encrypted blob to out
int brs_blob_encrypt(const uint8_t master[BRS_KEY_BYTES], const void *data, size_t len, brs_id_t *id, brs_buf_t *out);
// decrypt an encrypted blob of id, append the plaintext to out; BRS_ERR_CRYPTO if it is not
// exactly what was encrypted under that id (checks the id of the plaintext too)
int brs_blob_decrypt(const uint8_t master[BRS_KEY_BYTES], const brs_id_t *id, const void *data, size_t len, brs_buf_t *out);
// the same between files, streaming (large attachments): in_path is read twice when
// encrypting (once for the id, once to encrypt); out_path is written whole or not at all
// (written to a temporary name, then renamed)
int brs_blob_encrypt_file(const uint8_t master[BRS_KEY_BYTES], const char *in_path, const char *out_path, brs_id_t *id, uint64_t *size);
int brs_blob_decrypt_file(const uint8_t master[BRS_KEY_BYTES], const brs_id_t *id, const char *in_path, const char *out_path);


/* =========================================================
 * the recovery key: the master key as text a person can write down or type
 *
 * 32 key bytes + 2 check bytes (BLAKE2b of the key) in Crockford base32: 55 characters in
 * groups of 5 joined by '-'. Decoding ignores case, spaces and dashes and reads O as 0, I and L
 * as 1; a wrong character or check gives BRS_ERR_INVALID.
 * ========================================================= */

int brs_recovery_encode(const uint8_t key[BRS_KEY_BYTES], brs_buf_t *out);
int brs_recovery_decode(const char *text, uint8_t key[BRS_KEY_BYTES]);

#endif // BRS_BLOB_BLOB_H
