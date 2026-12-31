#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "search/norm.h"
#include "store/internal.h"
#include "util/utf8.h"


/* =========================================================
 * schema (docs/format.md §5)
 *
 * migrations[i] brings a database from user_version i to i + 1. Ids are 16-byte blobs, device
 * ids and hlc values 64-bit integers (device ids as their two's complement), the zero id is
 * "none" (the default folder, not merged).
 * ========================================================= */

#define ZERO_ID "x'00000000000000000000000000000000'"

static const char *const migrations[] = {
		// 0 -> 1
		"CREATE TABLE meta (key TEXT PRIMARY KEY, value) WITHOUT ROWID;"
		"CREATE TABLE kv (key TEXT PRIMARY KEY, value BLOB NOT NULL) WITHOUT ROWID;"
		"CREATE TABLE applied (device INTEGER PRIMARY KEY, seq INTEGER NOT NULL);"
		"CREATE TABLE ops ("
		"  n INTEGER PRIMARY KEY AUTOINCREMENT,"
		"  device INTEGER NOT NULL, seq INTEGER NOT NULL, span INTEGER NOT NULL,"
		"  kind INTEGER NOT NULL, hlc INTEGER NOT NULL, obj BLOB NOT NULL, data BLOB NOT NULL,"
		"  UNIQUE (device, seq));"
		"CREATE INDEX ops_obj ON ops (obj, n);"
		"CREATE TABLE folders ("
		"  id BLOB PRIMARY KEY, created INTEGER NOT NULL,"
		"  name TEXT NOT NULL, fold TEXT NOT NULL, name_hlc INTEGER NOT NULL, name_dev INTEGER NOT NULL,"
		"  ord INTEGER NOT NULL, ord_hlc INTEGER NOT NULL, ord_dev INTEGER NOT NULL,"
		"  deleted INTEGER NOT NULL DEFAULT 0, deleted_hlc INTEGER NOT NULL DEFAULT 0, deleted_dev INTEGER NOT NULL DEFAULT 0,"
		"  merged_into BLOB NOT NULL DEFAULT " ZERO_ID ", merged_hlc INTEGER NOT NULL DEFAULT 0,"
		"  merged_dev INTEGER NOT NULL DEFAULT 0"
		") WITHOUT ROWID;"
		"CREATE TABLE notes ("
		"  id BLOB PRIMARY KEY,"
		"  created INTEGER NOT NULL DEFAULT 0, updated INTEGER NOT NULL DEFAULT 0,"
		"  folder BLOB NOT NULL DEFAULT " ZERO_ID ", folder_hlc INTEGER NOT NULL DEFAULT 0,"
		"  folder_dev INTEGER NOT NULL DEFAULT 0,"
		"  pinned INTEGER NOT NULL DEFAULT 0, pinned_hlc INTEGER NOT NULL DEFAULT 0, pinned_dev INTEGER NOT NULL DEFAULT 0,"
		"  trashed INTEGER NOT NULL DEFAULT 0, trashed_hlc INTEGER NOT NULL DEFAULT 0, trashed_dev INTEGER NOT NULL DEFAULT 0,"
		"  purged INTEGER NOT NULL DEFAULT 0, purged_hlc INTEGER NOT NULL DEFAULT 0, purged_dev INTEGER NOT NULL DEFAULT 0,"
		"  view_folder BLOB NOT NULL DEFAULT " ZERO_ID ", in_trash INTEGER NOT NULL DEFAULT 0,"
		"  trash_ms INTEGER NOT NULL DEFAULT 0,"
		"  title TEXT NOT NULL DEFAULT '', snippet TEXT NOT NULL DEFAULT '',"
		"  tasks_done INTEGER NOT NULL DEFAULT 0, tasks_total INTEGER NOT NULL DEFAULT 0"
		") WITHOUT ROWID;"
		"CREATE INDEX notes_view ON notes (purged, in_trash, view_folder, updated);"
		"CREATE TABLE note_text (note BLOB PRIMARY KEY, state BLOB NOT NULL, upto INTEGER NOT NULL);"
		"CREATE TABLE note_tags ("
		"  note BLOB NOT NULL, fold TEXT NOT NULL, tag TEXT NOT NULL, pos INTEGER NOT NULL,"
		"  PRIMARY KEY (note, fold)) WITHOUT ROWID;"
		"CREATE INDEX note_tags_fold ON note_tags (fold);"
		"CREATE TABLE note_blobs ("
		"  note BLOB NOT NULL, blob BLOB NOT NULL, pos INTEGER NOT NULL,"
		"  PRIMARY KEY (note, blob)) WITHOUT ROWID;"
		"CREATE INDEX note_blobs_blob ON note_blobs (blob);"
		"CREATE TABLE blobs ("
		"  id BLOB PRIMARY KEY, size INTEGER NOT NULL, mime TEXT NOT NULL, name TEXT NOT NULL,"
		"  thumb BLOB NOT NULL, width INTEGER NOT NULL, height INTEGER NOT NULL,"
		"  hlc INTEGER NOT NULL, dev INTEGER NOT NULL,"
		"  local INTEGER NOT NULL DEFAULT 0, uploaded INTEGER NOT NULL DEFAULT 0"
		") WITHOUT ROWID;",
		// 1 -> 2: updated counts the text only (moving or pinning a note does not bring it to
		// the top), changed any op; the title's sort key. Purges: purged is now whether one is
		// in force (purge_base, the max-register of the PURGED ops, against the note's placement
		// stamp), and a purged note keeps its text (a restore may still win); a note purged by
		// version 1 has lost it (erased). The trash timer counts this device's own days too
		// (trash_seen_ms). note_base: the text snapshots brought
		"ALTER TABLE notes ADD COLUMN changed INTEGER NOT NULL DEFAULT 0;"
		"ALTER TABLE notes ADD COLUMN title_key BLOB NOT NULL DEFAULT x'ff';"
		"ALTER TABLE notes ADD COLUMN purge_base INTEGER NOT NULL DEFAULT 0;"
		"ALTER TABLE notes ADD COLUMN erased INTEGER NOT NULL DEFAULT 0;"
		"ALTER TABLE notes ADD COLUMN trash_seen_ms INTEGER NOT NULL DEFAULT 0;"
		"CREATE TABLE note_base (note BLOB PRIMARY KEY, state BLOB NOT NULL);"
		"UPDATE notes SET changed = updated, title_key = brs_title_key(title), trash_seen_ms = trash_ms;"
		"UPDATE notes SET purge_base = purged_hlc, erased = 1 WHERE purged != 0;"
		"UPDATE notes SET updated = (SELECT max(hlc) FROM ops WHERE obj = notes.id AND kind IN (1, 2)) "
		"  WHERE EXISTS (SELECT 1 FROM ops WHERE obj = notes.id AND kind IN (1, 2));",
		// 2 -> 3: the dates register of an import (NOTE_SET DATES: ms, with its stamp) and the
		// dates a note shows from it and its own (shown_*, hlc values: lists sort by them)
		"ALTER TABLE notes ADD COLUMN dates_created INTEGER NOT NULL DEFAULT 0;"
		"ALTER TABLE notes ADD COLUMN dates_updated INTEGER NOT NULL DEFAULT 0;"
		"ALTER TABLE notes ADD COLUMN dates_hlc INTEGER NOT NULL DEFAULT 0;"
		"ALTER TABLE notes ADD COLUMN dates_dev INTEGER NOT NULL DEFAULT 0;"
		"ALTER TABLE notes ADD COLUMN shown_created INTEGER NOT NULL DEFAULT 0;"
		"ALTER TABLE notes ADD COLUMN shown_updated INTEGER NOT NULL DEFAULT 0;"
		"UPDATE notes SET shown_created = created, shown_updated = updated;"
		"DROP INDEX notes_view;"
		"CREATE INDEX notes_view ON notes (purged, in_trash, view_folder, shown_updated);",
};

