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
 *
 * Errors of decryption: BRS_ERR_CORRUPT (not a blob: bad magic, short or malformed header),
 * BRS_ERR_VERSION (a blob of a newer format), BRS_ERR_CRYPTO (anything else: wrong key or id,
 * a changed, truncated, reordered or extended chunk, a plaintext whose id is not id). A failed
 * call leaves no output: out keeps its length, out_path is not created or changed.
 * ========================================================= */

// streaming id of a plaintext. libsodium's state needs 64-byte alignment, which malloc does
// not give: it lives at an aligned offset of state, moved there again if the struct was copied
// or moved, so the struct may sit anywhere (stack, heap, inside another struct)
struct brs_blob_hasher_t {
	uint8_t state[384 + 63]; // crypto_generichash_state at an aligned offset, opaque
	uint8_t off;
};

int brs_blob_hasher_init(struct brs_blob_hasher_t *h, const uint8_t master[BRS_KEY_BYTES]);
int brs_blob_hasher_update(struct brs_blob_hasher_t *h, const void *data, size_t len);
// the id; the hasher is used up (BRS_ERR_STATE until it is initialized again)
int brs_blob_hasher_final(struct brs_blob_hasher_t *h, brs_id_t *id);
int brs_blob_id(const uint8_t master[BRS_KEY_BYTES], const void *data, size_t len, brs_id_t *id);

// the size of the encrypted blob of a plaintext of size bytes (UINT64_MAX if that overflows)
uint64_t brs_blob_encrypted_size(uint64_t size);

// in memory: encrypt data (its id computed into *id) and append the encrypted blob to out
int brs_blob_encrypt(const uint8_t master[BRS_KEY_BYTES], const void *data, size_t len, brs_id_t *id, brs_buf_t *out);
// decrypt an encrypted blob of id, append the plaintext to out; BRS_ERR_CRYPTO if it is not
// exactly what was encrypted under that id (checks the id of the plaintext too)
int brs_blob_decrypt(const uint8_t master[BRS_KEY_BYTES], const brs_id_t *id, const void *data, size_t len, brs_buf_t *out);
// the same between files, streaming (large attachments, fixed buffers): in_path is read twice
// when encrypting (once for the id, once to encrypt; BRS_ERR_IO if it changed in between);
// out_path is written whole or not at all (written to "<out_path>.tmp.XXXXXX" with mode 0600,
// then renamed). *size (may be NULL) gets the plaintext size. BRS_ERR_NOTFOUND if in_path does
// not exist, BRS_ERR_IO for other file errors.
int brs_blob_encrypt_file(const uint8_t master[BRS_KEY_BYTES], const char *in_path, const char *out_path, brs_id_t *id, uint64_t *size);
int brs_blob_decrypt_file(const uint8_t master[BRS_KEY_BYTES], const brs_id_t *id, const char *in_path, const char *out_path);


/* =========================================================
 * the recovery key: the master key as text a person can write down or type
 *
 * 32 key bytes + 2 check bytes (the first two of an unkeyed BLAKE2b-256 of the key) in
 * Crockford base32: 55 characters in groups of 5 joined by '-'. Decoding ignores case, spaces
 * (also tabs and line breaks) and dashes and reads O as 0, I and L as 1; a wrong character
 * (U too), a wrong count, non-zero padding bits or a wrong check give BRS_ERR_INVALID.
 * ========================================================= */

#define BRS_RECOVERY_LEN 65 // 55 characters and 10 dashes

// append the BRS_RECOVERY_LEN characters to out, followed by a NUL not counted in out->len
int brs_recovery_encode(const uint8_t key[BRS_KEY_BYTES], brs_buf_t *out);
// key is written only on success
int brs_recovery_decode(const char *text, uint8_t key[BRS_KEY_BYTES]);

#endif // BRS_BLOB_BLOB_H
