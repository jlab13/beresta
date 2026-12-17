#include <stdlib.h>
#include <string.h>

#include "store/internal.h"
#include "util/id.h"


/* =========================================================
 * leaving a forked stream
 *
 * The database came back from a backup and wrote ops (L, own seqs from the fork point div on)
 * before it synced, while the storage holds other ops under those seqs. L moves to a new
 * device id: its ops are taken out and made again under it, seqs from 1, CRDT ids
 * (old, s >= div) renumbered to (new, s - div + 1) wherever they appear in L (the inserts'
 * own ids, their origins, delete targets); nothing outside L can name them, as L never left.
 *
 * Registers stay as they are, with the stamps of L moved to the new id: the new id is above
 * the old one, so every comparison L won the made-again ops win too, and applying them on top
 * gives what a fresh replica gets from (everything else + them). For the last-writer-wins
 * registers the made-again ops would move the stamps anyway (same hlc, greater device); a
 * blob's description keeps the least stamp, so there the move matters. Texts that L touched
 * are built again from the note's base and the ops left, then the made-again ops.
 * ========================================================= */

struct remap_t {
	uint64_t old, dev, div;
};

static struct brs_text_id_t map_id(const struct remap_t *m, struct brs_text_id_t id) {
	if (id.device == m->old && id.seq >= m->div)
		return (struct brs_text_id_t){m->dev, id.seq - m->div + 1};
	return id;
}

static struct brs_text_id_t get_origin(brs_reader_t *r, uint64_t device, uint64_t seq, bool same) {
	if (same)
		return (struct brs_text_id_t){device, seq - (uint64_t)brs_get_svarint(r)};
	const uint64_t d = brs_get_u64le(r);
	return (struct brs_text_id_t){d, brs_get_varint(r)};
}

static int put_origin(brs_buf_t *b, struct brs_text_id_t o, uint64_t seq, bool same) {
	if (same)
		return brs_buf_put_svarint(b, (int64_t)(seq - o.seq));
	BRS_TRY(brs_buf_put_u64le(b, o.device));
	return brs_buf_put_varint(b, o.seq);
}

// a CRDT op (docs/format.md §2, version 1) with the ids of L renumbered
static int remap_op(const struct remap_t *m, const uint8_t *data, size_t len, brs_buf_t *out) {
	enum { INS_LEFT = 1, INS_LEFT_SAME = 2, INS_RIGHT = 4, INS_RIGHT_SAME = 8 };
	brs_reader_t r;
	brs_reader_init(&r, data, len);
	const uint8_t version = brs_get_u8(&r), kind = brs_get_u8(&r);
	if (!brs_reader_ok(&r))
		return BRS_ERR_CORRUPT;
	if (version != 1)
		return BRS_ERR_VERSION;
	BRS_TRY(brs_buf_put_u8(out, version));
	BRS_TRY(brs_buf_put_u8(out, kind));
	if (kind == 1) {
		struct brs_text_id_t id	  = {brs_get_u64le(&r), 0};
		id.seq					  = brs_get_varint(&r);
		const uint8_t flags		  = brs_get_u8(&r);
		struct brs_text_id_t left = {0}, right = {0};
		if (flags & INS_LEFT)
			left = get_origin(&r, id.device, id.seq, flags & INS_LEFT_SAME);
		if (flags & INS_RIGHT)
			right = get_origin(&r, id.device, id.seq, flags & INS_RIGHT_SAME);
		size_t nbytes;
		const uint8_t *text = brs_get_bytes(&r, &nbytes);
		if (brs_reader_finish(&r) != BRS_OK || (flags & ~15))
			return BRS_ERR_CORRUPT;
		id		  = map_id(m, id);
		left	  = map_id(m, left);
		right	  = map_id(m, right);
		uint8_t f = flags & (INS_LEFT | INS_RIGHT);
		if ((f & INS_LEFT) && left.device == id.device)
			f |= INS_LEFT_SAME;
		if ((f & INS_RIGHT) && right.device == id.device)
			f |= INS_RIGHT_SAME;
		BRS_TRY(brs_buf_put_u64le(out, id.device));
		BRS_TRY(brs_buf_put_varint(out, id.seq));
		BRS_TRY(brs_buf_put_u8(out, f));
		if (f & INS_LEFT)
			BRS_TRY(put_origin(out, left, id.seq, f & INS_LEFT_SAME));
		if (f & INS_RIGHT)
			BRS_TRY(put_origin(out, right, id.seq, f & INS_RIGHT_SAME));
		return brs_buf_put_bytes(out, text, nbytes);
	}
	if (kind != 2)
		return BRS_ERR_VERSION;
	// a delete: ranges of the old id that cross div split in two
	const uint64_t n = brs_get_varint(&r);
	if (!brs_reader_ok(&r) || n == 0 || n > len)
		return BRS_ERR_CORRUPT;
	struct brs_text_range_t *v = malloc(2 * n * sizeof *v);
	if (!v)
		return BRS_ERR_NOMEM;
	size_t k = 0;
	for (uint64_t i = 0; i < n; i++) {
		struct brs_text_range_t x = {brs_get_u64le(&r), 0, 0};
		x.seq					  = brs_get_varint(&r);
		x.len					  = brs_get_varint(&r);
		if (x.device == m->old && x.seq < m->div && x.seq + x.len > m->div) {
			v[k++] = (struct brs_text_range_t){x.device, x.seq, m->div - x.seq};
			x.len -= m->div - x.seq;
			x.seq = m->div;
		}
		const struct brs_text_id_t to = map_id(m, (struct brs_text_id_t){x.device, x.seq});
		v[k++]						  = (struct brs_text_range_t){to.device, to.seq, x.len};
	}
	int rc = brs_reader_finish(&r) == BRS_OK ? brs_buf_put_varint(out, k) : BRS_ERR_CORRUPT;
	for (size_t i = 0; rc >= 0 && i < k; i++) {
		rc = brs_buf_put_u64le(out, v[i].device);
		if (rc >= 0)
			rc = brs_buf_put_varint(out, v[i].seq);
		if (rc >= 0)
			rc = brs_buf_put_varint(out, v[i].len);
	}
	free(v);
	return rc;
}

