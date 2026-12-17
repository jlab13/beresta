#include <stdlib.h>
#include <string.h>

#include "search/norm.h"
#include "store/internal.h"


/* =========================================================
 * last-writer-wins registers
 *
 * Each register is a value column with <col>_hlc and <col>_dev beside it. The comparison is
 * done here, not in SQL, because device ids are unsigned and SQLite's integers are not.
 * ========================================================= */

struct reg_t {
	const char *get; // SELECT <col>_hlc, <col>_dev ... WHERE id = ?
	const char *set; // UPDATE ... SET <col> = ?1, <col>_hlc = ?2, <col>_dev = ?3 WHERE id = ?4
};

static const struct reg_t note_regs[] = {
		[BRS_NOTE_FOLDER]  = {"SELECT folder_hlc, folder_dev FROM notes WHERE id = ?",
							  "UPDATE notes SET folder = ?1, folder_hlc = ?2, folder_dev = ?3 WHERE id = ?4"   },
		[BRS_NOTE_PINNED]  = {"SELECT pinned_hlc, pinned_dev FROM notes WHERE id = ?",
							  "UPDATE notes SET pinned = ?1, pinned_hlc = ?2, pinned_dev = ?3 WHERE id = ?4"   },
		[BRS_NOTE_TRASHED] = {"SELECT trashed_hlc, trashed_dev FROM notes WHERE id = ?",
							  "UPDATE notes SET trashed = ?1, trashed_hlc = ?2, trashed_dev = ?3 WHERE id = ?4"},
};

static const struct reg_t folder_regs[] = {
		[BRS_FOLDER_NAME]		 = {"SELECT name_hlc, name_dev FROM folders WHERE id = ?",
									"UPDATE folders SET name = ?1, name_hlc = ?2, name_dev = ?3, fold = ?5 WHERE id = ?4"},
		[BRS_FOLDER_ORDER]		 = {"SELECT ord_hlc, ord_dev FROM folders WHERE id = ?",
									"UPDATE folders SET ord = ?1, ord_hlc = ?2, ord_dev = ?3 WHERE id = ?4"				 },
		[BRS_FOLDER_DELETED]	 = {"SELECT deleted_hlc, deleted_dev FROM folders WHERE id = ?",
									"UPDATE folders SET deleted = ?1, deleted_hlc = ?2, deleted_dev = ?3 WHERE id = ?4"	 },
		[BRS_FOLDER_MERGED_INTO] = {"SELECT merged_hlc, merged_dev FROM folders WHERE id = ?",
									"UPDATE folders SET merged_into = ?1, merged_hlc = ?2, merged_dev = ?3 WHERE id = ?4"},
};

// write v into the register if (hlc, dev) is after its stamp; *won says whether it did
static int lww_set(brs_store_t *s, const struct reg_t *r, const brs_id_t *id, const struct store_value_t *v, brs_hlc_t hlc, uint64_t dev,
		bool *won) {
	*won = false;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, r->get, &st));
	store_bind_id(st, 1, id);
	const int rc = sqlite3_step(st);
	if (rc != SQLITE_ROW) {
		sqlite3_reset(st);
		return rc == SQLITE_DONE ? BRS_ERR_NOTFOUND : BRS_ERR_DB;
	}
	const brs_hlc_t cur_hlc = store_col_u64(st, 0);
	const uint64_t cur_dev	= store_col_u64(st, 1);
	sqlite3_reset(st);
	if (!store_lww_wins(hlc, dev, cur_hlc, cur_dev))
		return BRS_OK;

	BRS_TRY(store_sql(s, r->set, &st));
	brs_buf_t fold = BRS_BUF_INIT;
	int ret		   = BRS_OK;
	if (v->id)
		store_bind_id(st, 1, v->id);
	else if (v->str) {
		store_bind_text(st, 1, v->str, v->len);
		if ((ret = brs_norm_fold(v->str, v->len, &fold)) < 0)
			goto out;
		store_bind_text(st, 5, fold.data ? (const char *)fold.data : "", fold.len);
	} else
		sqlite3_bind_int64(st, 1, v->num);
	store_bind_u64(st, 2, hlc);
	store_bind_u64(st, 3, dev);
	store_bind_id(st, 4, id);
	ret = store_exec_step(s, st);
	if (ret >= 0)
		*won = true;