_Static_assert(BRS_ARRAY_SIZE(migrations) == STORE_SCHEMA_VERSION, "a migration per schema version");


/* =========================================================
 * the sort key of a title
 *
 * Titles sort by code point after case folding, except that Ukrainian letters outside а..я
 * take their place in the alphabet (ґ after г, є after е, і and ї after и), apostrophes are
 * ignored and an empty title goes last. Each code point becomes 3 bytes big-endian of
 * 4 × cp (+1, +2 for the letters placed after another), so memcmp() of the keys is the order.
 * ========================================================= */

static uint32_t title_weight(uint32_t cp) {
	switch (cp) {
	case 0x491: // ґ
		return 0x433 * 4 + 1;
	case 0x454: // є
		return 0x435 * 4 + 1;
	case 0x456: // і
		return 0x438 * 4 + 1;
	case 0x457: // ї
		return 0x438 * 4 + 2;
	default:
		return cp * 4;
	}
}

int store_title_key(const char *title, size_t len, brs_buf_t *out) {
	brs_buf_t fold = BRS_BUF_INIT;
	int rc		   = brs_norm_fold(title, len, &fold);
	for (size_t i = 0; rc >= 0 && i < fold.len;) {
		uint32_t cp;
		const size_t n = brs_utf8_decode(fold.data + i, fold.len - i, &cp);
		if (!n) {
			rc = BRS_ERR_INVALID;
			break;
		}
		i += n;
		if (cp == '\'' || cp == 0x2019 || cp == 0x2bc)
			continue;
		const uint32_t w   = title_weight(cp);
		const uint8_t b[3] = {(uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w};
		rc				   = brs_buf_append(out, b, sizeof b);
	}
	brs_buf_free(&fold);
	if (rc >= 0 && out->len == 0)
		rc = brs_buf_put_u8(out, 0xff); // above every weight (4 × U+10FFFF < 0x440000)
	return rc;
}

// brs_title_key(text): the key as a blob (the migration to version 2 uses it)
static void sql_title_key(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
	(void)argc;
	const char *t = (const char *)sqlite3_value_text(argv[0]);
	brs_buf_t key = BRS_BUF_INIT;
	if (store_title_key(t ? t : "", t ? (size_t)sqlite3_value_bytes(argv[0]) : 0, &key) < 0)
		sqlite3_result_error_nomem(ctx);
	else
		sqlite3_result_blob(ctx, key.data, (int)key.len, SQLITE_TRANSIENT);
	brs_buf_free(&key);
}


/* =========================================================
 * statements
 * ========================================================= */

int store_dberr(brs_store_t *s, int rc) {
	(void)s;
	switch (rc & 0xff) {
	case SQLITE_OK:
	case SQLITE_ROW:
	case SQLITE_DONE:
		return BRS_OK;
	case SQLITE_NOMEM:
		return BRS_ERR_NOMEM;
	case SQLITE_BUSY:
	case SQLITE_LOCKED:
		return BRS_ERR_BUSY;
	case SQLITE_IOERR:
	case SQLITE_FULL:
	case SQLITE_CANTOPEN:
		return BRS_ERR_IO;
	case SQLITE_CORRUPT:
	case SQLITE_NOTADB:
		return BRS_ERR_CORRUPT;
	default:
		return BRS_ERR_DB;
	}
}

int store_sql(brs_store_t *s, const char *sql, sqlite3_stmt **out) {
	for (size_t i = 0; i < s->n_stmts; i++)
		if (s->stmts[i].sql == sql) {
			sqlite3_reset(s->stmts[i].st);
			sqlite3_clear_bindings(s->stmts[i].st);
			*out = s->stmts[i].st;
			return BRS_OK;
		}
	sqlite3_stmt *st;
	const int rc = sqlite3_prepare_v3(s->db, sql, -1, SQLITE_PREPARE_PERSISTENT, &st, NULL);
	if (rc != SQLITE_OK)
		return store_dberr(s, rc) ? store_dberr(s, rc) : BRS_ERR_DB;
	if (s->n_stmts == STORE_STMT_MAX) {
		// should not happen (a fixed set of literals); stay correct anyway
		sqlite3_finalize(s->stmts[0].st);
		memmove(s->stmts, s->stmts + 1, (STORE_STMT_MAX - 1) * sizeof *s->stmts);
		s->n_stmts--;
	}
	s->stmts[s->n_stmts++] = (struct store_stmt_t){sql, st};
	*out				   = st;
	return BRS_OK;
}

int store_exec_step(brs_store_t *s, sqlite3_stmt *st) {
	const int rc = sqlite3_step(st);
	sqlite3_reset(st);
	return rc == SQLITE_DONE || rc == SQLITE_ROW ? BRS_OK : (store_dberr(s, rc) ? store_dberr(s, rc) : BRS_ERR_DB);
}

int store_exec(brs_store_t *s, const char *sql) {
	const int rc = sqlite3_exec(s->db, sql, NULL, NULL, NULL);
	return rc == SQLITE_OK ? BRS_OK : (store_dberr(s, rc) ? store_dberr(s, rc) : BRS_ERR_DB);
}

void store_col_id(sqlite3_stmt *st, int i, brs_id_t *id) {
	const void *p = sqlite3_column_blob(st, i);
	if (p && sqlite3_column_bytes(st, i) == (int)sizeof id->b)
		memcpy(id->b, p, sizeof id->b);
	else
		memset(id->b, 0, sizeof id->b);
}

uint64_t store_now_ms(brs_store_t *s) { return s->wall_ms ? s->wall_ms(s->clock_arg) : brs_wall_ms(); }


/* =========================================================
 * meta
 * ========================================================= */

int store_meta_get_int(brs_store_t *s, const char *key, int64_t *v) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT value FROM meta WHERE key = ?", &st));
	sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
	const int rc = sqlite3_step(st);
	if (rc == SQLITE_ROW) {
		*v = sqlite3_column_int64(st, 0);
		sqlite3_reset(st);
		return BRS_OK;
	}
	sqlite3_reset(st);
	return rc == SQLITE_DONE ? BRS_ERR_NOTFOUND : BRS_ERR_DB;
}

