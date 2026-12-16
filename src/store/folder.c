#include <stdlib.h>
#include <string.h>

#include "search/norm.h"
#include "store/internal.h"
#include "util/utf8.h"

// a new folder goes this far after the last one; reordering takes the middle of a gap
#define ORDER_STEP 1024


/* =========================================================
 * where things show
 * ========================================================= */

int store_folder_resolve(brs_store_t *s, const brs_id_t *folder, brs_id_t *out, bool *deleted, uint64_t *deleted_ms) {
	brs_id_t cur		= *folder;
	*deleted			= false;
	*deleted_ms			= 0;
	brs_hlc_t merged_at = 0; // the last merge on the way
	sqlite3_stmt *st;
	// merges go from a greater id to a smaller one, so following only those ends
	for (;;) {
		if (brs_id_is_zero(&cur))
			break;
		BRS_TRY(store_sql(s, "SELECT deleted, deleted_hlc, merged_into, merged_hlc FROM folders WHERE id = ?", &st));
		store_bind_id(st, 1, &cur);
		const int rc = sqlite3_step(st);
		if (rc != SQLITE_ROW) {
			sqlite3_reset(st);
			if (rc != SQLITE_DONE)
				return BRS_ERR_DB;
			memset(&cur, 0, sizeof cur); // unknown: the default folder
			break;
		}
		brs_id_t merged;
		store_col_id(st, 2, &merged);
		const bool del		   = sqlite3_column_int(st, 0) != 0;
		const brs_hlc_t del_at = store_col_u64(st, 1);
		const brs_hlc_t m_at   = store_col_u64(st, 3);
		sqlite3_reset(st);
		if (!brs_id_is_zero(&merged) && brs_id_cmp(&merged, &cur) < 0) {
			cur = merged;
			if (m_at > merged_at)
				merged_at = m_at;
			continue;
		}
		*deleted = del;
		// a note merged into a deleted folder went to the trash with the merge, not before it
		*deleted_ms = del ? brs_hlc_ms(del_at > merged_at ? del_at : merged_at) : 0;
		break;
	}
	*out = cur;
	return BRS_OK;
}

static int note_has_tags(brs_store_t *s, const brs_id_t *note, bool *has) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT 1 FROM note_tags WHERE note = ? LIMIT 1", &st));
	store_bind_id(st, 1, note);
	const int rc = sqlite3_step(st);
	sqlite3_reset(st);
	*has = rc == SQLITE_ROW;
	return rc == SQLITE_ROW || rc == SQLITE_DONE ? BRS_OK : BRS_ERR_DB;
}