out:
	brs_buf_free(&fold);
	return ret;
}


int store_note_reg(brs_store_t *s, enum brs_note_field_t field, const brs_id_t *note, const struct store_value_t *v, brs_hlc_t hlc,
		uint64_t dev, bool *won) {
	if (field >= BRS_ARRAY_SIZE(note_regs) || !note_regs[field].get)
		return BRS_ERR_VERSION;
	return lww_set(s, &note_regs[field], note, v, hlc, dev, won);
}

int store_folder_reg(brs_store_t *s, enum brs_folder_field_t field, const brs_id_t *folder, const struct store_value_t *v, brs_hlc_t hlc,
		uint64_t dev, bool *won) {
	if (field >= BRS_ARRAY_SIZE(folder_regs) || !folder_regs[field].get)
		return BRS_ERR_VERSION;
	BRS_TRY(lww_set(s, &folder_regs[field], folder, v, hlc, dev, won));
	if (*won && field != BRS_FOLDER_ORDER)
		s->folders_changed = true;
	return BRS_OK;
}


/* =========================================================
 * effects of ops on the tables
 * ========================================================= */

// the row of a note; made if missing, so an op that names a note before its create (which
// causal delivery rules out, but a snapshot may cover the create) still has a place. A new row
// shows nowhere (in_trash 2) until store_note_place() puts it in a folder or the trash
int store_note_ensure(brs_store_t *s, const brs_id_t *note, bool *erased) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "INSERT OR IGNORE INTO notes (id, in_trash) VALUES (?, 2)", &st));
	store_bind_id(st, 1, note);
	BRS_TRY(store_exec_step(s, st));
	BRS_TRY(store_sql(s, "SELECT erased FROM notes WHERE id = ?", &st));
	store_bind_id(st, 1, note);
	const int rc = sqlite3_step(st);
	*erased		 = rc == SQLITE_ROW && sqlite3_column_int(st, 0) != 0;
	sqlite3_reset(st);
	return rc == SQLITE_ROW ? BRS_OK : BRS_ERR_DB;
}


/* =========================================================
 * purges
 *
 * A PURGED op carries the note's placement stamp as its device saw it: the greater hlc of the
 * FOLDER and TRASHED registers. The purge is in force while that is not older than the
 * note's placement stamp, so a restore (or a trash, a move) made after the state the purge
 * saw wins over it, wherever the ops meet; the purges of a note form a max-register. Until a
 * grace period has passed the text stays, so a purge that loses later costs nothing.
 * ========================================================= */

int store_note_purge_set(brs_store_t *s, const brs_id_t *note, brs_hlc_t base, brs_hlc_t hlc, uint64_t dev, bool *won) {
	*won = false;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT purge_base FROM notes WHERE id = ?", &st));
	store_bind_id(st, 1, note);
	const int rc		 = sqlite3_step(st);
	const brs_hlc_t have = rc == SQLITE_ROW ? store_col_u64(st, 0) : 0;
	sqlite3_reset(st);
	if (rc != SQLITE_ROW)
		return rc == SQLITE_DONE ? BRS_ERR_NOTFOUND : BRS_ERR_DB;
	if (base <= have)
		return BRS_OK;
	BRS_TRY(store_sql(s, "UPDATE notes SET purge_base = ?1, purged_hlc = ?2, purged_dev = ?3 WHERE id = ?4", &st));
	store_bind_u64(st, 1, base);
	store_bind_u64(st, 2, hlc);
	store_bind_u64(st, 3, dev);
	store_bind_id(st, 4, note);
	BRS_TRY(store_exec_step(s, st));
	*won = true;
	return BRS_OK;
}

