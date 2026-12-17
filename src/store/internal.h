#ifndef BRS_STORE_INTERNAL_H
#define BRS_STORE_INTERNAL_H

#include <sqlite3.h>

#include "store/op.h"
#include "store/store.h"


/* =========================================================
 * what the files of src/store share (not for other modules)
 * ========================================================= */

#define STORE_SCHEMA_VERSION 3
#define STORE_DAY_MS (24ull * 3600 * 1000)
// a pause between edits that ends an undo group
#define STORE_UNDO_PAUSE_MS 1000
// derived data of an open document: at once after each edit of a note shorter than this (code
// points; parsing it takes ~2 ms), else at brs_store_flush() when typing pauses, and at most
// this often while the typing goes on (a 100 KB note takes ~30 ms to parse, ~34 ms with the
// SQLite and FTS writes, measured on an M-series Mac in a release build)
#define STORE_DERIVE_SMALL 4096
#define STORE_DERIVE_MS 5000
// the CRDT state of an open document is written after this many own ops (on load, the ops
// after the stored state are replayed)
#define STORE_SAVE_OPS 256
// undo groups kept per document
#define STORE_UNDO_MAX 200
#define STORE_SNIPPET_CP 200
#define STORE_STMT_MAX 96

struct store_stmt_t {
	const char *sql;
	sqlite3_stmt *st;
};

// the text of a note loaded by a transaction (remote ops, snapshot import, a new note):
// saved, derived and handed to the open document when the transaction commits
struct store_text_t {
	brs_id_t note;
	brs_text_t *t;
	int64_t upto; // the greatest ops.n of the text ops it holds
	bool changed;
};

struct brs_store_t {
	sqlite3 *db;
	uint8_t key[BRS_KEY_BYTES];
	uint64_t device;
	struct brs_clock_t clock;
	brs_hlc_t clock_saved;
	brs_vv_t vv;	  // applied ops
	uint64_t durable; // own ops up to this seq are on disk (brs_store_own_ops)
	// own ops up to own_sent went to the sync engine or matched the storage's (meta own_sent):
	// the storage can have no other op under those seqs. own_sent_saved: as in meta
	uint64_t own_sent, own_sent_saved;
	uint64_t diverged;	 // the first own seq the storage has another op for (meta diverged), or 0
	uint64_t diverge_at; // found by a transaction, which is rolled back: saved after it
	brs_vv_t vv_begin;	 // at the start of the transaction, restored on rollback
	uint64_t (*wall_ms)(void *arg);
	void *clock_arg;
	char *blob_dir; // NULL without one
	char *cache_dir;
	char *tmp_dir;

	brs_store_event_cb listener;
	void *listener_arg;
	brs_doc_t *docs; // open documents
	brs_md_t *md;	 // parser for notes without a document

	struct store_stmt_t stmts[STORE_STMT_MAX];
	size_t n_stmts;

	// the transaction
	int depth;
	bool failed;
	bool remote;		  // it applies ops of other devices
	bool folders_changed; // folder names, deletions or merges changed
	struct brs_store_event_t *events;
	size_t n_events, cap_events;
	struct store_text_t *texts;
	size_t n_texts, cap_texts;
};


/* ==== db.c: statements, transactions, meta ==== */

// a cached prepared statement for sql (a string literal: its address is the key), reset
int store_sql(brs_store_t *s, const char *sql, sqlite3_stmt **out);
// SQLite result code to ours
int store_dberr(brs_store_t *s, int rc);
// sqlite3_step() of a statement that returns no rows
int store_exec_step(brs_store_t *s, sqlite3_stmt *st);
int store_exec(brs_store_t *s, const char *sql);

static inline int store_bind_id(sqlite3_stmt *st, int i, const brs_id_t *id) {
	return sqlite3_bind_blob(st, i, id->b, sizeof id->b, SQLITE_STATIC) == SQLITE_OK ? BRS_OK : BRS_ERR_DB;
}
static inline int store_bind_u64(sqlite3_stmt *st, int i, uint64_t v) {
	return sqlite3_bind_int64(st, i, (sqlite3_int64)v) == SQLITE_OK ? BRS_OK : BRS_ERR_DB;
}
static inline int store_bind_text(sqlite3_stmt *st, int i, const char *s, size_t len) {
	return sqlite3_bind_text(st, i, s ? s : "", (int)len, SQLITE_STATIC) == SQLITE_OK ? BRS_OK : BRS_ERR_DB;
}
static inline uint64_t store_col_u64(sqlite3_stmt *st, int i) { return (uint64_t)sqlite3_column_int64(st, i); }
// a 16-byte id column; zero if NULL or of another size
void store_col_id(sqlite3_stmt *st, int i, brs_id_t *id);

