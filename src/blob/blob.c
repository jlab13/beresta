#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sodium.h>

#include "blob/blob.h"


/* =========================================================
 * format (docs/format.md, section 4)
 * ========================================================= */

#define MAGIC "BRSB"
#define MAGIC_BYTES 4
#define VERSION 1
// plaintext bytes of every chunk but the last
#define CHUNK ((size_t)64 * 1024)
#define SS_HEADER_BYTES crypto_secretstream_xchacha20poly1305_HEADERBYTES
// magic, version, chunk size (u32le), secretstream header
#define HEADER_BYTES (MAGIC_BYTES + 1 + 4 + SS_HEADER_BYTES)
// what secretstream adds to a chunk: the encrypted tag byte in front, the MAC behind
#define CHUNK_OVERHEAD crypto_secretstream_xchacha20poly1305_ABYTES
#define CT_CHUNK (CHUNK + CHUNK_OVERHEAD)
#define TAG_MESSAGE crypto_secretstream_xchacha20poly1305_TAG_MESSAGE
#define TAG_FINAL crypto_secretstream_xchacha20poly1305_TAG_FINAL

_Static_assert(sizeof(brs_id_t) == 16, "blob id size");
_Static_assert(SS_HEADER_BYTES == 24 && CHUNK_OVERHEAD == 17, "secretstream sizes are part of the format");
_Static_assert(crypto_secretstream_xchacha20poly1305_KEYBYTES == BRS_KEY_BYTES, "secretstream key size");
_Static_assert(HEADER_BYTES == 33, "header size");


/* =========================================================
 * blob id
 * ========================================================= */

#define HASH_ALIGN _Alignof(crypto_generichash_state)

_Static_assert(sizeof(crypto_generichash_state) + HASH_ALIGN - 1 <= sizeof(((struct brs_blob_hasher_t *)0)->state),
		"brs_blob_hasher_t too small for crypto_generichash_state at an aligned offset");
_Static_assert(HASH_ALIGN - 1 < UINT8_MAX, "the aligned offset fits in brs_blob_hasher_t.off");
// a used-up hasher: no offset is ever this large
#define HASH_SPENT UINT8_MAX

static size_t hasher_aligned_off(const struct brs_blob_hasher_t *h) {
	return (size_t)((HASH_ALIGN - (uintptr_t)h->state % HASH_ALIGN) % HASH_ALIGN);
}

// the libsodium state at its aligned offset: if the struct was copied or moved to an address
// of another alignment since the last call, the state is moved to the new aligned offset first
static crypto_generichash_state *hasher_state(struct brs_blob_hasher_t *h) {
	const size_t off = hasher_aligned_off(h);
	if (off != h->off) {
		memmove(h->state + off, h->state + h->off, sizeof(crypto_generichash_state));
		h->off = (uint8_t)off;
	}
	return (crypto_generichash_state *)(void *)(h->state + off);
}

int brs_blob_hasher_init(struct brs_blob_hasher_t *h, const uint8_t master[BRS_KEY_BYTES]) {
	if (!h || !master)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_crypto_init());
	uint8_t key[BRS_KEY_BYTES];
	int rc = brs_subkey(master, BRS_SUBKEY_BLOB_ID, key);
	if (rc == BRS_OK) {
		h->off = (uint8_t)hasher_aligned_off(h);
		rc	   = crypto_generichash_init(hasher_state(h), key, sizeof key, sizeof(brs_id_t)) == 0 ? BRS_OK : BRS_ERR_CRYPTO;
	}
	brs_wipe(key, sizeof key);
	return rc;
}

int brs_blob_hasher_update(struct brs_blob_hasher_t *h, const void *data, size_t len) {
	if (!h || (!data && len))
		return BRS_ERR_INVALID;
	if (h->off >= HASH_ALIGN)
		return BRS_ERR_STATE;
	if (len == 0)
		return BRS_OK;
	return crypto_generichash_update(hasher_state(h), data, len) == 0 ? BRS_OK : BRS_ERR_CRYPTO;
}

int brs_blob_hasher_final(struct brs_blob_hasher_t *h, brs_id_t *id) {
	if (!h || !id)
		return BRS_ERR_INVALID;
	if (h->off >= HASH_ALIGN)
		return BRS_ERR_STATE;
	const int rc = crypto_generichash_final(hasher_state(h), id->b, sizeof id->b) == 0 ? BRS_OK : BRS_ERR_CRYPTO;
	// the state holds the keyed hash's key material
	brs_wipe(h->state, sizeof h->state);
	h->off = HASH_SPENT;
	return rc;
}