// one op of L, as it was
struct lop_t {
	uint64_t seq, span;
	int kind;
	brs_hlc_t hlc;
	brs_id_t obj;
	uint8_t *data;
	size_t len;
};

struct ell_t {
	struct lop_t *v;
	size_t n;
	brs_id_t *notes; // the notes whose text L edited
	size_t n_notes;
};

static void ell_free(struct ell_t *l) {
	for (size_t i = 0; i < l->n; i++)
		free(l->v[i].data);
	free(l->v);
	free(l->notes);
}

static int ell_load(brs_store_t *s, uint64_t old, uint64_t div, struct ell_t *l) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT seq, span, kind, hlc, obj, data FROM ops WHERE device = ? AND seq >= ? ORDER BY seq", &st));
	store_bind_u64(st, 1, old);
	store_bind_u64(st, 2, div);
	int rc;
	size_t cap = 0;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		if (l->n == cap) {
			cap				= cap ? 2 * cap : 16;
			struct lop_t *v = realloc(l->v, cap * sizeof *v);
			if (!v) {
				rc = BRS_ERR_NOMEM;
				break;
			}
			l->v = v;
		}
		struct lop_t *x = &l->v[l->n];
		x->seq			= store_col_u64(st, 0);
		x->span			= store_col_u64(st, 1);
		x->kind			= sqlite3_column_int(st, 2);
		x->hlc			= store_col_u64(st, 3);
		store_col_id(st, 4, &x->obj);
		x->len	= (size_t)sqlite3_column_bytes(st, 5);
		x->data = malloc(x->len ? x->len : 1);
		if (!x->data) {
			rc = BRS_ERR_NOMEM;
			break;
		}
		if (x->len)
			memcpy(x->data, sqlite3_column_blob(st, 5), x->len);
		l->n++;
		// the stream has no gaps: L is div, div + 1, ... (a gap would be ops that only a
		// snapshot holds, which a forked stream cannot have)
		const uint64_t want = l->n == 1 ? div : l->v[l->n - 2].seq + l->v[l->n - 2].span;
		if (x->seq != want) {
			rc = BRS_ERR_CORRUPT;
			break;
		}
		if (x->kind == BRS_OP_NOTE_TEXT) {
			bool seen = false;
			for (size_t i = 0; i < l->n_notes && !seen; i++)
				seen = brs_id_eq(&l->notes[i], &x->obj);
			if (!seen) {
				brs_id_t *v = realloc(l->notes, (l->n_notes + 1) * sizeof *v);
				if (!v) {
					rc = BRS_ERR_NOMEM;
					break;
				}
				l->notes			   = v;
				l->notes[l->n_notes++] = x->obj;
			}
		}
	}
	sqlite3_reset(st);
	return rc < 0 ? rc : rc == SQLITE_DONE ? BRS_OK : BRS_ERR_DB;
}

