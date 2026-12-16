#include <time.h>

#include "crdt/text.h"
#include "test.h"
#include "util/utf8.h"


/* =========================================================
 * helpers
 * ========================================================= */

// the text as a C string (malloc'ed)
static char *text_of(const brs_text_t *t) {
	brs_buf_t b = BRS_BUF_INIT;
	if (brs_text_read(t, &b) < 0 || brs_buf_cstr(&b) < 0) {
		brs_buf_free(&b);
		return NULL;
	}
	return (char *)b.data;
}

static bool text_is(const brs_text_t *t, const char *want) {
	char *s = text_of(t);
	bool ok = s && strcmp(s, want) == 0 && brs_text_length(t) == brs_utf8_count(want, strlen(want));
	if (!ok)
		fprintf(stderr, "    text \"%s\" (%zu), want \"%s\"\n", s ? s : "(null)", brs_text_length(t), want);
	free(s);
	return ok;
}

// a local insert that advances *seq
static int ins(brs_text_t *t, uint64_t dev, uint64_t *seq, size_t pos, const char *s, brs_buf_t *op) {
	uint64_t used = 0;
	if (op)
		brs_buf_reset(op);
	const int rc = brs_text_insert(t, dev, *seq, pos, s, strlen(s), op, &used);
	if (rc >= 0)
		*seq += used;
	return rc;
}

static int del(brs_text_t *t, size_t pos, size_t count, brs_buf_t *op) {
	if (op)
		brs_buf_reset(op);
	return brs_text_delete(t, pos, count, op, NULL);
}

static bool same_state(const brs_text_t *a, const brs_text_t *b) {
	brs_buf_t x = BRS_BUF_INIT, y = BRS_BUF_INIT;
	const bool ok =
			brs_text_encode(a, &x) == BRS_OK && brs_text_encode(b, &y) == BRS_OK && x.len == y.len && memcmp(x.data, y.data, x.len) == 0;
	brs_buf_free(&x);
	brs_buf_free(&y);
	return ok;
}

static brs_text_t *copy_of(const brs_text_t *t) {
	brs_buf_t b	  = BRS_BUF_INIT;
	brs_text_t *c = NULL;
	if (brs_text_encode(t, &b) == BRS_OK && brs_text_decode(&c, b.data, b.len) != BRS_OK)
		c = NULL;
	brs_buf_free(&b);
	return c;
}

// replace code points [pos, pos + del) of the UTF-8 in m with ins
static int splice(brs_buf_t *m, size_t pos, size_t del, const char *ins, size_t ins_len) {
	const size_t a = brs_utf8_offset((const char *)m->data, m->len, pos);
	const size_t b = brs_utf8_offset((const char *)m->data, m->len, pos + del);
	if (pos > brs_utf8_count((const char *)m->data, m->len) || pos + del > brs_utf8_count((const char *)m->data, m->len))
		return BRS_ERR_RANGE;
	BRS_TRY(brs_buf_reserve(m, ins_len));
	memmove(m->data + a + ins_len, m->data + b, m->len - b);
	if (ins_len)
		memcpy(m->data + a, ins, ins_len);
	m->len = m->len - (b - a) + ins_len;
	return BRS_OK;
}

// a mirror of the text kept only through the change callbacks
struct mirror_t {
	brs_buf_t b;
	int bad;
	size_t calls;
};

static void mirror_cb(void *arg, const struct brs_text_change_t *ch) {
	struct mirror_t *m = arg;
	m->calls++;
	if ((ch->ins_len == 0) != (ch->ins == NULL) || (ch->del == 0 && ch->ins_len == 0) ||
			splice(&m->b, ch->pos, ch->del, ch->ins, ch->ins_len) < 0)
		m->bad = 1;
}

static bool mirror_ok(const struct mirror_t *m, const brs_text_t *t) {
	brs_buf_t b = BRS_BUF_INIT;
	bool ok		= !m->bad && brs_text_read(t, &b) == BRS_OK && b.len == m->b.len && (b.len == 0 || memcmp(b.data, m->b.data, b.len) == 0);
	brs_buf_free(&b);
	return ok;
}

static void mirror_reset(struct mirror_t *m, const brs_text_t *t) {
	brs_buf_reset(&m->b);
	brs_text_read(t, &m->b);
	m->bad	 = 0;
	m->calls = 0;
}


static const char *const ALPHABET[] = {"a", "b", "c", "d", "e", " ", "і", "ї", "Ж", "ґ", "😀", "🏽", "\n"};

static uint64_t seed_mix(uint64_t x) {
	x += 0x9e3779b97f4a7c15ULL;
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
	x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
	return (x ^ (x >> 31)) | 1;
}

static uint64_t master_seed;


/* =========================================================
 * local edits
 * ========================================================= */

TEST(insert_delete_positions) {
	brs_text_t *t = brs_text_new();
	brs_buf_t op = BRS_BUF_INIT, d = BRS_BUF_INIT;
	uint64_t seq = 1;
	CHECK(t);
	CHECK_OK(ins(t, 7, &seq, 0, "hello", &op));
	CHECK(op.len > 0);
	CHECK_OK(ins(t, 7, &seq, 5, " world", &op));
	CHECK_OK(ins(t, 7, &seq, 0, ">", &op));
	CHECK_OK(ins(t, 7, &seq, 6, ",", &op));
	CHECK(text_is(t, ">hello, world"));
	CHECK_EQ_U64(seq, 14);

	CHECK_OK(brs_text_delete(t, 0, 1, &op, &d));
	CHECK_EQ_MEM(d.data, d.len, ">");
	CHECK_OK(brs_text_delete(t, 5, 1, &op, &d));
	CHECK_EQ_MEM(d.data, d.len, ">,");
	CHECK_OK(brs_text_delete(t, 10, 1, &op, &d));
	CHECK(text_is(t, "hello worl"));
	brs_buf_reset(&d);
	CHECK_OK(brs_text_delete(t, 2, 5, &op, &d));
	CHECK_EQ_MEM(d.data, d.len, "llo w");
	CHECK(text_is(t, "heorl"));
	// across tombstones
	CHECK_OK(ins(t, 7, &seq, 2, "XY", &op));
	CHECK_OK(brs_text_delete(t, 1, 2, &op, &d));
	CHECK(text_is(t, "hYorl"));
	brs_buf_reset(&d);
	CHECK_OK(brs_text_delete(t, 0, 3, &op, &d));
	CHECK_EQ_MEM(d.data, d.len, "hYo");
	CHECK(text_is(t, "rl"));
	CHECK_OK(ins(t, 7, &seq, 0, "wo", &op));
	CHECK_OK(ins(t, 7, &seq, 4, "d!", &op));
	CHECK(text_is(t, "world!"));

	// errors change nothing
	brs_buf_reset(&op);
	CHECK_EQ_INT(brs_text_insert(t, 7, seq, 7, "x", 1, &op, NULL), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_text_insert(t, 7, seq, 0, "\xff", 1, &op, NULL), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_text_insert(t, 7, seq, 0, "\xd0", 1, &op, NULL), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_text_insert(t, 7, seq, 0, "", 0, &op, NULL), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_text_insert(t, 0, seq, 0, "x", 1, &op, NULL), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_text_insert(t, 7, 0, 0, "x", 1, &op, NULL), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_text_insert(t, 7, 3, 0, "x", 1, &op, NULL), BRS_ERR_INVALID); // ids taken
	CHECK_EQ_INT(brs_text_insert(t, 7, UINT64_MAX, 0, "xy", 2, &op, NULL), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_text_delete(t, 5, 2, &op, &d), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_text_delete(t, 7, 0, &op, &d), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_text_delete(t, 3, 0, &op, &d), BRS_DONE);
	CHECK_EQ_INT(op.len, 0);
	CHECK(text_is(t, "world!"));
	brs_buf_free(&op);
	brs_buf_free(&d);
	brs_text_free(t);
}

TEST(unicode_positions) {
	brs_text_t *t = brs_text_new();
	brs_buf_t d	  = BRS_BUF_INIT;
	uint64_t seq  = 1;
	CHECK_OK(ins(t, 9, &seq, 0, "Привіт, світе! 😀👍🏽", NULL));
	CHECK_EQ_INT(brs_text_length(t), 18);
	CHECK_EQ_U64(seq, 19);
	CHECK_OK(ins(t, 9, &seq, 6, "Ї", NULL));
	CHECK(text_is(t, "ПривітЇ, світе! 😀👍🏽"));
	CHECK_OK(brs_text_delete(t, 16, 1, NULL, &d));
	CHECK_EQ_MEM(d.data, d.len, "😀");
	CHECK(text_is(t, "ПривітЇ, світе! 👍🏽"));
	CHECK_OK(ins(t, 9, &seq, 17, "🎉", NULL));
	CHECK(text_is(t, "ПривітЇ, світе! 👍🎉🏽"));
	brs_buf_reset(&d);
	CHECK_OK(brs_text_delete(t, 0, 3, NULL, &d));
	CHECK_EQ_MEM(d.data, d.len, "При");
	CHECK_OK(ins(t, 9, &seq, 3, "ґ", NULL));
	CHECK(text_is(t, "вітґЇ, світе! 👍🎉🏽"));

	struct brs_text_anchor_t a;
	size_t pos;
	CHECK_OK(brs_text_anchor(t, 15, 1, &a)); // before 🎉
	CHECK_OK(ins(t, 9, &seq, 0, "😀", NULL));
	CHECK_OK(brs_text_anchor_pos(t, &a, &pos));
	CHECK_EQ_INT(pos, 16);
	brs_buf_free(&d);
	brs_text_free(t);
}

