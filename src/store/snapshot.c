#include <stdlib.h>
#include <string.h>

#include "store/internal.h"
#include "util/utf8.h"

// 2: a note has changed after updated (version 1 is still read: changed = updated)
// 3: a note has the dates register (NOTE_SET DATES) after the purge base (2 is still read: none)
#define SNAPSHOT_VERSION 3


/* =========================================================
 * snapshot: the whole state of the library (docs/format.md §1.3)
 *
 * Folders and notes with every register and its stamp (hlc, device), the CRDT state of each
 * note, the blob descriptions. Importing merges register by register (last writer wins), text
 * by brs_text_merge(): any number of snapshots and ops, in any order, give the same state.
 * ========================================================= */

static int put_id(brs_buf_t *b, const void *id) { return brs_buf_append(b, id, sizeof(brs_id_t)); }

static int put_stamp(brs_buf_t *b, sqlite3_stmt *st, int col) {
	BRS_TRY(brs_buf_put_u64le(b, store_col_u64(st, col)));
	return brs_buf_put_u64le(b, store_col_u64(st, col + 1));
}

static int put_col_id(brs_buf_t *b, sqlite3_stmt *st, int col) {
	brs_id_t id;
	store_col_id(st, col, &id);
	return put_id(b, &id);
}

static int put_col_text(brs_buf_t *b, sqlite3_stmt *st, int col) {
	return brs_buf_put_bytes(b, sqlite3_column_text(st, col), (size_t)sqlite3_column_bytes(st, col));
}

// rows of a statement, counted in front
static int export_rows(brs_store_t *s, brs_buf_t *out, const char *count_sql, const char *sql,
		int (*row)(brs_store_t *s, sqlite3_stmt *st, brs_buf_t *out)) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, count_sql, &st));
	const int has	 = sqlite3_step(st);
	const uint64_t n = has == SQLITE_ROW ? store_col_u64(st, 0) : 0;
	sqlite3_reset(st);
	if (has != SQLITE_ROW)
		return BRS_ERR_DB;
	BRS_TRY(brs_buf_put_varint(out, n));
	if (sqlite3_prepare_v2(s->db, sql, -1, &st, NULL) != SQLITE_OK)
		return BRS_ERR_DB;
	int rc;
	uint64_t seen = 0;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		if ((rc = row(s, st, out)) < 0)
			break;
		seen++;
	}
	sqlite3_finalize(st);
	if (rc < 0)
		return rc;
	return rc == SQLITE_DONE && seen == n ? BRS_OK : BRS_ERR_DB;
}

static int folder_row(brs_store_t *s, sqlite3_stmt *st, brs_buf_t *out) {
	BRS_TRY(put_col_id(out, st, 0));
	BRS_TRY(brs_buf_put_u64le(out, store_col_u64(st, 1)));
	BRS_TRY(put_col_text(out, st, 2));
	BRS_TRY(put_stamp(out, st, 3));
	BRS_TRY(brs_buf_put_svarint(out, sqlite3_column_int64(st, 5)));
	BRS_TRY(put_stamp(out, st, 6));
	BRS_TRY(brs_buf_put_varint(out, store_col_u64(st, 8)));
	BRS_TRY(put_stamp(out, st, 9));
	BRS_TRY(put_col_id(out, st, 11));
	return put_stamp(out, st, 12);
}

static int note_row(brs_store_t *s, sqlite3_stmt *st, brs_buf_t *out) {
	brs_id_t id;
	store_col_id(st, 0, &id);
	BRS_TRY(put_id(out, &id));
	BRS_TRY(brs_buf_put_u64le(out, store_col_u64(st, 1)));
	BRS_TRY(brs_buf_put_u64le(out, store_col_u64(st, 2)));
	BRS_TRY(brs_buf_put_u64le(out, store_col_u64(st, 15)));
	BRS_TRY(put_col_id(out, st, 3));
	BRS_TRY(put_stamp(out, st, 4));
	for (int col = 6; col <= 12; col += 3) {
		BRS_TRY(brs_buf_put_varint(out, store_col_u64(st, col)));
		BRS_TRY(put_stamp(out, st, col + 1));
	}
	BRS_TRY(brs_buf_put_varint(out, store_col_u64(st, 17)));
	BRS_TRY(brs_buf_put_varint(out, store_col_u64(st, 18)));
	BRS_TRY(put_stamp(out, st, 19));
	// an erased note (purged by version 1) has no text any more; a purged one keeps it (a restore
	// may still win)
	const bool erased = sqlite3_column_int(st, 16) != 0;
	BRS_TRY(brs_buf_put_varint(out, erased));
	if (erased)
		return brs_buf_put_varint(out, 0);
	// the text: the stored state and the ops after it
	brs_text_t *t;
	int64_t upto;
	BRS_TRY(store_text_load(s, &id, &t, &upto));
	brs_buf_t state = BRS_BUF_INIT;
	int rc			= brs_text_encode(t, &state);
	brs_text_free(t);
	if (rc >= 0)
		rc = brs_buf_put_bytes(out, state.data, state.len);
	brs_buf_free(&state);
	return rc;
}

