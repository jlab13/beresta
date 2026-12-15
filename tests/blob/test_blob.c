#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include <sodium.h>

#include "blob/blob.h"
#include "test.h"


/* =========================================================
 * helpers
 * ========================================================= */

#define CHUNK 65536
#define HEADER 33
#define OVERHEAD 17
#define CT_CHUNK (CHUNK + OVERHEAD)

static uint64_t seed, rng;
static char tmpdir[512], curdir[600];

static void fill_random(uint8_t *p, size_t len) {
	for (size_t i = 0; i < len; i++)
		p[i] = (uint8_t)(test_rand(&rng) >> 56);
}

static uint8_t *random_data(size_t len) {
	uint8_t *p = malloc(len ? len : 1);
	if (p)
		fill_random(p, len);
	return p;
}

static void test_key(uint8_t key[BRS_KEY_BYTES]) { fill_random(key, BRS_KEY_BYTES); }

// the subkey straight from libsodium, so the tests pin the KDF context and the subkey ids
static void subkey(const uint8_t master[BRS_KEY_BYTES], uint64_t id, uint8_t out[BRS_KEY_BYTES]) {
	crypto_kdf_derive_from_key(out, BRS_KEY_BYTES, id, "beresta1", master);
}

// every test with files gets its own directory, so a failed one does not disturb the next
static void use_dir(const char *name) {
	snprintf(curdir, sizeof curdir, "%s/%s", tmpdir, name);
	mkdir(curdir, 0700);
}

static void tmp_path(char out[700], const char *name) { snprintf(out, 700, "%s/%s", curdir, name); }

static int write_file(const char *path, const void *data, size_t len) {
	FILE *f = fopen(path, "wb");
	if (!f)
		return -1;
	const size_t n = len ? fwrite(data, 1, len, f) : 0;
	return fclose(f) == 0 && n == len ? 0 : -1;
}

static int read_file(const char *path, brs_buf_t *out) {
	FILE *f = fopen(path, "rb");
	if (!f)
		return -1;
	uint8_t buf[8192];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0)
		if (brs_buf_append(out, buf, n) < 0) {
			fclose(f);
			return -1;
		}
	fclose(f);
	return 0;
}

static bool file_exists(const char *path) {
	struct stat st;
	return stat(path, &st) == 0;
}

// files in the test's directory, and whether one of them is a temporary file of the blob module
static int dir_count(bool *has_tmp) {
	DIR *d = opendir(curdir);
	if (!d)
		return -1;
	int n	 = 0;
	*has_tmp = false;
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
			continue;
		n++;
		if (strstr(e->d_name, ".tmp."))
			*has_tmp = true;
	}
	closedir(d);
	return n;
}

// remove dir with its files and the files of its subdirectories
static void remove_tree(const char *dir, int depth) {
	DIR *d = opendir(dir);
	if (!d)
		return;
	struct dirent *e;
	char p[800];
	while ((e = readdir(d)) != NULL) {
		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
			continue;
		snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
		if (unlink(p) != 0 && depth > 0)
			remove_tree(p, depth - 1);
	}
	closedir(d);
	rmdir(dir);
}

// a blob made by hand from docs/format.md with libsodium alone: chunk sizes, tags, the
// additional data and the header fields are the test's choice
struct forge_chunk {
	size_t len;
	unsigned char tag;
};

static int forge(const uint8_t master[BRS_KEY_BYTES], const brs_id_t *ad, uint8_t version, uint32_t chunk, const uint8_t *pt,
		const struct forge_chunk *chunks, size_t n, brs_buf_t *out) {
	uint8_t key[BRS_KEY_BYTES];
	subkey(master, BRS_SUBKEY_BLOB, key);
	crypto_secretstream_xchacha20poly1305_state st;
	uint8_t ss[crypto_secretstream_xchacha20poly1305_HEADERBYTES];
	crypto_secretstream_xchacha20poly1305_init_push(&st, ss, key);
	BRS_TRY(brs_buf_append(out, "BRSB", 4));
	BRS_TRY(brs_buf_put_u8(out, version));
	BRS_TRY(brs_buf_put_u32le(out, chunk));
	BRS_TRY(brs_buf_append(out, ss, sizeof ss));
	for (size_t i = 0; i < n; i++) {
		BRS_TRY(brs_buf_reserve(out, chunks[i].len + OVERHEAD));
		crypto_secretstream_xchacha20poly1305_push(&st, out->data + out->len, NULL, pt, chunks[i].len, ad->b, sizeof ad->b, chunks[i].tag);
		out->len += chunks[i].len + OVERHEAD;
		pt += chunks[i].len;
	}
	return BRS_OK;
}

#define PREFIX "prefix"

// decrypt into a buffer that already holds PREFIX: a failure must leave exactly that
static int decrypt_keeps(const uint8_t master[BRS_KEY_BYTES], const brs_id_t *id, const void *data, size_t len) {
	brs_buf_t out = BRS_BUF_INIT;
	if (brs_buf_append(&out, PREFIX, strlen(PREFIX)) < 0)
		return BRS_ERR_NOMEM;
	int rc = brs_blob_decrypt(master, id, data, len, &out);
	if (rc < 0 && (out.len != strlen(PREFIX) || memcmp(out.data, PREFIX, out.len) != 0))
		rc = 1000; // output left behind: no error code matches it
	brs_buf_free(&out);
	return rc;
}


/* =========================================================
 * blob id
 * ========================================================= */