uint64_t store_now_ms(brs_store_t *s);
static inline uint64_t store_next_seq(const brs_store_t *s) { return brs_vv_get(&s->vv, s->device) + 1; }

// transactions nest; the outermost commits. store_txn_end(s, rc) commits if rc >= 0 and every
// nested part succeeded, else rolls back; returns rc or the commit's error
int store_txn_begin(brs_store_t *s);
int store_txn_end(brs_store_t *s, int rc);
// note an object changed, for the listener after the commit
int store_event(brs_store_t *s, enum brs_store_obj_t obj, const brs_id_t *id);

int store_meta_get_int(brs_store_t *s, const char *key, int64_t *v);
int store_meta_set_int(brs_store_t *s, const char *key, int64_t v);

// the own stream forked at seq (the storage has other ops from there on): BRS_ERR_CONFLICT,
// and the point is saved once the transaction is rolled back (store_diverged_save)
int store_diverge(brs_store_t *s, uint64_t seq);
// save a point store_diverge() found; returns rc (BRS_ERR_CONFLICT) or a write error
int store_diverged_save(brs_store_t *s, int rc);
// do the own ops in (from, to] include any (that this database wrote)?
int store_own_ops_in(brs_store_t *s, uint64_t from, uint64_t to, bool *any);
// append an op (checked by the caller: it follows its device's last one) and apply its effects
// like another device's: the text op on the note's text (apply.c)
int store_op_put(brs_store_t *s, const struct brs_op_t *o);


/* ==== apply.c: ops and their effects ==== */

struct store_value_t {
	const brs_id_t *id; // an id value, else
	int64_t num;		// a number, or
	const char *str;	// a string (not NUL-terminated)
	size_t len;
};

// stamp op with the next hlc, append it to the own stream as [seq, seq + span) (seq must be
// store_next_seq()) and apply its effects; text ops are already in the CRDT (the caller made
// them there). *n (may be NULL) = its row in ops
int store_op_local(brs_store_t *s, struct brs_opdata_t *op, uint64_t seq, uint64_t span, int64_t *n);
// last-writer-wins: (hlc, device) after (cur_hlc, cur_dev)
static inline bool store_lww_wins(brs_hlc_t hlc, uint64_t dev, brs_hlc_t cur_hlc, uint64_t cur_dev) {
	return hlc > cur_hlc || (hlc == cur_hlc && dev > cur_dev);
}


// the row of a note / folder, made if missing; *erased: the note is a tombstone for good
// (store_note_erase)
int store_note_ensure(brs_store_t *s, const brs_id_t *note, bool *erased);
// whether a purge is in force (apply.c): hides or shows the note again
int store_note_purge_eval(brs_store_t *s, const brs_id_t *note);
// raise the purge max-register to base (the placement stamp its purge saw); *won if it grew
int store_note_purge_set(brs_store_t *s, const brs_id_t *note, brs_hlc_t base, brs_hlc_t hlc, uint64_t dev, bool *won);
// raise changed (and updated if content) to hlc and work out the dates the note shows from its own
// and the dates register; an event for it if asked (unless it is purged)
int store_note_touch(brs_store_t *s, const brs_id_t *note, brs_hlc_t hlc, bool content, bool event);
// write the dates register (ms) if (hlc, dev) wins over its stamp; the caller then touches the note
int store_note_dates_set(brs_store_t *s, const brs_id_t *note, uint64_t created, uint64_t updated, brs_hlc_t hlc, uint64_t dev, bool *won);
int store_folder_ensure(brs_store_t *s, const brs_id_t *folder, brs_hlc_t created);
// write a register if (hlc, dev) wins over its stamp
int store_note_reg(brs_store_t *s, enum brs_note_field_t field, const brs_id_t *note, const struct store_value_t *v, brs_hlc_t hlc,
		uint64_t dev, bool *won);
