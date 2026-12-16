#include <zstd.h>

#include "crypto/crypto.h"
#include "sync/obj.h"
#include "test.h"
#include "util/buf.h"
#include "util/vv.h"


static uint8_t key[BRS_KEY_BYTES];
static uint64_t seed;

static void fill(uint8_t *p, size_t n, uint64_t *rs) {
	for (size_t i = 0; i < n; i++)
		p[i] = (uint8_t)test_rand(rs);
}

// an object made by hand: header with any bytes, sealed under key
static void raw_object(uint8_t version, uint8_t kind, uint8_t flags, const char *path, const void *pt, size_t len, brs_buf_t *out) {
	const uint8_t header[BRS_OBJ_HEADER_LEN] = {'B', 'R', version, kind, flags};
	brs_buf_t ad							 = BRS_BUF_INIT;
	brs_buf_append(&ad, header, sizeof header);
	brs_buf_append(&ad, path, strlen(path));
	brs_buf_append(out, header, sizeof header);
	brs_seal(key, ad.data, ad.len, pt, len, out);
	brs_buf_free(&ad);
}


/* =========================================================
 * sealed objects
 * ========================================================= */

TEST(seal_open_roundtrip) {
	uint64_t rs	  = seed;
	brs_buf_t obj = BRS_BUF_INIT, out = BRS_BUF_INIT;

	// small: as it is
	CHECK_OK(brs_sync_seal(key, BRS_OBJ_MANIFEST, "v1/d/x/manifest", "hello", 5, &obj));
	CHECK_EQ_INT(obj.len, BRS_OBJ_HEADER_LEN + 5 + BRS_SEAL_OVERHEAD);
	CHECK_EQ_INT(obj.data[4], 0);
	CHECK_OK(brs_sync_open(key, BRS_OBJ_MANIFEST, "v1/d/x/manifest", obj.data, obj.len, &out));
	CHECK_EQ_MEM(out.data, out.len, "hello");

	// compressible: zstd
	uint8_t zeros[10000] = {0};
	brs_buf_reset(&obj);
	brs_buf_reset(&out);
	CHECK_OK(brs_sync_seal(key, BRS_OBJ_SEGMENT, "v1/d/x/s/1", zeros, sizeof zeros, &obj));
	CHECK_EQ_INT(obj.data[4], BRS_OBJ_FLAG_ZSTD);
	CHECK(obj.len < 200);
	CHECK_OK(brs_sync_open(key, BRS_OBJ_SEGMENT, "v1/d/x/s/1", obj.data, obj.len, &out));
	CHECK(out.len == sizeof zeros && memcmp(out.data, zeros, sizeof zeros) == 0);

	// incompressible: as it is
	uint8_t noise[10000];
	fill(noise, sizeof noise, &rs);
	brs_buf_reset(&obj);
	brs_buf_reset(&out);
	CHECK_OK(brs_sync_seal(key, BRS_OBJ_SNAPSHOT, "v1/d/x/p/1", noise, sizeof noise, &obj));
	CHECK_EQ_INT(obj.data[4], 0);
	CHECK_OK(brs_sync_open(key, BRS_OBJ_SNAPSHOT, "v1/d/x/p/1", obj.data, obj.len, &out));
	CHECK(out.len == sizeof noise && memcmp(out.data, noise, sizeof noise) == 0);

	// too large to write
	CHECK_EQ_INT(brs_sync_seal(key, BRS_OBJ_SEGMENT, "p", zeros, BRS_OBJ_MAX_PAYLOAD + 1, &obj), BRS_ERR_RANGE);
	brs_buf_free(&obj);
	brs_buf_free(&out);
}