TEST(id_definition) {
	uint8_t master[BRS_KEY_BYTES], key[BRS_KEY_BYTES];
	test_key(master);
	subkey(master, BRS_SUBKEY_BLOB_ID, key);
	const size_t len = 3 * CHUNK + 77;
	uint8_t *data	 = random_data(len);
	CHECK(data);

	// a keyed BLAKE2b of 16 bytes
	uint8_t want[16];
	crypto_generichash(want, sizeof want, data, len, key, sizeof key);
	brs_id_t id;
	CHECK_OK(brs_blob_id(master, data, len, &id));
	CHECK(memcmp(id.b, want, 16) == 0);

	// streaming in uneven pieces, the hasher moved to another alignment midway
	uint8_t *raw = malloc(sizeof(struct brs_blob_hasher_t) + 64);
	CHECK(raw);
	struct brs_blob_hasher_t h;
	CHECK_OK(brs_blob_hasher_init(&h, master));
	size_t pos = 0, piece = 1;
	while (pos < len / 2) {
		const size_t n = MIN(piece, len / 2 - pos);
		CHECK_OK(brs_blob_hasher_update(&h, data + pos, n));
		pos += n;
		piece = piece * 3 + 1;
	}
	struct brs_blob_hasher_t *moved = (struct brs_blob_hasher_t *)(void *)(raw + 8);
	memcpy(moved, &h, sizeof h);
	CHECK_OK(brs_blob_hasher_update(moved, data + pos, 1000));
	struct brs_blob_hasher_t *again = (struct brs_blob_hasher_t *)(void *)(raw + 37);
	memmove(again, moved, sizeof h);
	CHECK_OK(brs_blob_hasher_update(again, data + pos + 1000, len - pos - 1000));
	brs_id_t streamed;
	CHECK_OK(brs_blob_hasher_final(again, &streamed));
	CHECK(brs_id_eq(&id, &streamed));
	// used up
	CHECK_EQ_INT(brs_blob_hasher_update(again, data, 1), BRS_ERR_STATE);
	CHECK_EQ_INT(brs_blob_hasher_final(again, &streamed), BRS_ERR_STATE);

	// another library names the same file differently
	uint8_t other[BRS_KEY_BYTES];
	test_key(other);
	brs_id_t id2;
	CHECK_OK(brs_blob_id(other, data, len, &id2));
	CHECK(!brs_id_eq(&id, &id2));
	CHECK_EQ_INT(brs_blob_id(master, NULL, 1, &id2), BRS_ERR_INVALID);
	CHECK_OK(brs_blob_id(master, NULL, 0, &id2));

	free(raw);
	free(data);
}


/* =========================================================
 * in memory
 * ========================================================= */

static const size_t SIZES[] = {0, 1, CHUNK - 1, CHUNK, CHUNK + 1, 16 * CHUNK + 4321};

TEST(header_layout) {
	uint8_t master[BRS_KEY_BYTES];
	test_key(master);
	brs_buf_t ct = BRS_BUF_INIT;
	brs_id_t id;
	CHECK_OK(brs_blob_encrypt(master, "abc", 3, &id, &ct));
	CHECK_EQ_INT(ct.len, HEADER + 3 + OVERHEAD);
	CHECK(memcmp(ct.data, "BRSB\x01\x00\x00\x01\x00", 9) == 0);
	brs_buf_free(&ct);

	CHECK_EQ_U64(brs_blob_encrypted_size(0), HEADER + OVERHEAD);
	CHECK_EQ_U64(brs_blob_encrypted_size(1), HEADER + 1 + OVERHEAD);
	CHECK_EQ_U64(brs_blob_encrypted_size(CHUNK), HEADER + CHUNK + OVERHEAD);
	CHECK_EQ_U64(brs_blob_encrypted_size(CHUNK + 1), HEADER + CHUNK + 1 + 2 * OVERHEAD);
	CHECK_EQ_U64(brs_blob_encrypted_size(2 * CHUNK), HEADER + 2 * CHUNK + 2 * OVERHEAD);
	CHECK_EQ_U64(brs_blob_encrypted_size(UINT64_MAX - 10), UINT64_MAX);
}

TEST(roundtrip_memory) {
	uint8_t master[BRS_KEY_BYTES];
	test_key(master);
	for (size_t i = 0; i < BRS_ARRAY_SIZE(SIZES); i++) {
		const size_t len = SIZES[i];
		uint8_t *data	 = random_data(len);
		CHECK(data);
		brs_buf_t ct = BRS_BUF_INIT, pt = BRS_BUF_INIT;
		brs_id_t id, want;
		CHECK_OK(brs_blob_id(master, data, len, &want));
		CHECK_OK(brs_buf_append(&ct, "x", 1)); // appends
		CHECK_OK(brs_blob_encrypt(master, data, len, &id, &ct));
		CHECK(brs_id_eq(&id, &want));
		CHECK_EQ_U64(ct.len - 1, brs_blob_encrypted_size(len));
		CHECK_OK(brs_buf_append(&pt, PREFIX, strlen(PREFIX)));
		CHECK_OK(brs_blob_decrypt(master, &id, ct.data + 1, ct.len - 1, &pt));
		CHECK_EQ_INT(pt.len, strlen(PREFIX) + len);
		CHECK(memcmp(pt.data, PREFIX, strlen(PREFIX)) == 0);
		CHECK(len == 0 || memcmp(pt.data + strlen(PREFIX), data, len) == 0);
		brs_buf_free(&ct);
		brs_buf_free(&pt);
		free(data);
	}
}