static int blob_row(brs_store_t *s, sqlite3_stmt *st, brs_buf_t *out) {
	BRS_TRY(put_col_id(out, st, 0));
	BRS_TRY(brs_buf_put_varint(out, store_col_u64(st, 1)));
	BRS_TRY(put_col_text(out, st, 2));
	BRS_TRY(put_col_text(out, st, 3));
	BRS_TRY(put_col_id(out, st, 4));
	BRS_TRY(brs_buf_put_varint(out, store_col_u64(st, 5)));
	BRS_TRY(brs_buf_put_varint(out, store_col_u64(st, 6)));
	return put_stamp(out, st, 7);
}

int brs_store_snapshot_export(brs_store_t *s, brs_buf_t *out, brs_vv_t *covers) {
	if (s->diverged)
		return BRS_ERR_CONFLICT; // it would carry the forked ops under the old ids
	const size_t start = out->len;
	int rc			   = brs_buf_put_u8(out, SNAPSHOT_VERSION);
	if (rc >= 0)
		rc = export_rows(s, out, "SELECT count(*) FROM folders",
				"SELECT id, created, name, name_hlc, name_dev, ord, ord_hlc, ord_dev, deleted, deleted_hlc, deleted_dev, merged_into, "
				"merged_hlc, merged_dev FROM folders ORDER BY id",
				folder_row);
	if (rc >= 0)
		rc = export_rows(s, out, "SELECT count(*) FROM notes",
				"SELECT id, created, updated, folder, folder_hlc, folder_dev, pinned, pinned_hlc, pinned_dev, trashed, trashed_hlc, "
				"trashed_dev, purge_base, purged_hlc, purged_dev, changed, erased, dates_created, dates_updated, dates_hlc, dates_dev "
				"FROM notes ORDER BY id",
				note_row);
	if (rc >= 0)
		rc = export_rows(s, out, "SELECT count(*) FROM blobs WHERE hlc != 0",
				"SELECT id, size, mime, name, thumb, width, height, hlc, dev FROM blobs WHERE hlc != 0 ORDER BY id", blob_row);
	if (rc >= 0 && covers)
		rc = brs_vv_copy(covers, &s->vv);
	if (rc < 0)
		out->len = start;
	return rc;
}


/* =========================================================
 * import
 * ========================================================= */

struct stamp_t {
	brs_hlc_t hlc;
	uint64_t dev;
};

struct import_t {
	brs_store_t *s;
	brs_reader_t r;
	uint8_t version;
	brs_hlc_t max_hlc; // the clock observes it
};

static void get_id(brs_reader_t *r, brs_id_t *id) {
	const uint8_t *p = brs_get_raw(r, sizeof id->b);
	if (p)
		memcpy(id->b, p, sizeof id->b);
	else
		memset(id, 0, sizeof *id);
}

static struct stamp_t get_stamp(struct import_t *im) {
	struct stamp_t t = {brs_get_u64le(&im->r), brs_get_u64le(&im->r)};
	if (t.hlc > im->max_hlc)
		im->max_hlc = t.hlc;
	return t;
}

static const char *get_str(brs_reader_t *r, size_t *len) {
	const uint8_t *p = brs_get_bytes(r, len);
	if (p && !brs_utf8_valid((const char *)p, *len)) {
		r->err = BRS_ERR_CORRUPT;
		return NULL;
	}
	return p ? (const char *)p : "";
}

