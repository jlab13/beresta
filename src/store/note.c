#include <stdlib.h>
#include <string.h>

#include "search/norm.h"
#include "store/internal.h"
#include "util/utf8.h"


int store_note_state(brs_store_t *s, const brs_id_t *note, bool *exists, bool *purged) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT purged FROM notes WHERE id = ?", &st));
	store_bind_id(st, 1, note);
	const int rc = sqlite3_step(st);
	*exists		 = rc == SQLITE_ROW;
	*purged		 = *exists && sqlite3_column_int(st, 0) != 0;
	sqlite3_reset(st);
	return rc == SQLITE_ROW || rc == SQLITE_DONE ? BRS_OK : BRS_ERR_DB;
}

// a note the user can act on: known and not purged
static int note_live(brs_store_t *s, const brs_id_t *note) {
	bool exists, purged;
	BRS_TRY(store_note_state(s, note, &exists, &purged));
	return exists && !purged ? BRS_OK : BRS_ERR_NOTFOUND;
}

// a folder notes can go to: the default one, or a live one (a merged folder means its target)
static int target_folder(brs_store_t *s, const brs_id_t *folder, brs_id_t *out) {
	memset(out, 0, sizeof *out);
	if (!folder || brs_id_is_zero(folder))
		return BRS_OK;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT 1 FROM folders WHERE id = ?", &st));
	store_bind_id(st, 1, folder);
	const bool known = sqlite3_step(st) == SQLITE_ROW;
	sqlite3_reset(st);
	if (!known)
		return BRS_ERR_NOTFOUND;
	bool deleted;
	uint64_t ms;
	BRS_TRY(store_folder_resolve(s, folder, out, &deleted, &ms));
	return deleted ? BRS_ERR_NOTFOUND : BRS_OK;
}

static int note_set(brs_store_t *s, const brs_id_t *note, enum brs_note_field_t field, uint64_t num, const brs_id_t *ref) {
	struct brs_opdata_t op = {.kind = BRS_OP_NOTE_SET, .id = *note, .field = (uint8_t)field, .num = num};
	if (ref)
		op.ref = *ref;
	return store_op_local(s, &op, store_next_seq(s), 1, NULL);
}


/* =========================================================
 * changes
 * ========================================================= */

static int create_in(brs_store_t *s, const brs_id_t *folder, const char *text, size_t len, brs_id_t *out) {
	brs_id_t f, id;
	BRS_TRY(target_folder(s, folder, &f));
	brs_id_new(&id);
	struct brs_opdata_t op = {.kind = BRS_OP_NOTE_CREATE, .id = id, .ref = f};
	BRS_TRY(store_op_local(s, &op, store_next_seq(s), 1, NULL));
	if (len) {
		struct store_text_t *x;
		BRS_TRY(store_txn_text(s, &id, &x));
		brs_buf_t crdt			= BRS_BUF_INIT;
		const uint64_t seq		= store_next_seq(s);
		uint64_t used			= 0;
		int rc					= brs_text_insert(x->t, s->device, seq, 0, text, len, &crdt, &used);
		struct brs_opdata_t top = {.kind = BRS_OP_NOTE_TEXT, .id = id, .n_text = 1, .text = {{crdt.data, crdt.len}}};
		if (rc >= 0)
			rc = store_op_local(s, &top, seq, used ? used : 1, NULL);
		brs_buf_free(&crdt);
		BRS_TRY(rc);
	} else {
		// an empty note still gets its derived data (and a search entry) at once
		struct store_text_t *x;
		BRS_TRY(store_txn_text(s, &id, &x));
		x->changed = true;
	}
	*out = id;
	return BRS_OK;
}

int brs_store_note_create(brs_store_t *s, const brs_id_t *folder, const char *text, size_t len, brs_id_t *out) {
	if ((!text && len) || (len && !brs_utf8_valid(text, len)))
		return BRS_ERR_INVALID;
	brs_id_t id;
	BRS_TRY(store_txn_begin(s));
	const int rc = store_txn_end(s, create_in(s, folder, text, len, &id));
	if (rc >= 0 && out)
		*out = id;
	return rc;
}

int brs_store_note_move(brs_store_t *s, const brs_id_t *id, const brs_id_t *folder) {
	BRS_TRY(store_txn_begin(s));
	brs_id_t f;
	int rc = note_live(s, id);
	if (rc >= 0)
		rc = target_folder(s, folder, &f);
	if (rc >= 0)
		rc = note_set(s, id, BRS_NOTE_FOLDER, 0, &f);
	return store_txn_end(s, rc);
}

