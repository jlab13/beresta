#include <string.h>

#include "store/op.h"
#include "util/utf8.h"


static int put_id(brs_buf_t *b, const brs_id_t *id) { return brs_buf_append(b, id->b, sizeof id->b); }

static void get_id(brs_reader_t *r, brs_id_t *id) {
	const uint8_t *p = brs_get_raw(r, sizeof id->b);
	if (p)
		memcpy(id->b, p, sizeof id->b);
	else
		memset(id->b, 0, sizeof id->b);
}

// a string field: valid UTF-8 or the op is malformed
static const char *get_str(brs_reader_t *r, size_t *len) {
	const uint8_t *p = brs_get_bytes(r, len);
	if (p && !brs_utf8_valid((const char *)p, *len)) {
		r->err = BRS_ERR_CORRUPT;
		return NULL;
	}
	return (const char *)p;
}


/* =========================================================
 * encode
 * ========================================================= */

static int encode_note_value(const struct brs_opdata_t *op, brs_buf_t *out) {
	switch (op->field) {
	case BRS_NOTE_FOLDER:
		return put_id(out, &op->ref);
	case BRS_NOTE_PINNED:
	case BRS_NOTE_TRASHED:
	case BRS_NOTE_PURGED:
		return brs_buf_put_varint(out, op->num);
	case BRS_NOTE_DATES:
		if (op->num == 0 || op->num2 < op->num || op->num2 > BRS_OP_DATE_MAX)
			return BRS_ERR_INVALID;
		BRS_TRY(brs_buf_put_varint(out, op->num));
		return brs_buf_put_varint(out, op->num2);
	default:
		return BRS_ERR_INVALID;
	}
}

static int encode_folder_value(const struct brs_opdata_t *op, brs_buf_t *out) {
	switch (op->field) {
	case BRS_FOLDER_NAME:
		return brs_buf_put_bytes(out, op->str, op->str_len);
	case BRS_FOLDER_ORDER:
		return brs_buf_put_svarint(out, (int64_t)op->num);
	case BRS_FOLDER_DELETED:
		return brs_buf_put_varint(out, op->num);
	case BRS_FOLDER_MERGED_INTO:
		return put_id(out, &op->ref);
	default:
		return BRS_ERR_INVALID;
	}
}

int brs_op_encode(const struct brs_opdata_t *op, brs_buf_t *out) {
	const size_t start = out->len;
	int rc			   = BRS_OK;
	if ((rc = brs_buf_put_u8(out, (uint8_t)op->kind)) < 0 || (rc = brs_buf_put_u64le(out, op->hlc)) < 0 || (rc = put_id(out, &op->id)) < 0)
		goto fail;
	switch (op->kind) {
	case BRS_OP_NOTE_CREATE:
		rc = put_id(out, &op->ref);
		break;
	case BRS_OP_NOTE_TEXT:
		if (op->n_text > BRS_OP_TEXT_MAX) {
			rc = BRS_ERR_INVALID;
			break;
		}
		rc = brs_buf_put_varint(out, op->n_text);
		for (size_t i = 0; rc >= 0 && i < op->n_text; i++)
			rc = brs_buf_put_bytes(out, op->text[i].data, op->text[i].len);
		break;
	case BRS_OP_NOTE_SET:
		if ((rc = brs_buf_put_u8(out, op->field)) >= 0)
			rc = encode_note_value(op, out);
		break;
	case BRS_OP_FOLDER_CREATE:
		if ((rc = brs_buf_put_bytes(out, op->str, op->str_len)) >= 0)
			rc = brs_buf_put_svarint(out, (int64_t)op->num);
		break;
	case BRS_OP_FOLDER_SET:
		if ((rc = brs_buf_put_u8(out, op->field)) >= 0)
			rc = encode_folder_value(op, out);
		break;
	case BRS_OP_BLOB_ADD:
		if ((rc = brs_buf_put_varint(out, op->size)) < 0 || (rc = brs_buf_put_bytes(out, op->str, op->str_len)) < 0 ||
				(rc = brs_buf_put_bytes(out, op->name, op->name_len)) < 0 || (rc = put_id(out, &op->thumb)) < 0 ||
				(rc = brs_buf_put_varint(out, op->width)) < 0)
			break;
		rc = brs_buf_put_varint(out, op->height);
		break;
	default:
		rc = BRS_ERR_INVALID;
	}
	if (rc >= 0)
		return BRS_OK;
fail:
	out->len = start;
	return rc;
}


