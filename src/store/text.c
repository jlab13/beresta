#include <stdlib.h>
#include <string.h>

#include "search/norm.h"
#include "store/internal.h"
#include "util/utf8.h"


/* =========================================================
 * the CRDT state of a note
 *
 * note_text holds an encoded state and upto, the greatest ops.n of the text ops in it. The ops
 * table is the truth: loading takes the state and applies the text ops of the note after upto,
 * in the order they were applied here (a causal order). So the state may be written lazily
 * (an open document saves it every few hundred ops), and a state that is missing is rebuilt
 * from all the ops. ops.n is AUTOINCREMENT: numbers are never reused, so upto stays exact.
 *
 * Ops covered by a snapshot never come here: what a snapshot brought is kept as the note's
 * base (note_base, the merge of every snapshot state imported), and a rebuild starts from it.
 * The truth is base + ops.
 * ========================================================= */

// the base of a note (an empty text if no snapshot brought one)
static int base_load(brs_store_t *s, const brs_id_t *note, brs_text_t **out) {
	*out = NULL;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT state FROM note_base WHERE note = ?", &st));
	store_bind_id(st, 1, note);
	int rc = sqlite3_step(st);
	if (rc == SQLITE_ROW)
		rc = brs_text_decode(out, sqlite3_column_blob(st, 0), (size_t)sqlite3_column_bytes(st, 0));
	else if (rc == SQLITE_DONE)
		rc = (*out = brs_text_new()) ? BRS_OK : BRS_ERR_NOMEM;
	else
		rc = store_dberr(s, rc);
	sqlite3_reset(st);
	return rc;
}

int store_text_base_add(brs_store_t *s, const brs_id_t *note, const brs_text_t *t) {
	brs_text_t *base;
	BRS_TRY(base_load(s, note, &base));
	brs_buf_t state = BRS_BUF_INIT;
	int rc			= brs_text_merge(base, t, NULL, NULL);
	if (rc >= 0)
		rc = brs_text_encode(base, &state);
	brs_text_free(base);
	sqlite3_stmt *st;
	if (rc >= 0)
		rc = store_sql(s, "INSERT OR REPLACE INTO note_base (note, state) VALUES (?, ?)", &st);
	if (rc >= 0) {
		store_bind_id(st, 1, note);
		sqlite3_bind_blob(st, 2, state.data ? (const void *)state.data : "", (int)state.len, SQLITE_STATIC);
		rc = store_exec_step(s, st);
	}
	brs_buf_free(&state);
	return rc;
}

static int replay(brs_store_t *s, const brs_id_t *note, brs_text_t *t, int64_t *upto) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT n, data FROM ops WHERE obj = ? AND kind = 2 AND n > ? ORDER BY n", &st));
	store_bind_id(st, 1, note);
	sqlite3_bind_int64(st, 2, *upto);
	int rc;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		struct brs_opdata_t op;
		const int64_t n = sqlite3_column_int64(st, 0);
		rc				= brs_op_decode(&op, sqlite3_column_blob(st, 1), (size_t)sqlite3_column_bytes(st, 1));
		for (size_t i = 0; rc >= 0 && i < op.n_text; i++)
			rc = brs_text_apply(t, op.text[i].data, op.text[i].len, NULL, NULL);
		if (rc < 0) {
			sqlite3_reset(st);
			// what was applied once applies again: anything else is a broken database
			return rc == BRS_ERR_MISSING ? BRS_ERR_CORRUPT : rc;
		}
		*upto = n;
	}
	sqlite3_reset(st);
	return rc == SQLITE_DONE ? BRS_OK : store_dberr(s, rc);
}

int store_text_load(brs_store_t *s, const brs_id_t *note, brs_text_t **out, int64_t *upto) {
	*out  = NULL;
	*upto = 0;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT state, upto FROM note_text WHERE note = ?", &st));
	store_bind_id(st, 1, note);
	int rc		  = sqlite3_step(st);
	brs_text_t *t = NULL;
	if (rc == SQLITE_ROW) {
		rc = brs_text_decode(&t, sqlite3_column_blob(st, 0), (size_t)sqlite3_column_bytes(st, 0));
		if (rc >= 0)
			*upto = sqlite3_column_int64(st, 1);
		else if (rc == BRS_ERR_VERSION || rc == BRS_ERR_CORRUPT) {
			// a state this build cannot read: rebuild it from the base and the ops
			t  = NULL;
			rc = BRS_OK;
		}
	} else
		rc = rc == SQLITE_DONE ? BRS_OK : store_dberr(s, rc);
	sqlite3_reset(st);
	BRS_TRY(rc);
	if (!t)
		BRS_TRY(base_load(s, note, &t));
	if ((rc = replay(s, note, t, upto)) < 0) {
		brs_text_free(t);
		return rc;
	}
	*out = t;
	return BRS_OK;
}