// the text of the note must be its base and its ops: what is about to be built from them
// without L must lose L only
static int text_explained(brs_store_t *s, const brs_id_t *note) {
	bool erased;
	BRS_TRY(store_note_ensure(s, note, &erased));
	if (erased)
		return BRS_OK;
	brs_text_t *a, *b;
	int64_t upto;
	BRS_TRY(store_text_load(s, note, &a, &upto));
	int rc = store_text_rebuild(s, note, &b);
	if (rc < 0) {
		brs_text_free(a);
		return rc;
	}
	brs_buf_t ea = BRS_BUF_INIT, eb = BRS_BUF_INIT;
	rc = brs_text_encode(a, &ea);
	if (rc >= 0)
		rc = brs_text_encode(b, &eb);
	if (rc >= 0 && (ea.len != eb.len || memcmp(ea.data, eb.data, ea.len) != 0))
		rc = BRS_ERR_CORRUPT; // a state from elsewhere (a snapshot imported before note_base)
	brs_buf_free(&ea);
	brs_buf_free(&eb);
	brs_text_free(a);
	brs_text_free(b);
	return rc;
}

// a new id above old, used by no device this database knows
static int new_device(brs_store_t *s, uint64_t old, uint64_t *out) {
	if (old == UINT64_MAX)
		return BRS_ERR_STATE;
	sqlite3_stmt *st;
	for (int tries = 0; tries < 64; tries++) {
		const uint64_t d = old + 1 + brs_device_new() % (UINT64_MAX - old);
		BRS_TRY(store_sql(s, "SELECT 1 FROM applied WHERE device = ?1 UNION ALL SELECT 1 FROM ops WHERE device = ?1 LIMIT 1", &st));
		store_bind_u64(st, 1, d);
		const int rc = sqlite3_step(st);
		sqlite3_reset(st);
		if (rc == SQLITE_DONE) {
			*out = d;
			return BRS_OK;
		}
		if (rc != SQLITE_ROW)
			return BRS_ERR_DB;
	}
	return BRS_ERR_STATE;
}

// register stamps L wrote: (hlc >= the first hlc of L, old) -> (hlc, dev). Own stamps from
// before the fork are below it (own hlcs grow), and nothing else can carry the old id with a
// later hlc: the storage's ops of the old id after the fork were refused
static int restamp(brs_store_t *s, uint64_t old, uint64_t dev, brs_hlc_t from) {
	static const char *const sql[] = {
			"UPDATE notes SET folder_dev = ?1 WHERE folder_dev = ?2 AND folder_hlc >= ?3",
			"UPDATE notes SET pinned_dev = ?1 WHERE pinned_dev = ?2 AND pinned_hlc >= ?3",
			"UPDATE notes SET trashed_dev = ?1 WHERE trashed_dev = ?2 AND trashed_hlc >= ?3",
			"UPDATE notes SET purged_dev = ?1 WHERE purged_dev = ?2 AND purged_hlc >= ?3",
			"UPDATE notes SET dates_dev = ?1 WHERE dates_dev = ?2 AND dates_hlc >= ?3",
			"UPDATE folders SET name_dev = ?1 WHERE name_dev = ?2 AND name_hlc >= ?3",
			"UPDATE folders SET ord_dev = ?1 WHERE ord_dev = ?2 AND ord_hlc >= ?3",
			"UPDATE folders SET deleted_dev = ?1 WHERE deleted_dev = ?2 AND deleted_hlc >= ?3",
			"UPDATE folders SET merged_dev = ?1 WHERE merged_dev = ?2 AND merged_hlc >= ?3",
			"UPDATE blobs SET dev = ?1 WHERE dev = ?2 AND hlc >= ?3",
	};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(sql); i++) {
		sqlite3_stmt *st;
		BRS_TRY(store_sql(s, sql[i], &st));
		store_bind_u64(st, 1, dev);
		store_bind_u64(st, 2, old);
		store_bind_u64(st, 3, from);
		BRS_TRY(store_exec_step(s, st));
	}
	return BRS_OK;
}