TEST(anchors) {
	brs_text_t *t = brs_text_new();
	uint64_t seq  = 1;
	CHECK_OK(ins(t, 5, &seq, 0, "abcdef", NULL));
	struct brs_text_anchor_t c, b, start, end, first;
	size_t pos = 99;
	CHECK_OK(brs_text_anchor(t, 2, 1, &c));	 // before 'c'
	CHECK_OK(brs_text_anchor(t, 2, -1, &b)); // after 'b'
	CHECK_OK(brs_text_anchor(t, 0, -1, &start));
	CHECK_OK(brs_text_anchor(t, 6, 1, &end));
	CHECK_OK(brs_text_anchor(t, 0, 1, &first));
	CHECK(start.id.device == 0 && start.id.seq == 0);
	CHECK(end.id.device == 0 && end.id.seq == 0);
	CHECK_EQ_U64(c.id.seq, 3);
	CHECK_EQ_U64(b.id.seq, 2);

	CHECK_OK(ins(t, 5, &seq, 2, "X", NULL)); // abXcdef
	CHECK_OK(brs_text_anchor_pos(t, &c, &pos));
	CHECK_EQ_INT(pos, 3);
	CHECK_OK(brs_text_anchor_pos(t, &b, &pos));
	CHECK_EQ_INT(pos, 2);

	CHECK_OK(del(t, 3, 1, NULL)); // 'c' gone: abXdef
	CHECK_OK(brs_text_anchor_pos(t, &c, &pos));
	CHECK_EQ_INT(pos, 3);
	CHECK_OK(del(t, 1, 1, NULL)); // 'b' gone: aXdef
	CHECK_OK(brs_text_anchor_pos(t, &b, &pos));
	CHECK_EQ_INT(pos, 1);
	CHECK_OK(brs_text_anchor_pos(t, &c, &pos));
	CHECK_EQ_INT(pos, 2);
	CHECK_OK(del(t, 0, 2, NULL)); // def: both tombstones at the start
	CHECK_OK(brs_text_anchor_pos(t, &b, &pos));
	CHECK_EQ_INT(pos, 0);
	CHECK_OK(brs_text_anchor_pos(t, &c, &pos));
	CHECK_EQ_INT(pos, 0);

	CHECK_OK(ins(t, 5, &seq, 0, "<<", NULL));
	CHECK_OK(ins(t, 5, &seq, 5, ">>", NULL));
	CHECK(text_is(t, "<<def>>"));
	CHECK_OK(brs_text_anchor_pos(t, &start, &pos));
	CHECK_EQ_INT(pos, 0);
	CHECK_OK(brs_text_anchor_pos(t, &end, &pos));
	CHECK_EQ_INT(pos, 7);
	CHECK_OK(brs_text_anchor_pos(t, &first, &pos)); // 'a': a tombstone, and "<<" went after it
	CHECK_EQ_INT(pos, 0);

	CHECK_EQ_INT(brs_text_anchor(t, 8, 1, &c), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_text_anchor(t, 1, 0, &c), BRS_ERR_INVALID);
	struct brs_text_anchor_t unknown = {
			{77, 1},
			1
	 };
	CHECK_EQ_INT(brs_text_anchor_pos(t, &unknown, &pos), BRS_ERR_NOTFOUND);
	brs_text_free(t);
}

TEST(ids_and_undo) {
	brs_text_t *a = brs_text_new(), *b = brs_text_new();
	brs_buf_t op = BRS_BUF_INIT;
	uint64_t seq = 1;
	CHECK_OK(ins(a, 3, &seq, 0, "hello world", &op));
	CHECK_OK(brs_text_apply(b, op.data, op.len, NULL, NULL));
	CHECK_OK(ins(a, 3, &seq, 6, "big ", &op));
	CHECK_OK(brs_text_apply(b, op.data, op.len, NULL, NULL));
	CHECK(text_is(a, "hello big world"));

	struct brs_text_range_t *ids = NULL;
	size_t n					 = 0;
	CHECK_OK(brs_text_ids(a, 6, 4, &ids, &n));
	CHECK_EQ_INT(n, 1);
	CHECK_EQ_U64(ids[0].device, 3);
	CHECK_EQ_U64(ids[0].seq, 12);
	CHECK_EQ_U64(ids[0].len, 4);
	CHECK_OK(brs_text_ids(a, 4, 3, &ids, &n)); // "o b": two runs
	CHECK_EQ_INT(n, 3);
	CHECK_EQ_U64(ids[1].seq, 5);
	CHECK_EQ_U64(ids[1].len, 2);
	CHECK_EQ_U64(ids[2].seq, 12);

	// someone deleted the 'i' meanwhile: the undo deletes what is left
	CHECK_OK(del(b, 7, 1, &op));
	CHECK_OK(brs_text_apply(a, op.data, op.len, NULL, NULL));
	CHECK(text_is(a, "hello bg world"));
	struct mirror_t m = {BRS_BUF_INIT, 0, 0};
	mirror_reset(&m, a);
	brs_buf_reset(&op);
	CHECK_OK(brs_text_delete_ids(a, ids, 1, mirror_cb, &m, &op));
	CHECK(text_is(a, "hello world"));
	CHECK(mirror_ok(&m, a));
	CHECK_EQ_INT(m.calls, 1); // one change: 3 code points at 6
	CHECK_OK(brs_text_apply(b, op.data, op.len, NULL, NULL));
	CHECK(text_is(b, "hello world"));
	CHECK(same_state(a, b));

	brs_buf_reset(&op);
	CHECK_EQ_INT(brs_text_delete_ids(a, ids, 1, NULL, NULL, &op), BRS_DONE);
	CHECK_EQ_INT(op.len, 0);
	struct brs_text_range_t bad = {3, 100, 1}, zero = {3, 1, 0};
	CHECK_EQ_INT(brs_text_delete_ids(a, &bad, 1, NULL, NULL, &op), BRS_ERR_NOTFOUND);
	CHECK_EQ_INT(brs_text_delete_ids(a, &zero, 1, NULL, NULL, &op), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_text_ids(a, 5, 7, &ids, &n), BRS_ERR_RANGE);
	free(ids);
	brs_buf_free(&op);
	brs_buf_free(&m.b);
	brs_text_free(a);
	brs_text_free(b);
}

TEST(remote_ops) {
	brs_text_t *a = brs_text_new(), *b = brs_text_new(), *c = brs_text_new();
	brs_buf_t op1 = BRS_BUF_INIT, op2 = BRS_BUF_INIT, op3 = BRS_BUF_INIT;
	uint64_t seq	  = 1;
	struct mirror_t m = {BRS_BUF_INIT, 0, 0};
	CHECK_OK(ins(a, 1, &seq, 0, "abc", &op1));
	CHECK_OK(ins(a, 1, &seq, 1, "ї", &op2));
	CHECK_OK(del(a, 2, 2, &op3)); // "aї"
	CHECK(text_is(a, "aї"));

	CHECK_OK(brs_text_apply(b, op1.data, op1.len, mirror_cb, &m));
	CHECK_OK(brs_text_apply(b, op2.data, op2.len, mirror_cb, &m));
	CHECK_OK(brs_text_apply(b, op3.data, op3.len, mirror_cb, &m));
	CHECK(mirror_ok(&m, b));
	CHECK(same_state(a, b));
	// twice: nothing changes
	m.calls = 0;
	CHECK_OK(brs_text_apply(b, op1.data, op1.len, mirror_cb, &m));
	CHECK_OK(brs_text_apply(b, op2.data, op2.len, mirror_cb, &m));
	CHECK_OK(brs_text_apply(b, op3.data, op3.len, mirror_cb, &m));
	CHECK_EQ_INT(m.calls, 0);
	CHECK(same_state(a, b));

	// out of order: refused, nothing changes
	CHECK_EQ_INT(brs_text_apply(c, op3.data, op3.len, NULL, NULL), BRS_ERR_MISSING);
	CHECK_EQ_INT(brs_text_apply(c, op2.data, op2.len, NULL, NULL), BRS_ERR_MISSING);
	CHECK_EQ_INT(brs_text_length(c), 0);
	CHECK_OK(brs_text_apply(c, op1.data, op1.len, NULL, NULL));
	CHECK(text_is(c, "abc"));

	// malformed
	uint8_t v2[64];
	memcpy(v2, op1.data, op1.len);
	v2[0] = 2;
	CHECK_EQ_INT(brs_text_apply(c, v2, op1.len, NULL, NULL), BRS_ERR_VERSION);
	v2[0] = 1;
	v2[1] = 9;
	CHECK_EQ_INT(brs_text_apply(c, v2, op1.len, NULL, NULL), BRS_ERR_CORRUPT);
	CHECK_EQ_INT(brs_text_apply(c, op2.data, op2.len - 1, NULL, NULL), BRS_ERR_CORRUPT);
	CHECK_EQ_INT(brs_text_apply(c, op2.data, 0, NULL, NULL), BRS_ERR_CORRUPT);
	CHECK_EQ_INT(brs_text_apply(c, NULL, 0, NULL, NULL), BRS_ERR_CORRUPT);
	memcpy(v2, op2.data, op2.len);
	v2[op2.len] = 0;
	CHECK_EQ_INT(brs_text_apply(c, v2, op2.len + 1, NULL, NULL), BRS_ERR_CORRUPT);
	CHECK(text_is(c, "abc"));
	CHECK_OK(brs_text_apply(c, op3.data, op3.len, NULL, NULL)); // deletes b and c: there now
	CHECK(text_is(c, "a"));

	// an insert that partly overlaps ids t has is forged
	brs_buf_t fake = BRS_BUF_INIT;
	brs_text_t *e  = brs_text_new();
	uint64_t s2	   = 3;
	CHECK_OK(ins(e, 1, &s2, 0, "xyz", &fake));
	CHECK_EQ_INT(brs_text_apply(c, fake.data, fake.len, NULL, NULL), BRS_ERR_CORRUPT);
	CHECK(text_is(c, "a"));
	brs_buf_free(&fake);
	brs_text_free(e);
	brs_buf_free(&op1);
	brs_buf_free(&op2);
	brs_buf_free(&op3);
	brs_buf_free(&m.b);
	brs_text_free(a);
	brs_text_free(b);
	brs_text_free(c);
}

