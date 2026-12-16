#ifndef BRS_TEST_H
#define BRS_TEST_H

/* =========================================================
 * a minimal test harness: one executable per test file, registered with CTest
 *
 *   TEST(name) { CHECK(x == 1); CHECK_EQ_INT(a, b); CHECK_EQ_STR(s, "x"); CHECK_OK(rc); }
 *   int main(void) { RUN(name); return test_summary(); }
 *
 * A failed CHECK prints file:line and leaves the test function; the others still run.
 * ========================================================= */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// unused in a test that only borrows the checks or the PRNG (gcc warns about such statics)
__attribute__((unused)) static int test_failed_ = 0;
__attribute__((unused)) static int test_count_	= 0;
__attribute__((unused)) static int test_current_failed_;

#define TEST(name) static void name(void)

#define TEST_FAIL_(...)                                                                                                                    \
	do {                                                                                                                                   \
		fprintf(stderr, "  %s:%d: ", __FILE__, __LINE__);                                                                                  \
		fprintf(stderr, __VA_ARGS__);                                                                                                      \
		fputc('\n', stderr);                                                                                                               \
		test_current_failed_ = 1;                                                                                                          \
		return;                                                                                                                            \
	} while (0)

#define CHECK(cond)                                                                                                                        \
	do {                                                                                                                                   \
		if (!(cond))                                                                                                                       \
			TEST_FAIL_("CHECK(%s)", #cond);                                                                                                \
	} while (0)

#define CHECK_EQ_INT(a, b)                                                                                                                 \
	do {                                                                                                                                   \
		const long long a_ = (long long)(a), b_ = (long long)(b);                                                                          \
		if (a_ != b_)                                                                                                                      \
			TEST_FAIL_("%s == %s: %lld != %lld", #a, #b, a_, b_);                                                                          \
	} while (0)

#define CHECK_EQ_U64(a, b)                                                                                                                 \
	do {                                                                                                                                   \
		const uint64_t a_ = (uint64_t)(a), b_ = (uint64_t)(b);                                                                             \
		if (a_ != b_)                                                                                                                      \
			TEST_FAIL_("%s == %s: %" PRIu64 " != %" PRIu64, #a, #b, a_, b_);                                                               \
	} while (0)

#define CHECK_EQ_STR(a, b)                                                                                                                 \
	do {                                                                                                                                   \
		const char *a_ = (a), *b_ = (b);                                                                                                   \
		if (!a_ || !b_ || strcmp(a_, b_) != 0)                                                                                             \
			TEST_FAIL_("%s == %s: \"%s\" != \"%s\"", #a, #b, a_ ? a_ : "(null)", b_ ? b_ : "(null)");                                      \
	} while (0)

// compare len bytes of a with the C string b
#define CHECK_EQ_MEM(a, len, b)                                                                                                            \
	do {                                                                                                                                   \
		const size_t l_ = (len);                                                                                                           \
		const char *b_	= (b);                                                                                                             \
		if (l_ != strlen(b_) || memcmp((a), b_, l_) != 0)                                                                                  \
			TEST_FAIL_("%s == %s: \"%.*s\" != \"%s\"", #a, #b, (int)l_, (const char *)(a), b_);                                            \
	} while (0)

// a return code that must not be an error (BRS_OK or a positive status)
#define CHECK_OK(expr)                                                                                                                     \
	do {                                                                                                                                   \
		const int rc_ = (expr);                                                                                                            \
		if (rc_ < 0)                                                                                                                       \
			TEST_FAIL_("%s: error %d", #expr, rc_);                                                                                        \
	} while (0)

#define RUN(name)                                                                                                                          \
	do {                                                                                                                                   \
		test_current_failed_ = 0;                                                                                                          \
		test_count_++;                                                                                                                     \
		name();                                                                                                                            \
		if (test_current_failed_) {                                                                                                        \
			test_failed_++;                                                                                                                \
			fprintf(stderr, "FAIL %s\n", #name);                                                                                           \
		} else                                                                                                                             \
			fprintf(stderr, "ok   %s\n", #name);                                                                                           \
	} while (0)

static inline int test_summary(void) {
	fprintf(stderr, "%d/%d passed\n", test_count_ - test_failed_, test_count_);
	return test_failed_ ? EXIT_FAILURE : EXIT_SUCCESS;
}

// a seedable PRNG for fuzz tests (xorshift64*): the seed comes from BRS_TEST_SEED if set
static inline uint64_t test_rand(uint64_t *s) {
	uint64_t x = *s;
	x ^= x >> 12;
	x ^= x << 25;
	x ^= x >> 27;
	*s = x;
	return x * 0x2545F4914F6CDD1DULL;
}

static inline uint64_t test_seed(uint64_t fallback) {
	const char *env = getenv("BRS_TEST_SEED");
	return env && *env ? strtoull(env, NULL, 0) : fallback;
}

#endif // BRS_TEST_H