/* =========================================================
 * decode
 * ========================================================= */

static int decode_note_value(struct brs_opdata_t *op, brs_reader_t *r) {
	switch (op->field) {
	case BRS_NOTE_FOLDER:
		get_id(r, &op->ref);
		return BRS_OK;
	case BRS_NOTE_PINNED:
		op->num = brs_get_varint(r);
		return op->num > 1 ? BRS_ERR_CORRUPT : BRS_OK;
	case BRS_NOTE_TRASHED:
	case BRS_NOTE_PURGED:
		op->num = brs_get_varint(r);
		return BRS_OK;
	case BRS_NOTE_DATES:
		op->num	 = brs_get_varint(r);
		op->num2 = brs_get_varint(r);
		return brs_reader_ok(r) && (op->num == 0 || op->num2 < op->num || op->num2 > BRS_OP_DATE_MAX) ? BRS_ERR_CORRUPT : BRS_OK;
	default:
		return BRS_ERR_VERSION;
	}
}

static int decode_folder_value(struct brs_opdata_t *op, brs_reader_t *r) {
	switch (op->field) {
	case BRS_FOLDER_NAME:
		op->str = get_str(r, &op->str_len);
		return BRS_OK;
	case BRS_FOLDER_ORDER:
		op->num = (uint64_t)brs_get_svarint(r);
		return BRS_OK;
	case BRS_FOLDER_DELETED:
		op->num = brs_get_varint(r);
		return op->num > 1 ? BRS_ERR_CORRUPT : BRS_OK;
	case BRS_FOLDER_MERGED_INTO:
		get_id(r, &op->ref);
		return BRS_OK;
	default:
		return BRS_ERR_VERSION;
	}
}

int brs_op_decode(struct brs_opdata_t *op, const uint8_t *data, size_t len) {
	memset(op, 0, sizeof *op);
	brs_reader_t r;
	brs_reader_init(&r, data, len);
	const uint8_t kind = brs_get_u8(&r);
	op->hlc			   = brs_get_u64le(&r);
	get_id(&r, &op->id);
	if (!brs_reader_ok(&r))
		return BRS_ERR_CORRUPT;
	op->kind = (enum brs_op_kind_t)kind;
	int rc	 = BRS_OK;
	switch (kind) {
	case BRS_OP_NOTE_CREATE:
		get_id(&r, &op->ref);
		break;
	case BRS_OP_NOTE_TEXT: {
		const uint64_t n = brs_get_varint(&r);
		if (n > BRS_OP_TEXT_MAX)
			return BRS_ERR_CORRUPT;
		op->n_text = (size_t)n;
		for (size_t i = 0; i < op->n_text; i++) {
			op->text[i].data = brs_get_bytes(&r, &op->text[i].len);
			if (op->text[i].data && op->text[i].len == 0)
				return BRS_ERR_CORRUPT;
		}
		break;
	}
	case BRS_OP_NOTE_SET:
		op->field = brs_get_u8(&r);
		if (brs_reader_ok(&r))
			rc = decode_note_value(op, &r);
		break;
	case BRS_OP_FOLDER_CREATE:
		op->str = get_str(&r, &op->str_len);
		op->num = (uint64_t)brs_get_svarint(&r);
		break;
	case BRS_OP_FOLDER_SET:
		op->field = brs_get_u8(&r);
		if (brs_reader_ok(&r))
			rc = decode_folder_value(op, &r);
		break;
	case BRS_OP_BLOB_ADD: {
		op->size = brs_get_varint(&r);
		op->str	 = get_str(&r, &op->str_len);
		op->name = get_str(&r, &op->name_len);
		get_id(&r, &op->thumb);
		const uint64_t w = brs_get_varint(&r), h = brs_get_varint(&r);
		if (w > UINT32_MAX || h > UINT32_MAX)
			return BRS_ERR_CORRUPT;
		op->width  = (uint32_t)w;
		op->height = (uint32_t)h;
		break;
	}
	default:
		return BRS_ERR_VERSION;
	}
	if (rc < 0)
		return rc;
	return brs_reader_finish(&r);
}