int brs_blob_id(const uint8_t master[BRS_KEY_BYTES], const void *data, size_t len, brs_id_t *id) {
	if (!id)
		return BRS_ERR_INVALID;
	struct brs_blob_hasher_t h;
	int rc = brs_blob_hasher_init(&h, master);
	if (rc == BRS_OK)
		rc = brs_blob_hasher_update(&h, data, len);
	if (rc == BRS_OK)
		rc = brs_blob_hasher_final(&h, id);
	brs_wipe(&h, sizeof h);
	return rc;
}

// the end of a decryption: the plaintext must be the one the id names
static int hasher_check(struct brs_blob_hasher_t *h, const brs_id_t *id) {
	brs_id_t got;
	BRS_TRY(brs_blob_hasher_final(h, &got));
	return sodium_memcmp(got.b, id->b, sizeof got.b) == 0 ? BRS_OK : BRS_ERR_CRYPTO;
}


/* =========================================================
 * the stream of chunks
 * ========================================================= */

struct stream {
	crypto_secretstream_xchacha20poly1305_state st;
	brs_id_t id; // the additional data of every chunk
};

uint64_t brs_blob_encrypted_size(uint64_t size) {
	// an empty blob is one empty FINAL chunk
	const uint64_t chunks = size == 0 ? 1 : size / CHUNK + (size % CHUNK != 0);
	const uint64_t extra  = HEADER_BYTES + chunks * CHUNK_OVERHEAD;
	return size > UINT64_MAX - extra ? UINT64_MAX : size + extra;
}

// write the blob header into hdr and start the stream
static int enc_init(struct stream *s, const uint8_t master[BRS_KEY_BYTES], const brs_id_t *id, uint8_t hdr[HEADER_BYTES]) {
	uint8_t key[BRS_KEY_BYTES];
	int rc = brs_subkey(master, BRS_SUBKEY_BLOB, key);
	if (rc == BRS_OK) {
		memcpy(hdr, MAGIC, MAGIC_BYTES);
		hdr[MAGIC_BYTES] = VERSION;
		for (int i = 0; i < 4; i++)
			hdr[MAGIC_BYTES + 1 + i] = (uint8_t)(CHUNK >> (8 * i));
		if (crypto_secretstream_xchacha20poly1305_init_push(&s->st, hdr + HEADER_BYTES - SS_HEADER_BYTES, key) != 0)
			rc = BRS_ERR_CRYPTO;
		s->id = *id;
	}
	brs_wipe(key, sizeof key);
	return rc;
}

// encrypt len (at most CHUNK) bytes of pt into len + CHUNK_OVERHEAD bytes of ct
static int enc_chunk(struct stream *s, const uint8_t *pt, size_t len, bool final, uint8_t *ct) {
	static const uint8_t none = 0;
	return crypto_secretstream_xchacha20poly1305_push(&s->st, ct, NULL, len ? pt : &none, len, s->id.b, sizeof s->id.b,
				   final ? TAG_FINAL : TAG_MESSAGE) == 0
				   ? BRS_OK
				   : BRS_ERR_CRYPTO;
}

// check the blob header (the first len bytes of a blob, at most HEADER_BYTES) and start the
// stream; the chunk size is fixed in version 1, as the header itself is not authenticated
static int dec_init(struct stream *s, const uint8_t master[BRS_KEY_BYTES], const brs_id_t *id, const uint8_t *hdr, size_t len) {
	if (len < MAGIC_BYTES)
		return BRS_ERR_CORRUPT;
	brs_reader_t r;
	brs_reader_init(&r, hdr, len);
	const uint8_t *magic = brs_get_raw(&r, MAGIC_BYTES);
	if (!magic || memcmp(magic, MAGIC, MAGIC_BYTES) != 0)
		return BRS_ERR_CORRUPT;
	const uint8_t version = brs_get_u8(&r);
	if (!brs_reader_ok(&r))
		return BRS_ERR_CORRUPT;
	if (version != VERSION)
		return BRS_ERR_VERSION;
	const uint32_t chunk = brs_get_u32le(&r);
	const uint8_t *ss	 = brs_get_raw(&r, SS_HEADER_BYTES);
	if (!brs_reader_ok(&r) || chunk != CHUNK)
		return BRS_ERR_CORRUPT;

	uint8_t key[BRS_KEY_BYTES];
	int rc = brs_subkey(master, BRS_SUBKEY_BLOB, key);
	if (rc == BRS_OK && crypto_secretstream_xchacha20poly1305_init_pull(&s->st, ss, key) != 0)
		rc = BRS_ERR_CRYPTO;
	s->id = *id;
	brs_wipe(key, sizeof key);
	return rc;
}