int store_note_place(brs_store_t *s, const brs_id_t *note) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s,
			"SELECT folder, trashed, purged, in_trash, view_folder, trash_ms, trashed_hlc, folder_hlc, trash_seen_ms FROM notes WHERE id = "
			"?",
			&st));
	store_bind_id(st, 1, note);
	int rc = sqlite3_step(st);
	if (rc != SQLITE_ROW) {
		sqlite3_reset(st);
		return rc == SQLITE_DONE ? BRS_ERR_NOTFOUND : BRS_ERR_DB;
	}
	brs_id_t folder, view;
	store_col_id(st, 0, &folder);
	store_col_id(st, 4, &view);
	const uint64_t trashed		= store_col_u64(st, 1);
	const bool purged			= sqlite3_column_int(st, 2) != 0;
	const int was_trash			= sqlite3_column_int(st, 3); // 2: not placed yet (store_note_ensure)
	const uint64_t was_ms		= store_col_u64(st, 5);
	const brs_hlc_t trashed_hlc = store_col_u64(st, 6);
	const brs_hlc_t folder_hlc	= store_col_u64(st, 7);
	const uint64_t seen_ms		= store_col_u64(st, 8);
	sqlite3_reset(st);

	brs_id_t vf;
	bool deleted;
	uint64_t deleted_ms;
	BRS_TRY(store_folder_resolve(s, &folder, &vf, &deleted, &deleted_ms));
	const bool in_trash = !purged && (trashed != 0 || deleted);
	// since when, from the ops' stamps (the same on every device), never a wall clock: trashed
	// by the user, or the folder went away; a note moved or created into a folder deleted
	// meanwhile is in the trash from then on, not from the folder's deletion
	uint64_t trash_ms = 0;
	if (in_trash && trashed)
		trash_ms = brs_hlc_ms(trashed_hlc);
	else if (in_trash)
		trash_ms = deleted_ms > brs_hlc_ms(folder_hlc) ? deleted_ms : brs_hlc_ms(folder_hlc);
	// and since when on this device (maintain() waits for both)
	const uint64_t seen = !in_trash ? 0 : was_trash == 1 && seen_ms ? seen_ms : store_now_ms(s);
	if ((int)in_trash == was_trash && trash_ms == was_ms && seen == seen_ms && brs_id_eq(&vf, &view))
		return BRS_OK;

	BRS_TRY(store_sql(s, "UPDATE notes SET view_folder = ?, in_trash = ?, trash_ms = ?, trash_seen_ms = ? WHERE id = ?", &st));
	store_bind_id(st, 1, &vf);
	sqlite3_bind_int(st, 2, in_trash);
	store_bind_u64(st, 3, trash_ms);
	store_bind_u64(st, 4, seen);
	store_bind_id(st, 5, note);
	BRS_TRY(store_exec_step(s, st));
	BRS_TRY(store_event(s, BRS_OBJ_NOTE, note));
	// the note counts of the folders it left and joined (the sidebar shows them)
	const bool was_counted = !purged && was_trash == 0, counted = !purged && !in_trash;
	const bool moved = !brs_id_eq(&vf, &view);
	if (was_counted && (!counted || moved))
		BRS_TRY(store_event(s, BRS_OBJ_FOLDER, &view));
	if (counted && (!was_counted || moved))
		BRS_TRY(store_event(s, BRS_OBJ_FOLDER, &vf));
	if (in_trash != (was_trash == 1)) {
		bool tags;
		BRS_TRY(note_has_tags(s, note, &tags));
		if (tags)
			BRS_TRY(store_event(s, BRS_OBJ_TAGS, &(brs_id_t){0}));
	}
	return BRS_OK;
}

// ids of a query's first column, collected before the rows are changed
int store_collect_ids(brs_store_t *s, sqlite3_stmt *st, brs_id_t **ids, size_t *n) {
	size_t cap = 0;
	int rc;
	*ids = NULL;
	*n	 = 0;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		if (*n == cap) {
			cap			= cap ? cap * 2 : 16;
			brs_id_t *p = realloc(*ids, cap * sizeof *p);
			if (!p) {
				sqlite3_reset(st);
				return BRS_ERR_NOMEM;
			}
			*ids = p;
		}
		store_col_id(st, 0, &(*ids)[(*n)++]);
	}
	sqlite3_reset(st);
	return rc == SQLITE_DONE ? BRS_OK : store_dberr(s, rc);
}

int store_notes_place_all(brs_store_t *s) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT id FROM notes WHERE purged = 0", &st));
	brs_id_t *ids;
	size_t n;
	int rc = store_collect_ids(s, st, &ids, &n);
	for (size_t i = 0; rc >= 0 && i < n; i++)
		rc = store_note_place(s, &ids[i]);
	free(ids);
	return rc;
}


/* =========================================================
 * duplicate names
 * ========================================================= */

static int write_set(brs_store_t *s, const brs_id_t *folder, enum brs_folder_field_t field, struct brs_opdata_t *op) {
	op->kind  = BRS_OP_FOLDER_SET;
	op->id	  = *folder;
	op->field = (uint8_t)field;
	return store_op_local(s, op, store_next_seq(s), 1, NULL);
}