TEST(open_rejects) {
	brs_buf_t obj = BRS_BUF_INIT, out = BRS_BUF_INIT, bad = BRS_BUF_INIT;
	uint8_t other[BRS_KEY_BYTES];
	memcpy(other, key, sizeof other);
	other[0] ^= 1;
	CHECK_OK(brs_sync_seal(key, BRS_OBJ_SEGMENT, "v1/d/a/s/1", "payload", 7, &obj));

	// moved to another path, read as another kind, under another key
	CHECK_EQ_INT(brs_sync_open(key, BRS_OBJ_SEGMENT, "v1/d/a/s/2", obj.data, obj.len, &out), BRS_ERR_CRYPTO);
	CHECK_EQ_INT(brs_sync_open(key, BRS_OBJ_MANIFEST, "v1/d/a/s/1", obj.data, obj.len, &out), BRS_ERR_CORRUPT);
	CHECK_EQ_INT(brs_sync_open(other, BRS_OBJ_SEGMENT, "v1/d/a/s/1", obj.data, obj.len, &out), BRS_ERR_CRYPTO);
	CHECK_EQ_INT(out.len, 0);

	// every byte flipped: never opens
	for (size_t i = 0; i < obj.len; i++) {
		brs_buf_reset(&bad);
		brs_buf_append(&bad, obj.data, obj.len);
		bad.data[i] ^= 0x40;
		CHECK(brs_sync_open(key, BRS_OBJ_SEGMENT, "v1/d/a/s/1", bad.data, bad.len, &out) < 0);
	}
	// truncated
	for (size_t len = 0; len < obj.len; len++)
		CHECK(brs_sync_open(key, BRS_OBJ_SEGMENT, "v1/d/a/s/1", obj.data, len, &out) < 0);
	CHECK_EQ_INT(brs_sync_open(key, BRS_OBJ_SEGMENT, "v1/d/a/s/1", NULL, 0, &out), BRS_ERR_CORRUPT);

	// a newer format or unknown flags
	brs_buf_reset(&bad);
	raw_object(2, BRS_OBJ_SEGMENT, 0, "p", "x", 1, &bad);
	CHECK_EQ_INT(brs_sync_open(key, BRS_OBJ_SEGMENT, "p", bad.data, bad.len, &out), BRS_ERR_VERSION);
	brs_buf_reset(&bad);
	raw_object(1, BRS_OBJ_SEGMENT, 0x80, "p", "x", 1, &bad);
	CHECK_EQ_INT(brs_sync_open(key, BRS_OBJ_SEGMENT, "p", bad.data, bad.len, &out), BRS_ERR_VERSION);
	CHECK_EQ_INT(out.len, 0);
	brs_buf_free(&obj);
	brs_buf_free(&out);
	brs_buf_free(&bad);
}

TEST(decompress_bounds) {
	brs_buf_t obj = BRS_BUF_INIT, out = BRS_BUF_INIT;
	// a frame that claims more than the limit: refused before any allocation
	const size_t big = BRS_OBJ_MAX_PAYLOAD + 1;
	uint8_t *zeros	 = calloc(1, big);
	const size_t cap = ZSTD_compressBound(big);
	uint8_t *z		 = malloc(cap);
	CHECK(zeros && z);
	size_t zlen = ZSTD_compress(z, cap, zeros, big, 3);
	free(zeros);
	CHECK(!ZSTD_isError(zlen));
	raw_object(1, BRS_OBJ_SNAPSHOT, BRS_OBJ_FLAG_ZSTD, "p", z, zlen, &obj);
	CHECK_EQ_INT(brs_sync_open(key, BRS_OBJ_SNAPSHOT, "p", obj.data, obj.len, &out), BRS_ERR_CORRUPT);

	// a good frame with a byte after it, truncated, or not zstd at all
	uint8_t small[1000] = {0};
	zlen				= ZSTD_compress(z, cap, small, sizeof small, 3);
	z[zlen]				= 0;
	brs_buf_reset(&obj);
	raw_object(1, BRS_OBJ_SNAPSHOT, BRS_OBJ_FLAG_ZSTD, "p", z, zlen + 1, &obj);
	CHECK_EQ_INT(brs_sync_open(key, BRS_OBJ_SNAPSHOT, "p", obj.data, obj.len, &out), BRS_ERR_CORRUPT);
	brs_buf_reset(&obj);
	raw_object(1, BRS_OBJ_SNAPSHOT, BRS_OBJ_FLAG_ZSTD, "p", z, zlen - 1, &obj);
	CHECK_EQ_INT(brs_sync_open(key, BRS_OBJ_SNAPSHOT, "p", obj.data, obj.len, &out), BRS_ERR_CORRUPT);
	brs_buf_reset(&obj);
	raw_object(1, BRS_OBJ_SNAPSHOT, BRS_OBJ_FLAG_ZSTD, "p", small, sizeof small, &obj);
	CHECK_EQ_INT(brs_sync_open(key, BRS_OBJ_SNAPSHOT, "p", obj.data, obj.len, &out), BRS_ERR_CORRUPT);
	brs_buf_reset(&obj);
	raw_object(1, BRS_OBJ_SNAPSHOT, BRS_OBJ_FLAG_ZSTD, "p", z, zlen, &obj);
	CHECK_OK(brs_sync_open(key, BRS_OBJ_SNAPSHOT, "p", obj.data, obj.len, &out));
	CHECK_EQ_INT(out.len, sizeof small);
	free(z);
	brs_buf_free(&obj);
	brs_buf_free(&out);
}