int store_text_rebuild(brs_store_t *s, const brs_id_t *note, brs_text_t **out) {
	brs_text_t *t;
	BRS_TRY(base_load(s, note, &t));
	int64_t upto = 0;
	const int rc = replay(s, note, t, &upto);
	if (rc < 0) {
		brs_text_free(t);
		return rc;
	}
	*out = t;
	return BRS_OK;
}

int store_text_save(brs_store_t *s, const brs_id_t *note, const brs_text_t *t, int64_t upto) {
	brs_buf_t state = BRS_BUF_INIT;
	int rc			= brs_text_encode(t, &state);
	sqlite3_stmt *st;
	if (rc >= 0)
		rc = store_sql(s, "INSERT OR REPLACE INTO note_text (note, state, upto) VALUES (?, ?, ?)", &st);
	if (rc >= 0) {
		store_bind_id(st, 1, note);
		sqlite3_bind_blob(st, 2, state.data ? (const void *)state.data : "", (int)state.len, SQLITE_STATIC);
		sqlite3_bind_int64(st, 3, upto);
		rc = store_exec_step(s, st);
	}
	brs_buf_free(&state);
	return rc;
}

int store_txn_text(brs_store_t *s, const brs_id_t *note, struct store_text_t **out) {
	for (size_t i = 0; i < s->n_texts; i++)
		if (brs_id_eq(&s->texts[i].note, note)) {
			*out = &s->texts[i];
			return BRS_OK;
		}
	if (s->n_texts == s->cap_texts) {
		const size_t cap	   = s->cap_texts ? s->cap_texts * 2 : 8;
		struct store_text_t *p = realloc(s->texts, cap * sizeof *p);
		if (!p)
			return BRS_ERR_NOMEM;
		s->texts	 = p;
		s->cap_texts = cap;
	}
	struct store_text_t *x = &s->texts[s->n_texts];
	*x					   = (struct store_text_t){.note = *note};
	BRS_TRY(store_text_load(s, note, &x->t, &x->upto));
	s->n_texts++;
	*out = x;
	return BRS_OK;
}


/* =========================================================
 * derived data
 * ========================================================= */

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// the plain text after the title, at most STORE_SNIPPET_CP code points
static void snippet_of(const brs_buf_t *plain, const brs_buf_t *title, const char **out, size_t *len) {
	const char *p = plain->data ? (const char *)plain->data : "";
	size_t n	  = plain->len;
	while (n && is_space(*p))
		p++, n--;
	if (title->len && n >= title->len && memcmp(p, title->data, title->len) == 0)
		p += title->len, n -= title->len;
	while (n && is_space(*p))
		p++, n--;
	n = brs_utf8_offset(p, n, STORE_SNIPPET_CP);
	while (n && is_space(p[n - 1]))
		n--;
	*out = p;
	*len = n;
}

// the folded tags of a note as stored, NUL-separated, in fold order
static int tags_stored(brs_store_t *s, const brs_id_t *note, brs_buf_t *out) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT fold, tag FROM note_tags WHERE note = ? ORDER BY pos", &st));
	store_bind_id(st, 1, note);
	int rc;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		if ((rc = brs_buf_append(out, sqlite3_column_text(st, 0), (size_t)sqlite3_column_bytes(st, 0))) < 0 ||
				(rc = brs_buf_put_u8(out, 0)) < 0 ||
				(rc = brs_buf_append(out, sqlite3_column_text(st, 1), (size_t)sqlite3_column_bytes(st, 1))) < 0 ||
				(rc = brs_buf_put_u8(out, 0)) < 0)
			break;
	}
	sqlite3_reset(st);
	return rc < 0 ? rc : rc == SQLITE_DONE ? BRS_OK : BRS_ERR_DB;
}

// tags as (fold NUL tag NUL)*, the first spelling of each folded tag in text order
static int tags_parsed(brs_md_t *md, brs_buf_t *out) {
	brs_buf_t raw = BRS_BUF_INIT, fold = BRS_BUF_INIT;
	size_t n;
	int rc			= brs_md_tags(md, &raw, &n);
	const char *tag = (const char *)raw.data;
	for (size_t i = 0; rc >= 0 && i < n; i++) {
		const size_t len = strlen(tag);
		brs_buf_reset(&fold);
		if ((rc = brs_norm_fold(tag, len, &fold)) < 0)
			break;
		// already there (another spelling)?
		bool dup = false;
		for (size_t off = 0; off < out->len && !dup;) {
			const char *f	  = (const char *)out->data + off;
			const size_t flen = strlen(f);
			dup				  = flen == fold.len && memcmp(f, fold.data, flen) == 0;
			off += flen + 1;
			off += strlen((const char *)out->data + off) + 1;
		}
		if (!dup && ((rc = brs_buf_append(out, fold.data, fold.len)) < 0 || (rc = brs_buf_put_u8(out, 0)) < 0 ||
							(rc = brs_buf_append(out, tag, len)) < 0 || (rc = brs_buf_put_u8(out, 0)) < 0))
			break;
		tag += len + 1;
	}
	brs_buf_free(&raw);
	brs_buf_free(&fold);
	return rc;
}