int store_meta_set_int(brs_store_t *s, const char *key, int64_t v) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "INSERT OR REPLACE INTO meta (key, value) VALUES (?, ?)", &st));
	sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
	sqlite3_bind_int64(st, 2, v);
	return store_exec_step(s, st);
}

int brs_store_kv_get(brs_store_t *s, const char *key, brs_buf_t *out) {
	if (!key)
		return BRS_ERR_INVALID;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT value FROM kv WHERE key = ?", &st));
	sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
	int rc = sqlite3_step(st);
	if (rc == SQLITE_ROW)
		rc = brs_buf_append(out, sqlite3_column_blob(st, 0), (size_t)sqlite3_column_bytes(st, 0));
	else
		rc = rc == SQLITE_DONE ? BRS_ERR_NOTFOUND : BRS_ERR_DB;
	sqlite3_reset(st);
	return rc;
}

int brs_store_kv_set(brs_store_t *s, const char *key, const void *value, size_t len) {
	if (!key || (!value && len))
		return BRS_ERR_INVALID;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "INSERT OR REPLACE INTO kv (key, value) VALUES (?, ?)", &st));
	sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
	sqlite3_bind_blob(st, 2, value ? value : "", (int)len, SQLITE_STATIC);
	return store_exec_step(s, st);
}