static int import_folder(struct import_t *im) {
	brs_store_t *s	= im->s;
	brs_reader_t *r = &im->r;
	brs_id_t id, merged;
	get_id(r, &id);
	const brs_hlc_t created = brs_get_u64le(r);
	size_t name_len;
	const char *name			 = get_str(r, &name_len);
	const struct stamp_t name_at = get_stamp(im);
	const int64_t ord			 = brs_get_svarint(r);
	const struct stamp_t ord_at	 = get_stamp(im);
	const uint64_t deleted		 = brs_get_varint(r);
	const struct stamp_t del_at	 = get_stamp(im);
	get_id(r, &merged);
	const struct stamp_t merged_at = get_stamp(im);
	if (!brs_reader_ok(r) || brs_id_is_zero(&id) || deleted > 1)
		return BRS_ERR_CORRUPT;

	BRS_TRY(store_folder_ensure(s, &id, created));
	bool won, any = false;
	const struct store_value_t vname = {.str = name, .len = name_len}, vord = {.num = ord}, vdel = {.num = (int64_t)deleted},
							   vmerged = {.id = &merged};
	BRS_TRY(store_folder_reg(s, BRS_FOLDER_NAME, &id, &vname, name_at.hlc, name_at.dev, &won));
	any |= won;
	BRS_TRY(store_folder_reg(s, BRS_FOLDER_ORDER, &id, &vord, ord_at.hlc, ord_at.dev, &won));
	any |= won;
	BRS_TRY(store_folder_reg(s, BRS_FOLDER_DELETED, &id, &vdel, del_at.hlc, del_at.dev, &won));
	any |= won;
	BRS_TRY(store_folder_reg(s, BRS_FOLDER_MERGED_INTO, &id, &vmerged, merged_at.hlc, merged_at.dev, &won));
	any |= won;
	return any ? store_event(s, BRS_OBJ_FOLDER, &id) : BRS_OK;
}

static int import_note(struct import_t *im) {
	brs_store_t *s	= im->s;
	brs_reader_t *r = &im->r;
	brs_id_t id, folder;
	get_id(r, &id);
	const brs_hlc_t created = brs_get_u64le(r);
	const brs_hlc_t updated = brs_get_u64le(r);
	const brs_hlc_t changed = im->version >= 2 ? brs_get_u64le(r) : updated;
	get_id(r, &folder);
	const struct stamp_t folder_at = get_stamp(im);
	uint64_t num[3];
	struct stamp_t at[3];
	for (int i = 0; i < 3; i++) {
		num[i] = brs_get_varint(r);
		at[i]  = get_stamp(im);
	}
	// the dates of an import (none before version 3): a stamp of 0 means none were set
	uint64_t dates_created = 0, dates_updated = 0;
	struct stamp_t dates_at = {0, 0};
	if (im->version >= 3) {
		dates_created = brs_get_varint(r);
		dates_updated = brs_get_varint(r);
		dates_at	  = get_stamp(im);
	}
	const bool dates_bad = dates_at.hlc ? dates_created == 0 || dates_updated < dates_created || dates_updated > BRS_OP_DATE_MAX
										: dates_created || dates_updated || dates_at.dev;
	// version 1 erased a purged note at once
	const uint64_t gone = im->version >= 2 ? brs_get_varint(r) : num[2];
	size_t text_len;
	const uint8_t *text = brs_get_bytes(r, &text_len);
	if (!brs_reader_ok(r) || brs_id_is_zero(&id) || num[0] > 1 || gone > 1 || (im->version < 2 && num[2] > 1) || (gone && text_len) ||
			dates_bad)
		return BRS_ERR_CORRUPT;
	if (changed > im->max_hlc)
		im->max_hlc = changed;
	if (updated > im->max_hlc)
		im->max_hlc = updated;

	bool erased, won;
	BRS_TRY(store_note_ensure(s, &id, &erased));
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s,
			"UPDATE notes SET created = CASE WHEN created = 0 THEN ?1 ELSE created END, updated = max(updated, ?2), "
			"changed = max(changed, ?4) WHERE id = ?3",
			&st));
	store_bind_u64(st, 1, created);
	store_bind_u64(st, 2, updated);
	store_bind_id(st, 3, &id);
	store_bind_u64(st, 4, changed);
	BRS_TRY(store_exec_step(s, st));
	bool dates_won = false;
	if (!erased && dates_at.hlc)
		BRS_TRY(store_note_dates_set(s, &id, dates_created, dates_updated, dates_at.hlc, dates_at.dev, &dates_won));
	// the dates it shows follow from those and the register
	BRS_TRY(store_note_touch(s, &id, 0, false, false));
	if (erased)
		return BRS_OK;
	const struct store_value_t vf = {.id = &folder}, vp = {.num = (int64_t)num[0]}, vt = {.num = (int64_t)num[1]};
	bool any = dates_won;
	BRS_TRY(store_note_reg(s, BRS_NOTE_FOLDER, &id, &vf, folder_at.hlc, folder_at.dev, &won));
	any |= won;
	BRS_TRY(store_note_reg(s, BRS_NOTE_PINNED, &id, &vp, at[0].hlc, at[0].dev, &won));
	any |= won;
	BRS_TRY(store_note_reg(s, BRS_NOTE_TRASHED, &id, &vt, at[1].hlc, at[1].dev, &won));
	any |= won;
	// the purge max-register (version 1 had a flag: it purged what came before it)
	if (num[2])
		BRS_TRY(store_note_purge_set(s, &id, im->version < 2 ? at[2].hlc : num[2], at[2].hlc, at[2].dev, &won));
	if (gone) {
		// erased where the snapshot comes from: here too, so that both drop the same late ops
		BRS_TRY(store_sql(s, "UPDATE notes SET erased = 1 WHERE id = ?", &st));
		store_bind_id(st, 1, &id);
		BRS_TRY(store_exec_step(s, st));
		BRS_TRY(store_note_purge_eval(s, &id));
		return store_note_erase(s, &id);
	}
	BRS_TRY(store_note_purge_eval(s, &id));
	BRS_TRY(store_note_place(s, &id));
	bool exists, purged;
	BRS_TRY(store_note_state(s, &id, &exists, &purged));
	if (any && !purged)
		BRS_TRY(store_event(s, BRS_OBJ_NOTE, &id));
	if (!text_len)
		return BRS_OK;
	brs_text_t *remote;
	int rc = brs_text_decode(&remote, text, text_len);
	if (rc < 0)
		return rc == BRS_ERR_VERSION ? rc : BRS_ERR_CORRUPT;
	struct store_text_t *x;
	rc = store_txn_text(s, &id, &x);
	if (rc >= 0)
		rc = brs_text_merge(x->t, remote, NULL, NULL);
	// the ops it covers will not come: it stays as the base a rebuild starts from
	if (rc >= 0)
		rc = store_text_base_add(s, &id, remote);
	brs_text_free(remote);
	BRS_TRY(rc);
	x->changed = true;
	return purged ? BRS_OK : store_event(s, BRS_OBJ_NOTE, &id);
}

