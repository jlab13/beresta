#include "test.h"
#include "util/buf.h"
#include "util/hlc.h"
#include "util/id.h"
#include "util/utf8.h"
#include "util/vv.h"


TEST(varint_roundtrip) {
	const uint64_t values[] = {0, 1, 127, 128, 300, 16383, 16384, UINT32_MAX, (uint64_t)1 << 63, UINT64_MAX};
	const int64_t svalues[] = {0, -1, 1, -64, 64, INT64_MIN, INT64_MAX};
	brs_buf_t b				= BRS_BUF_INIT;
	for (size_t i = 0; i < BRS_ARRAY_SIZE(values); i++)
		CHECK_OK(brs_buf_put_varint(&b, values[i]));
	for (size_t i = 0; i < BRS_ARRAY_SIZE(svalues); i++)
		CHECK_OK(brs_buf_put_svarint(&b, svalues[i]));
	brs_reader_t r;
	brs_reader_init(&r, b.data, b.len);
	for (size_t i = 0; i < BRS_ARRAY_SIZE(values); i++)
		CHECK_EQ_U64(brs_get_varint(&r), values[i]);
	for (size_t i = 0; i < BRS_ARRAY_SIZE(svalues); i++)
		CHECK(brs_get_svarint(&r) == svalues[i]);
	CHECK_EQ_INT(brs_reader_finish(&r), BRS_OK);
	brs_buf_free(&b);
}

TEST(reader_errors_are_sticky) {
	const uint8_t overlong[] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02};
	brs_reader_t r;
	brs_reader_init(&r, overlong, sizeof overlong);
	brs_get_varint(&r);
	CHECK_EQ_INT(r.err, BRS_ERR_CORRUPT);
	CHECK_EQ_U64(brs_get_u8(&r), 0);

	const uint8_t bytes[] = {5, 'a', 'b'};
	size_t len;
	brs_reader_init(&r, bytes, sizeof bytes);
	CHECK(brs_get_bytes(&r, &len) == NULL);
	CHECK_EQ_INT(r.err, BRS_ERR_CORRUPT);
}

TEST(buf_printf_cstr) {
	brs_buf_t b = BRS_BUF_INIT;
	CHECK_OK(brs_buf_printf(&b, "%s-%d", "ab", 42));
	CHECK_OK(brs_buf_cstr(&b));
	CHECK_EQ_STR((const char *)b.data, "ab-42");
	CHECK_EQ_INT(b.len, 5);
	brs_buf_free(&b);
}

TEST(id_hex) {
	brs_id_t a, b;
	brs_id_new(&a);
	CHECK(!brs_id_is_zero(&a));
	char hex[BRS_ID_HEX_LEN + 1];
	brs_id_hex(&a, hex);
	CHECK_EQ_INT(strlen(hex), 32);
	CHECK_OK(brs_id_from_hex(&b, hex));
	CHECK(brs_id_eq(&a, &b));
	CHECK_EQ_INT(brs_id_from_hex(&b, "xyz"), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_id_from_hex(&b, "0123456789abcdef0123456789abcdeg"), BRS_ERR_INVALID);
	CHECK(brs_device_new() != 0);
}

TEST(hlc_monotonic) {
	struct brs_clock_t c = {0};
	const brs_hlc_t a	 = brs_hlc_now(&c, 1000);
	const brs_hlc_t b	 = brs_hlc_now(&c, 1000);
	const brs_hlc_t d	 = brs_hlc_now(&c, 999); // the wall clock went back
	CHECK(a < b && b < d);
	CHECK_EQ_U64(brs_hlc_ms(a), 1000);
	brs_hlc_observe(&c, brs_hlc_from_ms(5000), 1000);
	CHECK(brs_hlc_now(&c, 1000) > brs_hlc_from_ms(5000));
	// a stamp far ahead of the wall clock counts as a day ahead
	brs_hlc_observe(&c, brs_hlc_from_ms(1000 + 50 * 365 * BRS_HLC_MAX_AHEAD_MS), 1000);
	CHECK_EQ_U64(brs_hlc_ms(c.last), 1000 + BRS_HLC_MAX_AHEAD_MS);
	// no wrap at the end of the range
	struct brs_clock_t e = {UINT64_MAX - 1};
	CHECK_EQ_U64(brs_hlc_now(&e, 0), UINT64_MAX);
	CHECK_EQ_U64(brs_hlc_now(&e, 0), UINT64_MAX);
	CHECK_EQ_U64(brs_hlc_from_ms(UINT64_MAX), UINT64_MAX);
	CHECK(brs_wall_ms() > 1700000000000ull);
}