static void dev_cb(void *arg, uint64_t device, uint64_t max_seq) {
	uint64_t *v = arg;
	v[0]++;
	v[1] ^= device;
	v[2] += max_seq;
}

TEST(encode_decode) {
	brs_text_t *a = brs_text_new(), *b = brs_text_new(), *x = NULL;
	brs_buf_t op = BRS_BUF_INIT, e1 = BRS_BUF_INIT, e2 = BRS_BUF_INIT;
	uint64_t sa = 1, sb = 100;
	CHECK_OK(ins(a, 0xA000000000000000ULL, &sa, 0, "Привіт ", &op));
	CHECK_OK(brs_text_apply(b, op.data, op.len, NULL, NULL));
	CHECK_OK(ins(b, 0xB, &sb, 7, "світе", &op));
	CHECK_OK(brs_text_apply(a, op.data, op.len, NULL, NULL));
	CHECK_OK(del(a, 2, 3, &op));
	CHECK_OK(brs_text_apply(b, op.data, op.len, NULL, NULL));
	CHECK_OK(ins(a, 0xA000000000000000ULL, &sa, 2, "😀", &op));
	CHECK_OK(brs_text_apply(b, op.data, op.len, NULL, NULL));
	CHECK(text_is(a, "Пр😀т світе"));

	CHECK_OK(brs_text_encode(a, &e1));
	CHECK_OK(brs_text_encode(b, &e2));
	CHECK(e1.len == e2.len && memcmp(e1.data, e2.data, e1.len) == 0);
	CHECK_OK(brs_text_decode(&x, e1.data, e1.len));
	CHECK(text_is(x, "Пр😀т світе"));
	brs_buf_reset(&e2);
	CHECK_OK(brs_text_encode(x, &e2));
	CHECK(e1.len == e2.len && memcmp(e1.data, e2.data, e1.len) == 0);
	uint64_t va[3] = {0}, vx[3] = {0};
	brs_text_devices(a, dev_cb, va);
	brs_text_devices(x, dev_cb, vx);
	CHECK_EQ_U64(va[0], 2);
	CHECK(memcmp(va, vx, sizeof va) == 0);
	// the decoded text goes on like the original
	CHECK_OK(ins(x, 0xB, &sb, 0, "!", &op));
	CHECK_OK(brs_text_apply(a, op.data, op.len, NULL, NULL));
	CHECK(same_state(a, x));
	brs_text_free(x);
	x = NULL;

	// errors
	CHECK_EQ_INT(brs_text_decode(&x, e1.data, e1.len - 1), BRS_ERR_CORRUPT);
	CHECK(!x);
	CHECK_OK(brs_buf_put_u8(&e1, 0));
	CHECK_EQ_INT(brs_text_decode(&x, e1.data, e1.len), BRS_ERR_CORRUPT);
	e1.data[0] = 2;
	CHECK_EQ_INT(brs_text_decode(&x, e1.data, e1.len), BRS_ERR_VERSION);
	CHECK_EQ_INT(brs_text_decode(&x, e1.data, 0), BRS_ERR_CORRUPT);
	CHECK_EQ_INT(brs_text_decode(&x, NULL, 0), BRS_ERR_CORRUPT);

	// empty
	brs_text_t *empty = brs_text_new();
	brs_buf_reset(&e1);
	CHECK_OK(brs_text_encode(empty, &e1));
	CHECK_OK(brs_text_decode(&x, e1.data, e1.len));
	CHECK_EQ_INT(brs_text_length(x), 0);
	brs_text_free(x);
	brs_text_free(empty);
	brs_buf_free(&op);
	brs_buf_free(&e1);
	brs_buf_free(&e2);
	brs_text_free(a);
	brs_text_free(b);
}

TEST(merge_states) {
	brs_text_t *a = brs_text_new(), *b = brs_text_new(), *ops = brs_text_new();
	brs_buf_t op = BRS_BUF_INIT, ab = BRS_BUF_INIT, ba = BRS_BUF_INIT;
	uint64_t sa = 1, sb = 1;
	CHECK_OK(ins(a, 10, &sa, 0, "shared text", &op));
	CHECK_OK(brs_text_apply(b, op.data, op.len, NULL, NULL));
	CHECK_OK(brs_text_apply(ops, op.data, op.len, NULL, NULL));
	// concurrent edits, kept as ops for a third replica
	brs_buf_t log = BRS_BUF_INIT;
	CHECK_OK(ins(a, 10, &sa, 6, "A-", &op));
	CHECK_OK(brs_buf_put_bytes(&log, op.data, op.len));
	CHECK_OK(del(a, 0, 2, &op));
	CHECK_OK(brs_buf_put_bytes(&log, op.data, op.len));
	CHECK_OK(ins(b, 20, &sb, 6, "B-", &op));
	CHECK_OK(brs_buf_put_bytes(&log, op.data, op.len));
	CHECK_OK(del(b, 9, 4, &op));
	CHECK_OK(brs_buf_put_bytes(&log, op.data, op.len));
	CHECK_OK(ins(b, 20, &sb, 0, "Б", &op));
	CHECK_OK(brs_buf_put_bytes(&log, op.data, op.len));
	brs_reader_t r;
	brs_reader_init(&r, log.data, log.len);
	while (brs_reader_left(&r)) {
		size_t len;
		const uint8_t *p = brs_get_bytes(&r, &len);
		CHECK_OK(brs_text_apply(ops, p, len, NULL, NULL));
	}

	brs_text_t *m1 = copy_of(a), *m2 = copy_of(b), *m3 = brs_text_new();
	struct mirror_t m = {BRS_BUF_INIT, 0, 0};
	mirror_reset(&m, m1);
	CHECK_OK(brs_text_merge(m1, b, mirror_cb, &m));
	CHECK(mirror_ok(&m, m1));
	CHECK_OK(brs_text_merge(m2, a, NULL, NULL));
	mirror_reset(&m, m3);
	CHECK_OK(brs_text_merge(m3, a, mirror_cb, &m));
	CHECK(mirror_ok(&m, m3));
	CHECK_OK(brs_text_merge(m3, b, mirror_cb, &m));
	CHECK(mirror_ok(&m, m3));
	CHECK(same_state(m1, ops));
	CHECK(same_state(m2, ops));
	CHECK(same_state(m3, ops));
	CHECK_OK(brs_text_merge(m3, m3, NULL, NULL));
	CHECK_OK(brs_text_merge(m3, ops, mirror_cb, &m));
	CHECK(same_state(m3, ops));
	char *s = text_of(ops);
	CHECK(s && (strcmp(s, "БaredA-B- ") == 0 || strcmp(s, "БaredB-A- ") == 0));
	free(s);
	brs_text_free(m1);
	brs_text_free(m2);
	brs_text_free(m3);
	brs_buf_free(&m.b);
	brs_buf_free(&log);
	brs_buf_free(&op);
	brs_buf_free(&ab);
	brs_buf_free(&ba);
	brs_text_free(a);
	brs_text_free(b);
	brs_text_free(ops);
}


/* =========================================================
 * non-interleaving: concurrent typing at one place stays in one piece
 * ========================================================= */

