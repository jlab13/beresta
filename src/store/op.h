#ifndef BRS_STORE_OP_H
#define BRS_STORE_OP_H

#include "util/buf.h"
#include "util/hlc.h"
#include "util/id.h"


/* =========================================================
 * the data of one op of the stream (docs/format.md §1)
 *
 * kind u8, hlc u64le, then the fields of the kind. Version 1 of the format defines the kinds
 * and fields below; a later version adds kinds or fields with new numbers, and an older reader
 * refuses them with BRS_ERR_VERSION instead of guessing.
 * ========================================================= */

enum brs_op_kind_t {
	BRS_OP_NOTE_CREATE	 = 1,
	BRS_OP_NOTE_TEXT	 = 2,
	BRS_OP_NOTE_SET		 = 3,
	BRS_OP_FOLDER_CREATE = 4,
	BRS_OP_FOLDER_SET	 = 5,
	BRS_OP_BLOB_ADD		 = 6,
};

enum brs_note_field_t {
	BRS_NOTE_FOLDER	 = 1, // id
	BRS_NOTE_PINNED	 = 2, // 0 / 1
	BRS_NOTE_TRASHED = 3, // non-zero (the wall clock ms) when trashed, 0 = restored
	BRS_NOTE_PURGED	 = 4, // the note's placement stamp the purge saw (see docs/format.md §1)
	BRS_NOTE_DATES	 = 5, // the dates it shows (an import): created, updated in ms (num, num2)
};

// the greatest date BRS_NOTE_DATES takes: a time an hlc holds (48 bits of ms)
#define BRS_OP_DATE_MAX ((1ull << 48) - 1)

enum brs_folder_field_t {
	BRS_FOLDER_NAME		   = 1, // string
	BRS_FOLDER_ORDER	   = 2, // signed
	BRS_FOLDER_DELETED	   = 3, // 0 / 1
	BRS_FOLDER_MERGED_INTO = 4, // id, zero = not merged
};

// CRDT ops of one NOTE_TEXT op (an edit is a delete then an insert, an undo several of each)
#define BRS_OP_TEXT_MAX 64

struct brs_op_text_t {
	const uint8_t *data;
	size_t len;
};

// a decoded op; strings and CRDT ops point into the encoded data (or the caller's memory when
// encoding), strings are not NUL-terminated
struct brs_opdata_t {
	enum brs_op_kind_t kind;
	brs_hlc_t hlc;
	brs_id_t id; // the note, folder or blob

	// NOTE_CREATE: folder; NOTE_SET FOLDER, FOLDER_SET MERGED_INTO: the value
	brs_id_t ref;
	// NOTE_SET, FOLDER_SET
	uint8_t field;
	// NOTE_SET PINNED / TRASHED / PURGED, FOLDER_SET DELETED; FOLDER_CREATE and FOLDER_SET ORDER
	// (signed, as int64); NOTE_SET DATES: created (ms)
	uint64_t num;
	// NOTE_SET DATES: updated (ms)
	uint64_t num2;
	// FOLDER_CREATE, FOLDER_SET NAME: the name; BLOB_ADD: the MIME type
	const char *str;
	size_t str_len;

	// NOTE_TEXT
	struct brs_op_text_t text[BRS_OP_TEXT_MAX];
	size_t n_text;

	// BLOB_ADD
	uint64_t size;
	const char *name;
	size_t name_len;
	brs_id_t thumb;
	uint32_t width, height;
};

// append the encoding of op to out; BRS_ERR_INVALID for an unknown kind or field
int brs_op_encode(const struct brs_opdata_t *op, brs_buf_t *out);
// BRS_ERR_CORRUPT if malformed, BRS_ERR_VERSION for a kind or field of a newer format
int brs_op_decode(struct brs_opdata_t *op, const uint8_t *data, size_t len);

#endif // BRS_STORE_OP_H