// decrypt one chunk (len bytes of ct, at most CT_CHUNK) into pt; *final if it was the last
static int dec_chunk(struct stream *s, const uint8_t *ct, size_t len, uint8_t *pt, size_t *ptlen, bool *final) {
	unsigned long long mlen = 0;
	unsigned char tag		= 0;
	if (crypto_secretstream_xchacha20poly1305_pull(&s->st, pt, &mlen, &tag, ct, len, s->id.b, sizeof s->id.b) != 0)
		return BRS_ERR_CRYPTO;
	// we never write PUSH or REKEY
	if (tag != TAG_MESSAGE && tag != TAG_FINAL)
		return BRS_ERR_CRYPTO;
	*ptlen = (size_t)mlen;
	*final = tag == TAG_FINAL;
	return BRS_OK;
}


/* =========================================================
 * in memory
 * ========================================================= */

int brs_blob_encrypt(const uint8_t master[BRS_KEY_BYTES], const void *data, size_t len, brs_id_t *id, brs_buf_t *out) {
	if (!master || (!data && len) || !id || !out)
		return BRS_ERR_INVALID;
	const uint64_t total = brs_blob_encrypted_size(len);
	if (total > SIZE_MAX)
		return BRS_ERR_RANGE;
	BRS_TRY(brs_blob_id(master, data, len, id));
	BRS_TRY(brs_buf_reserve(out, (size_t)total));

	struct stream s;
	uint8_t *p		  = out->data + out->len;
	const uint8_t *in = data;
	size_t left		  = len;
	int rc			  = enc_init(&s, master, id, p);
	p += HEADER_BYTES;
	while (rc == BRS_OK) {
		const size_t n = MIN(left, CHUNK);
		rc			   = enc_chunk(&s, in, n, n == left, p);
		left -= n;
		if (left == 0)
			break;
		p += n + CHUNK_OVERHEAD;
		in += n;
	}
	if (rc == BRS_OK)
		out->len += (size_t)total;
	brs_wipe(&s, sizeof s);
	return rc;
}

int brs_blob_decrypt(const uint8_t master[BRS_KEY_BYTES], const brs_id_t *id, const void *data, size_t len, brs_buf_t *out) {
	if (!master || !id || (!data && len) || !out)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_crypto_init());
	const uint8_t *in  = data;
	const size_t start = out->len;
	struct stream s;
	struct brs_blob_hasher_t h;
	int rc = dec_init(&s, master, id, in, MIN(len, HEADER_BYTES));
	if (rc == BRS_OK)
		rc = brs_blob_hasher_init(&h, master);
	// all at once: the plaintext is shorter than the chunks, and a later realloc would leave
	// a copy of it in freed memory
	if (rc == BRS_OK)
		rc = brs_buf_reserve(out, len - HEADER_BYTES);

	size_t pos = HEADER_BYTES;
	bool final = false;
	while (rc == BRS_OK && !final) {
		if (pos == len) {
			rc = BRS_ERR_CRYPTO; // no FINAL chunk: truncated
			break;
		}
		const size_t n = MIN(len - pos, CT_CHUNK);
		size_t m	   = 0;
		rc			   = dec_chunk(&s, in + pos, n, out->data + out->len, &m, &final);
		if (rc == BRS_OK)
			rc = brs_blob_hasher_update(&h, out->data + out->len, m);
		out->len += m;
		pos += n;
	}
	if (rc == BRS_OK && pos != len)
		rc = BRS_ERR_CRYPTO; // bytes after the FINAL chunk
	if (rc == BRS_OK)
		rc = hasher_check(&h, id);

	if (rc != BRS_OK && out->len > start) {
		brs_wipe(out->data + start, out->len - start);
		out->len = start;
	}
	brs_wipe(&s, sizeof s);
	brs_wipe(&h, sizeof h);
	return rc;
}


/* =========================================================
 * files
 * ========================================================= */

// up to len bytes; fewer only at the end of the file
static int read_full(int fd, void *buf, size_t len, size_t *got) {
	size_t n = 0;
	while (n < len) {
		const ssize_t r = read(fd, (uint8_t *)buf + n, len - n);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			return BRS_ERR_IO;
		if (r == 0)
			break;
		n += (size_t)r;
	}
	*got = n;
	return BRS_OK;
}