// each code point of s typed as its own op at pos (forward: pos, pos + 1, ...; backward: pos
// each time); ops appended to log as bytes
static int type(brs_text_t *t, uint64_t dev, uint64_t *seq, size_t pos, const char *s, bool backward, uint64_t gap, brs_buf_t *log) {
	brs_buf_t op   = BRS_BUF_INIT;
	const size_t n = brs_utf8_count(s, strlen(s));
	int rc		   = BRS_OK;
	for (size_t i = 0; rc >= 0 && i < n; i++) {
		const size_t k = backward ? n - 1 - i : i;
		const size_t a = brs_utf8_offset(s, strlen(s), k), b = brs_utf8_offset(s, strlen(s), k + 1);
		uint64_t used = 0;
		brs_buf_reset(&op);
		rc = brs_text_insert(t, dev, *seq, backward ? pos : pos + i, s + a, b - a, &op, &used);
		*seq += used + gap;
		if (rc >= 0)
			rc = brs_buf_put_bytes(log, op.data, op.len);
	}
	brs_buf_free(&op);
	return rc;
}

static int replay(brs_text_t *t, const brs_buf_t *log) {
	brs_reader_t r;
	brs_reader_init(&r, log->data, log->len);
	while (brs_reader_left(&r)) {
		size_t len;
		const uint8_t *p = brs_get_bytes(&r, &len);
		if (!p)
			return BRS_ERR_CORRUPT;
		BRS_TRY(brs_text_apply(t, p, len, NULL, NULL));
	}
	return BRS_OK;
}

// two replicas with base, typing x and y concurrently at pos
static bool no_interleave(const char *base, size_t pos, uint64_t da, uint64_t db, const char *x, const char *y, bool xb, bool yb,
		uint64_t gap) {
	brs_text_t *a = brs_text_new(), *b = brs_text_new();
	brs_buf_t la = BRS_BUF_INIT, lb = BRS_BUF_INIT;
	uint64_t sa = 1000, sb = 1;
	bool ok = !*base || (ins(a, da, &sa, 0, base, &la) == BRS_OK && brs_text_apply(b, la.data, la.len, NULL, NULL) == BRS_OK);
	brs_buf_reset(&la);
	ok				  = ok && type(a, da, &sa, pos, x, xb, gap, &la) == BRS_OK && type(b, db, &sb, pos, y, yb, gap, &lb) == BRS_OK;
	ok				  = ok && replay(a, &lb) == BRS_OK && replay(b, &la) == BRS_OK;
	const size_t size = strlen(base) + strlen(x) + strlen(y) + 1, off = brs_utf8_offset(base, strlen(base), pos);
	char *s = text_of(a), *want1 = malloc(size), *want2 = malloc(size);
	snprintf(want1, size, "%.*s%s%s%s", (int)off, base, x, y, base + off);
	snprintf(want2, size, "%.*s%s%s%s", (int)off, base, y, x, base + off);
	ok = ok && s && (strcmp(s, want1) == 0 || strcmp(s, want2) == 0) && same_state(a, b);
	if (!ok)
		fprintf(stderr, "    \"%s\" + \"%s\"%s \"%s\"%s at %zu: \"%s\"\n", base, x, xb ? " (backward)" : "", y, yb ? " (backward)" : "",
				pos, s ? s : "(null)");
	free(s);
	free(want1);
	free(want2);
	brs_buf_free(&la);
	brs_buf_free(&lb);
	brs_text_free(a);
	brs_text_free(b);
	return ok;
}

TEST(no_interleaving) {
	const uint64_t devs[][2] = {
			{1,						2					 },
			   {2,					   1					},
			  {0x8000000000000001ULL, 5					   },
			 {5,					 0x8000000000000001ULL}
	   };
	const char *bases[] = {"", "12", "Привіт"};
	for (size_t d = 0; d < BRS_ARRAY_SIZE(devs); d++)
		for (size_t bi = 0; bi < BRS_ARRAY_SIZE(bases); bi++) {
			const size_t len = brs_utf8_count(bases[bi], strlen(bases[bi]));
			for (size_t pos = 0; pos <= len; pos++)
				for (int dir = 0; dir < 4; dir++)
					for (uint64_t gap = 0; gap < 2; gap++)
						CHECK(no_interleave(bases[bi], pos, devs[d][0], devs[d][1], "abc", "xyz😀", dir & 1, dir & 2, gap));
		}
}

// three replicas typing at one place
TEST(no_interleaving_three) {
	brs_text_t *t[3];
	brs_buf_t log[3]	 = {BRS_BUF_INIT, BRS_BUF_INIT, BRS_BUF_INIT};
	const char *words[3] = {"aaa", "bbb", "ccc"};
	for (int i = 0; i < 3; i++) {
		uint64_t seq = 1;
		t[i]		 = brs_text_new();
		CHECK_OK(type(t[i], (uint64_t)(3 - i), &seq, 0, words[i], i == 1, 0, &log[i]));
	}
	for (int i = 0; i < 3; i++)
		for (int j = 0; j < 3; j++)
			if (i != j)
				CHECK_OK(replay(t[i], &log[j]));
	char *s = text_of(t[0]);
	CHECK(s && strlen(s) == 9);
	for (int i = 0; s && i < 3; i++)
		CHECK(strstr(s, words[i]));
	CHECK(same_state(t[0], t[1]) && same_state(t[0], t[2]));
	free(s);
	for (int i = 0; i < 3; i++) {
		brs_buf_free(&log[i]);
		brs_text_free(t[i]);
	}
}


/* =========================================================
 * undo of deletes: each deleted range goes back right after its own last id
 * ========================================================= */

// put a deleted text back the way an undo does: each range of runs (from brs_text_ids before
// the delete, in text order) right after its own last id, with the matching slice of text.
// m (if not NULL) follows through the reported positions, each op goes to sink, seqs (if not
// NULL) gets the first new seq of each range
static int restore(brs_text_t *t, uint64_t dev, uint64_t *seq, const struct brs_text_range_t *runs, size_t n, const char *text, size_t len,
		struct mirror_t *m, int (*sink)(void *arg, const brs_buf_t *op), void *arg, uint64_t *seqs) {
	brs_buf_t op = BRS_BUF_INIT;
	int rc		 = BRS_OK;
	for (size_t i = 0, off = 0; rc >= 0 && i < n; i++) {
		const size_t nb					 = brs_utf8_offset(text + off, len - off, runs[i].len);
		const struct brs_text_id_t after = {runs[i].device, runs[i].seq + runs[i].len - 1};
		uint64_t used					 = 0;
		size_t pos						 = 0;
		brs_buf_reset(&op);
		if (seqs)
			seqs[i] = *seq;
		rc = brs_text_insert_after(t, dev, *seq, &after, text + off, nb, &op, &used, &pos);
		*seq += used;
		if (rc >= 0 && used != runs[i].len)
			rc = BRS_ERR_INVALID;
		if (rc >= 0 && m)
			rc = splice(&m->b, pos, 0, text + off, nb);
		if (rc >= 0 && sink)
			rc = sink(arg, &op);
		off += nb;
	}
	brs_buf_free(&op);
	return rc;
}

static int sink_buf(void *arg, const brs_buf_t *op) { return brs_buf_put_bytes(arg, op->data, op->len); }

// an undo history kept the way the store keeps it: an insert remembers its ids, a delete the
// ids and text it took; putting a delete back maps the old ids to the new ones in the inserts
struct ustep_t {
	bool ins;
	bool undone;
	struct brs_text_range_t *runs;
	size_t n;
	char *text;
	size_t len;
	char *before; // the text before the step
};

struct undo_t {
	brs_text_t *t;
	uint64_t dev;
	uint64_t seq;
	struct ustep_t v[64];
	size_t n;
	brs_buf_t log; // every op, for a second replica
};

static int u_add_run(struct ustep_t *st, struct brs_text_range_t r) {
	struct brs_text_range_t *v = realloc(st->runs, (st->n + 1) * sizeof *v);
	if (!v)
		return BRS_ERR_NOMEM;
	st->runs		  = v;
	st->runs[st->n++] = r;
	return BRS_OK;
}

static int u_insert(struct undo_t *u, size_t pos, const char *text) {
	struct ustep_t *st = &u->v[u->n++];
	brs_buf_t op	   = BRS_BUF_INIT;
	uint64_t used	   = 0;
	*st				   = (struct ustep_t){.ins = true, .before = text_of(u->t)};
	const uint64_t seq = u->seq;
	int rc			   = brs_text_insert(u->t, u->dev, seq, pos, text, strlen(text), &op, &used);
	u->seq += used + 1; // a gap, as other ops take seqs too
	if (rc >= 0)
		rc = u_add_run(st, (struct brs_text_range_t){u->dev, seq, used});
	if (rc >= 0)
		rc = sink_buf(&u->log, &op);
	brs_buf_free(&op);
	return rc;
}

static int u_delete(struct undo_t *u, size_t pos, size_t count) {
	struct ustep_t *st = &u->v[u->n++];
	brs_buf_t op = BRS_BUF_INIT, d = BRS_BUF_INIT;
	*st	   = (struct ustep_t){.before = text_of(u->t)};
	int rc = brs_text_ids(u->t, pos, count, &st->runs, &st->n);
	if (rc >= 0)
		rc = brs_text_delete(u->t, pos, count, &op, &d);
	if (rc >= 0)
		rc = sink_buf(&u->log, &op);
	if (rc >= 0 && !(st->text = malloc(d.len + 1)))
		rc = BRS_ERR_NOMEM;
	if (rc >= 0) {
		memcpy(st->text, d.data, d.len);
		st->len = d.len;
	}
	brs_buf_free(&op);
	brs_buf_free(&d);
	return rc;
}