int brs_store_note_pin(brs_store_t *s, const brs_id_t *id, bool pinned) {
	BRS_TRY(store_txn_begin(s));
	int rc = note_live(s, id);
	if (rc >= 0)
		rc = note_set(s, id, BRS_NOTE_PINNED, pinned, NULL);
	return store_txn_end(s, rc);
}

int brs_store_note_trash(brs_store_t *s, const brs_id_t *id) {
	BRS_TRY(store_txn_begin(s));
	int rc = note_live(s, id);
	if (rc >= 0) {
		const uint64_t now = store_now_ms(s);
		rc				   = note_set(s, id, BRS_NOTE_TRASHED, now ? now : 1, NULL);
	}
	return store_txn_end(s, rc);
}

static int restore_in(brs_store_t *s, const brs_id_t *id) {
	BRS_TRY(note_live(s, id));
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT trashed, folder FROM notes WHERE id = ?", &st));
	store_bind_id(st, 1, id);
	if (sqlite3_step(st) != SQLITE_ROW) {
		sqlite3_reset(st);
		return BRS_ERR_DB;
	}
	const bool trashed = sqlite3_column_int64(st, 0) != 0;
	brs_id_t folder, view;
	store_col_id(st, 1, &folder);
	sqlite3_reset(st);
	bool deleted;
	uint64_t ms;
	BRS_TRY(store_folder_resolve(s, &folder, &view, &deleted, &ms));
	if (!trashed && !deleted)
		return BRS_DONE;
	if (trashed)
		BRS_TRY(note_set(s, id, BRS_NOTE_TRASHED, 0, NULL));
	if (deleted)
		BRS_TRY(note_set(s, id, BRS_NOTE_FOLDER, 0, &(brs_id_t){0}));
	return BRS_OK;
}

int brs_store_note_restore(brs_store_t *s, const brs_id_t *id) {
	BRS_TRY(store_txn_begin(s));
	return store_txn_end(s, restore_in(s, id));
}

int brs_store_note_set_dates(brs_store_t *s, const brs_id_t *id, uint64_t created_ms, uint64_t updated_ms) {
	if (created_ms == 0 || updated_ms < created_ms || updated_ms > BRS_OP_DATE_MAX)
		return BRS_ERR_INVALID;
	BRS_TRY(store_txn_begin(s));
	int rc = note_live(s, id);
	if (rc >= 0) {
		struct brs_opdata_t op = {.kind = BRS_OP_NOTE_SET, .id = *id, .field = BRS_NOTE_DATES, .num = created_ms, .num2 = updated_ms};
		rc					   = store_op_local(s, &op, store_next_seq(s), 1, NULL);
	}
	return store_txn_end(s, rc);
}

// a purge op: it holds the note's placement stamp as this device sees it (apply.c)
static int purge(brs_store_t *s, const brs_id_t *id) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT trashed_hlc, folder_hlc FROM notes WHERE id = ?", &st));
	store_bind_id(st, 1, id);
	const int rc = sqlite3_step(st);
	brs_hlc_t at = 0;
	if (rc == SQLITE_ROW) {
		const brs_hlc_t a = store_col_u64(st, 0), b = store_col_u64(st, 1);
		at = a > b ? a : b;
	}
	sqlite3_reset(st);
	if (rc != SQLITE_ROW)
		return BRS_ERR_DB;
	return note_set(s, id, BRS_NOTE_PURGED, at > 1 ? at : 2, NULL); // 0 and 1 mean other things
}

int brs_store_note_purge(brs_store_t *s, const brs_id_t *id) {
	BRS_TRY(store_txn_begin(s));
	int rc = note_live(s, id);
	if (rc >= 0)
		rc = purge(s, id);
	return store_txn_end(s, rc);
}

// ids of a query with ?1 bound to a cutoff
static int ids_before(brs_store_t *s, const char *sql, uint64_t cutoff, brs_id_t **ids, size_t *n) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, sql, &st));
	store_bind_u64(st, 1, cutoff);
	return store_collect_ids(s, st, ids, n);
}