/* =========================================================
 * payloads
 * ========================================================= */

static void sample_manifest(struct brs_sync_manifest_t *m) {
	brs_sync_manifest_init(m);
	brs_vv_t deps = BRS_VV_INIT;
	brs_vv_set(&deps, 7, 3);
	brs_vv_set(&deps, 9, 1);
	m->device = 5;
	m->gen	  = 12;
	m->time	  = 1700000000000ull;
	brs_buf_append(&m->name, "MacBook", 7);
	brs_vv_set(&m->applied, 5, 40);
	brs_vv_set(&m->applied, 7, 3);
	brs_sync_manifest_insert(m, 0, 3, 1, 10, 500, &deps);
	brs_sync_manifest_insert(m, 1, 4, 11, 30, 900, &deps);
	brs_sync_manifest_insert(m, 2, 6, 31, 40, 100, NULL);
	m->snap.n	 = 2;
	m->snap.size = 4000;
	m->snap.time = 1700000000001ull;
	brs_vv_set(&m->snap.covers, 5, 30);
	brs_vv_free(&deps);
}

static bool vv_same(const brs_vv_t *a, const brs_vv_t *b) { return brs_vv_covers(a, b) && brs_vv_covers(b, a); }

TEST(manifest_roundtrip) {
	struct brs_sync_manifest_t m, d, c;
	sample_manifest(&m);
	brs_sync_manifest_init(&d);
	brs_sync_manifest_init(&c);
	brs_buf_t b = BRS_BUF_INIT;
	CHECK_OK(brs_sync_manifest_encode(&m, &b));
	CHECK_OK(brs_sync_manifest_decode(&d, b.data, b.len));
	CHECK_OK(brs_sync_manifest_copy(&c, &d));
	const struct brs_sync_manifest_t *all[] = {&d, &c};
	for (size_t k = 0; k < 2; k++) {
		const struct brs_sync_manifest_t *x = all[k];
		CHECK_EQ_U64(x->device, 5);
		CHECK_EQ_U64(x->gen, 12);
		CHECK_EQ_U64(x->time, m.time);
		CHECK_EQ_MEM(x->name.data, x->name.len, "MacBook");
		CHECK(vv_same(&x->applied, &m.applied));
		CHECK_EQ_INT(x->n_segs, 3);
		for (size_t i = 0; i < 3; i++) {
			CHECK_EQ_U64(x->segs[i].n, m.segs[i].n);
			CHECK_EQ_U64(x->segs[i].first, m.segs[i].first);
			CHECK_EQ_U64(x->segs[i].last, m.segs[i].last);
			CHECK_EQ_U64(x->segs[i].size, m.segs[i].size);
			CHECK(vv_same(&x->segs[i].deps, &m.segs[i].deps));
		}
		CHECK_EQ_U64(x->snap.n, 2);
		CHECK_EQ_U64(x->snap.size, 4000);
		CHECK_EQ_U64(x->snap.time, m.snap.time);
		CHECK(vv_same(&x->snap.covers, &m.snap.covers));
	}
	brs_sync_manifest_remove(&c, 0, 2);
	CHECK_EQ_INT(c.n_segs, 1);
	CHECK_EQ_U64(c.segs[0].n, 6);

	// segments must be contiguous and numbered once, and not depend on their own device; numbers
	// stay at most BRS_OBJ_MAX_NUM
	struct brs_sync_manifest_t bad;
	const int cases = 5;
	for (int k = 0; k < cases; k++) {
		sample_manifest(&bad);
		if (k == 0)
			bad.segs[1].first = 12;
		else if (k == 1)
			bad.segs[2].n = 3;
		else if (k == 2)
			brs_vv_set(&bad.segs[0].deps, 5, 1);
		else if (k == 3)
			bad.segs[2].n = BRS_OBJ_MAX_NUM + 1;
		else
			bad.snap.n = BRS_OBJ_MAX_NUM + 1;
		brs_buf_reset(&b);
		CHECK_OK(brs_sync_manifest_encode(&bad, &b));
		CHECK_EQ_INT(brs_sync_manifest_decode(&d, b.data, b.len), BRS_ERR_CORRUPT);
		brs_sync_manifest_free(&bad);
	}
	sample_manifest(&bad);
	bad.segs[2].n = BRS_OBJ_MAX_NUM;
	bad.snap.n	  = BRS_OBJ_MAX_NUM;
	brs_buf_reset(&b);
	CHECK_OK(brs_sync_manifest_encode(&bad, &b));
	CHECK_OK(brs_sync_manifest_decode(&d, b.data, b.len));
	brs_sync_manifest_free(&bad);
	brs_buf_free(&b);
	brs_sync_manifest_free(&m);
	brs_sync_manifest_free(&d);
	brs_sync_manifest_free(&c);
}