int store_note_purge_eval(brs_store_t *s, const brs_id_t *note) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT purge_base, trashed_hlc, folder_hlc, purged, erased FROM notes WHERE id = ?", &st));
	store_bind_id(st, 1, note);
	const int rc = sqlite3_step(st);
	if (rc != SQLITE_ROW) {
		sqlite3_reset(st);
		return rc == SQLITE_DONE ? BRS_OK : BRS_ERR_DB;
	}
	const brs_hlc_t base = store_col_u64(st, 0), trashed = store_col_u64(st, 1), folder = store_col_u64(st, 2);
	const bool purged = sqlite3_column_int(st, 3) != 0, erased = sqlite3_column_int(st, 4) != 0;
	sqlite3_reset(st);
	const brs_hlc_t placed = trashed > folder ? trashed : folder;
	const bool in_force	   = erased || (base != 0 && base >= placed);
	if (in_force == purged)
		return BRS_OK;
	BRS_TRY(store_sql(s, "UPDATE notes SET purged = ?1 WHERE id = ?2", &st));
	sqlite3_bind_int(st, 1, in_force);
	store_bind_id(st, 2, note);
	BRS_TRY(store_exec_step(s, st));
	if (in_force)
		return store_note_hide(s, note);
	// back: where it shows, and its derived data from the text it kept
	BRS_TRY(store_note_place(s, note));
	struct store_text_t *x;
	BRS_TRY(store_txn_text(s, note, &x));
	x->changed = true;
	return store_event(s, BRS_OBJ_NOTE, note);
}

/* =========================================================
 * the dates a note shows
 *
 * Its own: created is the hlc of its NOTE_CREATE, updated the greatest hlc of its create and
 * text ops (moving or pinning a note does not bring it to the top of a list sorted by it),
 * changed that of any op. An import sets the dates it had elsewhere (NOTE_SET DATES, a
 * last-writer-wins register in ms): created shows the register's, updated the register's
 * while no text op has a later hlc than the register's stamp, the note's own after one. Both
 * follow from the state alone, so every device shows the same whatever order the ops came in.
 * Compared here, not in SQL: hlc values are unsigned.
 * ========================================================= */

static void note_shown(brs_hlc_t created, brs_hlc_t updated, uint64_t dates_created, uint64_t dates_updated, brs_hlc_t dates_hlc,
		brs_hlc_t *shown_created, brs_hlc_t *shown_updated) {
	*shown_created = dates_hlc ? brs_hlc_from_ms(dates_created) : created;
	*shown_updated = dates_hlc && dates_hlc > updated ? brs_hlc_from_ms(dates_updated) : updated;
}

int store_note_touch(brs_store_t *s, const brs_id_t *note, brs_hlc_t hlc, bool content, bool event) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT created, updated, changed, dates_created, dates_updated, dates_hlc, purged FROM notes WHERE id = ?", &st));
	store_bind_id(st, 1, note);
	const int rc = sqlite3_step(st);
	if (rc != SQLITE_ROW) {
		sqlite3_reset(st);
		return rc == SQLITE_DONE ? BRS_ERR_NOTFOUND : BRS_ERR_DB;
	}
	const brs_hlc_t created = store_col_u64(st, 0);
	brs_hlc_t updated = store_col_u64(st, 1), changed = store_col_u64(st, 2);
	const uint64_t dates_created = store_col_u64(st, 3), dates_updated = store_col_u64(st, 4);
	const brs_hlc_t dates_hlc = store_col_u64(st, 5);
	const bool purged		  = sqlite3_column_int(st, 6) != 0;
	sqlite3_reset(st);
	if (hlc > changed)
		changed = hlc;
	if (content && hlc > updated)
		updated = hlc;
	brs_hlc_t shown_created, shown_updated;
	note_shown(created, updated, dates_created, dates_updated, dates_hlc, &shown_created, &shown_updated);
	BRS_TRY(store_sql(s, "UPDATE notes SET updated = ?1, changed = ?2, shown_created = ?3, shown_updated = ?4 WHERE id = ?5", &st));
	store_bind_u64(st, 1, updated);
	store_bind_u64(st, 2, changed);
	store_bind_u64(st, 3, shown_created);
	store_bind_u64(st, 4, shown_updated);
	store_bind_id(st, 5, note);
	BRS_TRY(store_exec_step(s, st));
	return purged || !event ? BRS_OK : store_event(s, BRS_OBJ_NOTE, note); // nothing to show of a purged one
}

static int note_touch(brs_store_t *s, const brs_id_t *note, brs_hlc_t hlc, bool content) {
	return store_note_touch(s, note, hlc, content, true);
}