TEST(same_plaintext_same_id) {
	uint8_t master[BRS_KEY_BYTES];
	test_key(master);
	uint8_t *data = random_data(CHUNK + 5);
	CHECK(data);
	brs_buf_t a = BRS_BUF_INIT, b = BRS_BUF_INIT, pt = BRS_BUF_INIT;
	brs_id_t ida, idb;
	CHECK_OK(brs_blob_encrypt(master, data, CHUNK + 5, &ida, &a));
	CHECK_OK(brs_blob_encrypt(master, data, CHUNK + 5, &idb, &b));
	CHECK(brs_id_eq(&ida, &idb));
	CHECK_EQ_INT(a.len, b.len);
	CHECK(memcmp(a.data, b.data, a.len) != 0);
	CHECK(memcmp(a.data + 9, b.data + 9, 24) != 0); // a fresh secretstream header
	CHECK_OK(brs_blob_decrypt(master, &ida, b.data, b.len, &pt));
	CHECK_EQ_INT(pt.len, CHUNK + 5);
	brs_buf_free(&a);
	brs_buf_free(&b);
	brs_buf_free(&pt);
	free(data);
}

TEST(tamper_header) {
	uint8_t master[BRS_KEY_BYTES];
	test_key(master);
	uint8_t *data = random_data(1000);
	CHECK(data);
	brs_buf_t ct = BRS_BUF_INIT;
	brs_id_t id;
	CHECK_OK(brs_blob_encrypt(master, data, 1000, &id, &ct));
	for (size_t i = 0; i < HEADER; i++) {
		for (int bit = 0; bit < 8; bit++) {
			ct.data[i] ^= (uint8_t)(1u << bit);
			const int rc   = decrypt_keeps(master, &id, ct.data, ct.len);
			const int want = i < 4 ? BRS_ERR_CORRUPT : i == 4 ? BRS_ERR_VERSION : i < 9 ? BRS_ERR_CORRUPT : BRS_ERR_CRYPTO;
			ct.data[i] ^= (uint8_t)(1u << bit);
			if (rc != want)
				TEST_FAIL_("header byte %zu bit %d: %d != %d", i, bit, rc, want);
		}
	}
	CHECK_OK(decrypt_keeps(master, &id, ct.data, ct.len));
	brs_buf_free(&ct);
	free(data);
}

TEST(tamper_chunks) {
	uint8_t master[BRS_KEY_BYTES];
	test_key(master);
	const size_t len = 2 * CHUNK + 1000;
	uint8_t *data	 = random_data(len);
	CHECK(data);
	brs_buf_t ct = BRS_BUF_INIT, mod = BRS_BUF_INIT;
	brs_id_t id;
	CHECK_OK(brs_blob_encrypt(master, data, len, &id, &ct));
	CHECK_EQ_INT(ct.len, HEADER + 2 * CT_CHUNK + 1000 + OVERHEAD);
	CHECK_OK(decrypt_keeps(master, &id, ct.data, ct.len));

	// a flipped byte: the encrypted tag byte, the ciphertext, the MAC of each chunk
	const size_t flips[] = {HEADER, HEADER + 1, HEADER + 500, HEADER + CT_CHUNK - 1, HEADER + CT_CHUNK, HEADER + CT_CHUNK + 30000,
			HEADER + 2 * CT_CHUNK - 16, HEADER + 2 * CT_CHUNK, HEADER + 2 * CT_CHUNK + 999, ct.len - 1};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(flips); i++) {
		ct.data[flips[i]] ^= 0x20;
		const int rc = decrypt_keeps(master, &id, ct.data, ct.len);
		ct.data[flips[i]] ^= 0x20;
		if (rc != BRS_ERR_CRYPTO)
			TEST_FAIL_("flip at %zu: %d", flips[i], rc);
	}

	// truncated at a chunk boundary (no FINAL chunk) or inside a chunk
	const size_t cuts[] = {HEADER, HEADER + 1, HEADER + OVERHEAD, HEADER + CT_CHUNK, HEADER + CT_CHUNK + 1, HEADER + 2 * CT_CHUNK - 1,
			HEADER + 2 * CT_CHUNK, HEADER + 2 * CT_CHUNK + 1, ct.len - 1};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(cuts); i++) {
		const int rc = decrypt_keeps(master, &id, ct.data, cuts[i]);
		if (rc != BRS_ERR_CRYPTO)
			TEST_FAIL_("cut at %zu: %d", cuts[i], rc);
	}
	// truncated inside the header: not a blob
	const size_t short_cuts[] = {0, 3, 4, 5, 8, 9, HEADER - 1};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(short_cuts); i++) {
		const int rc = decrypt_keeps(master, &id, ct.data, short_cuts[i]);
		if (rc != BRS_ERR_CORRUPT)
			TEST_FAIL_("cut at %zu: %d", short_cuts[i], rc);
	}

	// bytes after the FINAL chunk: one, a MAC's worth, the last chunk again, the whole blob
	const size_t last = HEADER + 2 * CT_CHUNK;
	const struct {
		const uint8_t *p;
		size_t len;
	} tails[] = {
			{(const uint8_t *)"\0", 1			 },
			   {ct.data + 5,		   17			},
			 {ct.data + last,		 ct.len - last},
			 {ct.data,				 ct.len		  }
	  };
	for (size_t i = 0; i < BRS_ARRAY_SIZE(tails); i++) {
		brs_buf_reset(&mod);
		CHECK_OK(brs_buf_append(&mod, ct.data, ct.len));
		CHECK_OK(brs_buf_append(&mod, tails[i].p, tails[i].len));
		const int rc = decrypt_keeps(master, &id, mod.data, mod.len);
		if (rc != BRS_ERR_CRYPTO)
			TEST_FAIL_("tail %zu: %d", i, rc);
	}

	// chunks reordered or dropped
	brs_buf_reset(&mod);
	CHECK_OK(brs_buf_append(&mod, ct.data, HEADER));
	CHECK_OK(brs_buf_append(&mod, ct.data + HEADER + CT_CHUNK, CT_CHUNK));
	CHECK_OK(brs_buf_append(&mod, ct.data + HEADER, CT_CHUNK));
	CHECK_OK(brs_buf_append(&mod, ct.data + last, ct.len - last));
	CHECK_EQ_INT(decrypt_keeps(master, &id, mod.data, mod.len), BRS_ERR_CRYPTO);
	brs_buf_reset(&mod);
	CHECK_OK(brs_buf_append(&mod, ct.data, HEADER + CT_CHUNK));
	CHECK_OK(brs_buf_append(&mod, ct.data + last, ct.len - last));
	CHECK_EQ_INT(decrypt_keeps(master, &id, mod.data, mod.len), BRS_ERR_CRYPTO);

	brs_buf_free(&ct);
	brs_buf_free(&mod);
	free(data);
}