int store_folders_merge_dups(brs_store_t *s) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s,
			"SELECT id, fold FROM folders WHERE deleted = 0 AND merged_into = x'00000000000000000000000000000000' AND fold != '' "
			"ORDER BY fold, id",
			&st));
	// pairs (folder, the smallest id of its name) collected first: the merges change the table
	brs_id_t *pairs = NULL;
	size_t n = 0, cap = 0;
	brs_buf_t fold = BRS_BUF_INIT;
	brs_id_t first = {0};
	int rc;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		brs_id_t id;
		store_col_id(st, 0, &id);
		const char *f	 = (const char *)sqlite3_column_text(st, 1);
		const size_t len = (size_t)sqlite3_column_bytes(st, 1);
		if (fold.len == len && memcmp(fold.data, f, len) == 0) {
			if (n + 2 > cap) {
				cap			= cap ? cap * 2 : 16;
				brs_id_t *p = realloc(pairs, cap * sizeof *p);
				if (!p) {
					rc = BRS_ERR_NOMEM;
					break;
				}
				pairs = p;
			}
			pairs[n++] = id;
			pairs[n++] = first;
			continue;
		}
		brs_buf_reset(&fold);
		if (brs_buf_append(&fold, f, len) < 0) {
			rc = BRS_ERR_NOMEM;
			break;
		}
		first = id;
	}
	sqlite3_reset(st);
	brs_buf_free(&fold);
	rc = rc == SQLITE_DONE ? BRS_OK : rc < 0 ? rc : BRS_ERR_DB;
	for (size_t i = 0; rc >= 0 && i < n; i += 2) {
		struct brs_opdata_t op = {.ref = pairs[i + 1]};
		rc					   = write_set(s, &pairs[i], BRS_FOLDER_MERGED_INTO, &op);
	}
	free(pairs);
	return rc;
}


/* =========================================================
 * the folder API
 * ========================================================= */

// a live folder: known, not deleted, not merged
static int folder_live(brs_store_t *s, const brs_id_t *id) {
	if (brs_id_is_zero(id))
		return BRS_ERR_INVALID;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT deleted, merged_into FROM folders WHERE id = ?", &st));
	store_bind_id(st, 1, id);
	const int rc = sqlite3_step(st);
	if (rc != SQLITE_ROW) {
		sqlite3_reset(st);
		return rc == SQLITE_DONE ? BRS_ERR_NOTFOUND : BRS_ERR_DB;
	}
	brs_id_t merged;
	store_col_id(st, 1, &merged);
	const bool deleted = sqlite3_column_int(st, 0) != 0;
	sqlite3_reset(st);
	return deleted || !brs_id_is_zero(&merged) ? BRS_ERR_NOTFOUND : BRS_OK;
}

// a name a user may give: valid UTF-8, not only white space; *fold its folded form
static int check_name(const char *name, brs_buf_t *fold) {
	if (!name)
		return BRS_ERR_INVALID;
	const size_t len = strlen(name);
	if (!brs_utf8_valid(name, len))
		return BRS_ERR_INVALID;
	bool blank = true;
	for (size_t i = 0; i < len && blank; i++)
		blank = name[i] == ' ' || name[i] == '\t' || name[i] == '\n' || name[i] == '\r';
	if (blank)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_norm_fold(name, len, fold));
	return brs_buf_cstr(fold);
}

// BRS_ERR_CONFLICT if a live folder other than self has this folded name
static int name_free(brs_store_t *s, const brs_buf_t *fold, const brs_id_t *self) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT id FROM folders WHERE fold = ? AND deleted = 0 AND merged_into = x'00000000000000000000000000000000'",
			&st));
	store_bind_text(st, 1, (const char *)fold->data, fold->len);
	int rc;
	bool taken = false;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		brs_id_t id;
		store_col_id(st, 0, &id);
		if (!self || !brs_id_eq(&id, self))
			taken = true;
	}
	sqlite3_reset(st);
	if (rc != SQLITE_DONE)
		return BRS_ERR_DB;
	return taken ? BRS_ERR_CONFLICT : BRS_OK;
}

