#ifndef BRS_CRDT_TEXT_H
#define BRS_CRDT_TEXT_H

#include "util/buf.h"


/* =========================================================
 * text CRDT of one note: a sequence of Unicode code points
 *
 * Algorithm: YjsMod / FugueMax (Weidner, Gentle, Kleppmann: "The Art of the Fugue", 2023;
 * reference: josephg/reference-crdts, integrateYjsMod). Every inserted code point has an id
 * (device, seq) and two origins: the ids of its left and right neighbours when it was inserted.
 * Deleted code points stay as tombstones. Runs of code points inserted one after another by one
 * device (consecutive seqs, each the left origin of the next, one right origin) are kept as one
 * item (run-length encoding).
 *
 * Seqs come from the caller: the op stream of a device numbers every op, and an insert of n
 * code points takes the n seqs [seq, seq + n). Ids are therefore unique across all notes of a
 * library, and the seqs of one device in one note grow but have gaps.
 *
 * Integration needs the origins of an insert and the targets of a delete to be present: an op
 * whose dependencies are missing is refused with BRS_ERR_MISSING and changes nothing (the
 * caller delivers ops in causal order; this is the safety net). Applying an op twice is a no-op.
 *
 * Positions are code point indexes into the visible text. All text in and out is UTF-8.
 * ========================================================= */

typedef struct brs_text_t brs_text_t;

// id of one code point; seq 0 is never used, {0, 0} means "none" (start / end of the text)
struct brs_text_id_t {
	uint64_t device;
	uint64_t seq;
};

// a run of ids of one device: seq, seq + 1, ..., seq + len - 1
struct brs_text_range_t {
	uint64_t device;
	uint64_t seq;
	uint64_t len;
};

// a visible change, reported to the caller while an op is applied, in the order the changes
// happen (positions are those of the text at that moment): delete del code points at pos, then
// insert ins (ins_len bytes) at pos
struct brs_text_change_t {
	size_t pos;
	size_t del;
	const char *ins;
	size_t ins_len;
};

typedef void (*brs_text_change_cb)(void *arg, const struct brs_text_change_t *change);

// a position that follows the text: the id of the code point after it (assoc > 0, the anchor
// stays before that code point) or before it (assoc < 0, it stays after that one). A zero id
// is the end (assoc > 0: no code point after) or the start (assoc < 0: none before) of the
// text. When the code point is deleted the anchor stays where the tombstone is
struct brs_text_anchor_t {
	struct brs_text_id_t id;
	int8_t assoc;
};

brs_text_t *brs_text_new(void);
void brs_text_free(brs_text_t *t);

// visible length in code points
size_t brs_text_length(const brs_text_t *t);
// the visible text, appended to out as UTF-8 (no NUL)
int brs_text_read(const brs_text_t *t, brs_buf_t *out);


/* =========================================================
 * local edits: apply to t and append the encoded op to op_out (if not NULL)
 *
 * On an error nothing changes (t, op_out and deleted are as before).
 * ========================================================= */

// insert utf8 (valid UTF-8, nbytes > 0) at pos; the code points get ids (device, seq),
// (device, seq + 1), ...; *used = the number of seqs taken (the code point count).
// BRS_ERR_INVALID: bad UTF-8, a zero device or seq, or ids t already has; BRS_ERR_RANGE: pos
// past the end
int brs_text_insert(brs_text_t *t, uint64_t device, uint64_t seq, size_t pos, const char *utf8, size_t nbytes, brs_buf_t *op_out,
		uint64_t *used);