static int tags_write(brs_store_t *s, const brs_id_t *note, const brs_buf_t *tags) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "DELETE FROM note_tags WHERE note = ?", &st));
	store_bind_id(st, 1, note);
	BRS_TRY(store_exec_step(s, st));
	int pos = 0;
	for (size_t off = 0; off < tags->len; pos++) {
		const char *fold = (const char *)tags->data + off;
		off += strlen(fold) + 1;
		const char *tag = (const char *)tags->data + off;
		off += strlen(tag) + 1;
		BRS_TRY(store_sql(s, "INSERT INTO note_tags (note, fold, tag, pos) VALUES (?, ?, ?, ?)", &st));
		store_bind_id(st, 1, note);
		store_bind_text(st, 2, fold, strlen(fold));
		store_bind_text(st, 3, tag, strlen(tag));
		sqlite3_bind_int(st, 4, pos);
		BRS_TRY(store_exec_step(s, st));
	}
	return BRS_OK;
}

static int blobs_write(brs_store_t *s, const brs_id_t *note, brs_md_t *md) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "DELETE FROM note_blobs WHERE note = ?", &st));
	store_bind_id(st, 1, note);
	BRS_TRY(store_exec_step(s, st));
	brs_buf_t hex = BRS_BUF_INIT;
	size_t n;
	int rc		  = brs_md_blobs(md, &hex, &n);
	const char *h = (const char *)hex.data;
	for (size_t i = 0; rc >= 0 && i < n; i++, h += strlen(h) + 1) {
		brs_id_t id;
		if (brs_id_from_hex(&id, h) < 0)
			continue;
		if ((rc = store_sql(s, "INSERT OR IGNORE INTO note_blobs (note, blob, pos) VALUES (?, ?, ?)", &st)) < 0)
			break;
		store_bind_id(st, 1, note);
		store_bind_id(st, 2, &id);
		sqlite3_bind_int64(st, 3, (int64_t)i);
		rc = store_exec_step(s, st);
	}
	brs_buf_free(&hex);
	return rc;
}

int store_derive(brs_store_t *s, const brs_id_t *note, const char *text, size_t len, brs_md_t *md, bool parsed) {
	if (!parsed)
		BRS_TRY(brs_md_parse(md, text, len));
	brs_buf_t title = BRS_BUF_INIT, plain = BRS_BUF_INIT, old_tags = BRS_BUF_INIT, new_tags = BRS_BUF_INIT;
	size_t n_tasks, done = 0;
	const struct brs_md_task_t *tasks = brs_md_tasks(md, &n_tasks);
	for (size_t i = 0; i < n_tasks; i++)
		done += tasks[i].checked;
	int rc = brs_md_title(md, &title);
	if (rc >= 0)
		rc = brs_md_plain(md, &plain);
	if (rc >= 0)
		rc = tags_stored(s, note, &old_tags);
	if (rc >= 0)
		rc = tags_parsed(md, &new_tags);

	const char *snip;
	size_t snip_len;
	snippet_of(&plain, &title, &snip, &snip_len);
	sqlite3_stmt *st;
	if (rc >= 0)
		rc = store_sql(s,
				"UPDATE notes SET title = ?1, title_key = brs_title_key(?1), snippet = ?2, tasks_done = ?3, tasks_total = ?4 WHERE id = ?5",
				&st);
	if (rc >= 0) {
		store_bind_text(st, 1, (const char *)title.data, title.len);
		store_bind_text(st, 2, snip, snip_len);
		sqlite3_bind_int64(st, 3, (int64_t)done);
		sqlite3_bind_int64(st, 4, (int64_t)n_tasks);
		store_bind_id(st, 5, note);
		rc = store_exec_step(s, st);
	}
	// the tag list is rewritten only when it changed: the TAGS event says so
	if (rc >= 0 && (old_tags.len != new_tags.len || (old_tags.len && memcmp(old_tags.data, new_tags.data, old_tags.len) != 0))) {
		rc = tags_write(s, note, &new_tags);
		if (rc >= 0)
			rc = store_event(s, BRS_OBJ_TAGS, &(brs_id_t){0});
	}
	if (rc >= 0)
		rc = blobs_write(s, note, md);
	if (rc >= 0)
		rc = brs_search_index(s->db, note, title.data ? (const char *)title.data : "", title.len,
				plain.data ? (const char *)plain.data : "", plain.len);
	if (rc >= 0)
		rc = store_event(s, BRS_OBJ_NOTE, note);
	brs_buf_free(&title);
	brs_buf_free(&plain);
	brs_buf_free(&old_tags);
	brs_buf_free(&new_tags);
	return rc;
}