int store_folder_reg(brs_store_t *s, enum brs_folder_field_t field, const brs_id_t *folder, const struct store_value_t *v, brs_hlc_t hlc,
		uint64_t dev, bool *won);
// the description of a blob (BLOB_ADD, snapshots, a download without one: hlc 0)
int store_blob_meta(brs_store_t *s, const brs_id_t *id, uint64_t size, const char *mime, size_t mime_len, const char *name, size_t name_len,
		const brs_id_t *thumb, uint32_t width, uint32_t height, brs_hlc_t hlc, uint64_t dev);


// the sort key of a title (db.c); appended to out
int store_title_key(const char *title, size_t len, brs_buf_t *out);

/* ==== text.c: note texts and derived data ==== */

// the CRDT of a note: its stored state and the text ops after it
int store_text_load(brs_store_t *s, const brs_id_t *note, brs_text_t **out, int64_t *upto);
// merge a snapshot's state of a note into its base (text.c)
int store_text_base_add(brs_store_t *s, const brs_id_t *note, const brs_text_t *t);
// the text built from the base and all the note's text ops, not from the saved state (text.c)
int store_text_rebuild(brs_store_t *s, const brs_id_t *note, brs_text_t **out);
int store_text_save(brs_store_t *s, const brs_id_t *note, const brs_text_t *t, int64_t upto);
// the text of a note in this transaction (loaded once)
int store_txn_text(brs_store_t *s, const brs_id_t *note, struct store_text_t **out);
// title, snippet, tags, tasks, blob links and the search entry of a note from its text
int store_derive(brs_store_t *s, const brs_id_t *note, const char *text, size_t len, brs_md_t *md, bool parsed);
// derived data and search entries of every note again (the search index was made anew)
int store_reindex_all(brs_store_t *s);
// a purge in force: the note shows nowhere, its derived data and search entry go; the text stays
int store_note_hide(brs_store_t *s, const brs_id_t *note);
// a grace period after: its text and the text ops of other devices go, the row stays as a
// tombstone that nothing brings back
int store_note_erase(brs_store_t *s, const brs_id_t *note);


/* ==== note.c, folder.c ==== */

// is the note (in)visible: purged, missing
int store_note_state(brs_store_t *s, const brs_id_t *note, bool *exists, bool *purged);
// recompute where a note shows (its folder after merges, the trash) from its fields
int store_note_place(brs_store_t *s, const brs_id_t *note);
// ids of a query's first column (*ids freed by the caller); the statement is reset
int store_collect_ids(brs_store_t *s, sqlite3_stmt *st, brs_id_t **ids, size_t *n);
// the same for every note (after folder deletions or merges)
int store_notes_place_all(brs_store_t *s);
// the folder a note in folder shows in: merges followed, zero if unknown; *deleted if it is
// deleted (then *deleted_ms since when)
int store_folder_resolve(brs_store_t *s, const brs_id_t *folder, brs_id_t *out, bool *deleted, uint64_t *deleted_ms);
// two live folders with the same folded name: write the merge (design §3)
int store_folders_merge_dups(brs_store_t *s);


/* ==== blob.c ==== */

// remove what a crash left in the blob directory
void store_blob_cleanup(brs_store_t *s);
int store_blob_path(brs_store_t *s, const brs_id_t *id, brs_buf_t *path);
int store_blob_uploaded(brs_store_t *s, const brs_id_t *id);
int store_blob_downloaded(brs_store_t *s, const brs_id_t *id, const char *path);
int store_temp_path(brs_store_t *s, brs_buf_t *path);


/* ==== doc.c ==== */

// the open document of a note, or NULL
brs_doc_t *store_doc_find(brs_store_t *s, const brs_id_t *note);
// after a commit that changed the text of the note: bring t into the open document
int store_doc_sync(brs_doc_t *d, const brs_text_t *t, int64_t upto);
// the note was purged
void store_doc_purged(brs_doc_t *d);
// the next store_doc_sync() loads the text from the database instead of merging (its ids
// changed: brs_store_rehome); set false to cancel
void store_doc_reload_due(brs_doc_t *d, bool due);
int store_doc_flush_all(brs_store_t *s);

#endif // BRS_STORE_INTERNAL_H
