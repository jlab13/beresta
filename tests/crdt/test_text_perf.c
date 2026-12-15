#include <time.h>

#include "crdt/text.h"
#include "test.h"
#include "util/utf8.h"


/* =========================================================
 * timings of the common paths: printed, not asserted (the build may have sanitizers on)
 *
 * Targets for a release build: 100k single code point appends < 1 s, 10k remote single code
 * point ops < 1 s, encode + decode of a 100k document < 50 ms.
 * ========================================================= */

static double now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

static void report(const char *what, double ms) { fprintf(stderr, "  %-52s %9.1f ms\n", what, ms); }

static uint64_t rng = 12345;

static const char *const CHARS[] = {"a", "b", "ї", "😀"};

// n single code point inserts by device dev: at the end, or at a cursor that jumps to a random
// place every jump keystrokes; seqs with gaps if gap; ops appended to ops (if not NULL)
static int typing(brs_text_t *t, uint64_t dev, uint64_t *seq, size_t n, size_t jump, uint64_t gap, brs_buf_t *ops) {
	brs_buf_t op  = BRS_BUF_INIT;
	size_t cursor = brs_text_length(t);
	int rc		  = BRS_OK;
	for (size_t i = 0; rc == BRS_OK && i < n; i++) {
		if (jump && i % jump == 0)
			cursor = test_rand(&rng) % (brs_text_length(t) + 1);
		const char *c = CHARS[i % 4];
		uint64_t used = 0;
		brs_buf_reset(&op);
		rc = brs_text_insert(t, dev, *seq, cursor++, c, strlen(c), &op, &used);
		*seq += used + gap;
		if (rc == BRS_OK && ops)
			rc = brs_buf_put_bytes(ops, op.data, op.len);
	}
	brs_buf_free(&op);
	return rc;
}

static int replay(brs_text_t *t, const brs_buf_t *ops, size_t *n) {
	brs_reader_t r;
	brs_reader_init(&r, ops->data, ops->len);
	*n = 0;
	while (brs_reader_left(&r)) {
		size_t len;
		const uint8_t *p = brs_get_bytes(&r, &len);
		if (!p)
			return BRS_ERR_CORRUPT;
		BRS_TRY(brs_text_apply(t, p, len, NULL, NULL));
		(*n)++;
	}
	return BRS_OK;
}

static bool roundtrip(const char *what, const brs_text_t *t) {
	brs_buf_t e = BRS_BUF_INIT, e2 = BRS_BUF_INIT;
	brs_text_t *x	= NULL;
	const double t0 = now_ms();
	bool ok			= brs_text_encode(t, &e) == BRS_OK;
	const double t1 = now_ms();
	ok				= ok && brs_text_decode(&x, e.data, e.len) == BRS_OK;
	const double t2 = now_ms();
	ok				= ok && brs_text_encode(x, &e2) == BRS_OK && e.len == e2.len && memcmp(e.data, e2.data, e.len) == 0;
	char line[128];
	snprintf(line, sizeof line, "encode %s (%zu bytes)", what, e.len);
	report(line, t1 - t0);
	snprintf(line, sizeof line, "decode %s", what);
	report(line, t2 - t1);
	brs_text_free(x);
	brs_buf_free(&e);
	brs_buf_free(&e2);
	return ok;
}