/* =========================================================
 * transactions
 * ========================================================= */

int store_event(brs_store_t *s, enum brs_store_obj_t obj, const brs_id_t *id) {
	for (size_t i = 0; i < s->n_events; i++) {
		struct brs_store_event_t *e = &s->events[i];
		if (!brs_id_eq(&e->id, id))
			continue;
		if (e->obj == obj)
			return BRS_OK;
		// a purged note is only gone
		if (e->obj == BRS_OBJ_NOTE_GONE && obj == BRS_OBJ_NOTE)
			return BRS_OK;
		if (e->obj == BRS_OBJ_NOTE && obj == BRS_OBJ_NOTE_GONE) {
			e->obj = obj;
			return BRS_OK;
		}
	}
	if (s->n_events == s->cap_events) {
		const size_t cap			 = s->cap_events ? s->cap_events * 2 : 16;
		struct brs_store_event_t *ev = realloc(s->events, cap * sizeof *ev);
		if (!ev)
			return BRS_ERR_NOMEM;
		s->events	  = ev;
		s->cap_events = cap;
	}
	s->events[s->n_events++] = (struct brs_store_event_t){.obj = obj, .id = *id, .remote = s->remote};
	return BRS_OK;
}

int store_txn_begin(brs_store_t *s) {
	if (s->depth++ > 0)
		return BRS_OK;
	s->failed		   = false;
	s->remote		   = false;
	s->folders_changed = false;
	int rc			   = brs_vv_copy(&s->vv_begin, &s->vv);
	if (rc >= 0)
		rc = store_exec(s, "BEGIN IMMEDIATE");
	if (rc < 0)
		s->depth = 0;
	return rc;
}