int brs_store_folder_create(brs_store_t *s, const char *name, brs_id_t *out) {
	brs_buf_t fold = BRS_BUF_INIT;
	int rc		   = check_name(name, &fold);
	if (rc < 0) {
		brs_buf_free(&fold);
		return rc;
	}
	if ((rc = store_txn_begin(s)) < 0) {
		brs_buf_free(&fold);
		return rc;
	}
	rc			 = name_free(s, &fold, NULL);
	int64_t last = 0;
	sqlite3_stmt *st;
	if (rc >= 0)
		rc = store_sql(s, "SELECT max(ord) FROM folders WHERE deleted = 0 AND merged_into = x'00000000000000000000000000000000'", &st);
	if (rc >= 0) {
		if (sqlite3_step(st) == SQLITE_ROW)
			last = sqlite3_column_int64(st, 0);
		sqlite3_reset(st);
		brs_id_t id;
		brs_id_new(&id);
		struct brs_opdata_t op = {.kind = BRS_OP_FOLDER_CREATE,
				.id						= id,
				.str					= name,
				.str_len				= strlen(name),
				.num					= (uint64_t)(last + ORDER_STEP)};
		rc					   = store_op_local(s, &op, store_next_seq(s), 1, NULL);
		if (rc >= 0 && out)
			*out = id;
	}
	brs_buf_free(&fold);
	return store_txn_end(s, rc);
}

int brs_store_folder_rename(brs_store_t *s, const brs_id_t *id, const char *name) {
	brs_buf_t fold = BRS_BUF_INIT;
	int rc		   = check_name(name, &fold);
	if (rc < 0) {
		brs_buf_free(&fold);
		return rc;
	}
	if ((rc = store_txn_begin(s)) < 0) {
		brs_buf_free(&fold);
		return rc;
	}
	rc = folder_live(s, id);
	if (rc >= 0)
		rc = name_free(s, &fold, id);
	if (rc >= 0) {
		struct brs_opdata_t op = {.str = name, .str_len = strlen(name)};
		rc					   = write_set(s, id, BRS_FOLDER_NAME, &op);
	}
	brs_buf_free(&fold);
	return store_txn_end(s, rc);
}

struct ord_t {
	brs_id_t id;
	int64_t ord;
};

static int move_in(brs_store_t *s, const brs_id_t *id, const brs_id_t *before) {
	BRS_TRY(folder_live(s, id));
	if (before && brs_id_eq(before, id))
		return BRS_DONE;
	if (before)
		BRS_TRY(folder_live(s, before));
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s,
			"SELECT id, ord FROM folders WHERE deleted = 0 AND merged_into = x'00000000000000000000000000000000' ORDER BY ord, id", &st));
	struct ord_t *list = NULL;
	size_t n = 0, cap = 0, at = SIZE_MAX;
	int rc;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		struct ord_t o;
		store_col_id(st, 0, &o.id);
		o.ord = sqlite3_column_int64(st, 1);
		if (brs_id_eq(&o.id, id))
			continue;
		if (before && brs_id_eq(&o.id, before))
			at = n;
		if (n == cap) {
			cap				= cap ? cap * 2 : 16;
			struct ord_t *p = realloc(list, cap * sizeof *p);
			if (!p) {
				rc = BRS_ERR_NOMEM;
				break;
			}
			list = p;
		}
		list[n++] = o;
	}
	sqlite3_reset(st);
	rc = rc == SQLITE_DONE ? BRS_OK : rc < 0 ? rc : BRS_ERR_DB;
	if (at == SIZE_MAX)
		at = n;
	// the gap between the neighbours of the new place
	const int64_t lo = at > 0 ? list[at - 1].ord : (n ? list[0].ord - 2 * ORDER_STEP : 0);
	const int64_t hi = at < n ? list[at].ord : lo + 2 * ORDER_STEP;
	struct brs_opdata_t op;
	if (rc >= 0 && hi - lo >= 2) {
		op = (struct brs_opdata_t){.num = (uint64_t)(lo + (hi - lo) / 2)};
		rc = write_set(s, id, BRS_FOLDER_ORDER, &op);
	} else if (rc >= 0) {
		// no room: number them all again, in the new order
		for (size_t i = 0, k = 1; rc >= 0 && i <= n; i++, k++) {
			const brs_id_t *f = i == at ? id : &list[i < at ? i : i - 1].id;
			const int64_t cur = i == at ? INT64_MIN : list[i < at ? i : i - 1].ord;
			if (cur == (int64_t)k * ORDER_STEP)
				continue;
			op = (struct brs_opdata_t){.num = (uint64_t)((int64_t)k * ORDER_STEP)};
			rc = write_set(s, f, BRS_FOLDER_ORDER, &op);
		}
	}
	free(list);
	return rc;
}