int store_note_dates_set(brs_store_t *s, const brs_id_t *note, uint64_t created, uint64_t updated, brs_hlc_t hlc, uint64_t dev, bool *won) {
	*won = false;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT dates_hlc, dates_dev FROM notes WHERE id = ?", &st));
	store_bind_id(st, 1, note);
	const int rc = sqlite3_step(st);
	if (rc != SQLITE_ROW) {
		sqlite3_reset(st);
		return rc == SQLITE_DONE ? BRS_ERR_NOTFOUND : BRS_ERR_DB;
	}
	const brs_hlc_t cur_hlc = store_col_u64(st, 0);
	const uint64_t cur_dev	= store_col_u64(st, 1);
	sqlite3_reset(st);
	if (!store_lww_wins(hlc, dev, cur_hlc, cur_dev))
		return BRS_OK;
	BRS_TRY(store_sql(s, "UPDATE notes SET dates_created = ?1, dates_updated = ?2, dates_hlc = ?3, dates_dev = ?4 WHERE id = ?5", &st));
	store_bind_u64(st, 1, created);
	store_bind_u64(st, 2, updated);
	store_bind_u64(st, 3, hlc);
	store_bind_u64(st, 4, dev);
	store_bind_id(st, 5, note);
	BRS_TRY(store_exec_step(s, st));
	*won = true;
	return BRS_OK;
}

int store_folder_ensure(brs_store_t *s, const brs_id_t *folder, brs_hlc_t created) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s,
			"INSERT OR IGNORE INTO folders (id, created, name, fold, name_hlc, name_dev, ord, ord_hlc, ord_dev) "
			"VALUES (?, ?, '', '', 0, 0, 0, 0, 0)",
			&st));
	store_bind_id(st, 1, folder);
	store_bind_u64(st, 2, created);
	BRS_TRY(store_exec_step(s, st));
	// a folder known first from a snapshot or a set gets its creation time when the create comes
	BRS_TRY(store_sql(s, "UPDATE folders SET created = ? WHERE id = ? AND created = 0", &st));
	store_bind_u64(st, 1, created);
	store_bind_id(st, 2, folder);
	return store_exec_step(s, st);
}

static int effect_note_set(brs_store_t *s, uint64_t dev, const struct brs_opdata_t *op) {
	bool erased, won;
	BRS_TRY(store_note_ensure(s, &op->id, &erased));
	BRS_TRY(note_touch(s, &op->id, op->hlc, false));
	if (erased)
		return BRS_OK; // a tombstone: nothing changes it any more
	const struct store_value_t v = {.id = op->field == BRS_NOTE_FOLDER ? &op->ref : NULL, .num = (int64_t)op->num};
	if (op->field == BRS_NOTE_PURGED) {
		if (!op->num)
			return BRS_OK; // un-purging does not exist
		// 1: before purges carried a stamp; it purged what came before it
		BRS_TRY(store_note_purge_set(s, &op->id, op->num == 1 ? op->hlc : op->num, op->hlc, dev, &won));
		return won ? store_note_purge_eval(s, &op->id) : BRS_OK;
	}
	if (op->field == BRS_NOTE_DATES) {
		BRS_TRY(store_note_dates_set(s, &op->id, op->num, op->num2, op->hlc, dev, &won));
		return won ? note_touch(s, &op->id, 0, false) : BRS_OK;
	}
	if (op->field >= BRS_ARRAY_SIZE(note_regs) || !note_regs[op->field].get)
		return BRS_ERR_VERSION;
	BRS_TRY(lww_set(s, &note_regs[op->field], &op->id, &v, op->hlc, dev, &won));
	if (!won || op->field == BRS_NOTE_PINNED)
		return BRS_OK;
	BRS_TRY(store_note_purge_eval(s, &op->id));
	return store_note_place(s, &op->id);
}

static int effect_folder_set(brs_store_t *s, uint64_t dev, const struct brs_opdata_t *op) {
	if (brs_id_is_zero(&op->id))
		return BRS_ERR_CORRUPT; // the default folder has no registers
	if (op->field >= BRS_ARRAY_SIZE(folder_regs) || !folder_regs[op->field].get)
		return BRS_ERR_VERSION;
	BRS_TRY(store_folder_ensure(s, &op->id, 0));
	struct store_value_t v = {.num = (int64_t)op->num};
	if (op->field == BRS_FOLDER_MERGED_INTO)
		v.id = &op->ref;
	else if (op->field == BRS_FOLDER_NAME) {
		v.str = op->str ? op->str : "";
		v.len = op->str_len;
	}
	bool won;
	BRS_TRY(lww_set(s, &folder_regs[op->field], &op->id, &v, op->hlc, dev, &won));
	if (won && op->field != BRS_FOLDER_ORDER)
		s->folders_changed = true;
	return store_event(s, BRS_OBJ_FOLDER, &op->id);
}