static int u_undo(struct undo_t *u, size_t i) {
	struct ustep_t *st = &u->v[i];
	st->undone		   = true;
	if (st->ins) {
		brs_buf_t op = BRS_BUF_INIT;
		int rc		 = brs_text_delete_ids(u->t, st->runs, st->n, NULL, NULL, &op);
		if (rc == BRS_OK)
			rc = sink_buf(&u->log, &op);
		brs_buf_free(&op);
		return rc;
	}
	uint64_t *seqs = malloc((st->n + 1) * sizeof *seqs);
	if (!seqs)
		return BRS_ERR_NOMEM;
	int rc = restore(u->t, u->dev, &u->seq, st->runs, st->n, st->text, st->len, NULL, sink_buf, &u->log, seqs);
	// the inserts that typed the put back code points own their copies now
	for (size_t j = 0; rc >= 0 && j < st->n; j++)
		for (size_t k = 0; rc >= 0 && k < u->n; k++) {
			struct ustep_t *x = &u->v[k];
			for (size_t r = 0, n = x->n; rc >= 0 && x->ins && r < n; r++) {
				const struct brs_text_range_t o = st->runs[j], y = x->runs[r];
				const uint64_t lo = MAX(o.seq, y.seq), hi = MIN(o.seq + o.len, y.seq + y.len);
				if (o.device == y.device && lo < hi)
					rc = u_add_run(x, (struct brs_text_range_t){u->dev, seqs[j] + (lo - o.seq), hi - lo});
			}
		}
	free(seqs);
	return rc;
}

static void u_free(struct undo_t *u) {
	for (size_t i = 0; i < u->n; i++) {
		free(u->v[i].runs);
		free(u->v[i].text);
		free(u->v[i].before);
	}
	brs_buf_free(&u->log);
	brs_text_free(u->t);
}

// the ops of u on a fresh replica give the same state
static bool u_replica_agrees(const struct undo_t *u) {
	brs_text_t *b = brs_text_new();
	const bool ok = b && replay(b, &u->log) == BRS_OK && same_state(b, u->t);
	brs_text_free(b);
	return ok;
}

TEST(insert_after) {
	brs_text_t *t = brs_text_new(), *b = brs_text_new();
	brs_buf_t op = BRS_BUF_INIT;
	uint64_t seq = 1, used = 0;
	size_t pos = 99;
	CHECK_OK(ins(t, 1, &seq, 0, "abc", &op));
	CHECK_OK(brs_text_apply(b, op.data, op.len, NULL, NULL));
	const struct brs_text_id_t a_id = {1, 1}, b_id = {1, 2}, c_id = {1, 3}, zero = {0, 0}, unknown = {1, 99};
#define AFTER(id, s)                                                                                                                       \
	(brs_buf_reset(&op), brs_text_insert_after(t, 2, seq, id, s, strlen(s), &op, &used, &pos) >= 0 &&                                      \
								 (seq += used, brs_text_apply(b, op.data, op.len, NULL, NULL) == BRS_OK))
	CHECK(AFTER(&a_id, "X"));
	CHECK_EQ_INT(pos, 1);
	CHECK(AFTER(NULL, "S"));
	CHECK_EQ_INT(pos, 0);
	CHECK(AFTER(&zero, "Ї"));
	CHECK_EQ_INT(pos, 0);
	CHECK(AFTER(&c_id, "E"));
	CHECK_EQ_INT(pos, 6);
	CHECK(text_is(t, "ЇSaXbcE"));
	CHECK_OK(del(t, 4, 2, &op)); // "bc"
	CHECK_OK(brs_text_apply(b, op.data, op.len, NULL, NULL));
	CHECK(AFTER(&b_id, "B")); // right after the tombstone, before c's
	CHECK_EQ_INT(pos, 4);
	CHECK(AFTER(&c_id, "C"));
	CHECK_EQ_INT(pos, 5);
	CHECK(AFTER(&b_id, "😀")); // the newest right behind the tombstone
	CHECK_EQ_INT(pos, 4);
	CHECK(text_is(t, "ЇSaX😀BCE"));
	CHECK(same_state(t, b));
#undef AFTER
	CHECK_EQ_INT(brs_text_insert_after(t, 2, seq, &unknown, "x", 1, &op, NULL, NULL), BRS_ERR_NOTFOUND);
	CHECK_EQ_INT(brs_text_insert_after(t, 2, seq, &a_id, "\xff", 1, &op, NULL, NULL), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_text_insert_after(t, 1, 3, &a_id, "x", 1, &op, NULL, NULL), BRS_ERR_INVALID); // ids taken
	CHECK(text_is(t, "ЇSaX😀BCE"));
	brs_buf_free(&op);
	brs_text_free(t);
	brs_text_free(b);
}

// a range of brs_text_ids never spans a tombstone, even when the seqs go on
TEST(ids_stop_at_tombstones) {
	brs_text_t *t = brs_text_new();
	uint64_t seq = 1, other = 50;
	CHECK_OK(ins(t, 1, &seq, 0, "ab", NULL));
	CHECK_OK(ins(t, 2, &other, 1, "Y", NULL)); // aYb
	CHECK_OK(ins(t, 1, &seq, 3, "c", NULL));   // aYbc: b, c have seqs 2, 3
	CHECK_OK(del(t, 1, 1, NULL));			   // ab c
	CHECK(text_is(t, "abc"));
	struct brs_text_range_t *ids = NULL;
	size_t n					 = 0;
	CHECK_OK(brs_text_ids(t, 0, 3, &ids, &n));
	CHECK_EQ_INT(n, 2); // a | b c
	CHECK_EQ_U64(ids[0].len, 1);
	CHECK_EQ_U64(ids[1].seq, 2);
	CHECK_EQ_U64(ids[1].len, 2);
	free(ids);
	brs_text_free(t);
}

static bool next_perm(size_t *p, size_t n) {
	size_t i = n - 1;
	while (i > 0 && p[i - 1] >= p[i])
		i--;
	if (i == 0)
		return false;
	size_t j = n - 1;
	while (p[j] <= p[i - 1])
		j--;
	size_t x = p[i - 1];
	p[i - 1] = p[j];
	p[j]	 = x;
	for (size_t a = i, b = n - 1; a < b; a++, b--) {
		x	 = p[a];
		p[a] = p[b];
		p[b] = x;
	}
	return true;
}

// deletes done one after another, put back in every order
static bool undo_every_order(const char *text, const size_t (*dels)[2], size_t n) {
	size_t perm[8];
	for (size_t i = 0; i < n; i++)
		perm[i] = i;
	bool ok = true;
	do {
		struct undo_t u = {.t = brs_text_new(), .dev = 7, .seq = 1};
		ok				= ok && u.t && u_insert(&u, 0, text) == BRS_OK;
		for (size_t i = 0; ok && i < n; i++)
			ok = u_delete(&u, dels[i][0], dels[i][1]) == BRS_OK;
		for (size_t i = 0; ok && i < n; i++)
			ok = u_undo(&u, 1 + perm[i]) == BRS_OK;
		ok = ok && text_is(u.t, text) && u_replica_agrees(&u);
		u_free(&u);
	} while (ok && next_perm(perm, n));
	return ok;
}

TEST(undo_deletes_in_any_order) {
	const size_t backspaces[][2] = {
			{10, 1},
			{9,	 1},
			   {8,	1},
			  {7,  1},
			 {6,  1}
	   };
	CHECK(undo_every_order("hello world", backspaces, 5));
	const size_t word_space[][2] = {
			{6, 5},
			   {5, 1}
	 };
	CHECK(undo_every_order("hello world", word_space, 2));
	// a word, then the spaces on both sides, then across all of it
	const size_t around[][2] = {
			{4, 3},
			   {3, 2},
			  {1, 3},
			 {0, 4}
	   };
	CHECK(undo_every_order("one two three", around, 4));
	// forward deletes at one place, and overlapping spans
	const size_t forward[][2] = {
			{2, 1},
			   {2, 1},
			  {2, 2},
			 {1, 3},
			{0, 2}
	  };
	CHECK(undo_every_order("Привіт, 😀 світе", forward, 5));
}