TEST(swap_between_blobs) {
	uint8_t master[BRS_KEY_BYTES];
	test_key(master);
	const size_t len = 3 * CHUNK;
	uint8_t *a = random_data(len), *b = random_data(len);
	CHECK(a && b);
	brs_buf_t ca = BRS_BUF_INIT, cb = BRS_BUF_INIT, ca2 = BRS_BUF_INIT, mod = BRS_BUF_INIT;
	brs_id_t ida, idb, ida2;
	CHECK_OK(brs_blob_encrypt(master, a, len, &ida, &ca));
	CHECK_OK(brs_blob_encrypt(master, b, len, &idb, &cb));
	CHECK_OK(brs_blob_encrypt(master, a, len, &ida2, &ca2)); // the same plaintext, the same id
	CHECK(brs_id_eq(&ida, &ida2));

	const brs_buf_t *others[] = {&cb, &ca2};
	for (size_t o = 0; o < BRS_ARRAY_SIZE(others); o++) {
		// one chunk of the other blob
		for (size_t c = 0; c < 3; c++) {
			brs_buf_reset(&mod);
			CHECK_OK(brs_buf_append(&mod, ca.data, ca.len));
			memcpy(mod.data + HEADER + c * CT_CHUNK, others[o]->data + HEADER + c * CT_CHUNK, CT_CHUNK);
			CHECK_EQ_INT(decrypt_keeps(master, &ida, mod.data, mod.len), BRS_ERR_CRYPTO);
		}
		// the other blob's header with our chunks
		brs_buf_reset(&mod);
		CHECK_OK(brs_buf_append(&mod, ca.data, ca.len));
		memcpy(mod.data, others[o]->data, HEADER);
		CHECK_EQ_INT(decrypt_keeps(master, &ida, mod.data, mod.len), BRS_ERR_CRYPTO);
	}
	CHECK_OK(decrypt_keeps(master, &ida, ca2.data, ca2.len));

	brs_buf_free(&ca);
	brs_buf_free(&cb);
	brs_buf_free(&ca2);
	brs_buf_free(&mod);
	free(a);
	free(b);
}

TEST(wrong_id_key_library) {
	uint8_t master[BRS_KEY_BYTES], other[BRS_KEY_BYTES];
	test_key(master);
	test_key(other);
	uint8_t *data = random_data(CHUNK + 10);
	CHECK(data);
	brs_buf_t ct = BRS_BUF_INIT, theirs = BRS_BUF_INIT;
	brs_id_t id, wrong, zero = {{0}}, their_id;
	CHECK_OK(brs_blob_encrypt(master, data, CHUNK + 10, &id, &ct));

	CHECK_OK(brs_blob_id(master, data, CHUNK + 9, &wrong));
	CHECK_EQ_INT(decrypt_keeps(master, &wrong, ct.data, ct.len), BRS_ERR_CRYPTO);
	CHECK_EQ_INT(decrypt_keeps(master, &zero, ct.data, ct.len), BRS_ERR_CRYPTO);
	wrong = id;
	wrong.b[15] ^= 1;
	CHECK_EQ_INT(decrypt_keeps(master, &wrong, ct.data, ct.len), BRS_ERR_CRYPTO);

	// the wrong key
	CHECK_EQ_INT(decrypt_keeps(other, &id, ct.data, ct.len), BRS_ERR_CRYPTO);

	// a blob of another library (another master key), with its id or with ours
	CHECK_OK(brs_blob_encrypt(other, data, CHUNK + 10, &their_id, &theirs));
	CHECK(!brs_id_eq(&id, &their_id));
	CHECK_EQ_INT(decrypt_keeps(master, &their_id, theirs.data, theirs.len), BRS_ERR_CRYPTO);
	CHECK_EQ_INT(decrypt_keeps(master, &id, theirs.data, theirs.len), BRS_ERR_CRYPTO);
	CHECK_OK(decrypt_keeps(other, &their_id, theirs.data, theirs.len));

	brs_buf_free(&ct);
	brs_buf_free(&theirs);
	free(data);
}