static int effect_folder_create(brs_store_t *s, uint64_t dev, const struct brs_opdata_t *op) {
	if (brs_id_is_zero(&op->id))
		return BRS_ERR_CORRUPT;
	BRS_TRY(store_folder_ensure(s, &op->id, op->hlc));
	const struct store_value_t name = {.str = op->str ? op->str : "", .len = op->str_len};
	const struct store_value_t ord	= {.num = (int64_t)op->num};
	bool won;
	BRS_TRY(lww_set(s, &folder_regs[BRS_FOLDER_NAME], &op->id, &name, op->hlc, dev, &won));
	BRS_TRY(lww_set(s, &folder_regs[BRS_FOLDER_ORDER], &op->id, &ord, op->hlc, dev, &won));
	s->folders_changed = true;
	return store_event(s, BRS_OBJ_FOLDER, &op->id);
}

static int effect_note_create(brs_store_t *s, uint64_t dev, const struct brs_opdata_t *op) {
	bool erased, won;
	BRS_TRY(store_note_ensure(s, &op->id, &erased));
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "UPDATE notes SET created = ? WHERE id = ? AND created = 0", &st));
	store_bind_u64(st, 1, op->hlc);
	store_bind_id(st, 2, &op->id);
	BRS_TRY(store_exec_step(s, st));
	BRS_TRY(note_touch(s, &op->id, op->hlc, true));
	if (erased)
		return BRS_OK;
	const struct store_value_t v = {.id = &op->ref};
	BRS_TRY(lww_set(s, &note_regs[BRS_NOTE_FOLDER], &op->id, &v, op->hlc, dev, &won));
	if (won)
		BRS_TRY(store_note_purge_eval(s, &op->id));
	return store_note_place(s, &op->id);
}

static int effect_note_text(brs_store_t *s, int64_t n, const struct brs_opdata_t *op, bool local) {
	bool erased;
	BRS_TRY(store_note_ensure(s, &op->id, &erased));
	BRS_TRY(note_touch(s, &op->id, op->hlc, true));
	if (erased)
		return BRS_OK; // late edits of an erased note are dropped (maintain() deletes them)
	if (local) {
		// the CRDT op was made on a loaded text or the open document: it holds this op now
		for (size_t i = 0; i < s->n_texts; i++)
			if (brs_id_eq(&s->texts[i].note, &op->id)) {
				s->texts[i].upto	= n;
				s->texts[i].changed = true;
			}
		return BRS_OK;
	}
	struct store_text_t *x;
	BRS_TRY(store_txn_text(s, &op->id, &x));
	for (size_t i = 0; i < op->n_text; i++)
		BRS_TRY(brs_text_apply(x->t, op->text[i].data, op->text[i].len, NULL, NULL));
	x->upto	   = n;
	x->changed = true;
	return BRS_OK;
}

