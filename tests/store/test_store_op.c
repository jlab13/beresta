#include "store/op.h"
#include "test.h"


static brs_id_t id_of(uint8_t x) {
	brs_id_t id;
	memset(id.b, x, sizeof id.b);
	return id;
}

// encode, decode, encode again: the same bytes
static int roundtrip(const struct brs_opdata_t *op, struct brs_opdata_t *back, brs_buf_t *enc) {
	brs_buf_reset(enc);
	int rc = brs_op_encode(op, enc);
	if (rc < 0)
		return rc;
	rc = brs_op_decode(back, enc->data, enc->len);
	if (rc < 0)
		return rc;
	brs_buf_t again = BRS_BUF_INIT;
	rc				= brs_op_encode(back, &again);
	if (rc >= 0 && (again.len != enc->len || memcmp(again.data, enc->data, enc->len) != 0))
		rc = BRS_ERR_CORRUPT;
	brs_buf_free(&again);
	return rc;
}

TEST(op_kinds_roundtrip) {
	brs_buf_t enc = BRS_BUF_INIT;
	struct brs_opdata_t back;
	const uint8_t crdt1[] = {1, 2, 3}, crdt2[] = {9};

	struct brs_opdata_t create = {.kind = BRS_OP_NOTE_CREATE, .hlc = 0x123456789abcull, .id = id_of(1), .ref = id_of(2)};
	CHECK_OK(roundtrip(&create, &back, &enc));
	CHECK_EQ_INT(back.kind, BRS_OP_NOTE_CREATE);
	CHECK_EQ_U64(back.hlc, 0x123456789abcull);
	CHECK(brs_id_eq(&back.id, &create.id) && brs_id_eq(&back.ref, &create.ref));
	CHECK_EQ_INT(enc.len, 1 + 8 + 16 + 16);

	struct brs_opdata_t text = {
			.kind	= BRS_OP_NOTE_TEXT,
			.hlc	= 7,
			.id		= id_of(3),
			.n_text = 2,
			.text	= {{crdt1, 3}, {crdt2, 1}}
	  };
	CHECK_OK(roundtrip(&text, &back, &enc));
	CHECK_EQ_INT(back.n_text, 2);
	CHECK_EQ_INT(back.text[0].len, 3);
	CHECK(memcmp(back.text[0].data, crdt1, 3) == 0 && back.text[1].data[0] == 9);

	struct brs_opdata_t set = {.kind = BRS_OP_NOTE_SET, .hlc = 8, .id = id_of(4), .field = BRS_NOTE_TRASHED, .num = 1734000000000ull};
	CHECK_OK(roundtrip(&set, &back, &enc));
	CHECK_EQ_U64(back.num, 1734000000000ull);
	set.field = BRS_NOTE_FOLDER;
	set.ref	  = id_of(5);
	CHECK_OK(roundtrip(&set, &back, &enc));
	CHECK(brs_id_eq(&back.ref, &set.ref));

	struct brs_opdata_t dates =
			{.kind = BRS_OP_NOTE_SET, .hlc = 8, .id = id_of(4), .field = BRS_NOTE_DATES, .num = 1262304000000ull, .num2 = 1420070400000ull};
	CHECK_OK(roundtrip(&dates, &back, &enc));
	CHECK_EQ_U64(back.num, 1262304000000ull);
	CHECK_EQ_U64(back.num2, 1420070400000ull);
	CHECK_EQ_INT(enc.len, 1 + 8 + 16 + 1 + 6 + 6);

	struct brs_opdata_t folder =
			{.kind = BRS_OP_FOLDER_CREATE, .hlc = 9, .id = id_of(6), .str = "Робота", .str_len = strlen("Робота"), .num = (uint64_t)-2048};
	CHECK_OK(roundtrip(&folder, &back, &enc));
	CHECK_EQ_MEM(back.str, back.str_len, "Робота");
	CHECK(back.num == (uint64_t)-2048);

	struct brs_opdata_t fset = {.kind = BRS_OP_FOLDER_SET, .hlc = 10, .id = id_of(6), .field = BRS_FOLDER_ORDER, .num = 5000};
	CHECK_OK(roundtrip(&fset, &back, &enc));
	CHECK_EQ_U64(back.num, 5000);
	fset.field = BRS_FOLDER_MERGED_INTO;
	fset.ref   = id_of(1);
	CHECK_OK(roundtrip(&fset, &back, &enc));
	CHECK(brs_id_eq(&back.ref, &fset.ref));

	struct brs_opdata_t blob = {.kind = BRS_OP_BLOB_ADD,
			.hlc					  = 11,
			.id						  = id_of(7),
			.size					  = 1 << 20,
			.str					  = "image/jpeg",
			.str_len				  = 10,
			.name					  = "фото.jpg",
			.name_len				  = strlen("фото.jpg"),
			.thumb					  = id_of(8),
			.width					  = 4032,
			.height					  = 3024};
	CHECK_OK(roundtrip(&blob, &back, &enc));
	CHECK_EQ_U64(back.size, 1 << 20);
	CHECK_EQ_MEM(back.name, back.name_len, "фото.jpg");
	CHECK(back.width == 4032 && back.height == 3024 && brs_id_eq(&back.thumb, &blob.thumb));
	brs_buf_free(&enc);
}