static int import_blob(struct import_t *im) {
	brs_reader_t *r = &im->r;
	brs_id_t id, thumb;
	get_id(r, &id);
	const uint64_t size = brs_get_varint(r);
	size_t mime_len, name_len;
	const char *mime = get_str(r, &mime_len);
	const char *name = get_str(r, &name_len);
	get_id(r, &thumb);
	const uint64_t w = brs_get_varint(r), h = brs_get_varint(r);
	const struct stamp_t at = get_stamp(im);
	if (!brs_reader_ok(r) || w > UINT32_MAX || h > UINT32_MAX || at.hlc == 0)
		return BRS_ERR_CORRUPT;
	return store_blob_meta(im->s, &id, size, mime, mime_len, name, name_len, &thumb, (uint32_t)w, (uint32_t)h, at.hlc, at.dev);
}

static int import_all(struct import_t *im, const brs_vv_t *covers) {
	brs_store_t *s		  = im->s;
	const uint8_t version = brs_get_u8(&im->r);
	if (!brs_reader_ok(&im->r))
		return BRS_ERR_CORRUPT;
	if (version < 1 || version > SNAPSHOT_VERSION)
		return BRS_ERR_VERSION;
	im->version								= version;
	int (*const parts[])(struct import_t *) = {import_folder, import_note, import_blob};
	for (size_t p = 0; p < BRS_ARRAY_SIZE(parts); p++) {
		const uint64_t n = brs_get_varint(&im->r);
		if (!brs_reader_ok(&im->r) || n > brs_reader_left(&im->r))
			return BRS_ERR_CORRUPT;
		for (uint64_t i = 0; i < n; i++)
			BRS_TRY(parts[p](im));
	}
	BRS_TRY(brs_reader_finish(&im->r));
	// the folders may hold duplicates now, and notes moved to folders they did not know
	s->folders_changed = true;
	brs_hlc_observe(&s->clock, im->max_hlc, store_now_ms(s));
	return covers ? brs_vv_merge(&s->vv, covers) : BRS_OK;
}

int brs_store_snapshot_import(brs_store_t *s, const uint8_t *data, size_t len, const brs_vv_t *covers) {
	if (!data && len)
		return BRS_ERR_INVALID;
	if (s->diverged)
		return BRS_ERR_CONFLICT;
	// a snapshot that covers own ops this database neither handed out nor compared: the
	// storage has other ops under those seqs
	const uint64_t own = covers ? brs_vv_get(covers, s->device) : 0;
	bool unsent;
	BRS_TRY(store_own_ops_in(s, s->own_sent, own, &unsent));
	if (unsent) {
		store_diverge(s, s->own_sent + 1);
		return store_diverged_save(s, BRS_ERR_CONFLICT);
	}
	struct import_t im = {.s = s};
	brs_reader_init(&im.r, data, len);
	BRS_TRY(store_txn_begin(s));
	s->remote = true;
	int rc	  = import_all(&im, covers);
	if (rc >= 0 && own > s->own_sent)
		s->own_sent = own; // on the storage
	return store_txn_end(s, rc);
}