int store_blob_meta(brs_store_t *s, const brs_id_t *id, uint64_t size, const char *mime, size_t mime_len, const char *name, size_t name_len,
		const brs_id_t *thumb, uint32_t width, uint32_t height, brs_hlc_t hlc, uint64_t dev) {
	sqlite3_stmt *st;
	// a blob is immutable, but the same file added on two devices comes with two descriptions:
	// the first (hlc, device) is kept, on every device alike. Compared here, not in SQL: SQLite
	// integers are signed, stamps and devices are not
	BRS_TRY(store_sql(s, "SELECT hlc, dev FROM blobs WHERE id = ?", &st));
	store_bind_id(st, 1, id);
	int rc = sqlite3_step(st);
	bool take;
	if (rc == SQLITE_ROW) {
		const brs_hlc_t cur_hlc = store_col_u64(st, 0);
		const uint64_t cur_dev	= store_col_u64(st, 1);
		take					= cur_hlc == 0 || (hlc && (hlc < cur_hlc || (hlc == cur_hlc && dev < cur_dev)));
	} else
		take = rc == SQLITE_DONE;
	sqlite3_reset(st);
	if (rc != SQLITE_ROW && rc != SQLITE_DONE)
		return store_dberr(s, rc);
	if (!take)
		return store_event(s, BRS_OBJ_BLOB, id);
	BRS_TRY(store_sql(s,
			"INSERT INTO blobs (id, size, mime, name, thumb, width, height, hlc, dev) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9) "
			"ON CONFLICT (id) DO UPDATE SET size = ?2, mime = ?3, name = ?4, thumb = ?5, width = ?6, height = ?7, hlc = ?8, dev = ?9",
			&st));
	store_bind_id(st, 1, id);
	store_bind_u64(st, 2, size);
	store_bind_text(st, 3, mime, mime_len);
	store_bind_text(st, 4, name, name_len);
	store_bind_id(st, 5, thumb);
	sqlite3_bind_int64(st, 6, width);
	sqlite3_bind_int64(st, 7, height);
	store_bind_u64(st, 8, hlc);
	store_bind_u64(st, 9, dev);
	BRS_TRY(store_exec_step(s, st));
	if (hlc) {
		// the notes that link it may show it now (brs_note_info_t.first_image)
		BRS_TRY(store_sql(s, "SELECT note FROM note_blobs WHERE blob = ?", &st));
		store_bind_id(st, 1, id);
		brs_id_t *notes = NULL;
		size_t n		= 0;
		rc				= store_collect_ids(s, st, &notes, &n);
		for (size_t i = 0; rc >= 0 && i < n; i++)
			rc = store_event(s, BRS_OBJ_NOTE, &notes[i]);
		free(notes);
		BRS_TRY(rc);
	}
	return store_event(s, BRS_OBJ_BLOB, id);
}

static int effect_blob_add(brs_store_t *s, uint64_t dev, const struct brs_opdata_t *op) {
	return store_blob_meta(s, &op->id, op->size, op->str, op->str_len, op->name, op->name_len, &op->thumb, op->width, op->height, op->hlc,
			dev);
}

static int effect(brs_store_t *s, uint64_t dev, int64_t n, const struct brs_opdata_t *op, bool local) {
	switch (op->kind) {
	case BRS_OP_NOTE_CREATE:
		return effect_note_create(s, dev, op);
	case BRS_OP_NOTE_TEXT:
		return effect_note_text(s, n, op, local);
	case BRS_OP_NOTE_SET:
		return effect_note_set(s, dev, op);
	case BRS_OP_FOLDER_CREATE:
		return effect_folder_create(s, dev, op);
	case BRS_OP_FOLDER_SET:
		return effect_folder_set(s, dev, op);
	case BRS_OP_BLOB_ADD:
		return effect_blob_add(s, dev, op);
	}
	return BRS_ERR_VERSION;
}


/* =========================================================
 * the stream
 * ========================================================= */

static int op_insert(brs_store_t *s, uint64_t dev, uint64_t seq, uint64_t span, const struct brs_opdata_t *op, const uint8_t *data,
		size_t len, int64_t *n) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "INSERT INTO ops (device, seq, span, kind, hlc, obj, data) VALUES (?, ?, ?, ?, ?, ?, ?)", &st));
	store_bind_u64(st, 1, dev);
	store_bind_u64(st, 2, seq);
	store_bind_u64(st, 3, span);
	sqlite3_bind_int(st, 4, op->kind);
	store_bind_u64(st, 5, op->hlc);
	store_bind_id(st, 6, &op->id);
	sqlite3_bind_blob(st, 7, data, (int)len, SQLITE_STATIC);
	BRS_TRY(store_exec_step(s, st));
	*n = sqlite3_last_insert_rowid(s->db);
	return BRS_OK;
}

int store_op_local(brs_store_t *s, struct brs_opdata_t *op, uint64_t seq, uint64_t span, int64_t *row) {
	if (s->depth == 0 || seq != store_next_seq(s) || span == 0)
		return BRS_ERR_STATE;
	op->hlc		   = brs_hlc_now(&s->clock, store_now_ms(s));
	brs_buf_t data = BRS_BUF_INIT;
	int64_t n	   = 0;
	int rc		   = brs_op_encode(op, &data);
	if (rc >= 0)
		rc = op_insert(s, s->device, seq, span, op, data.data, data.len, &n);
	brs_buf_free(&data);
	BRS_TRY(rc);
	BRS_TRY(effect(s, s->device, n, op, true));
	if (row)
		*row = n;
	return brs_vv_set(&s->vv, s->device, seq + span - 1);
}