// insert utf8 right after the code point `after` (visible or deleted; NULL or a zero id: at the
// start), before whatever follows it in the document, tombstones included. For an undo of a
// delete: put each range brs_text_ids() gave for the deleted text back after its own last id
// (seq + len - 1); every piece then lands next to its own tombstones, so pieces deleted apart
// come back in their order, whatever order they are put back in. *pos_out = the visible
// position of the first inserted code point. Errors as brs_text_insert; BRS_ERR_NOTFOUND if
// after is unknown to t. The op is a plain insert
int brs_text_insert_after(brs_text_t *t, uint64_t device, uint64_t seq, const struct brs_text_id_t *after, const char *utf8, size_t nbytes,
		brs_buf_t *op_out, uint64_t *used, size_t *pos_out);
// delete count code points at pos; the deleted text is appended to deleted (if not NULL), so
// an undo can insert it again. A delete takes no seq of its own from the CRDT. count 0:
// BRS_DONE and no op; BRS_ERR_RANGE if [pos, pos + count) is not in the text
int brs_text_delete(brs_text_t *t, size_t pos, size_t count, brs_buf_t *op_out, brs_buf_t *deleted);
// delete the code points of the given ids that are still visible (undo of an insert); cb (may
// be NULL) hears the visible changes, as the caller does not know where those ids are now.
// Appends nothing to op_out and returns BRS_DONE if none is visible; BRS_ERR_NOTFOUND if an
// id is unknown to t
int brs_text_delete_ids(brs_text_t *t, const struct brs_text_range_t *ranges, size_t n, brs_text_change_cb cb, void *arg,
		brs_buf_t *op_out);
// the ids of the code points in [pos, pos + count) as runs in text order (appended to *ranges,
// *n updated; *ranges is realloc'ed): the undo manager keeps them for a later
// brs_text_delete_ids() or brs_text_insert_after(). Nothing else of the document, not even a
// tombstone, lies between the code points of one range
int brs_text_ids(const brs_text_t *t, size_t pos, size_t count, struct brs_text_range_t **ranges, size_t *n);


/* =========================================================
 * remote ops
 * ========================================================= */

// apply an op made by brs_text_insert / brs_text_delete / brs_text_delete_ids on any replica;
// cb (may be NULL) hears each visible change. An op already applied is a no-op (BRS_OK), as is
// a delete of code points already deleted. On an error nothing changed: BRS_ERR_MISSING if a
// dependency is not there, BRS_ERR_CORRUPT if the op is malformed, BRS_ERR_VERSION if it is of
// an unknown format version
int brs_text_apply(brs_text_t *t, const uint8_t *op, size_t len, brs_text_change_cb cb, void *arg);


/* =========================================================
 * positions
 * ========================================================= */

// the anchor of pos (assoc != 0, else BRS_ERR_INVALID); BRS_ERR_RANGE if pos is past the end
int brs_text_anchor(const brs_text_t *t, size_t pos, int8_t assoc, struct brs_text_anchor_t *out);
// current position of an anchor; BRS_ERR_NOTFOUND if its id is unknown to t
int brs_text_anchor_pos(const brs_text_t *t, const struct brs_text_anchor_t *a, size_t *pos);


/* =========================================================
 * state
 * ========================================================= */

// the whole state (items in document order with their ids, origins, tombstone flags and
// content), appended to out; deterministic: two replicas with the same state encode the same
int brs_text_encode(const brs_text_t *t, brs_buf_t *out);
// a new text from brs_text_encode() output; BRS_ERR_CORRUPT / BRS_ERR_VERSION
int brs_text_decode(brs_text_t **t, const uint8_t *data, size_t len);
// bring into t everything of other (inserts it lacks, tombstones): after it t has the state of
// a replica that applied the ops of both. cb hears the visible changes of t. BRS_ERR_CORRUPT
// if the two states contradict each other (only possible with forged data; t may then hold a
// part of other)
int brs_text_merge(brs_text_t *t, const brs_text_t *other, brs_text_change_cb cb, void *arg);
// the greatest seq of each device in t (for checks and tests): calls fn per device
void brs_text_devices(const brs_text_t *t, void (*fn)(void *arg, uint64_t device, uint64_t max_seq), void *arg);

#endif // BRS_CRDT_TEXT_H