static void texts_free(brs_store_t *s) {
	for (size_t i = 0; i < s->n_texts; i++)
		brs_text_free(s->texts[i].t);
	s->n_texts = 0;
}

// the vector entries that changed in this transaction, and the clock
static int save_vv_clock(brs_store_t *s) {
	sqlite3_stmt *st;
	for (size_t i = 0; i < s->vv.n; i++) {
		const struct brs_vv_entry_t *e = &s->vv.e[i];
		if (brs_vv_get(&s->vv_begin, e->device) == e->seq)
			continue;
		BRS_TRY(store_sql(s, "INSERT OR REPLACE INTO applied (device, seq) VALUES (?, ?)", &st));
		store_bind_u64(st, 1, e->device);
		store_bind_u64(st, 2, e->seq);
		BRS_TRY(store_exec_step(s, st));
	}
	if (s->clock.last != s->clock_saved)
		BRS_TRY(store_meta_set_int(s, "clock", (int64_t)s->clock.last));
	if (s->own_sent != s->own_sent_saved)
		BRS_TRY(store_meta_set_int(s, "own_sent", (int64_t)s->own_sent));
	return BRS_OK;
}

// the work left for the end of a transaction: duplicate folders, where notes show, the texts
// it loaded (saved, derived)
static int finish(brs_store_t *s) {
	// a merge writes ops, which may change folders again; names only converge, so a few rounds do
	for (int round = 0; s->folders_changed && round < 4; round++) {
		s->folders_changed = false;
		BRS_TRY(store_folders_merge_dups(s));
		BRS_TRY(store_notes_place_all(s));
	}
	for (size_t i = 0; i < s->n_texts; i++) {
		struct store_text_t *x = &s->texts[i];
		if (!x->changed)
			continue;
		bool exists, purged, erased;
		BRS_TRY(store_note_state(s, &x->note, &exists, &purged));
		if (!exists)
			continue;
		BRS_TRY(store_note_ensure(s, &x->note, &erased)); // it exists: only reads
		if (erased)
			continue;
		// a purged note keeps its text (a restore may win over the purge), derives nothing
		BRS_TRY(store_text_save(s, &x->note, x->t, x->upto));
		if (purged)
			continue;
		brs_buf_t text = BRS_BUF_INIT;
		int rc		   = brs_text_read(x->t, &text);
		if (rc >= 0)
			rc = brs_buf_cstr(&text);
		if (rc >= 0)
			rc = store_derive(s, &x->note, text.data ? (const char *)text.data : "", text.len, s->md, false);
		brs_buf_free(&text);
		BRS_TRY(rc);
	}
	return save_vv_clock(s);
}

// after the commit: open documents get the new texts, the listener the events. Both may call
// back into the store and write (a transaction of its own, which ends here too), so the arrays
// of this one are taken out of s first
static void after_commit(brs_store_t *s) {
	struct store_text_t *texts		 = s->texts;
	const size_t n_texts			 = s->n_texts;
	const size_t cap_texts			 = s->cap_texts;
	struct brs_store_event_t *events = s->events;
	const size_t n_events			 = s->n_events;
	const size_t cap_events			 = s->cap_events;
	s->texts						 = NULL;
	s->n_texts = s->cap_texts = 0;
	s->events				  = NULL;
	s->n_events = s->cap_events = 0;

	for (size_t i = 0; i < n_texts; i++) {
		brs_doc_t *d = texts[i].changed ? store_doc_find(s, &texts[i].note) : NULL;
		if (d)
			store_doc_sync(d, texts[i].t, texts[i].upto);
	}
	for (size_t i = 0; i < n_texts; i++)
		brs_text_free(texts[i].t);
	for (size_t i = 0; i < n_events; i++) {
		brs_doc_t *d = events[i].obj == BRS_OBJ_NOTE_GONE ? store_doc_find(s, &events[i].id) : NULL;
		if (d)
			store_doc_purged(d);
	}
	for (size_t i = 0; i < n_events; i++)
		if (s->listener) // a callback may set another one, or none
			s->listener(s->listener_arg, &events[i]);

	// keep the arrays for the next transaction unless a nested one made its own
	if (!s->texts) {
		s->texts	 = texts;
		s->cap_texts = cap_texts;
	} else
		free(texts);
	if (!s->events) {
		s->events	  = events;
		s->cap_events = cap_events;
	} else
		free(events);
}