TEST(utf8_units) {
	// "aй😀b": 1 + 2 + 4 + 1 bytes, 4 code points, 5 UTF-16 units
	const char *s	 = "a\xd0\xb9\xf0\x9f\x98\x80"
					   "b";
	const size_t len = strlen(s);
	CHECK(brs_utf8_valid(s, len));
	CHECK_EQ_INT(brs_utf8_count(s, len), 4);
	CHECK_EQ_INT(brs_utf16_len(s, len), 5);
	CHECK_EQ_INT(brs_utf8_offset(s, len, 2), 3);
	CHECK_EQ_INT(brs_utf8_offset(s, len, 9), len);
	CHECK_EQ_INT(brs_cp_to_utf16(s, len, 3), 4);
	CHECK_EQ_INT(brs_utf16_to_cp(s, len, 4), 3);
	CHECK_EQ_INT(brs_utf16_to_cp(s, len, 3), 2); // inside the surrogate pair
	CHECK(!brs_utf8_valid("\xc0\x80", 2));		 // overlong NUL
	CHECK(!brs_utf8_valid("\xed\xa0\x80", 3));	 // surrogate
	CHECK(!brs_utf8_valid("\xd0", 1));			 // truncated
	uint8_t out[4];
	CHECK_EQ_INT(brs_utf8_encode(0x1f600, out), 4);
	CHECK(memcmp(out, "\xf0\x9f\x98\x80", 4) == 0);
	CHECK_EQ_INT(brs_utf8_encode(0xd800, out), 0);
}

TEST(vv_ops) {
	brs_vv_t a = BRS_VV_INIT, b = BRS_VV_INIT, c = BRS_VV_INIT;
	CHECK_OK(brs_vv_set(&a, 30, 5));
	CHECK_OK(brs_vv_set(&a, 10, 7));
	CHECK_OK(brs_vv_raise(&a, 10, 3));
	CHECK_EQ_U64(brs_vv_get(&a, 10), 7);
	CHECK_OK(brs_vv_set(&b, 20, 1));
	CHECK(!brs_vv_covers(&a, &b));
	CHECK_OK(brs_vv_merge(&a, &b));
	CHECK(brs_vv_covers(&a, &b));
	CHECK_EQ_INT(a.n, 3);
	CHECK(a.e[0].device == 10 && a.e[1].device == 20 && a.e[2].device == 30);

	brs_buf_t buf = BRS_BUF_INIT;
	CHECK_OK(brs_vv_encode(&a, &buf));
	brs_reader_t r;
	brs_reader_init(&r, buf.data, buf.len);
	CHECK_OK(brs_vv_decode(&c, &r));
	CHECK_EQ_INT(brs_reader_finish(&r), BRS_OK);
	CHECK(brs_vv_covers(&c, &a) && brs_vv_covers(&a, &c));
	CHECK_OK(brs_vv_set(&c, 20, 0));
	CHECK_EQ_INT(c.n, 2);
	brs_buf_free(&buf);
	brs_vv_free(&a);
	brs_vv_free(&b);
	brs_vv_free(&c);
}

int main(void) {
	RUN(varint_roundtrip);
	RUN(reader_errors_are_sticky);
	RUN(buf_printf_cstr);
	RUN(id_hex);
	RUN(hlc_monotonic);
	RUN(utf8_units);
	RUN(vv_ops);
	return test_summary();
}