// random deletes over a text typed in pieces, put back in a random order or last first
TEST(undo_random_deletes) {
	uint64_t rng = seed_mix(master_seed ^ 0xde1e7e);
	for (int iter = 0; iter < 400; iter++) {
		struct undo_t u = {.t = brs_text_new(), .dev = 3 + (uint64_t)iter, .seq = 1};
		CHECK(u.t);
		const size_t pieces = 3 + test_rand(&rng) % 12;
		for (size_t i = 0; i < pieces; i++) {
			char text[32] = "";
			for (size_t k = 1 + test_rand(&rng) % 5; k > 0; k--)
				strcat(text, ALPHABET[test_rand(&rng) % BRS_ARRAY_SIZE(ALPHABET)]);
			CHECK_OK(u_insert(&u, test_rand(&rng) % (brs_text_length(u.t) + 1), text));
		}
		char *original	   = text_of(u.t);
		const size_t first = u.n;
		const size_t ndel  = 1 + test_rand(&rng) % 8;
		for (size_t i = 0; i < ndel && brs_text_length(u.t) > 0; i++) {
			const size_t len = brs_text_length(u.t), pos = test_rand(&rng) % len;
			CHECK_OK(u_delete(&u, pos, 1 + test_rand(&rng) % MIN(6, len - pos)));
		}
		size_t order[16];
		const size_t m = u.n - first;
		for (size_t i = 0; i < m; i++)
			order[i] = first + (iter % 3 == 0 ? m - 1 - i : i);
		for (size_t i = m; iter % 3 != 0 && i > 1; i--) {
			const size_t j = test_rand(&rng) % i, x = order[i - 1];
			order[i - 1] = order[j];
			order[j]	 = x;
		}
		for (size_t i = 0; i < m; i++)
			CHECK_OK(u_undo(&u, order[i]));
		const bool ok = text_is(u.t, original) && u_replica_agrees(&u);
		if (!ok)
			fprintf(stderr, "    BRS_TEST_SEED=%#" PRIx64 ", iteration %d\n", master_seed, iter);
		free(original);
		u_free(&u);
		CHECK(ok);
	}
}

// random typing and deleting, undone last first: after each undo the text is the one before
// that step
TEST(undo_random_edits) {
	uint64_t rng = seed_mix(master_seed ^ 0x0dd);
	for (int iter = 0; iter < 400; iter++) {
		struct undo_t u = {.t = brs_text_new(), .dev = 0x8000000000000000ULL + (uint64_t)iter, .seq = 1};
		CHECK(u.t);
		const size_t steps = 2 + test_rand(&rng) % 30;
		for (size_t i = 0; i < steps; i++) {
			const size_t len = brs_text_length(u.t);
			if (len == 0 || test_rand(&rng) % 2) {
				char text[32] = "";
				for (size_t k = 1 + test_rand(&rng) % 4; k > 0; k--)
					strcat(text, ALPHABET[test_rand(&rng) % BRS_ARRAY_SIZE(ALPHABET)]);
				CHECK_OK(u_insert(&u, test_rand(&rng) % (len + 1), text));
			} else {
				const size_t pos = test_rand(&rng) % len;
				CHECK_OK(u_delete(&u, pos, 1 + test_rand(&rng) % MIN(5, len - pos)));
			}
		}
		bool ok = true;
		for (size_t i = u.n; ok && i-- > 0;) {
			ok = u_undo(&u, i) == BRS_OK && text_is(u.t, u.v[i].before);
			if (!ok)
				fprintf(stderr, "    BRS_TEST_SEED=%#" PRIx64 ", iteration %d, undo of step %zu (%s)\n", master_seed, iter, i,
						u.v[i].ins ? "insert" : "delete");
		}
		ok = ok && u_replica_agrees(&u);
		u_free(&u);
		CHECK(ok);
	}
}

// a put back text and inserts of another replica at the same place
TEST(undo_concurrent) {
	brs_text_t *a = brs_text_new(), *b = brs_text_new();
	brs_buf_t op = BRS_BUF_INIT, la = BRS_BUF_INIT, lb = BRS_BUF_INIT;
	uint64_t sa = 1, sb = 1, used = 0;
	size_t pos;
	CHECK_OK(ins(a, 1, &sa, 0, "abc", &op));
	CHECK_OK(brs_text_apply(b, op.data, op.len, NULL, NULL));
	struct brs_text_range_t *ids = NULL;
	size_t n					 = 0;
	CHECK_OK(brs_text_ids(a, 1, 1, &ids, &n));
	CHECK_OK(del(a, 1, 1, &op));
	CHECK_OK(brs_text_apply(b, op.data, op.len, NULL, NULL));
	// a puts "b" back while b types at the same place, once plainly, once after the tombstone
	CHECK_OK(restore(a, 1, &sa, ids, n, "b", 1, NULL, sink_buf, &la, NULL));
	CHECK_OK(ins(b, 2, &sb, 1, "X", &op));
	CHECK_OK(sink_buf(&lb, &op));
	brs_buf_reset(&op);
	const struct brs_text_id_t after = {ids[0].device, ids[0].seq};
	CHECK_OK(brs_text_insert_after(b, 2, sb, &after, "Y", 1, &op, &used, &pos));
	CHECK_EQ_INT(pos, 1);
	CHECK_OK(sink_buf(&lb, &op));
	CHECK_OK(replay(a, &lb));
	CHECK_OK(replay(b, &la));
	CHECK(same_state(a, b));
	char *s = text_of(a);
	CHECK(s && strlen(s) == 5 && s[0] == 'a' && s[4] == 'c' && strchr(s, 'b') && strchr(s, 'X') && strchr(s, 'Y'));
	CHECK(s && strstr(s, "YX")); // Y went before X at b, and stays there
	free(s);
	free(ids);
	brs_buf_free(&op);
	brs_buf_free(&la);
	brs_buf_free(&lb);
	brs_text_free(a);
	brs_text_free(b);
}


/* =========================================================
 * randomized convergence
 *
 * Replicas edit at random; every op reaches every other replica in a random interleaving
 * that keeps each sender's order, and is retried when its dependencies are not there yet.
 * Observers built by merging two replicas' states get every op again from the start (most are
 * duplicates). Each replica keeps a mirror of its text through the change callbacks only.
 * ========================================================= */

#define SIM_MAX 8
#define SIM_SNAPS 4

struct oplog_t {
	brs_buf_t *v;
	size_t n;
	size_t cap;
};

// a delete as an undo keeps it
struct drec_t {
	struct brs_text_range_t *runs;
	size_t n;
	char *text;
	size_t len;
};

struct rep_t {
	brs_text_t *t;
	uint64_t device; // 0: an observer, it makes no ops
	uint64_t seq;
	size_t cursor;
	struct mirror_t m;
	size_t next[SIM_MAX];
	struct drec_t dels[16]; // the last deletes, to put back
	size_t ndels;
};

struct sim_t {
	uint64_t rng;
	size_t nrep;
	size_t nprod;
	struct rep_t rep[SIM_MAX];
	struct oplog_t log[SIM_MAX];
	brs_buf_t snaps[SIM_SNAPS];
	size_t nsnaps;
	char fail[200];
};

static uint64_t rnd(struct sim_t *s, uint64_t n) { return n ? test_rand(&s->rng) % n : 0; }