static void rollback(brs_store_t *s) {
	sqlite3_exec(s->db, "ROLLBACK", NULL, NULL, NULL);
	brs_vv_copy(&s->vv, &s->vv_begin); // cannot fail: same size or smaller than vv was
	s->own_sent = s->own_sent_saved;
	texts_free(s);
	s->n_events = 0;
}

int store_txn_end(brs_store_t *s, int rc) {
	if (rc < 0)
		s->failed = true;
	if (s->depth > 1) {
		s->depth--;
		return rc;
	}
	// still inside: finish() may write ops of its own
	if (!s->failed) {
		int frc = finish(s);
		if (frc >= 0)
			frc = store_exec(s, "COMMIT");
		if (frc >= 0) {
			s->depth		  = 0;
			s->clock_saved	  = s->clock.last;
			s->own_sent_saved = s->own_sent;
			after_commit(s);
			return rc;
		}
		rc = frc;
	}
	s->depth = 0;
	rollback(s);
	return rc < 0 ? rc : BRS_ERR_DB;
}


/* =========================================================
 * open and close
 * ========================================================= */

static int migrate(brs_store_t *s) {
	int64_t version = 0;
	sqlite3_stmt *st;
	if (sqlite3_prepare_v2(s->db, "PRAGMA user_version", -1, &st, NULL) != SQLITE_OK)
		return BRS_ERR_DB;
	if (sqlite3_step(st) == SQLITE_ROW)
		version = sqlite3_column_int64(st, 0);
	sqlite3_finalize(st);
	if (version > STORE_SCHEMA_VERSION)
		return BRS_ERR_VERSION;
	if (version == STORE_SCHEMA_VERSION)
		return BRS_OK;
	BRS_TRY(store_exec(s, "BEGIN IMMEDIATE"));
	int rc = BRS_OK;
	for (int64_t v = version; rc >= 0 && v < STORE_SCHEMA_VERSION; v++)
		rc = store_exec(s, migrations[v]);
	if (rc >= 0) {
		char pragma[48];
		snprintf(pragma, sizeof pragma, "PRAGMA user_version = %d", STORE_SCHEMA_VERSION);
		rc = store_exec(s, pragma);
	}
	if (rc >= 0)
		rc = store_exec(s, "COMMIT");
	if (rc < 0)
		sqlite3_exec(s->db, "ROLLBACK", NULL, NULL, NULL);
	return rc;
}

// a keyed hash of a constant under the master key: a database opened with another key is
// refused before anything is written with it
static int key_check(brs_store_t *s) {
	static const char what[] = "beresta local database";
	uint8_t sub[BRS_KEY_BYTES], mac[16];
	BRS_TRY(brs_subkey(s->key, BRS_SUBKEY_KEYCHECK, sub));
	const int krc = brs_keyed_hash(sub, what, sizeof what - 1, mac, sizeof mac);
	brs_wipe(sub, sizeof sub);
	BRS_TRY(krc);
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT value FROM meta WHERE key = 'keycheck'", &st));
	int rc = sqlite3_step(st);
	if (rc == SQLITE_ROW) {
		const bool same = sqlite3_column_bytes(st, 0) == (int)sizeof mac && memcmp(sqlite3_column_blob(st, 0), mac, sizeof mac) == 0;
		sqlite3_reset(st);
		return same ? BRS_OK : BRS_ERR_CRYPTO;
	}
	sqlite3_reset(st);
	if (rc != SQLITE_DONE)
		return BRS_ERR_DB;
	BRS_TRY(store_sql(s, "INSERT INTO meta (key, value) VALUES ('keycheck', ?)", &st));
	sqlite3_bind_blob(st, 1, mac, sizeof mac, SQLITE_TRANSIENT);
	return store_exec_step(s, st);
}