TEST(forged) {
	uint8_t master[BRS_KEY_BYTES];
	test_key(master);
	const size_t len = 2 * CHUNK;
	uint8_t *data	 = random_data(len);
	CHECK(data);
	brs_id_t id, other_id;
	CHECK_OK(brs_blob_id(master, data, CHUNK + 10, &id));
	CHECK_OK(brs_blob_id(master, data + 1, CHUNK + 10, &other_id));
	brs_buf_t ct = BRS_BUF_INIT, pt = BRS_BUF_INIT;
	const unsigned char M = crypto_secretstream_xchacha20poly1305_TAG_MESSAGE, F = crypto_secretstream_xchacha20poly1305_TAG_FINAL;

	// the format as documented decrypts
	const struct forge_chunk good[] = {
			{CHUNK, M},
			   {10,	   F}
	  };
	CHECK_OK(forge(master, &id, 1, CHUNK, data, good, 2, &ct));
	CHECK_OK(brs_blob_decrypt(master, &id, ct.data, ct.len, &pt));
	CHECK_EQ_INT(pt.len, CHUNK + 10);
	CHECK(memcmp(pt.data, data, pt.len) == 0);

	// chunks bound to an id that does not name the plaintext
	brs_buf_reset(&ct);
	CHECK_OK(forge(master, &other_id, 1, CHUNK, data, good, 2, &ct));
	CHECK_EQ_INT(decrypt_keeps(master, &other_id, ct.data, ct.len), BRS_ERR_CRYPTO);

	const struct {
		struct forge_chunk c[3];
		size_t n;
		uint8_t version;
		uint32_t chunk;
		int want;
	} cases[] = {
			{{{CHUNK, M}, {10, M}},												  2, 1, CHUNK, BRS_ERR_CRYPTO }, // no FINAL tag
			{{{10, M}},															  1, 1, CHUNK, BRS_ERR_CRYPTO }, // no FINAL tag
			{{{CHUNK, F}, {10, F}},												  2, 1, CHUNK, BRS_ERR_CRYPTO }, // a chunk after FINAL
			{{{CHUNK, F}, {0, M}},												  2, 1, CHUNK, BRS_ERR_CRYPTO }, // a chunk after FINAL
			{{{5, M}, {5, F}},													  2, 1, CHUNK, BRS_ERR_CRYPTO }, // a short chunk before the last
			{{{CHUNK, crypto_secretstream_xchacha20poly1305_TAG_PUSH}, {10, F}},  2, 1, CHUNK, BRS_ERR_CRYPTO },
			{{{CHUNK, M}, {10, crypto_secretstream_xchacha20poly1305_TAG_REKEY}}, 2, 1, CHUNK, BRS_ERR_CRYPTO },
			{{{1024, M}, {10, F}},												  2, 1, 1024,  BRS_ERR_CORRUPT}, // another chunk size
			{{{CHUNK, M}, {10, F}},												  2, 2, CHUNK, BRS_ERR_VERSION}, // a newer format
			{{{CHUNK, M}, {10, F}},												  2, 0, CHUNK, BRS_ERR_VERSION},
	};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(cases); i++) {
		brs_buf_reset(&ct);
		CHECK_OK(forge(master, &id, cases[i].version, cases[i].chunk, data, cases[i].c, cases[i].n, &ct));
		const int rc = decrypt_keeps(master, &id, ct.data, ct.len);
		if (rc != cases[i].want)
			TEST_FAIL_("case %zu: %d != %d", i, rc, cases[i].want);
	}

	use_dir("forged");
	// a FINAL chunk whose plaintext the id names, then one more chunk: only the check for
	// bytes after FINAL catches it, in memory and in a file
	brs_id_t first;
	CHECK_OK(brs_blob_id(master, data, CHUNK, &first));
	const struct forge_chunk extra[] = {
			{CHUNK, F},
			   {10,	   M}
	  };
	brs_buf_reset(&ct);
	CHECK_OK(forge(master, &first, 1, CHUNK, data, extra, 1, &ct));
	CHECK_OK(decrypt_keeps(master, &first, ct.data, ct.len));
	for (size_t n = 1; n <= 2; n++) {
		brs_buf_reset(&ct);
		CHECK_OK(forge(master, &first, 1, CHUNK, data, extra, n, &ct));
		if (n == 1)
			CHECK_OK(brs_buf_append(&ct, "x", 1));
		CHECK_EQ_INT(decrypt_keeps(master, &first, ct.data, ct.len), BRS_ERR_CRYPTO);
		char in[700], out[700];
		tmp_path(in, "forged");
		tmp_path(out, "forged.out");
		CHECK(write_file(in, ct.data, ct.len) == 0);
		CHECK_EQ_INT(brs_blob_decrypt_file(master, &first, in, out), BRS_ERR_CRYPTO);
		CHECK(!file_exists(out));
		unlink(in);
	}

	brs_buf_free(&ct);
	brs_buf_free(&pt);
	free(data);
}

TEST(appended_after_full_final) {
	use_dir("appended");
	// the last chunk is full, so appended bytes form a chunk of their own
	uint8_t master[BRS_KEY_BYTES];
	test_key(master);
	const size_t len = 2 * CHUNK;
	uint8_t *data	 = random_data(len);
	CHECK(data);
	brs_buf_t ct = BRS_BUF_INIT;
	brs_id_t id;
	CHECK_OK(brs_blob_encrypt(master, data, len, &id, &ct));
	CHECK_EQ_INT(ct.len, HEADER + 2 * CT_CHUNK);
	const size_t tails[] = {1, OVERHEAD, CT_CHUNK};
	char in[700], out[700];
	tmp_path(in, "appended");
	tmp_path(out, "appended.out");
	for (size_t i = 0; i < BRS_ARRAY_SIZE(tails); i++) {
		brs_buf_t mod = BRS_BUF_INIT;
		CHECK_OK(brs_buf_append(&mod, ct.data, ct.len));
		CHECK_OK(brs_buf_append(&mod, ct.data + HEADER, tails[i]));
		CHECK_EQ_INT(decrypt_keeps(master, &id, mod.data, mod.len), BRS_ERR_CRYPTO);
		CHECK(write_file(in, mod.data, mod.len) == 0);
		CHECK_EQ_INT(brs_blob_decrypt_file(master, &id, in, out), BRS_ERR_CRYPTO);
		CHECK(!file_exists(out));
		brs_buf_free(&mod);
	}
	unlink(in);
	brs_buf_free(&ct);
	free(data);
}