static void sample_segment(brs_buf_t *out) {
	brs_buf_t ops = BRS_BUF_INIT;
	brs_vv_t deps = BRS_VV_INIT;
	brs_vv_set(&deps, 2, 8);
	brs_sync_segment_put_op(&ops, 3, "abc", 3);
	brs_sync_segment_put_op(&ops, 1, "", 0);
	brs_sync_segment_put_op(&ops, 2, "xy", 2);
	brs_sync_segment_encode(9, 10, 15, &deps, 3, &ops, out);
	brs_buf_free(&ops);
	brs_vv_free(&deps);
}

TEST(segment_roundtrip) {
	brs_buf_t b = BRS_BUF_INIT;
	sample_segment(&b);
	struct brs_sync_segment_t g;
	CHECK_OK(brs_sync_segment_decode(&g, b.data, b.len));
	CHECK_EQ_U64(g.device, 9);
	CHECK_EQ_U64(g.first, 10);
	CHECK_EQ_U64(g.last, 15);
	CHECK_EQ_U64(brs_vv_get(&g.deps, 2), 8);
	CHECK_EQ_INT(g.n_ops, 3);
	CHECK_EQ_U64(g.ops[0].seq, 10);
	CHECK_EQ_U64(g.ops[0].span, 3);
	CHECK_EQ_MEM(g.ops[0].data, g.ops[0].len, "abc");
	CHECK_EQ_U64(g.ops[1].seq, 13);
	CHECK_EQ_INT(g.ops[1].len, 0);
	CHECK_EQ_U64(g.ops[2].seq, 14);
	CHECK_EQ_U64(g.ops[2].device, 9);
	CHECK_EQ_MEM(g.ops[2].data, g.ops[2].len, "xy");
	brs_sync_segment_free(&g);

	// the spans must add up to the range
	brs_buf_t ops = BRS_BUF_INIT;
	brs_vv_t none = BRS_VV_INIT;
	brs_sync_segment_put_op(&ops, 2, "a", 1);
	const uint64_t lasts[] = {10, 12, 1};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(lasts); i++) {
		brs_buf_reset(&b);
		brs_sync_segment_encode(9, 10, lasts[i], &none, 1, &ops, &b);
		CHECK_EQ_INT(brs_sync_segment_decode(&g, b.data, b.len), BRS_ERR_CORRUPT);
	}
	brs_buf_free(&ops);
	brs_buf_free(&b);
}