int brs_store_folder_move(brs_store_t *s, const brs_id_t *id, const brs_id_t *before) {
	BRS_TRY(store_txn_begin(s));
	return store_txn_end(s, move_in(s, id, before));
}

int brs_store_folder_delete(brs_store_t *s, const brs_id_t *id) {
	BRS_TRY(store_txn_begin(s));
	int rc			= folder_live(s, id);
	brs_id_t *notes = NULL;
	size_t n		= 0;
	sqlite3_stmt *st;
	if (rc >= 0)
		rc = store_sql(s, "SELECT id FROM notes WHERE view_folder = ? AND in_trash = 0 AND purged = 0", &st);
	if (rc >= 0) {
		store_bind_id(st, 1, id);
		rc = store_collect_ids(s, st, &notes, &n);
	}
	if (rc >= 0) {
		struct brs_opdata_t op = {.num = 1};
		rc					   = write_set(s, id, BRS_FOLDER_DELETED, &op);
	}
	// each note is trashed by its own op, so a note moved here meanwhile by another device is
	// not (it shows in the trash anyway, through the deleted folder)
	const uint64_t now = store_now_ms(s);
	for (size_t i = 0; rc >= 0 && i < n; i++) {
		struct brs_opdata_t op = {.kind = BRS_OP_NOTE_SET, .id = notes[i], .field = BRS_NOTE_TRASHED, .num = now ? now : 1};
		rc					   = store_op_local(s, &op, store_next_seq(s), 1, NULL);
	}
	free(notes);
	return store_txn_end(s, rc);
}

int brs_store_folders(brs_store_t *s, brs_store_folder_cb cb, void *arg) {
	// a statement of its own: the callback may call the store
	sqlite3_stmt *st;
	int rc = sqlite3_prepare_v2(s->db,
			"SELECT x'00000000000000000000000000000000', '', 0, "
			"  (SELECT count(*) FROM notes WHERE purged = 0 AND in_trash = 0 AND view_folder = x'00000000000000000000000000000000'), 0 "
			"UNION ALL "
			"SELECT f.id, f.name, f.ord, "
			"  (SELECT count(*) FROM notes n WHERE n.purged = 0 AND n.in_trash = 0 AND n.view_folder = f.id), 1 "
			"  FROM folders f WHERE f.deleted = 0 AND f.merged_into = x'00000000000000000000000000000000' "
			"ORDER BY 5, 3, 1",
			-1, &st, NULL);
	if (rc != SQLITE_OK)
		return BRS_ERR_DB;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		struct brs_folder_info_t f = {
				.name  = (const char *)sqlite3_column_text(st, 1),
				.order = sqlite3_column_int64(st, 2),
				.notes = (uint32_t)sqlite3_column_int64(st, 3),
		};
		store_col_id(st, 0, &f.id);
		const int stop = cb(arg, &f);
		if (stop) {
			sqlite3_finalize(st);
			return stop;
		}
	}
	sqlite3_finalize(st);
	return rc == SQLITE_DONE ? BRS_OK : BRS_ERR_DB;
}