static int write_full(int fd, const void *buf, size_t len) {
	size_t n = 0;
	while (n < len) {
		const ssize_t w = write(fd, (const uint8_t *)buf + n, len - n);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return BRS_ERR_IO;
		n += (size_t)w;
	}
	return BRS_OK;
}

static int open_in(const char *path, int *fd) {
	*fd = open(path, O_RDONLY | O_CLOEXEC);
	if (*fd < 0)
		return errno == ENOENT ? BRS_ERR_NOTFOUND : BRS_ERR_IO;
	return BRS_OK;
}

// the output goes to a temporary file next to path and is renamed into place on success, so
// a reader never sees half a file and a failure leaves nothing behind
struct out_file {
	const char *path;
	char *tmp;
	int fd;
};

#define TMP_SUFFIX ".tmp.XXXXXX"

static int out_open(struct out_file *o, const char *path) {
	o->path			  = path;
	o->fd			  = -1;
	const size_t plen = strlen(path);
	o->tmp			  = malloc(plen + sizeof TMP_SUFFIX);
	if (!o->tmp)
		return BRS_ERR_NOMEM;
	memcpy(o->tmp, path, plen);
	memcpy(o->tmp + plen, TMP_SUFFIX, sizeof TMP_SUFFIX);
	o->fd = mkstemp(o->tmp);
	if (o->fd < 0) {
		free(o->tmp);
		o->tmp = NULL;
		return BRS_ERR_IO;
	}
	(void)fcntl(o->fd, F_SETFD, FD_CLOEXEC);
	return BRS_OK;
}

// rename the temporary file into place if rc is BRS_OK, else remove it; the final rc
static int out_close(struct out_file *o, int rc) {
	if (!o->tmp)
		return rc;
	if (rc == BRS_OK && fsync(o->fd) != 0)
		rc = BRS_ERR_IO;
	if (close(o->fd) != 0 && rc == BRS_OK)
		rc = BRS_ERR_IO;
	if (rc == BRS_OK && rename(o->tmp, o->path) != 0)
		rc = BRS_ERR_IO;
	if (rc != BRS_OK)
		unlink(o->tmp);
	free(o->tmp);
	o->tmp = NULL;
	o->fd  = -1;
	return rc;
}

// pass 1: the id and the size, as the id is the additional data of every chunk
static int hash_fd(const uint8_t master[BRS_KEY_BYTES], int in, uint8_t *buf, brs_id_t *id, uint64_t *size) {
	struct brs_blob_hasher_t h;
	int rc	 = brs_blob_hasher_init(&h, master);
	*size	 = 0;
	size_t n = CHUNK;
	while (rc == BRS_OK && n == CHUNK) {
		rc = read_full(in, buf, CHUNK, &n);
		if (rc == BRS_OK)
			rc = brs_blob_hasher_update(&h, buf, n);
		*size += n;
	}
	if (rc == BRS_OK)
		rc = brs_blob_hasher_final(&h, id);
	brs_wipe(&h, sizeof h);
	return rc;
}

// pass 2: encrypt in (size bytes, id) to out; BRS_ERR_IO if in is not what pass 1 read
static int encrypt_fd(const uint8_t master[BRS_KEY_BYTES], int in, int out, uint8_t *pt, uint8_t *ct, const brs_id_t *id, uint64_t size) {
	if (lseek(in, 0, SEEK_SET) != 0)
		return BRS_ERR_IO;
	struct stream s;
	struct brs_blob_hasher_t h;
	int rc = enc_init(&s, master, id, ct);
	if (rc == BRS_OK)
		rc = write_full(out, ct, HEADER_BYTES);
	if (rc == BRS_OK)
		rc = brs_blob_hasher_init(&h, master);

	uint64_t left = size;
	while (rc == BRS_OK) {
		const size_t want = (size_t)MIN(left, (uint64_t)CHUNK);
		size_t n		  = 0;
		rc				  = read_full(in, pt, want, &n);
		if (rc == BRS_OK && n != want)
			rc = BRS_ERR_IO; // the file got shorter
		if (rc == BRS_OK)
			rc = brs_blob_hasher_update(&h, pt, n);
		if (rc == BRS_OK)
			rc = enc_chunk(&s, pt, n, n == left, ct);
		if (rc == BRS_OK)
			rc = write_full(out, ct, n + CHUNK_OVERHEAD);
		left -= n;
		if (left == 0)
			break;
	}
	if (rc == BRS_OK) {
		size_t n = 0;
		rc		 = read_full(in, pt, 1, &n);
		if (rc == BRS_OK && n != 0)
			rc = BRS_ERR_IO; // the file got longer
	}
	if (rc == BRS_OK) {
		// the same size but other bytes: the chunks would carry a wrong id
		rc = hasher_check(&h, id);
		if (rc == BRS_ERR_CRYPTO)
			rc = BRS_ERR_IO;
	}
	brs_wipe(&s, sizeof s);
	brs_wipe(&h, sizeof h);
	return rc;
}