int store_diverge(brs_store_t *s, uint64_t seq) {
	if (seq && (!s->diverge_at || seq < s->diverge_at))
		s->diverge_at = seq;
	return BRS_ERR_CONFLICT;
}

int store_diverged_save(brs_store_t *s, int rc) {
	if (!s->diverge_at)
		return rc;
	const uint64_t at = s->diverged && s->diverged < s->diverge_at ? s->diverged : s->diverge_at;
	s->diverge_at	  = 0;
	int w			  = store_txn_begin(s);
	if (w >= 0)
		w = store_txn_end(s, store_meta_set_int(s, "diverged", (int64_t)at));
	if (w < 0)
		return w;
	s->diverged = at;
	return rc;
}

int store_own_ops_in(brs_store_t *s, uint64_t from, uint64_t to, bool *any) {
	*any = false;
	if (to <= from)
		return BRS_OK;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT 1 FROM ops WHERE device = ?1 AND seq > ?2 AND seq <= ?3 LIMIT 1", &st));
	store_bind_u64(st, 1, s->device);
	store_bind_u64(st, 2, from);
	store_bind_u64(st, 3, to);
	const int rc = sqlite3_step(st);
	*any		 = rc == SQLITE_ROW;
	sqlite3_reset(st);
	return rc == SQLITE_ROW || rc == SQLITE_DONE ? BRS_OK : BRS_ERR_DB;
}

// where the stream forked when the storage's op at seq differs: the own ops after own_sent were
// not compared one by one, so the first of them is the earliest it can be
static uint64_t fork_point(const brs_store_t *s, uint64_t seq) { return seq <= s->own_sent ? seq : s->own_sent + 1; }

// an own op that came back from the storage and that this device has: it must be the same one.
// Another one means this database was restored from a backup (or lost a commit) after the op
// was uploaded and then gave its seq to a new op: the device's stream forked
static int own_check(brs_store_t *s, const struct brs_op_t *o) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT seq, span, data FROM ops WHERE device = ?1 AND seq <= ?2 ORDER BY seq DESC LIMIT 1", &st));
	store_bind_u64(st, 1, s->device);
	store_bind_u64(st, 2, o->seq);
	int rc = sqlite3_step(st);
	if (rc == SQLITE_ROW) {
		const uint64_t seq = store_col_u64(st, 0), span = store_col_u64(st, 1);
		if (seq == o->seq)
			rc = span == o->span && (size_t)sqlite3_column_bytes(st, 2) == o->len &&
								 (o->len == 0 || memcmp(sqlite3_column_blob(st, 2), o->data, o->len) == 0)
						 ? BRS_OK
						 : BRS_ERR_CONFLICT;
		else // inside an op of another span, or covered by a snapshot (no row): nothing to compare
			rc = o->seq < seq + span ? BRS_ERR_CONFLICT : BRS_OK;
	} else
		rc = rc == SQLITE_DONE ? BRS_OK : BRS_ERR_DB;
	sqlite3_reset(st);
	if (rc == BRS_ERR_CONFLICT)
		return store_diverge(s, fork_point(s, o->seq));
	// the same op: the storage has it, the ones before were compared too
	if (rc == BRS_OK && o->seq == s->own_sent + 1)
		s->own_sent = o->seq + o->span - 1;
	return rc;
}

static int apply_one(brs_store_t *s, const struct brs_op_t *o) {
	if (o->device == 0 || o->span == 0 || o->seq == 0 || o->seq + o->span < o->seq)
		return BRS_ERR_CORRUPT;
	const uint64_t applied = brs_vv_get(&s->vv, o->device);
	if (o->seq <= applied)
		return o->device == s->device ? own_check(s, o) : BRS_OK;
	if (o->seq != applied + 1)
		return BRS_ERR_MISSING;
	// own ops after the applied ones are ops this database lost (a restored backup, a commit
	// lost to a power cut) that the storage has: taken like any other device's, so that new
	// ops get seqs after them. Unless this database has own ops that were neither handed out
	// nor compared: the storage's may go on from other ops under those seqs
	if (o->device == s->device) {
		if (s->own_sent < applied)
			return store_diverge(s, s->own_sent + 1);
		s->own_sent = o->seq + o->span - 1;
	}
	return store_op_put(s, o);
}