TEST(bad_arguments) {
	uint8_t master[BRS_KEY_BYTES] = {0};
	brs_buf_t out				  = BRS_BUF_INIT;
	brs_id_t id					  = {{0}};
	CHECK_EQ_INT(brs_blob_encrypt(NULL, "a", 1, &id, &out), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_blob_encrypt(master, NULL, 1, &id, &out), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_blob_encrypt(master, "a", 1, NULL, &out), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_blob_decrypt(master, &id, NULL, 1, &out), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_blob_decrypt(master, NULL, "a", 1, &out), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_blob_decrypt(master, &id, NULL, 0, &out), BRS_ERR_CORRUPT);
	CHECK_EQ_INT(brs_blob_encrypt_file(master, NULL, "x", &id, NULL), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_blob_decrypt_file(master, &id, "x", NULL), BRS_ERR_INVALID);
	// an empty blob from a NULL pointer
	CHECK_OK(brs_blob_encrypt(master, NULL, 0, &id, &out));
	CHECK_EQ_INT(out.len, HEADER + OVERHEAD);
	brs_buf_free(&out);
}


/* =========================================================
 * files
 * ========================================================= */

TEST(roundtrip_files) {
	use_dir("roundtrip");
	uint8_t master[BRS_KEY_BYTES];
	test_key(master);
	char plain[700], enc[700], dec[700], enc2[700];
	tmp_path(plain, "plain");
	tmp_path(enc, "enc");
	tmp_path(dec, "dec");
	tmp_path(enc2, "enc2");
	for (size_t i = 0; i < BRS_ARRAY_SIZE(SIZES); i++) {
		const size_t len = SIZES[i];
		uint8_t *data	 = random_data(len);
		CHECK(data);
		CHECK(write_file(plain, data, len) == 0);
		brs_id_t id, want;
		uint64_t size = 12345;
		CHECK_OK(brs_blob_id(master, data, len, &want));
		CHECK_OK(brs_blob_encrypt_file(master, plain, enc, &id, &size));
		CHECK(brs_id_eq(&id, &want));
		CHECK_EQ_U64(size, len);

		// the file decrypts in memory and through a file
		brs_buf_t ct = BRS_BUF_INIT, pt = BRS_BUF_INIT;
		CHECK(read_file(enc, &ct) == 0);
		CHECK_EQ_U64(ct.len, brs_blob_encrypted_size(len));
		CHECK_OK(brs_blob_decrypt(master, &id, ct.data, ct.len, &pt));
		CHECK_EQ_INT(pt.len, len);
		CHECK(len == 0 || memcmp(pt.data, data, len) == 0);
		CHECK_OK(brs_blob_decrypt_file(master, &id, enc, dec));
		brs_buf_reset(&pt);
		CHECK(read_file(dec, &pt) == 0);
		CHECK_EQ_INT(pt.len, len);
		CHECK(len == 0 || memcmp(pt.data, data, len) == 0);

		// a blob encrypted in memory decrypts through a file, over an existing output
		brs_buf_reset(&ct);
		CHECK_OK(brs_blob_encrypt(master, data, len, &id, &ct));
		CHECK(write_file(enc2, ct.data, ct.len) == 0);
		CHECK_OK(brs_blob_decrypt_file(master, &id, enc2, dec));
		brs_buf_reset(&pt);
		CHECK(read_file(dec, &pt) == 0);
		CHECK_EQ_INT(pt.len, len);
		CHECK(len == 0 || memcmp(pt.data, data, len) == 0);

		bool has_tmp;
		CHECK_EQ_INT(dir_count(&has_tmp), 4);
		CHECK(!has_tmp);
		brs_buf_free(&ct);
		brs_buf_free(&pt);
		free(data);
	}
	unlink(plain);
	unlink(enc);
	unlink(dec);
	unlink(enc2);
}