TEST(op_malformed) {
	brs_buf_t enc = BRS_BUF_INIT;
	struct brs_opdata_t back;
	struct brs_opdata_t set = {.kind = BRS_OP_NOTE_SET, .hlc = 8, .id = id_of(4), .field = BRS_NOTE_PINNED, .num = 1};
	CHECK_OK(brs_op_encode(&set, &enc));
	// every truncation fails, and so does a byte too many
	for (size_t len = 0; len < enc.len; len++)
		CHECK_EQ_INT(brs_op_decode(&back, enc.data, len), BRS_ERR_CORRUPT);
	CHECK_OK(brs_buf_put_u8(&enc, 0));
	CHECK_EQ_INT(brs_op_decode(&back, enc.data, enc.len), BRS_ERR_CORRUPT);

	// a pinned flag of 2 is no flag
	brs_buf_reset(&enc);
	set.num = 2;
	CHECK_OK(brs_op_encode(&set, &enc));
	CHECK_EQ_INT(brs_op_decode(&back, enc.data, enc.len), BRS_ERR_CORRUPT);

	// dates: none, updated before created, past what an hlc holds; refused when encoding too
	static const uint64_t bad_dates[][2] = {
			{0,	 5					},
			   {10, 9				   },
			   {5,	BRS_OP_DATE_MAX + 1}
	   };
	for (size_t k = 0; k < BRS_ARRAY_SIZE(bad_dates); k++) {
		struct brs_opdata_t dates = {.kind = BRS_OP_NOTE_SET,
				.id						   = id_of(4),
				.field					   = BRS_NOTE_DATES,
				.num					   = bad_dates[k][0],
				.num2					   = bad_dates[k][1]};
		brs_buf_reset(&enc);
		CHECK_EQ_INT(brs_op_encode(&dates, &enc), BRS_ERR_INVALID);
		CHECK_OK(brs_buf_put_u8(&enc, BRS_OP_NOTE_SET));
		CHECK_OK(brs_buf_put_u64le(&enc, 1));
		CHECK_OK(brs_buf_append(&enc, dates.id.b, 16));
		CHECK_OK(brs_buf_put_u8(&enc, BRS_NOTE_DATES));
		CHECK_OK(brs_buf_put_varint(&enc, dates.num));
		CHECK_OK(brs_buf_put_varint(&enc, dates.num2));
		CHECK_EQ_INT(brs_op_decode(&back, enc.data, enc.len), BRS_ERR_CORRUPT);
	}

	// a name that is not UTF-8
	brs_buf_reset(&enc);
	struct brs_opdata_t folder = {.kind = BRS_OP_FOLDER_CREATE, .id = id_of(6), .str = "\xff\xfe", .str_len = 2};
	CHECK_OK(brs_op_encode(&folder, &enc));
	CHECK_EQ_INT(brs_op_decode(&back, enc.data, enc.len), BRS_ERR_CORRUPT);

	// a kind or a field of a newer format
	brs_buf_reset(&enc);
	CHECK_OK(brs_op_encode(&set, &enc));
	enc.data[0] = 42;
	CHECK_EQ_INT(brs_op_decode(&back, enc.data, enc.len), BRS_ERR_VERSION);
	enc.data[0]			 = BRS_OP_NOTE_SET;
	enc.data[1 + 8 + 16] = 99;
	CHECK_EQ_INT(brs_op_decode(&back, enc.data, enc.len), BRS_ERR_VERSION);
	set.field = 99;
	CHECK_EQ_INT(brs_op_encode(&set, &enc), BRS_ERR_INVALID);

	// too many CRDT ops, or an empty one
	brs_buf_reset(&enc);
	CHECK_OK(brs_buf_put_u8(&enc, BRS_OP_NOTE_TEXT));
	CHECK_OK(brs_buf_put_u64le(&enc, 1));
	CHECK_OK(brs_buf_append(&enc, id_of(1).b, 16));
	const size_t head = enc.len;
	CHECK_OK(brs_buf_put_varint(&enc, BRS_OP_TEXT_MAX + 1));
	CHECK_EQ_INT(brs_op_decode(&back, enc.data, enc.len), BRS_ERR_CORRUPT);
	enc.len = head;
	CHECK_OK(brs_buf_put_varint(&enc, 1));
	CHECK_OK(brs_buf_put_varint(&enc, 0));
	CHECK_EQ_INT(brs_op_decode(&back, enc.data, enc.len), BRS_ERR_CORRUPT);
	brs_buf_free(&enc);
}

int main(void) {
	RUN(op_kinds_roundtrip);
	RUN(op_malformed);
	return test_summary();
}