int store_op_put(brs_store_t *s, const struct brs_op_t *o) {
	struct brs_opdata_t op;
	BRS_TRY(brs_op_decode(&op, o->data, o->len));
	if (op.kind == BRS_OP_NOTE_TEXT) {
		// load the text before the op is in the table, so the load does not replay it
		bool erased;
		BRS_TRY(store_note_ensure(s, &op.id, &erased));
		struct store_text_t *x;
		if (!erased)
			BRS_TRY(store_txn_text(s, &op.id, &x));
	}
	if (o->device != s->device)
		brs_hlc_observe(&s->clock, op.hlc, store_now_ms(s));
	else if (op.hlc > s->clock.last)
		s->clock.last = op.hlc; // an own stamp: the next own one must be above it, however far
	int64_t n;
	BRS_TRY(op_insert(s, o->device, o->seq, o->span, &op, o->data, o->len, &n));
	BRS_TRY(effect(s, o->device, n, &op, false));
	return brs_vv_set(&s->vv, o->device, o->seq + o->span - 1);
}

int brs_store_apply(brs_store_t *s, const struct brs_op_t *ops, size_t n) {
	if (!ops && n)
		return BRS_ERR_INVALID;
	if (s->diverged)
		return BRS_ERR_CONFLICT;
	BRS_TRY(store_txn_begin(s));
	s->remote = true;
	int rc	  = BRS_OK;
	for (size_t i = 0; rc >= 0 && i < n; i++)
		rc = apply_one(s, &ops[i]);
	return store_diverged_save(s, store_txn_end(s, rc));
}

int brs_store_diverged(brs_store_t *s, bool *diverged) {
	if (!diverged)
		return BRS_ERR_INVALID;
	*diverged = s->diverged != 0;
	return BRS_OK;
}

int brs_store_own_ops(brs_store_t *s, uint64_t after, brs_op_emit_cb emit, void *arg) {
	// ops leave only once they are on disk: with synchronous = NORMAL a commit in WAL mode can
	// be lost to a power cut, and this device would then give an uploaded op's seq to another.
	// A checkpoint syncs the WAL first: once per sync round, not per keystroke
	if (s->diverged)
		return BRS_ERR_CONFLICT;
	// the engine takes ops after `after` as on the storage already. Own ops up to there that
	// this database never handed out nor compared are not: the storage holds other ops under
	// their seqs (it came back from a backup and wrote before it synced)
	bool unsent;
	BRS_TRY(store_own_ops_in(s, s->own_sent, after, &unsent));
	if (unsent) {
		store_diverge(s, s->own_sent + 1);
		return store_diverged_save(s, BRS_ERR_CONFLICT);
	}
	// what leaves now counts as handed out, saved before it leaves
	const uint64_t mine = brs_vv_get(&s->vv, s->device);
	if (mine > s->own_sent) {
		BRS_TRY(store_txn_begin(s));
		s->own_sent = mine;
		BRS_TRY(store_txn_end(s, BRS_OK));
	}
	if (mine > s->durable) {
		const int rc = sqlite3_wal_checkpoint_v2(s->db, NULL, SQLITE_CHECKPOINT_PASSIVE, NULL, NULL);
		if (rc != SQLITE_OK)
			return store_dberr(s, rc) ? store_dberr(s, rc) : BRS_ERR_DB;
		s->durable = mine;
	}
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT seq, span, data FROM ops WHERE device = ? AND seq > ? ORDER BY seq", &st));
	store_bind_u64(st, 1, s->device);
	store_bind_u64(st, 2, after);
	int rc;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		const struct brs_op_t op = {
				.device = s->device,
				.seq	= store_col_u64(st, 0),
				.span	= store_col_u64(st, 1),
				.data	= sqlite3_column_blob(st, 2),
				.len	= (size_t)sqlite3_column_bytes(st, 2),
		};
		const int stop = emit(arg, &op);
		if (stop) {
			sqlite3_reset(st);
			return stop;
		}
	}
	sqlite3_reset(st);
	return rc == SQLITE_DONE ? BRS_OK : BRS_ERR_DB;
}