int store_reindex_all(brs_store_t *s) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT id FROM notes WHERE purged = 0", &st));
	int rc;
	brs_buf_t text = BRS_BUF_INIT;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		brs_id_t id;
		store_col_id(st, 0, &id);
		brs_text_t *t;
		int64_t upto;
		if ((rc = store_text_load(s, &id, &t, &upto)) >= 0) {
			brs_buf_reset(&text);
			rc = brs_text_read(t, &text);
			brs_text_free(t);
			if (rc >= 0)
				rc = brs_buf_cstr(&text);
			if (rc >= 0)
				rc = store_derive(s, &id, (const char *)text.data, text.len, s->md, false);
		}
		// a note whose text cannot be read stays out; the others go in all the same
		if (rc == BRS_ERR_CORRUPT || rc == BRS_ERR_VERSION || rc == BRS_ERR_MISSING || rc == BRS_ERR_INVALID)
			rc = BRS_OK;
		if (rc < 0)
			break;
	}
	sqlite3_reset(st);
	brs_buf_free(&text);
	return rc < 0 ? rc : rc == SQLITE_DONE ? BRS_OK : BRS_ERR_DB;
}


/* =========================================================
 * purge
 * ========================================================= */

int store_note_hide(brs_store_t *s, const brs_id_t *note) {
	static const char *const sql[] = {
			"DELETE FROM note_blobs WHERE note = ?",
			("UPDATE notes SET title = '', title_key = x'ff', snippet = '', tasks_done = 0, tasks_total = 0, in_trash = 2, trash_ms = 0, "
			 "trash_seen_ms = 0 WHERE id = ?"),
	};
	bool tags;
	sqlite3_stmt *st;
	// a note that showed in a folder leaves its count
	BRS_TRY(store_sql(s, "SELECT view_folder FROM notes WHERE id = ? AND in_trash = 0", &st));
	store_bind_id(st, 1, note);
	if (sqlite3_step(st) == SQLITE_ROW) {
		brs_id_t folder;
		store_col_id(st, 0, &folder);
		sqlite3_reset(st);
		BRS_TRY(store_event(s, BRS_OBJ_FOLDER, &folder));
	} else
		sqlite3_reset(st);
	BRS_TRY(store_sql(s, "SELECT 1 FROM note_tags WHERE note = ? LIMIT 1", &st));
	store_bind_id(st, 1, note);
	tags = sqlite3_step(st) == SQLITE_ROW;
	sqlite3_reset(st);
	if (tags) {
		BRS_TRY(store_sql(s, "DELETE FROM note_tags WHERE note = ?", &st));
		store_bind_id(st, 1, note);
		BRS_TRY(store_exec_step(s, st));
		BRS_TRY(store_event(s, BRS_OBJ_TAGS, &(brs_id_t){0}));
	}
	for (size_t i = 0; i < BRS_ARRAY_SIZE(sql); i++) {
		BRS_TRY(store_sql(s, sql[i], &st));
		store_bind_id(st, 1, note);
		BRS_TRY(store_exec_step(s, st));
	}
	BRS_TRY(brs_search_remove(s->db, note));
	// its text stays (a restore may still win over the purge), but nothing is derived from it
	for (size_t i = 0; i < s->n_texts; i++)
		if (brs_id_eq(&s->texts[i].note, note))
			s->texts[i].changed = false;
	return store_event(s, BRS_OBJ_NOTE_GONE, note);
}

int store_note_erase(brs_store_t *s, const brs_id_t *note) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "DELETE FROM note_text WHERE note = ?", &st));
	store_bind_id(st, 1, note);
	BRS_TRY(store_exec_step(s, st));
	BRS_TRY(store_sql(s, "DELETE FROM note_base WHERE note = ?", &st));
	store_bind_id(st, 1, note);
	BRS_TRY(store_exec_step(s, st));
	// the text ops of other devices are not needed any more (the own ones stay: they are the
	// stream this device hands to the sync engine)
	BRS_TRY(store_sql(s, "DELETE FROM ops WHERE obj = ? AND kind = 2 AND device != ?", &st));
	store_bind_id(st, 1, note);
	store_bind_u64(st, 2, s->device);
	BRS_TRY(store_exec_step(s, st));
	BRS_TRY(store_sql(s, "UPDATE notes SET erased = 1 WHERE id = ?", &st));
	store_bind_id(st, 1, note);
	return store_exec_step(s, st);
}