TEST(snapshot_roundtrip) {
	brs_buf_t b		= BRS_BUF_INIT;
	brs_vv_t covers = BRS_VV_INIT, got = BRS_VV_INIT;
	brs_vv_set(&covers, 4, 100);
	brs_vv_set(&covers, 8, 7);
	CHECK_OK(brs_sync_snapshot_encode(4, &covers, "state", 5, &b));
	uint64_t device;
	const uint8_t *st;
	size_t st_len;
	CHECK_OK(brs_sync_snapshot_decode(b.data, b.len, &device, &got, &st, &st_len));
	CHECK_EQ_U64(device, 4);
	CHECK(vv_same(&got, &covers));
	CHECK_EQ_MEM(st, st_len, "state");
	CHECK_EQ_INT(brs_sync_snapshot_decode(b.data, b.len - 1, &device, &got, &st, &st_len), BRS_ERR_CORRUPT);
	brs_buf_free(&b);
	brs_vv_free(&covers);
	brs_vv_free(&got);
}

// mutated payloads decode or are BRS_ERR_CORRUPT: never a crash (ASan watches)
TEST(decoders_fuzz) {
	uint64_t rs		  = seed;
	brs_buf_t good[3] = {BRS_BUF_INIT, BRS_BUF_INIT, BRS_BUF_INIT};
	struct brs_sync_manifest_t m;
	sample_manifest(&m);
	brs_sync_manifest_encode(&m, &good[0]);
	brs_sync_manifest_free(&m);
	sample_segment(&good[1]);
	brs_vv_t covers = BRS_VV_INIT;
	brs_vv_set(&covers, 4, 100);
	brs_sync_snapshot_encode(4, &covers, "state", 5, &good[2]);
	brs_buf_t b = BRS_BUF_INIT;
	for (int it = 0; it < 30000; it++) {
		const brs_buf_t *g = &good[it % 3];
		brs_buf_reset(&b);
		if (test_rand(&rs) % 8 == 0) {
			const size_t len = test_rand(&rs) % 64;
			brs_buf_reserve(&b, len);
			fill(b.data, len, &rs);
			b.len = len;
		} else {
			brs_buf_append(&b, g->data, g->len);
			const int muts = 1 + (int)(test_rand(&rs) % 4);
			for (int k = 0; k < muts && b.len; k++) {
				const size_t at = test_rand(&rs) % b.len;
				switch (test_rand(&rs) % 3) {
				case 0:
					b.data[at] = (uint8_t)test_rand(&rs);
					break;
				case 1:
					b.len = at;
					break;
				default:
					b.data[at] ^= (uint8_t)(1u << (test_rand(&rs) % 8));
				}
			}
		}
		int rc;
		if (it % 3 == 0) {
			brs_sync_manifest_init(&m);
			rc = brs_sync_manifest_decode(&m, b.data, b.len);
			brs_sync_manifest_free(&m);
		} else if (it % 3 == 1) {
			struct brs_sync_segment_t sg;
			rc = brs_sync_segment_decode(&sg, b.data, b.len);
			if (rc == BRS_OK) {
				uint64_t seq = sg.first;
				for (size_t i = 0; i < sg.n_ops; i++) {
					if (sg.ops[i].seq != seq)
						rc = -100;
					seq += sg.ops[i].span;
				}
				if (seq != sg.last + 1)
					rc = -100;
			}
			brs_sync_segment_free(&sg);
		} else {
			uint64_t device;
			const uint8_t *st;
			size_t st_len;
			brs_vv_t cv = BRS_VV_INIT;
			rc			= brs_sync_snapshot_decode(b.data, b.len, &device, &cv, &st, &st_len);
			brs_vv_free(&cv);
		}
		if (rc != BRS_OK && rc != BRS_ERR_CORRUPT) {
			fprintf(stderr, "  BRS_TEST_SEED=%" PRIu64 " it %d: rc %d\n", seed, it, rc);
			CHECK(false);
		}
	}
	for (int i = 0; i < 3; i++)
		brs_buf_free(&good[i]);
	brs_buf_free(&b);
	brs_vv_free(&covers);
}

int main(void) {
	seed		= test_seed(0x5eed0b1ull);
	uint64_t rs = seed;
	fill(key, sizeof key, &rs);
	RUN(seal_open_roundtrip);
	RUN(open_rejects);
	RUN(decompress_bounds);
	RUN(manifest_roundtrip);
	RUN(segment_roundtrip);
	RUN(snapshot_roundtrip);
	RUN(decoders_fuzz);
	if (test_failed_)
		fprintf(stderr, "seed: BRS_TEST_SEED=%" PRIu64 "\n", seed);
	return test_summary();
}