int brs_store_maintain(brs_store_t *s, size_t *purged) {
	if (purged)
		*purged = 0;
	BRS_TRY(store_doc_flush_all(s));
	const uint64_t now = store_now_ms(s);
	if (now < BRS_STORE_TRASH_DAYS * STORE_DAY_MS)
		return BRS_OK;
	BRS_TRY(store_txn_begin(s));
	// in the trash for the period by the ops' stamps and on this device: a device whose clock
	// is far behind or ahead (or that was away) does not purge at once what it sees trashed
	brs_id_t *ids = NULL;
	size_t n	  = 0;
	int rc		  = ids_before(s,
			"SELECT id FROM notes WHERE purged = 0 AND in_trash = 1 AND trash_ms > 0 AND trash_ms <= ?1 AND trash_seen_ms <= ?1",
			now - BRS_STORE_TRASH_DAYS * STORE_DAY_MS, &ids, &n);
	for (size_t i = 0; rc >= 0 && i < n; i++)
		rc = purge(s, &ids[i]);
	free(ids);
	if (rc >= 0 && purged)
		*purged = n;
	// the text of a purged note stays (hidden): a restore made before the purge was seen may
	// still come and win, and only a text kept here can come back with it. Erasing it safely
	// needs to know that every device has seen the purge (docs/design.md §12). Text ops of
	// other devices that come for an erased note (purged by version 1) are not needed
	if (rc >= 0) {
		sqlite3_stmt *st;
		rc = store_sql(s, "DELETE FROM ops WHERE kind = 2 AND device != ? AND obj IN (SELECT id FROM notes WHERE erased = 1)", &st);
		if (rc >= 0) {
			store_bind_u64(st, 1, s->device);
			rc = store_exec_step(s, st);
		}
	}
	return store_txn_end(s, rc);
}


/* =========================================================
 * reading
 * ========================================================= */

#define NOTE_COLS                                                                                                                          \
	"n.id, n.view_folder, n.shown_created, n.shown_updated, n.pinned, n.in_trash, n.trash_ms, n.title, n.snippet, n.tasks_done, "          \
	"n.tasks_total, "                                                                                                                      \
	"n.changed"

// tags and blob links of one note into bufs, then the callback
static int emit_note(brs_store_t *s, sqlite3_stmt *row, brs_buf_t *tags, brs_buf_t *blobs, brs_store_note_cb cb, void *arg) {
	struct brs_note_info_t n = {
			.created	 = store_col_u64(row, 2),
			.updated	 = store_col_u64(row, 3),
			.changed	 = store_col_u64(row, 11),
			.pinned		 = sqlite3_column_int(row, 4) != 0,
			.trashed	 = sqlite3_column_int(row, 5) == 1,
			.trashed_ms	 = store_col_u64(row, 6),
			.title		 = (const char *)sqlite3_column_text(row, 7),
			.snippet	 = (const char *)sqlite3_column_text(row, 8),
			.tasks_done	 = (uint32_t)sqlite3_column_int64(row, 9),
			.tasks_total = (uint32_t)sqlite3_column_int64(row, 10),
	};
	store_col_id(row, 0, &n.id);
	store_col_id(row, 1, &n.folder);
	brs_buf_reset(tags);
	brs_buf_reset(blobs);
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT tag FROM note_tags WHERE note = ? ORDER BY pos", &st));
	store_bind_id(st, 1, &n.id);
	int rc;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		if ((rc = brs_buf_append(tags, sqlite3_column_text(st, 0), (size_t)sqlite3_column_bytes(st, 0))) < 0 ||
				(rc = brs_buf_put_u8(tags, 0)) < 0)
			break;
		n.n_tags++;
	}
	sqlite3_reset(st);
	if (rc < 0 || rc != SQLITE_DONE)
		return rc < 0 ? rc : BRS_ERR_DB;
	BRS_TRY(store_sql(s,
			"SELECT nb.blob, coalesce(b.mime LIKE 'image/%', 0) FROM note_blobs nb LEFT JOIN blobs b ON b.id = nb.blob "
			"WHERE nb.note = ? ORDER BY nb.pos",
			&st));
	store_bind_id(st, 1, &n.id);
	size_t image = SIZE_MAX;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		brs_id_t b;
		store_col_id(st, 0, &b);
		if ((rc = brs_buf_append(blobs, &b, sizeof b)) < 0)
			break;
		if (image == SIZE_MAX && sqlite3_column_int(st, 1))
			image = n.n_blobs;
		n.n_blobs++;
	}
	sqlite3_reset(st);
	if (rc < 0 || rc != SQLITE_DONE)
		return rc < 0 ? rc : BRS_ERR_DB;
	n.tags	= n.n_tags ? (const char *)tags->data : "";
	n.blobs = n.n_blobs ? (const brs_id_t *)(const void *)blobs->data : NULL;
	if (image != SIZE_MAX)
		n.first_image = &n.blobs[image];
	return cb(arg, &n);
}