int brs_blob_encrypt_file(const uint8_t master[BRS_KEY_BYTES], const char *in_path, const char *out_path, brs_id_t *id, uint64_t *size) {
	if (!master || !in_path || !out_path || !id)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_crypto_init());
	int in;
	BRS_TRY(open_in(in_path, &in));
	uint8_t *buf	  = malloc(CHUNK + CT_CHUNK);
	struct out_file o = {0};
	uint64_t total	  = 0;
	int rc			  = buf ? BRS_OK : BRS_ERR_NOMEM;
	if (rc == BRS_OK)
		rc = hash_fd(master, in, buf, id, &total);
	if (rc == BRS_OK)
		rc = out_open(&o, out_path);
	if (rc == BRS_OK)
		rc = encrypt_fd(master, in, o.fd, buf, buf + CHUNK, id, total);
	rc = out_close(&o, rc);
	close(in);
	if (buf) {
		brs_wipe(buf, CHUNK);
		free(buf);
	}
	if (rc == BRS_OK && size)
		*size = total;
	return rc;
}

static int decrypt_fd(const uint8_t master[BRS_KEY_BYTES], const brs_id_t *id, int in, int out, uint8_t *pt, uint8_t *ct) {
	size_t n = 0;
	BRS_TRY(read_full(in, ct, HEADER_BYTES, &n));
	struct stream s;
	struct brs_blob_hasher_t h;
	int rc = dec_init(&s, master, id, ct, n);
	if (rc == BRS_OK)
		rc = brs_blob_hasher_init(&h, master);

	bool final = false;
	while (rc == BRS_OK && !final) {
		rc = read_full(in, ct, CT_CHUNK, &n);
		if (rc == BRS_OK && n == 0)
			rc = BRS_ERR_CRYPTO; // no FINAL chunk: truncated
		size_t m = 0;
		if (rc == BRS_OK)
			rc = dec_chunk(&s, ct, n, pt, &m, &final);
		if (rc == BRS_OK)
			rc = brs_blob_hasher_update(&h, pt, m);
		if (rc == BRS_OK)
			rc = write_full(out, pt, m);
	}
	if (rc == BRS_OK) {
		rc = read_full(in, ct, 1, &n);
		if (rc == BRS_OK && n != 0)
			rc = BRS_ERR_CRYPTO; // bytes after the FINAL chunk
	}
	if (rc == BRS_OK)
		rc = hasher_check(&h, id);
	brs_wipe(&s, sizeof s);
	brs_wipe(&h, sizeof h);
	return rc;
}

int brs_blob_decrypt_file(const uint8_t master[BRS_KEY_BYTES], const brs_id_t *id, const char *in_path, const char *out_path) {
	if (!master || !id || !in_path || !out_path)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_crypto_init());
	int in;
	BRS_TRY(open_in(in_path, &in));
	uint8_t *buf	  = malloc(CHUNK + CT_CHUNK);
	struct out_file o = {0};
	int rc			  = buf ? BRS_OK : BRS_ERR_NOMEM;
	if (rc == BRS_OK)
		rc = out_open(&o, out_path);
	if (rc == BRS_OK)
		rc = decrypt_fd(master, id, in, o.fd, buf, buf + CHUNK);
	rc = out_close(&o, rc);
	close(in);
	if (buf) {
		brs_wipe(buf, CHUNK);
		free(buf);
	}
	return rc;
}


/* =========================================================
 * the recovery key
 * ========================================================= */

#define RECOVERY_CHECK 2
#define RECOVERY_BYTES (BRS_KEY_BYTES + RECOVERY_CHECK)
#define RECOVERY_SYMBOLS ((RECOVERY_BYTES * 8 + 4) / 5)
#define RECOVERY_GROUP 5
#define RECOVERY_PAD_BITS (RECOVERY_SYMBOLS * 5 - RECOVERY_BYTES * 8)