TEST(file_failures) {
	use_dir("failures");
	uint8_t master[BRS_KEY_BYTES], other[BRS_KEY_BYTES];
	test_key(master);
	test_key(other);
	char plain[700], enc[700], bad[700], dec[700], old[700], nodir[700];
	tmp_path(plain, "plain");
	tmp_path(enc, "enc");
	tmp_path(bad, "bad");
	tmp_path(dec, "dec");
	tmp_path(old, "old");
	tmp_path(nodir, "no/such/dir");
	const size_t len = 3 * CHUNK + 99;
	uint8_t *data	 = random_data(len);
	CHECK(data);
	CHECK(write_file(plain, data, len) == 0);
	brs_id_t id, wrong;
	CHECK_OK(brs_blob_encrypt_file(master, plain, enc, &id, NULL));
	CHECK_OK(brs_blob_id(master, "x", 1, &wrong));
	brs_buf_t ct = BRS_BUF_INIT, got = BRS_BUF_INIT;
	CHECK(read_file(enc, &ct) == 0);
	CHECK(write_file(old, "old content", 11) == 0);
	bool has_tmp;
	CHECK_EQ_INT(dir_count(&has_tmp), 3);

	// every failure leaves no output and no temporary file: tampered, truncated, extended, not
	// a blob, a wrong id or key
	const struct {
		size_t cut;	 // length of the file written
		size_t flip; // byte flipped, or SIZE_MAX
		const brs_id_t *id;
		const uint8_t *key;
		int want;
	} cases[] = {
			{ct.len,					 HEADER + CT_CHUNK + 7, &id,	master, BRS_ERR_CRYPTO },
			{ct.len,					 ct.len - 1,			&id,	master, BRS_ERR_CRYPTO },
			{ct.len,					 2,						&id,	master, BRS_ERR_CORRUPT},
			{ct.len,					 4,						&id,	master, BRS_ERR_VERSION},
			{HEADER + 2 * CT_CHUNK,		 SIZE_MAX,				&id,	master, BRS_ERR_CRYPTO },
			{HEADER + 2 * CT_CHUNK + 50, SIZE_MAX,				&id,	master, BRS_ERR_CRYPTO },
			{HEADER,					 SIZE_MAX,				&id,	master, BRS_ERR_CRYPTO },
			{20,						 SIZE_MAX,				&id,	master, BRS_ERR_CORRUPT},
			{0,							 SIZE_MAX,				&id,	master, BRS_ERR_CORRUPT},
			{ct.len,					 SIZE_MAX,				&wrong, master, BRS_ERR_CRYPTO },
			{ct.len,					 SIZE_MAX,				&id,	other,	BRS_ERR_CRYPTO },
	};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(cases); i++) {
		if (cases[i].flip != SIZE_MAX)
			ct.data[cases[i].flip] ^= 1;
		CHECK(write_file(bad, ct.data, cases[i].cut) == 0);
		if (cases[i].flip != SIZE_MAX)
			ct.data[cases[i].flip] ^= 1;
		const int rc = brs_blob_decrypt_file(cases[i].key, cases[i].id, bad, dec);
		if (rc != cases[i].want)
			TEST_FAIL_("case %zu: %d != %d", i, rc, cases[i].want);
		CHECK(!file_exists(dec));
		// an existing output stays as it was
		CHECK_EQ_INT(brs_blob_decrypt_file(cases[i].key, cases[i].id, bad, old), cases[i].want);
		brs_buf_reset(&got);
		CHECK(read_file(old, &got) == 0);
		CHECK_EQ_MEM(got.data, got.len, "old content");
		CHECK_EQ_INT(dir_count(&has_tmp), 4);
		CHECK(!has_tmp);
	}
	// appended bytes
	CHECK(write_file(bad, ct.data, ct.len) == 0);
	FILE *f = fopen(bad, "ab");
	CHECK(f);
	fputc(0, f);
	fclose(f);
	CHECK_EQ_INT(brs_blob_decrypt_file(master, &id, bad, dec), BRS_ERR_CRYPTO);
	CHECK(!file_exists(dec));
	unlink(bad);

	// no input, no output directory
	CHECK_EQ_INT(brs_blob_decrypt_file(master, &id, dec, old), BRS_ERR_NOTFOUND);
	CHECK_EQ_INT(brs_blob_encrypt_file(master, dec, old, &id, NULL), BRS_ERR_NOTFOUND);
	CHECK_EQ_INT(brs_blob_decrypt_file(master, &id, enc, nodir), BRS_ERR_IO);
	CHECK_EQ_INT(brs_blob_encrypt_file(master, plain, nodir, &id, NULL), BRS_ERR_IO);
	CHECK_EQ_INT(dir_count(&has_tmp), 3);
	CHECK(!has_tmp);

	brs_buf_free(&ct);
	brs_buf_free(&got);
	unlink(plain);
	unlink(enc);
	unlink(old);
	free(data);
}


/* =========================================================
 * the recovery key
 * ========================================================= */

// checked in: the encoding of a written-down key can never change
static const struct {
	const char *hex;
	const char *text;
} VECTORS[] = {
		{"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f",
		 "000G4-0R40M-30E20-9185G-R38E1-W8124-GK2GA-HC5RR-34D1P-70X3R-FWPBR"},
		{"ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
		 "ZZZZZ-ZZZZZ-ZZZZZ-ZZZZZ-ZZZZZ-ZZZZZ-ZZZZZ-ZZZZZ-ZZZZZ-ZZZZZ-ZY40G"},
		{"0000000000000000000000000000000000000000000000000000000000000000",
		 "00000-00000-00000-00000-00000-00000-00000-00000-00000-00000-08KTR"},
};

TEST(recovery_vectors) {
	for (size_t i = 0; i < BRS_ARRAY_SIZE(VECTORS); i++) {
		uint8_t key[BRS_KEY_BYTES], back[BRS_KEY_BYTES];
		CHECK_OK(brs_unhex(VECTORS[i].hex, key, sizeof key));
		brs_buf_t out = BRS_BUF_INIT;
		CHECK_OK(brs_buf_append(&out, "#", 1)); // appends
		CHECK_OK(brs_recovery_encode(key, &out));
		CHECK_EQ_INT(out.len, 1 + BRS_RECOVERY_LEN);
		CHECK_EQ_STR((const char *)out.data + 1, VECTORS[i].text);
		CHECK_OK(brs_recovery_decode(VECTORS[i].text, back));
		CHECK(memcmp(key, back, sizeof key) == 0);
		brs_buf_free(&out);
	}
}

TEST(recovery_roundtrip) {
	for (int i = 0; i < 300; i++) {
		uint8_t key[BRS_KEY_BYTES], back[BRS_KEY_BYTES];
		test_key(key);
		brs_buf_t out = BRS_BUF_INIT;
		CHECK_OK(brs_recovery_encode(key, &out));
		CHECK_EQ_INT(out.len, BRS_RECOVERY_LEN);
		for (size_t j = 0; j < out.len; j++)
			CHECK(j % 6 == 5 ? out.data[j] == '-' : strchr("0123456789ABCDEFGHJKMNPQRSTVWXYZ", out.data[j]) != NULL);
		CHECK_OK(brs_recovery_decode((const char *)out.data, back));
		CHECK(memcmp(key, back, sizeof key) == 0);
		brs_buf_free(&out);
	}
}

// the vector, each character mapped by a function, the separators replaced by sep
static void vector_variant(char *out, int (*map)(int), const char *sep) {
	const char *s = VECTORS[0].text;
	for (; *s; s++) {
		if (*s == '-') {
			strcpy(out, sep);
			out += strlen(sep);
		} else
			*out++ = (char)map((unsigned char)*s);
	}
	*out = 0;
}