// the folded tag of a filter (a leading '#' dropped), NUL-terminated
static int filter_tag(const char *tag, brs_buf_t *fold) {
	if (tag[0] == '#')
		tag++;
	BRS_TRY(brs_norm_fold(tag, strlen(tag), fold));
	return brs_buf_cstr(fold);
}

static int notes_query(brs_store_t *s, const struct brs_note_filter_t *f, bool count, sqlite3_stmt **out, brs_buf_t *fold) {
	static const char *const where	 = "FROM notes n WHERE n.purged = 0 AND n.in_trash = ?1 AND (?2 IS NULL OR n.view_folder = ?2) "
									   "AND (?3 IS NULL OR EXISTS (SELECT 1 FROM note_tags t WHERE t.note = n.id AND t.fold = ?3)) ";
	static const char *const order[] = {
			[BRS_SORT_UPDATED] = "n.shown_updated DESC",
			[BRS_SORT_CREATED] = "n.shown_created DESC",
			[BRS_SORT_TITLE]   = "n.title_key",
	};
	const unsigned sort = f ? (unsigned)f->sort : BRS_SORT_UPDATED;
	if (sort >= BRS_ARRAY_SIZE(order))
		return BRS_ERR_INVALID;
	brs_buf_t sql = BRS_BUF_INIT;
	int rc		  = count ? brs_buf_printf(&sql, "SELECT count(*) %s", where)
						  : brs_buf_printf(&sql,
									"SELECT " NOTE_COLS " %s ORDER BY CASE WHEN ?4 THEN n.pinned ELSE 0 END DESC, %s, n.id "
									"LIMIT ?5 OFFSET ?6",
									where, order[sort]);
	if (rc >= 0)
		rc = brs_buf_cstr(&sql);
	if (rc >= 0 && sqlite3_prepare_v2(s->db, (const char *)sql.data, -1, out, NULL) != SQLITE_OK)
		rc = BRS_ERR_DB;
	brs_buf_free(&sql);
	BRS_TRY(rc);
	sqlite3_bind_int(*out, 1, f && f->trash);
	if (f && f->by_folder)
		store_bind_id(*out, 2, &f->folder);
	if (f && f->tag) {
		if ((rc = filter_tag(f->tag, fold)) < 0) {
			sqlite3_finalize(*out);
			return rc;
		}
		store_bind_text(*out, 3, (const char *)fold->data, fold->len);
	}
	if (!count) {
		sqlite3_bind_int(*out, 4, f && f->pinned_first);
		sqlite3_bind_int64(*out, 5, f && f->limit ? (int64_t)f->limit : -1);
		sqlite3_bind_int64(*out, 6, f ? (int64_t)f->offset : 0);
	}
	return BRS_OK;
}

int brs_store_notes(brs_store_t *s, const struct brs_note_filter_t *f, brs_store_note_cb cb, void *arg) {
	brs_buf_t fold = BRS_BUF_INIT, tags = BRS_BUF_INIT, blobs = BRS_BUF_INIT;
	sqlite3_stmt *st;
	int rc = notes_query(s, f, false, &st, &fold);
	if (rc >= 0) {
		int step;
		while ((step = sqlite3_step(st)) == SQLITE_ROW)
			if ((rc = emit_note(s, st, &tags, &blobs, cb, arg)) != 0)
				break;
		if (rc == 0 && step != SQLITE_DONE)
			rc = BRS_ERR_DB;
		sqlite3_finalize(st);
	}
	brs_buf_free(&fold);
	brs_buf_free(&tags);
	brs_buf_free(&blobs);
	return rc;
}

int brs_store_note_count(brs_store_t *s, const struct brs_note_filter_t *f, size_t *n) {
	brs_buf_t fold = BRS_BUF_INIT;
	sqlite3_stmt *st;
	int rc = notes_query(s, f, true, &st, &fold);
	if (rc >= 0) {
		rc = sqlite3_step(st) == SQLITE_ROW ? BRS_OK : BRS_ERR_DB;
		*n = (size_t)sqlite3_column_int64(st, 0);
		sqlite3_finalize(st);
	}
	brs_buf_free(&fold);
	return rc;
}