_Static_assert(RECOVERY_SYMBOLS == 55 && RECOVERY_PAD_BITS == 3, "recovery key layout");
_Static_assert(BRS_RECOVERY_LEN == RECOVERY_SYMBOLS + RECOVERY_SYMBOLS / RECOVERY_GROUP - 1, "recovery key length");

static const char CROCKFORD[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

// the check bytes: a typo in a written-down key is caught before the key is tried
static int recovery_check(const uint8_t key[BRS_KEY_BYTES], uint8_t check[RECOVERY_CHECK]) {
	uint8_t hash[crypto_generichash_BYTES];
	if (crypto_generichash(hash, sizeof hash, key, BRS_KEY_BYTES, NULL, 0) != 0)
		return BRS_ERR_CRYPTO;
	memcpy(check, hash, RECOVERY_CHECK);
	brs_wipe(hash, sizeof hash);
	return BRS_OK;
}

int brs_recovery_encode(const uint8_t key[BRS_KEY_BYTES], brs_buf_t *out) {
	if (!key || !out)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_crypto_init());
	BRS_TRY(brs_buf_reserve(out, BRS_RECOVERY_LEN));
	uint8_t raw[RECOVERY_BYTES];
	memcpy(raw, key, BRS_KEY_BYTES);
	int rc = recovery_check(key, raw + BRS_KEY_BYTES);
	if (rc == BRS_OK) {
		// big-endian bit order; the last symbol is padded with zero bits
		uint32_t acc  = 0;
		unsigned bits = 0;
		size_t i	  = 0;
		for (size_t sym = 0; sym < RECOVERY_SYMBOLS; sym++) {
			if (sym > 0 && sym % RECOVERY_GROUP == 0)
				out->data[out->len++] = '-';
			if (bits < 5) {
				acc = (acc << 8) | (i < RECOVERY_BYTES ? raw[i++] : 0);
				bits += 8;
			}
			bits -= 5;
			out->data[out->len++] = (uint8_t)CROCKFORD[(acc >> bits) & 31];
			acc &= (1u << bits) - 1;
		}
		rc = brs_buf_cstr(out);
	}
	brs_wipe(raw, sizeof raw);
	return rc;
}

// the value of a Crockford base32 character, -1 if it is not one
static int crockford_value(unsigned char c) {
	if (c >= 'a' && c <= 'z')
		c = (unsigned char)(c - 'a' + 'A');
	switch (c) {
	case 'O':
		return 0;
	case 'I':
	case 'L':
		return 1;
	}
	for (int v = 0; v < 32; v++)
		if (CROCKFORD[v] == c)
			return v;
	return -1;
}

int brs_recovery_decode(const char *text, uint8_t key[BRS_KEY_BYTES]) {
	if (!text || !key)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_crypto_init());
	uint8_t raw[RECOVERY_BYTES];
	uint32_t acc  = 0;
	unsigned bits = 0;
	size_t syms = 0, n = 0;
	int rc = BRS_OK;
	for (const char *p = text; *p && rc == BRS_OK; p++) {
		const unsigned char c = (unsigned char)*p;
		if (c == '-' || c == ' ' || c == '\t' || c == '\n' || c == '\r')
			continue;
		const int v = crockford_value(c);
		if (v < 0 || syms == RECOVERY_SYMBOLS) {
			rc = BRS_ERR_INVALID;
			break;
		}
		syms++;
		acc = (acc << 5) | (uint32_t)v;
		bits += 5;
		if (bits >= 8 && n < RECOVERY_BYTES) {
			bits -= 8;
			raw[n++] = (uint8_t)(acc >> bits);
			acc &= (1u << bits) - 1;
		}
	}
	// what is left in acc are the padding bits of the last symbol
	if (rc == BRS_OK && (syms != RECOVERY_SYMBOLS || n != RECOVERY_BYTES || bits != RECOVERY_PAD_BITS || acc != 0))
		rc = BRS_ERR_INVALID;
	uint8_t check[RECOVERY_CHECK];
	if (rc == BRS_OK)
		rc = recovery_check(raw, check);
	if (rc == BRS_OK && sodium_memcmp(check, raw + BRS_KEY_BYTES, RECOVERY_CHECK) != 0)
		rc = BRS_ERR_INVALID;
	if (rc == BRS_OK)
		memcpy(key, raw, BRS_KEY_BYTES);
	brs_wipe(raw, sizeof raw);
	brs_wipe(&acc, sizeof acc);
	return rc;
}