// make an op of L again under the new id
static int reissue(brs_store_t *s, const struct remap_t *m, const struct lop_t *x) {
	struct brs_opdata_t op;
	BRS_TRY(brs_op_decode(&op, x->data, x->len));
	brs_buf_t bufs[BRS_OP_TEXT_MAX], enc = BRS_BUF_INIT;
	for (size_t i = 0; i < BRS_ARRAY_SIZE(bufs); i++)
		bufs[i] = (brs_buf_t)BRS_BUF_INIT;
	int rc = BRS_OK;
	for (size_t i = 0; rc >= 0 && i < op.n_text; i++)
		rc = remap_op(m, op.text[i].data, op.text[i].len, &bufs[i]);
	for (size_t i = 0; rc >= 0 && i < op.n_text; i++)
		op.text[i] = (struct brs_op_text_t){bufs[i].data, bufs[i].len};
	if (rc >= 0)
		rc = brs_op_encode(&op, &enc);
	if (rc >= 0) {
		const struct brs_op_t o = {.device = m->dev, .seq = x->seq - m->div + 1, .span = x->span, .data = enc.data, .len = enc.len};
		rc						= store_op_put(s, &o);
	}
	for (size_t i = 0; i < BRS_ARRAY_SIZE(bufs); i++)
		brs_buf_free(&bufs[i]);
	brs_buf_free(&enc);
	return rc;
}

static int rehome_txn(brs_store_t *s, const struct ell_t *l, uint64_t old, uint64_t div, uint64_t *dev) {
	// a text L edited must be its base and its ops, or building it again would lose text
	for (size_t i = 0; i < l->n_notes; i++)
		BRS_TRY(text_explained(s, &l->notes[i]));
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "DELETE FROM ops WHERE device = ? AND seq >= ?", &st));
	store_bind_u64(st, 1, old);
	store_bind_u64(st, 2, div);
	BRS_TRY(store_exec_step(s, st));
	for (size_t i = 0; i < l->n_notes; i++) {
		BRS_TRY(store_sql(s, "DELETE FROM note_text WHERE note = ?", &st));
		store_bind_id(st, 1, &l->notes[i]);
		BRS_TRY(store_exec_step(s, st));
	}
	BRS_TRY(new_device(s, old, dev));
	if (l->n) {
		brs_hlc_t from = l->v[0].hlc;
		for (size_t i = 1; i < l->n; i++)
			from = MIN(from, l->v[i].hlc);
		BRS_TRY(restamp(s, old, *dev, from));
	}

	// the old id is another device now, applied up to the fork
	const uint64_t upto = MIN(brs_vv_get(&s->vv, old), div - 1);
	BRS_TRY(brs_vv_set(&s->vv, old, upto));
	BRS_TRY(store_sql(s, upto ? "INSERT OR REPLACE INTO applied (device, seq) VALUES (?1, ?2)" : "DELETE FROM applied WHERE device = ?1",
			&st));
	store_bind_u64(st, 1, old);
	if (upto)
		store_bind_u64(st, 2, upto);
	BRS_TRY(store_exec_step(s, st));

	s->device	= *dev;
	s->own_sent = 0;
	s->durable	= 0;
	BRS_TRY(store_meta_set_int(s, "device", (int64_t)*dev));
	BRS_TRY(store_meta_set_int(s, "diverged", 0));
	// the engine's state is the old id's
	BRS_TRY(store_exec(s, "DELETE FROM meta WHERE key = 'sync_state'"));

	const struct remap_t m = {old, *dev, div};
	for (size_t i = 0; i < l->n; i++)
		BRS_TRY(reissue(s, &m, &l->v[i]));
	return BRS_OK;
}

int brs_store_rehome(brs_store_t *s, uint64_t *new_device_out) {
	if (!new_device_out)
		return BRS_ERR_INVALID;
	if (!s->diverged || s->depth)
		return BRS_ERR_STATE;
	const uint64_t old = s->device, div = s->diverged;
	struct ell_t l = {0};
	BRS_TRY(store_txn_begin(s));
	int rc = ell_load(s, old, div, &l);
	// open documents of the notes get their text from the database, not by a merge
	for (size_t i = 0; rc >= 0 && i < l.n_notes; i++) {
		brs_doc_t *d = store_doc_find(s, &l.notes[i]);
		if (d)
			store_doc_reload_due(d, true);
	}
	uint64_t dev = 0;
	if (rc >= 0)
		rc = rehome_txn(s, &l, old, div, &dev);
	rc = store_txn_end(s, rc);
	for (size_t i = 0; i < l.n_notes; i++) {
		brs_doc_t *d = store_doc_find(s, &l.notes[i]);
		if (d)
			store_doc_reload_due(d, false); // used by the commit, or not wanted after a failure
	}
	ell_free(&l);
	if (rc < 0) {
		s->device  = old;
		s->durable = 0;
		return rc;
	}
	s->diverged		= 0;
	*new_device_out = dev;
	return BRS_OK;
}