/* =========================================================
 * the sync host
 * ========================================================= */

static int host_own_ops(void *ctx, uint64_t after, brs_op_emit_cb emit, void *arg) { return brs_store_own_ops(ctx, after, emit, arg); }

static int host_apply(void *ctx, const struct brs_op_t *ops, size_t n) { return brs_store_apply(ctx, ops, n); }

static int host_applied(void *ctx, brs_vv_t *out) { return brs_store_applied(ctx, out); }

// own ops up to it are those on the storage: the engine sends the own ones after it back, to
// be compared (a database restored from a backup brings its own_sent back with it)
static int host_own_sent(void *ctx, uint64_t *seq) {
	*seq = ((brs_store_t *)ctx)->own_sent;
	return BRS_OK;
}

static int host_export(void *ctx, brs_buf_t *out, brs_vv_t *covers) { return brs_store_snapshot_export(ctx, out, covers); }

static int host_import(void *ctx, const uint8_t *data, size_t len, const brs_vv_t *covers) {
	return brs_store_snapshot_import(ctx, data, len, covers);
}

// the host's blob callbacks take a void fn; the store's take brs_store_id_fn: the same shape
static int host_to_upload(void *ctx, void (*fn)(void *arg, const brs_id_t *id), void *arg) {
	return brs_store_blobs_to_upload(ctx, fn, arg);
}

static int host_wanted(void *ctx, void (*fn)(void *arg, const brs_id_t *id), void *arg) { return brs_store_blobs_wanted(ctx, fn, arg); }

static int host_blob_path(void *ctx, const brs_id_t *id, brs_buf_t *path) { return store_blob_path(ctx, id, path); }

static int host_uploaded(void *ctx, const brs_id_t *id) { return store_blob_uploaded(ctx, id); }

static int host_downloaded(void *ctx, const brs_id_t *id, const char *path) { return store_blob_downloaded(ctx, id, path); }

static int size_of(void *arg, const struct brs_blob_info_t *b) {
	*(uint64_t *)arg = b->size;
	return BRS_OK;
}

// the plaintext size from the blob's metadata: it bounds the download
static int host_blob_size(void *ctx, const brs_id_t *id, uint64_t *size) { return brs_store_blob_get(ctx, id, size_of, size); }

static int host_temp_path(void *ctx, brs_buf_t *path) { return store_temp_path(ctx, path); }

static int host_state_load(void *ctx, brs_buf_t *out) {
	brs_store_t *s = ctx;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT value FROM meta WHERE key = 'sync_state'", &st));
	int rc = sqlite3_step(st);
	if (rc == SQLITE_ROW)
		rc = brs_buf_append(out, sqlite3_column_blob(st, 0), (size_t)sqlite3_column_bytes(st, 0));
	else
		rc = rc == SQLITE_DONE ? BRS_ERR_NOTFOUND : BRS_ERR_DB;
	sqlite3_reset(st);
	return rc;
}

static int host_state_save(void *ctx, const uint8_t *data, size_t len) {
	brs_store_t *s = ctx;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "INSERT OR REPLACE INTO meta (key, value) VALUES ('sync_state', ?)", &st));
	sqlite3_bind_blob(st, 1, data ? (const void *)data : "", (int)len, SQLITE_STATIC);
	return store_exec_step(s, st);
}

void brs_store_host(brs_store_t *s, struct brs_sync_host_t *out) {
	*out = (struct brs_sync_host_t){
			.ctx			 = s,
			.own_ops		 = host_own_ops,
			.apply			 = host_apply,
			.applied		 = host_applied,
			.own_sent		 = host_own_sent,
			.snapshot_export = host_export,
			.snapshot_import = host_import,
			.blobs_to_upload = host_to_upload,
			.blob_path		 = host_blob_path,
			.blob_uploaded	 = host_uploaded,
			.blobs_wanted	 = host_wanted,
			.blob_downloaded = host_downloaded,
			.blob_size		 = host_blob_size,
			.temp_path		 = host_temp_path,
			.state_load		 = host_state_load,
			.state_save		 = host_state_save,
	};
}