static int load_identity(brs_store_t *s) {
	BRS_TRY(key_check(s));
	int64_t v;
	int rc = store_meta_get_int(s, "device", &v);
	if (rc == BRS_ERR_NOTFOUND) {
		s->device = brs_device_new();
		BRS_TRY(store_meta_set_int(s, "device", (int64_t)s->device));
	} else {
		BRS_TRY(rc);
		s->device = (uint64_t)v;
	}
	if (store_meta_get_int(s, "clock", &v) >= 0)
		s->clock.last = (brs_hlc_t)v;
	// the clock must be above every hlc stored, even if the last save of it was lost
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT max(hlc) FROM ops WHERE device = ?", &st));
	store_bind_u64(st, 1, s->device);
	if (sqlite3_step(st) == SQLITE_ROW && store_col_u64(st, 0) > s->clock.last)
		s->clock.last = store_col_u64(st, 0);
	sqlite3_reset(st);
	BRS_TRY(store_sql(s, "SELECT max(hlc) FROM ops", &st));
	if (sqlite3_step(st) == SQLITE_ROW)
		brs_hlc_observe(&s->clock, store_col_u64(st, 0), store_now_ms(s));
	sqlite3_reset(st);
	s->clock_saved = s->clock.last;

	BRS_TRY(store_sql(s, "SELECT device, seq FROM applied", &st));
	while ((rc = sqlite3_step(st)) == SQLITE_ROW)
		if ((rc = brs_vv_set(&s->vv, store_col_u64(st, 0), store_col_u64(st, 1))) < 0)
			break;
	sqlite3_reset(st);
	if (rc < 0 || rc != SQLITE_DONE)
		return rc < 0 ? rc : BRS_ERR_DB;
	// a database from before own_sent was kept: everything it has counts as handed out
	rc = store_meta_get_int(s, "own_sent", &v);
	if (rc == BRS_ERR_NOTFOUND) {
		v  = (int64_t)brs_vv_get(&s->vv, s->device);
		rc = store_meta_set_int(s, "own_sent", v);
	}
	BRS_TRY(rc);
	s->own_sent = s->own_sent_saved = (uint64_t)v;
	rc								= store_meta_get_int(s, "diverged", &v);
	if (rc == BRS_ERR_NOTFOUND)
		v = 0;
	else
		BRS_TRY(rc);
	s->diverged = (uint64_t)v;
	return BRS_OK;
}

static int mkdir_p(const char *path) {
	if (mkdir(path, 0700) == 0 || errno == EEXIST)
		return BRS_OK;
	return BRS_ERR_IO;
}

static char *path_join(const char *a, const char *b) {
	brs_buf_t p = BRS_BUF_INIT;
	if (brs_buf_printf(&p, "%s/%s", a, b) < 0 || brs_buf_cstr(&p) < 0) {
		brs_buf_free(&p);
		return NULL;
	}
	return (char *)p.data;
}

static int blob_dirs(brs_store_t *s, const struct brs_store_cfg_t *cfg) {
	const bool memory = strcmp(cfg->path, ":memory:") == 0 || cfg->path[0] == 0;
	if (cfg->blob_dir)
		s->blob_dir = strdup(cfg->blob_dir);
	else if (!memory) {
		brs_buf_t p = BRS_BUF_INIT;
		if (brs_buf_printf(&p, "%s.blobs", cfg->path) < 0 || brs_buf_cstr(&p) < 0) {
			brs_buf_free(&p);
			return BRS_ERR_NOMEM;
		}
		s->blob_dir = (char *)p.data;
	} else
		return BRS_OK;
	if (!s->blob_dir)
		return BRS_ERR_NOMEM;
	s->cache_dir = path_join(s->blob_dir, "cache");
	s->tmp_dir	 = path_join(s->blob_dir, "tmp");
	if (!s->cache_dir || !s->tmp_dir)
		return BRS_ERR_NOMEM;
	BRS_TRY(mkdir_p(s->blob_dir));
	BRS_TRY(mkdir_p(s->cache_dir));
	BRS_TRY(mkdir_p(s->tmp_dir));
	store_blob_cleanup(s);
	return BRS_OK;
}