TEST(local_typing) {
	brs_text_t *a = brs_text_new(), *b = brs_text_new(), *c = brs_text_new();
	uint64_t sa = 1, sb = 1, sc = 1;
	double t0 = now_ms();
	CHECK_OK(typing(a, 1, &sa, 100000, 0, 0, NULL));
	report("100k appends, one run", now_ms() - t0);
	t0 = now_ms();
	CHECK_OK(typing(b, 2, &sb, 100000, 0, 1, NULL));
	report("100k appends, seq gaps (100k runs)", now_ms() - t0);
	brs_text_t *d0 = brs_text_new();
	uint64_t sd	   = 1;
	t0			   = now_ms();
	CHECK_OK(typing(d0, 4, &sd, 100000, 200, 0, NULL));
	report("100k inserts, bursts of 200 at random places", now_ms() - t0);
	brs_text_free(d0);
	// every keystroke its own run: each insert moves the array behind it
	t0 = now_ms();
	CHECK_OK(typing(c, 3, &sc, 100000, 200, 1, NULL));
	report("the same, seq gaps (100k runs)", now_ms() - t0);
	CHECK_EQ_INT(brs_text_length(a), 100000);
	CHECK_EQ_INT(brs_text_length(c), 100000);

	brs_buf_t d = BRS_BUF_INIT;
	t0			= now_ms();
	for (size_t i = 0; i < 10000; i++)
		CHECK_OK(brs_text_delete(b, brs_text_length(b) - 1, 1, NULL, &d));
	report("10k backspaces at the end (100k runs)", now_ms() - t0);
	t0 = now_ms();
	for (size_t i = 0; i < 10000; i++)
		CHECK_OK(brs_text_delete(c, 50000, 1, NULL, NULL));
	report("10k deletes in the middle", now_ms() - t0);

	CHECK(roundtrip("100k, one run", a));
	CHECK(roundtrip("100k, 100k runs", b));
	CHECK(roundtrip("100k, edited at random", c));
	brs_buf_free(&d);
	brs_text_free(a);
	brs_text_free(b);
	brs_text_free(c);
}

TEST(remote_ops) {
	brs_text_t *a = brs_text_new(), *b = brs_text_new();
	brs_buf_t ops = BRS_BUF_INIT;
	uint64_t sa	  = 1;
	size_t n	  = 0;
	CHECK_OK(typing(a, 1, &sa, 10000, 0, 0, &ops));
	double t0 = now_ms();
	CHECK_OK(replay(b, &ops, &n));
	report("10k remote ops, appends", now_ms() - t0);
	CHECK_EQ_INT(n, 10000);

	brs_buf_reset(&ops);
	CHECK_OK(typing(a, 1, &sa, 10000, 50, 1, &ops));
	t0 = now_ms();
	CHECK_OK(replay(b, &ops, &n));
	report("10k remote ops, bursts of 50 at random places", now_ms() - t0);

	brs_buf_reset(&ops);
	CHECK_OK(typing(a, 1, &sa, 10000, 1, 1, &ops));
	t0 = now_ms();
	CHECK_OK(replay(b, &ops, &n));
	report("10k remote ops, each at a random place", now_ms() - t0);

	brs_buf_t e1 = BRS_BUF_INIT, e2 = BRS_BUF_INIT;
	CHECK_OK(brs_text_encode(a, &e1));
	CHECK_OK(brs_text_encode(b, &e2));
	CHECK(e1.len == e2.len && memcmp(e1.data, e2.data, e1.len) == 0);
	brs_buf_free(&e1);
	brs_buf_free(&e2);
	brs_buf_free(&ops);
	brs_text_free(a);
	brs_text_free(b);
}

TEST(merge_diverged) {
	brs_text_t *a = brs_text_new(), *b = NULL;
	brs_buf_t e = BRS_BUF_INIT;
	uint64_t sa = 1, sb = 1;
	CHECK_OK(typing(a, 1, &sa, 20000, 0, 0, NULL));
	CHECK_OK(brs_text_encode(a, &e));
	CHECK_OK(brs_text_decode(&b, e.data, e.len));
	CHECK_OK(typing(a, 1, &sa, 30000, 300, 1, NULL));
	CHECK_OK(typing(b, 2, &sb, 30000, 300, 1, NULL));
	CHECK_OK(brs_text_delete(a, 100, 5000, NULL, NULL));
	const double t0 = now_ms();
	CHECK_OK(brs_text_merge(a, b, NULL, NULL));
	report("merge of two 50k states, 30k new code points each", now_ms() - t0);
	CHECK_EQ_INT(brs_text_length(a), 75000);
	brs_buf_free(&e);
	brs_text_free(a);
	brs_text_free(b);
}


int main(void) {
	RUN(local_typing);
	RUN(remote_ops);
	RUN(merge_diverged);
	return test_summary();
}