#define SIM_CHECK(s, cond)                                                                                                                 \
	do {                                                                                                                                   \
		if (!(cond)) {                                                                                                                     \
			snprintf((s)->fail, sizeof(s)->fail, "%s:%d: %s", __FILE__, __LINE__, #cond);                                                  \
			return false;                                                                                                                  \
		}                                                                                                                                  \
	} while (0)

static int log_add(struct oplog_t *l, const brs_buf_t *op) {
	if (l->n == l->cap) {
		const size_t cap = l->cap ? l->cap * 2 : 16;
		brs_buf_t *v	 = realloc(l->v, cap * sizeof *v);
		if (!v)
			return BRS_ERR_NOMEM;
		l->v   = v;
		l->cap = cap;
	}
	brs_buf_init(&l->v[l->n]);
	BRS_TRY(brs_buf_append(&l->v[l->n], op->data, op->len));
	l->n++;
	return BRS_OK;
}

static int sink_log(void *arg, const brs_buf_t *op) { return log_add(arg, op); }

static bool sim_local(struct sim_t *s, struct rep_t *r, struct oplog_t *log) {
	brs_buf_t op = BRS_BUF_INIT, d = BRS_BUF_INIT;
	const size_t len	= brs_text_length(r->t);
	const uint64_t kind = rnd(s, 100);
	bool ok				= true;
	if (kind >= 92 && r->ndels) {
		// an undo of one of the recent deletes (not necessarily the last)
		const size_t i	  = rnd(s, r->ndels);
		struct drec_t *d0 = &r->dels[i];
		ok				  = restore(r->t, r->device, &r->seq, d0->runs, d0->n, d0->text, d0->len, &r->m, sink_log, log, NULL) == BRS_OK;
		free(d0->runs);
		free(d0->text);
		r->dels[i] = r->dels[--r->ndels];
		ok		   = ok && mirror_ok(&r->m, r->t);
		brs_buf_free(&op);
		brs_buf_free(&d);
		SIM_CHECK(s, ok);
		return true;
	}
	if (len == 0 || kind < 55) {
		char text[32]  = "";
		const size_t n = 1 + rnd(s, 3);
		for (size_t i = 0; i < n; i++)
			strcat(text, ALPHABET[rnd(s, BRS_ARRAY_SIZE(ALPHABET))]);
		const size_t pos = rnd(s, 3) && r->cursor <= len ? r->cursor : rnd(s, len + 1);
		r->seq += rnd(s, 4) == 0 ? rnd(s, 3) : 0;
		uint64_t used = 0;
		ok			  = brs_text_insert(r->t, r->device, r->seq, pos, text, strlen(text), &op, &used) == BRS_OK && used == n;
		r->seq += used;
		r->cursor = pos + n;
		ok		  = ok && splice(&r->m.b, pos, 0, text, strlen(text)) == BRS_OK;
	} else if (kind < 85) {
		const size_t pos = rnd(s, len), count = 1 + rnd(s, MIN(4, len - pos));
		const size_t a	  = brs_utf8_offset((const char *)r->m.b.data, r->m.b.len, pos);
		const size_t b	  = brs_utf8_offset((const char *)r->m.b.data, r->m.b.len, pos + count);
		struct drec_t rec = {0};
		ok				  = brs_text_ids(r->t, pos, count, &rec.runs, &rec.n) == BRS_OK;
		ok = ok && brs_text_delete(r->t, pos, count, &op, &d) == BRS_OK && d.len == b - a && memcmp(d.data, r->m.b.data + a, d.len) == 0;
		if (ok && r->ndels < BRS_ARRAY_SIZE(r->dels) && (rec.text = malloc(d.len + 1))) {
			memcpy(rec.text, d.data, d.len);
			rec.len				= d.len;
			r->dels[r->ndels++] = rec;
		} else
			free(rec.runs);
		ok		  = ok && splice(&r->m.b, pos, count, NULL, 0) == BRS_OK;
		r->cursor = pos;
	} else {
		// undo-like: delete ids taken a moment ago
		const size_t pos = rnd(s, len), count = 1 + rnd(s, MIN(4, len - pos));
		struct brs_text_range_t *ids = NULL;
		size_t n					 = 0;
		ok							 = brs_text_ids(r->t, pos, count, &ids, &n) == BRS_OK && n > 0;
		ok							 = ok && brs_text_delete_ids(r->t, ids, n, mirror_cb, &r->m, &op) == BRS_OK;
		free(ids);
	}
	ok = ok && op.len > 0 && log_add(log, &op) == BRS_OK && mirror_ok(&r->m, r->t);
	brs_buf_free(&op);
	brs_buf_free(&d);
	SIM_CHECK(s, ok);
	return true;
}

// deliver the next op of sender to r; *progress if it was applied
static bool sim_deliver(struct sim_t *s, struct rep_t *r, size_t sender, bool *progress) {
	const brs_buf_t *op = &s->log[sender].v[r->next[sender]];
	const int rc		= brs_text_apply(r->t, op->data, op->len, mirror_cb, &r->m);
	SIM_CHECK(s, rc == BRS_OK || rc == BRS_ERR_MISSING);
	SIM_CHECK(s, mirror_ok(&r->m, r->t));
	if (rc == BRS_OK) {
		r->next[sender]++;
		*progress = true;
	}
	return true;
}

static bool sim_duplicate(struct sim_t *s, struct rep_t *r, size_t sender) {
	if (r->next[sender] == 0)
		return true;
	brs_buf_t before = BRS_BUF_INIT, after = BRS_BUF_INIT;
	const brs_buf_t *op = &s->log[sender].v[rnd(s, r->next[sender])];
	const size_t calls	= r->m.calls;
	bool ok = brs_text_encode(r->t, &before) == BRS_OK && brs_text_apply(r->t, op->data, op->len, mirror_cb, &r->m) == BRS_OK &&
			  brs_text_encode(r->t, &after) == BRS_OK && before.len == after.len && memcmp(before.data, after.data, before.len) == 0 &&
			  r->m.calls == calls;
	brs_buf_free(&before);
	brs_buf_free(&after);
	SIM_CHECK(s, ok);
	return true;
}

// a new observer: the merge of two replicas' states, checked both ways
static bool sim_observer(struct sim_t *s) {
	const size_t i = rnd(s, s->nprod), j = rnd(s, s->nprod);
	struct rep_t *o = &s->rep[s->nrep];
	memset(o, 0, sizeof *o);
	o->t = rnd(s, 4) ? copy_of(s->rep[i].t) : brs_text_new();
	SIM_CHECK(s, o->t);
	s->nrep++; // freed with the others from here
	mirror_reset(&o->m, o->t);
	if (brs_text_length(o->t) == 0)
		SIM_CHECK(s, brs_text_merge(o->t, s->rep[i].t, mirror_cb, &o->m) == BRS_OK);
	SIM_CHECK(s, brs_text_merge(o->t, s->rep[j].t, mirror_cb, &o->m) == BRS_OK);
	SIM_CHECK(s, mirror_ok(&o->m, o->t));
	brs_text_t *other = copy_of(s->rep[j].t);
	SIM_CHECK(s, other);
	const bool ok = brs_text_merge(other, s->rep[i].t, NULL, NULL) == BRS_OK && same_state(other, o->t);
	brs_text_free(other);
	SIM_CHECK(s, ok);
	return true;
}

static bool sim_final(struct sim_t *s) {
	// deliver everything
	for (bool progress = true; progress;) {
		progress = false;
		for (size_t r = 0; r < s->nrep; r++)
			for (size_t p = 0; p < s->nprod; p++)
				while (s->rep[r].next[p] < s->log[p].n) {
					bool moved = false;
					if (!sim_deliver(s, &s->rep[r], p, &moved))
						return false;
					if (!moved)
						break;
					progress = true;
				}
	}
	for (size_t r = 0; r < s->nrep; r++)
		for (size_t p = 0; p < s->nprod; p++)
			SIM_CHECK(s, s->rep[r].next[p] == s->log[p].n);

	brs_buf_t e0 = BRS_BUF_INIT, e = BRS_BUF_INIT;
	SIM_CHECK(s, brs_text_encode(s->rep[0].t, &e0) == BRS_OK);
	for (size_t r = 1; r < s->nrep; r++) {
		brs_buf_reset(&e);
		const bool ok = brs_text_encode(s->rep[r].t, &e) == BRS_OK && e.len == e0.len && memcmp(e.data, e0.data, e.len) == 0 &&
						brs_text_length(s->rep[r].t) == brs_text_length(s->rep[0].t);
		if (!ok) {
			char *a = text_of(s->rep[0].t), *b = text_of(s->rep[r].t);
			fprintf(stderr, "    replica 0: \"%s\"\n    replica %zu: \"%s\"\n", a, r, b);
			free(a);
			free(b);
			brs_buf_free(&e0);
			brs_buf_free(&e);
		}
		SIM_CHECK(s, ok);
	}
	brs_buf_free(&e);

	// decode, and merges: pairwise, and of the snapshots taken on the way
	brs_text_t *x = NULL;
	bool ok		  = brs_text_decode(&x, e0.data, e0.len) == BRS_OK && same_state(x, s->rep[0].t);
	brs_text_free(x);
	brs_buf_free(&e0);
	SIM_CHECK(s, ok);
	for (size_t i = 0; i < s->nrep; i++)
		for (size_t j = 0; j < s->nrep; j++) {
			x  = copy_of(s->rep[i].t);
			ok = x && brs_text_merge(x, s->rep[j].t, NULL, NULL) == BRS_OK && same_state(x, s->rep[0].t);
			brs_text_free(x);
			SIM_CHECK(s, ok);
		}
	struct mirror_t m = {BRS_BUF_INIT, 0, 0};
	x				  = brs_text_new();
	ok				  = x != NULL;
	for (size_t i = 0; ok && i < s->nsnaps; i++) {
		brs_text_t *snap = NULL;
		ok = brs_text_decode(&snap, s->snaps[i].data, s->snaps[i].len) == BRS_OK && brs_text_merge(x, snap, mirror_cb, &m) == BRS_OK &&
			 mirror_ok(&m, x);
		brs_text_free(snap);
	}
	ok = ok && brs_text_merge(x, s->rep[0].t, mirror_cb, &m) == BRS_OK && mirror_ok(&m, x) && same_state(x, s->rep[0].t);
	brs_text_free(x);
	brs_buf_free(&m.b);
	SIM_CHECK(s, ok);
	return true;
}

static bool sim_run(struct sim_t *s) {
	s->nprod = 3 + rnd(s, 3);
	s->nrep	 = s->nprod;
	for (size_t i = 0; i < s->nprod; i++) {
		struct rep_t *r = &s->rep[i];
		r->t			= brs_text_new();
		SIM_CHECK(s, r->t);
		// small, large and high-bit devices, so the unsigned order matters
		const uint64_t kind = rnd(s, 3);
		r->device			= (kind == 0 ? 1 + i : kind == 1 ? (test_rand(&s->rng) | 1) : (UINT64_MAX - i)) ^ (i << 8);
		for (size_t j = 0; j < i; j++)
			if (s->rep[j].device == r->device)
				r->device += 1 + i;
		r->seq = 1 + rnd(s, 5);
	}
	const size_t steps = 20 + rnd(s, 120);
	for (size_t step = 0; step < steps; step++) {
		const uint64_t what = rnd(s, 100);
		if (what < 45) {
			const size_t p = rnd(s, s->nprod);
			if (!sim_local(s, &s->rep[p], &s->log[p]))
				return false;
		} else if (what < 92) {
			struct rep_t *r = &s->rep[rnd(s, s->nrep)];
			const size_t p	= rnd(s, s->nprod);
			if (r != &s->rep[p] && r->next[p] < s->log[p].n) {
				bool moved = false;
				if (!sim_deliver(s, r, p, &moved))
					return false;
			}
		} else if (what < 95) {
			struct rep_t *r = &s->rep[rnd(s, s->nrep)];
			const size_t p	= rnd(s, s->nprod);
			if (r != &s->rep[p] && !sim_duplicate(s, r, p))
				return false;
		} else if (what < 98) {
			if (s->nrep < SIM_MAX && !sim_observer(s))
				return false;
		} else if (s->nsnaps < SIM_SNAPS) {
			brs_buf_init(&s->snaps[s->nsnaps]);
			SIM_CHECK(s, brs_text_encode(s->rep[rnd(s, s->nrep)].t, &s->snaps[s->nsnaps++]) == BRS_OK);
		}
	}
	// the producers' own ops are applied
	for (size_t p = 0; p < s->nprod; p++)
		s->rep[p].next[p] = s->log[p].n;
	return sim_final(s);
}

static void sim_free(struct sim_t *s) {
	for (size_t i = 0; i < s->nrep; i++) {
		brs_text_free(s->rep[i].t);
		brs_buf_free(&s->rep[i].m.b);
		for (size_t j = 0; j < s->rep[i].ndels; j++) {
			free(s->rep[i].dels[j].runs);
			free(s->rep[i].dels[j].text);
		}
	}
	for (size_t i = 0; i < SIM_MAX; i++) {
		for (size_t j = 0; j < s->log[i].n; j++)
			brs_buf_free(&s->log[i].v[j]);
		free(s->log[i].v);
	}
	for (size_t i = 0; i < s->nsnaps; i++)
		brs_buf_free(&s->snaps[i]);
}


TEST(convergence) {
	const int scenarios = 3000;
	for (int i = 0; i < scenarios; i++) {
		struct sim_t *s = calloc(1, sizeof *s);
		CHECK(s);
		s->rng		  = seed_mix(master_seed + (uint64_t)i);
		const bool ok = sim_run(s);
		if (!ok)
			fprintf(stderr, "  BRS_TEST_SEED=%#" PRIx64 ", scenario %d: %s\n", master_seed, i, s->fail);
		sim_free(s);
		free(s);
		CHECK(ok);
	}
}


/* =========================================================
 * malformed input: random and mutated ops and states never crash
 * ========================================================= */

// a text that took a malformed op or state must still be whole
static bool consistent(const brs_text_t *t) {
	brs_buf_t a = BRS_BUF_INIT, b = BRS_BUF_INIT, e = BRS_BUF_INIT;
	brs_text_t *x = NULL;
	bool ok		  = brs_text_read(t, &a) == BRS_OK && brs_utf8_valid((const char *)a.data, a.len) &&
					brs_utf8_count((const char *)a.data, a.len) == brs_text_length(t) && brs_text_encode(t, &e) == BRS_OK &&
					brs_text_decode(&x, e.data, e.len) == BRS_OK && same_state(t, x) && brs_text_read(x, &b) == BRS_OK && a.len == b.len &&
					(a.len == 0 || memcmp(a.data, b.data, a.len) == 0);
	brs_text_free(x);
	brs_buf_free(&a);
	brs_buf_free(&b);
	brs_buf_free(&e);
	return ok;
}

static void mutate(uint64_t *rng, brs_buf_t *b) {
	const uint64_t how = test_rand(rng) % 6;
	if (b->len == 0 || how == 0) {
		brs_buf_put_u8(b, (uint8_t)test_rand(rng));
		return;
	}
	const size_t at = test_rand(rng) % b->len;
	switch (how) {
	case 1:
		b->len = at;
		break;
	case 2:
		b->data[at] ^= (uint8_t)(1u << (test_rand(rng) % 8));
		break;
	case 3:
		b->data[at] = (const uint8_t[]){0, 1, 2, 0x7f, 0x80, 0xff}[test_rand(rng) % 6];
		break;
	case 4:
		b->data[at] = (uint8_t)test_rand(rng);
		break;
	default:
		for (int i = 0; i < 3; i++)
			b->data[test_rand(rng) % b->len] = (uint8_t)test_rand(rng);
	}
}

TEST(fuzz_decoders) {
	// material: the ops and states of a short session
	struct sim_t *s = calloc(1, sizeof *s);
	CHECK(s);
	s->rng	 = seed_mix(master_seed ^ 0xf00d);
	s->nprod = s->nrep = 3;
	for (size_t i = 0; i < 3; i++) {
		s->rep[i].t		 = brs_text_new();
		s->rep[i].device = 0x100 + i * 0x80000000000ULL;
		s->rep[i].seq	 = 1;
	}
	for (int step = 0; step < 300; step++) {
		const size_t p = rnd(s, 3);
		if (rnd(s, 2)) {
			if (!sim_local(s, &s->rep[p], &s->log[p]))
				break;
		} else {
			struct rep_t *r = &s->rep[rnd(s, 3)];
			bool moved		= false;
			if (r != &s->rep[p] && r->next[p] < s->log[p].n && !sim_deliver(s, r, p, &moved))
				break;
		}
	}
	CHECK(!s->fail[0]);
	brs_buf_t state = BRS_BUF_INIT, m = BRS_BUF_INIT;
	CHECK_OK(brs_text_encode(s->rep[1].t, &state));

	uint64_t rng = seed_mix(master_seed ^ 0xbeef);
	for (int i = 0; i < 20000; i++) {
		brs_buf_reset(&m);
		const bool is_state = i % 4 == 0;
		if (i % 16 == 15) {
			const size_t n = test_rand(&rng) % 40;
			for (size_t k = 0; k < n; k++)
				brs_buf_put_u8(&m, (uint8_t)test_rand(&rng));
			if (n && !is_state)
				m.data[0] = 1;
		} else {
			const brs_buf_t *src = &state;
			if (!is_state) {
				const size_t p = test_rand(&rng) % 3;
				if (s->log[p].n == 0)
					continue;
				src = &s->log[p].v[test_rand(&rng) % s->log[p].n];
			}
			brs_buf_append(&m, src->data, src->len);
			const uint64_t times = 1 + test_rand(&rng) % 3;
			for (uint64_t k = 0; k < times; k++)
				mutate(&rng, &m);
		}
		if (is_state) {
			brs_text_t *x = NULL;
			const int rc  = brs_text_decode(&x, m.data, m.len);
			CHECK(rc == BRS_OK || rc == BRS_ERR_CORRUPT || rc == BRS_ERR_VERSION);
			if (rc == BRS_OK) {
				CHECK(consistent(x));
				brs_text_t *y = copy_of(s->rep[0].t);
				const int mr  = brs_text_merge(y, x, NULL, NULL);
				CHECK(mr == BRS_OK || mr == BRS_ERR_CORRUPT);
				brs_text_free(y);
			}
			brs_text_free(x);
		} else {
			brs_text_t *x = copy_of(s->rep[i % 3].t);
			CHECK(x);
			brs_buf_t before = BRS_BUF_INIT, after = BRS_BUF_INIT;
			CHECK_OK(brs_text_encode(x, &before));
			struct mirror_t mm = {BRS_BUF_INIT, 0, 0};
			mirror_reset(&mm, x);
			const int rc = brs_text_apply(x, m.data, m.len, mirror_cb, &mm);
			CHECK(rc == BRS_OK || rc == BRS_ERR_CORRUPT || rc == BRS_ERR_MISSING || rc == BRS_ERR_VERSION);
			CHECK_OK(brs_text_encode(x, &after));
			if (rc != BRS_OK)
				CHECK(before.len == after.len && memcmp(before.data, after.data, before.len) == 0 && mm.calls == 0);
			CHECK(mirror_ok(&mm, x));
			CHECK(consistent(x));
			brs_buf_free(&before);
			brs_buf_free(&after);
			brs_buf_free(&mm.b);
			brs_text_free(x);
		}
	}
	brs_buf_free(&state);
	brs_buf_free(&m);
	sim_free(s);
	free(s);
}


int main(void) {
	master_seed = test_seed((uint64_t)time(NULL));
	RUN(insert_delete_positions);
	RUN(unicode_positions);
	RUN(anchors);
	RUN(ids_and_undo);
	RUN(insert_after);
	RUN(ids_stop_at_tombstones);
	RUN(undo_deletes_in_any_order);
	RUN(undo_random_deletes);
	RUN(undo_random_edits);
	RUN(undo_concurrent);
	RUN(remote_ops);
	RUN(encode_decode);
	RUN(merge_states);
	RUN(no_interleaving);
	RUN(no_interleaving_three);
	RUN(convergence);
	RUN(fuzz_decoders);
	if (test_failed_)
		fprintf(stderr, "BRS_TEST_SEED=%#" PRIx64 "\n", master_seed);
	return test_summary();
}