int brs_store_note_get(brs_store_t *s, const brs_id_t *id, brs_store_note_cb cb, void *arg) {
	sqlite3_stmt *st;
	if (sqlite3_prepare_v2(s->db, "SELECT " NOTE_COLS " FROM notes n WHERE n.id = ? AND n.purged = 0", -1, &st, NULL) != SQLITE_OK)
		return BRS_ERR_DB;
	store_bind_id(st, 1, id);
	brs_buf_t tags = BRS_BUF_INIT, blobs = BRS_BUF_INIT;
	int rc = sqlite3_step(st);
	if (rc == SQLITE_ROW)
		rc = emit_note(s, st, &tags, &blobs, cb, arg);
	else
		rc = rc == SQLITE_DONE ? BRS_ERR_NOTFOUND : BRS_ERR_DB;
	sqlite3_finalize(st);
	brs_buf_free(&tags);
	brs_buf_free(&blobs);
	return rc;
}

int brs_store_note_text(brs_store_t *s, const brs_id_t *id, brs_buf_t *out) {
	BRS_TRY(note_live(s, id));
	brs_doc_t *d = store_doc_find(s, id);
	if (d) {
		size_t len;
		const char *text = brs_doc_text(d, &len);
		return text ? brs_buf_append(out, text, len) : BRS_ERR_NOMEM;
	}
	brs_text_t *t;
	int64_t upto;
	BRS_TRY(store_text_load(s, id, &t, &upto));
	const int rc = brs_text_read(t, out);
	brs_text_free(t);
	return rc;
}


/* =========================================================
 * tags and search
 * ========================================================= */

int brs_store_tags(brs_store_t *s, brs_store_tag_cb cb, void *arg) {
	BRS_TRY(store_doc_flush_all(s));
	sqlite3_stmt *st;
	if (sqlite3_prepare_v2(s->db,
				"SELECT (SELECT t2.tag FROM note_tags t2 JOIN notes n2 ON n2.id = t2.note "
				"        WHERE t2.fold = t.fold AND n2.purged = 0 AND n2.in_trash = 0 ORDER BY n2.created, n2.id LIMIT 1), "
				"  count(*) FROM note_tags t JOIN notes n ON n.id = t.note "
				"WHERE n.purged = 0 AND n.in_trash = 0 GROUP BY t.fold ORDER BY t.fold",
				-1, &st, NULL) != SQLITE_OK)
		return BRS_ERR_DB;
	int rc;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		const int stop = cb(arg, (const char *)sqlite3_column_text(st, 0), (uint32_t)sqlite3_column_int64(st, 1));
		if (stop) {
			sqlite3_finalize(st);
			return stop;
		}
	}
	sqlite3_finalize(st);
	return rc == SQLITE_DONE ? BRS_OK : BRS_ERR_DB;
}

struct search_ctx_t {
	brs_store_t *s;
	bool with_trash;
	size_t left;
	brs_search_cb cb;
	void *arg;
	int user_rc; // what the caller's callback returned to stop
	int err;
};

// a distinct stop value of our own
#define SEARCH_ENOUGH 0x5eac

static int search_hit(void *arg, const struct brs_search_hit_t *hit) {
	struct search_ctx_t *c = arg;
	sqlite3_stmt *st;
	if ((c->err = store_sql(c->s, "SELECT in_trash, purged FROM notes WHERE id = ?", &st)) < 0)
		return SEARCH_ENOUGH;
	store_bind_id(st, 1, &hit->note);
	const int rc  = sqlite3_step(st);
	const bool ok = rc == SQLITE_ROW && !sqlite3_column_int(st, 1) && (c->with_trash || !sqlite3_column_int(st, 0));
	sqlite3_reset(st);
	if (!ok)
		return 0;
	const int stop = c->cb(c->arg, hit);
	if (stop) {
		c->user_rc = stop;
		return SEARCH_ENOUGH;
	}
	return --c->left == 0 ? SEARCH_ENOUGH : 0;
}

int brs_store_search(brs_store_t *s, const char *query, size_t len, size_t limit, bool with_trash, brs_search_cb cb, void *arg) {
	if (!query || !cb)
		return BRS_ERR_INVALID;
	BRS_TRY(store_doc_flush_all(s));
	// the index holds trashed notes too: take every hit and stop after limit kept ones
	struct search_ctx_t c = {.s = s, .with_trash = with_trash, .left = limit ? limit : 50, .cb = cb, .arg = arg};
	const int rc		  = brs_search_query(s->db, query, len, 0, search_hit, &c);
	if (c.err < 0)
		return c.err;
	if (c.user_rc)
		return c.user_rc;
	return rc == SEARCH_ENOUGH || rc == BRS_DONE ? BRS_OK : rc;
}