static int open_db(brs_store_t *s, const struct brs_store_cfg_t *cfg) {
	const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX;
	int rc			= sqlite3_open_v2(cfg->path, &s->db, flags, NULL);
	if (rc != SQLITE_OK)
		return store_dberr(s, rc) ? store_dberr(s, rc) : BRS_ERR_IO;
	sqlite3_extended_result_codes(s->db, 1);
	sqlite3_busy_timeout(s->db, 5000);
	BRS_TRY(store_exec(s, "PRAGMA journal_mode = WAL"));
	BRS_TRY(store_exec(s, "PRAGMA synchronous = NORMAL"));
	BRS_TRY(store_exec(s, "PRAGMA foreign_keys = OFF"));
	if (sqlite3_create_function_v2(s->db, "brs_title_key", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC | SQLITE_INNOCUOUS, NULL, sql_title_key,
				NULL, NULL, NULL) != SQLITE_OK)
		return BRS_ERR_DB;
	BRS_TRY(migrate(s));
	BRS_TRY(load_identity(s));
	// the index tables and their content in one transaction: a new (or rebuilt) index gets every
	// note, and if the app is stopped before that commits, the next open starts over
	// (meta search_indexed says that a complete reindex committed: a database whose tables were
	// made without one, by an older version, gets it now)
	BRS_TRY(store_txn_begin(s));
	int64_t indexed = 0;
	rc				= brs_search_init(s->db);
	if (rc >= 0 && store_meta_get_int(s, "search_indexed", &indexed) == BRS_ERR_NOTFOUND)
		indexed = 0;
	if (rc == BRS_DONE || (rc >= 0 && !indexed)) {
		rc = store_reindex_all(s);
		if (rc >= 0)
			rc = store_meta_set_int(s, "search_indexed", 1);
	}
	return store_txn_end(s, rc);
}

int brs_store_open(const struct brs_store_cfg_t *cfg, brs_store_t **out) {
	*out = NULL;
	if (!cfg || !cfg->path || !cfg->master_key)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_util_init());
	brs_store_t *s = calloc(1, sizeof *s);
	if (!s)
		return BRS_ERR_NOMEM;
	memcpy(s->key, cfg->master_key, BRS_KEY_BYTES);
	s->wall_ms	 = cfg->wall_ms;
	s->clock_arg = cfg->clock_arg;
	int rc		 = (s->md = brs_md_new()) ? BRS_OK : BRS_ERR_NOMEM;
	// it parses one note after another (a sync, an import): none is a change of the last
	if (rc >= 0)
		brs_md_set_reuse(s->md, false);
	if (rc >= 0)
		rc = blob_dirs(s, cfg);
	if (rc >= 0)
		rc = open_db(s, cfg);
	if (rc < 0) {
		brs_store_close(s);
		return rc;
	}
	*out = s;
	return BRS_OK;
}

void brs_store_close(brs_store_t *s) {
	if (!s)
		return;
	while (s->docs)
		brs_doc_close(s->docs);
	for (size_t i = 0; i < s->n_stmts; i++)
		sqlite3_finalize(s->stmts[i].st);
	if (s->db)
		sqlite3_close(s->db);
	texts_free(s);
	free(s->texts);
	free(s->events);
	brs_vv_free(&s->vv);
	brs_vv_free(&s->vv_begin);
	brs_md_free(s->md);
	free(s->blob_dir);
	free(s->cache_dir);
	free(s->tmp_dir);
	brs_wipe(s->key, sizeof s->key);
	free(s);
}

uint64_t brs_store_device(const brs_store_t *s) { return s->device; }

int brs_store_applied(brs_store_t *s, brs_vv_t *out) { return brs_vv_copy(out, &s->vv); }

struct sqlite3 *brs_store_db(brs_store_t *s) { return s->db; }

void brs_store_set_listener(brs_store_t *s, brs_store_event_cb cb, void *arg) {
	s->listener		= cb;
	s->listener_arg = arg;
}

int brs_store_flush(brs_store_t *s) { return store_doc_flush_all(s); }