static int map_lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }
static int map_same(int c) { return c; }
static int map_lookalike(int c) {
	static int n = 0;
	if (c == '0')
		return "Oo"[n++ % 2];
	if (c == '1')
		return "IiLl"[n++ % 4];
	return c;
}

TEST(recovery_lenient) {
	uint8_t want[BRS_KEY_BYTES], key[BRS_KEY_BYTES];
	CHECK_OK(brs_unhex(VECTORS[0].hex, want, sizeof want));
	char text[256];
	const struct {
		int (*map)(int);
		const char *sep;
	} variants[] = {
			{map_lower,		"-"		},
			{map_same,		" "		},
			{map_same,		""		},
			{map_lower,		" - "	},
			{map_same,		"\n"	},
			{map_same,		"\t\r\n"},
			{map_lookalike, "-"		},
			{map_lookalike, "  "	},
	};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(variants); i++) {
		vector_variant(text, variants[i].map, variants[i].sep);
		memset(key, 0, sizeof key);
		const int rc = brs_recovery_decode(text, key);
		if (rc != BRS_OK || memcmp(key, want, sizeof key) != 0)
			TEST_FAIL_("variant %zu \"%s\": %d", i, text, rc);
	}
	// the look-alikes really were there
	vector_variant(text, map_lookalike, "-");
	CHECK(strchr(text, '0') == NULL && strchr(text, '1') == NULL);
	CHECK(strpbrk(text, "Oo") && strpbrk(text, "IiLl"));
	// leading, trailing and doubled separators
	snprintf(text, sizeof text, " -%s-- \n", VECTORS[0].text);
	CHECK_OK(brs_recovery_decode(text, key));
	CHECK(memcmp(key, want, sizeof key) == 0);
}

TEST(recovery_errors) {
	const char *v = VECTORS[0].text; // last symbol 'R': 2 data bits 11, padding 000
	char text[256];
	uint8_t key[BRS_KEY_BYTES], keep[BRS_KEY_BYTES];
	memset(keep, 0xAA, sizeof keep);
#define BAD(s)                                                                                                                             \
	do {                                                                                                                                   \
		memcpy(key, keep, sizeof key);                                                                                                     \
		CHECK_EQ_INT(brs_recovery_decode((s), key), BRS_ERR_INVALID);                                                                      \
		CHECK(memcmp(key, keep, sizeof key) == 0);                                                                                         \
	} while (0)

	CHECK_EQ_INT(brs_recovery_decode(NULL, key), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_recovery_decode(v, NULL), BRS_ERR_INVALID);
	BAD("");
	BAD("-- --");
	// one symbol short, one too many
	snprintf(text, sizeof text, "%.*s", BRS_RECOVERY_LEN - 1, v);
	BAD(text);
	snprintf(text, sizeof text, "%s0", v);
	BAD(text);
	snprintf(text, sizeof text, "%s-%s", v, v);
	BAD(text);
	// characters outside the alphabet: U, punctuation, a Cyrillic look-alike of O, NUL-free UTF-8
	const char *subst[] = {"U", "u", "*", "_", ".", "+", "=", "\xD0\x9E", "\xC3\x98", "\x7F", "\x01"};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(subst); i++) {
		snprintf(text, sizeof text, "%s%s", subst[i], v + 1);
		BAD(text);
		snprintf(text, sizeof text, "%.30s%s%s", v, subst[i], v + 31);
		BAD(text);
	}
	// non-zero padding bits: R (11000) -> S..Z (11001..11111)
	for (const char *c = "STVWXYZ"; *c; c++) {
		snprintf(text, sizeof text, "%.*s%c", BRS_RECOVERY_LEN - 1, v, *c);
		BAD(text);
	}
	// a wrong check: a changed key character, a changed check character, two swapped
	snprintf(text, sizeof text, "1%s", v + 1);
	BAD(text);
	snprintf(text, sizeof text, "%.*sQ%s", BRS_RECOVERY_LEN - 3, v, v + BRS_RECOVERY_LEN - 2);
	BAD(text);
	snprintf(text, sizeof text, "%s", v);
	const char t = text[3];
	text[3]		 = text[4];
	text[4]		 = t;
	BAD(text);
#undef BAD
}


int main(void) {
	if (brs_crypto_init() < 0)
		return EXIT_FAILURE;
	seed = rng	  = test_seed(0x6265726573746121ULL);
	const char *t = getenv("TMPDIR");
	snprintf(tmpdir, sizeof tmpdir, "%s/brs-blob-XXXXXX", t && *t ? t : "/tmp");
	if (!mkdtemp(tmpdir)) {
		fprintf(stderr, "mkdtemp %s: %s\n", tmpdir, strerror(errno));
		return EXIT_FAILURE;
	}

	RUN(id_definition);
	RUN(header_layout);
	RUN(roundtrip_memory);
	RUN(same_plaintext_same_id);
	RUN(tamper_header);
	RUN(tamper_chunks);
	RUN(swap_between_blobs);
	RUN(wrong_id_key_library);
	RUN(forged);
	RUN(appended_after_full_final);
	RUN(bad_arguments);
	RUN(roundtrip_files);
	RUN(file_failures);
	RUN(recovery_vectors);
	RUN(recovery_roundtrip);
	RUN(recovery_lenient);
	RUN(recovery_errors);

	remove_tree(tmpdir, 1);
	if (test_failed_)
		fprintf(stderr, "BRS_TEST_SEED=%#" PRIx64 "\n", seed);
	return test_summary();
}
