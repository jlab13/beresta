#ifndef BRS_STORE_STORE_H
#define BRS_STORE_STORE_H

#include "crdt/text.h"
#include "crypto/crypto.h"
#include "md/md.h"
#include "search/search.h"
#include "sync/sync.h"
#include "util/buf.h"
#include "util/hlc.h"
#include "util/id.h"
#include "util/vv.h"


/* =========================================================
 * the store: the local model of a library (docs/design.md §3–§7)
 *
 * One SQLite database (WAL) holds the op stream of every device (own and remote ops: they are
 * the truth), the state derived from it (notes, folders, blob metadata, LWW registers), the
 * CRDT state of each note as a cache of its text ops, derived data of the text (title, snippet,
 * tags, tasks, blob links) and the search index. Attachments live next to the database:
 * "<db>.blobs/" holds the encrypted files, "<db>.blobs/cache/" decrypted copies, ".../tmp/"
 * downloads in progress.
 *
 * Every local change becomes an op of this device's stream (docs/format.md §1) and is applied
 * at once; remote ops come in through the sync host (brs_store_host()). Last-writer-wins
 * registers compare (hlc, device).
 *
 * A store is used from one thread at a time. Strings in and out are UTF-8; text positions are
 * code points. Pointers handed to callbacks are valid only during the callback.
 * ========================================================= */

typedef struct brs_store_t brs_store_t;

struct brs_store_cfg_t {
	const char *path;		   // the database file, or ":memory:"
	const uint8_t *master_key; // BRS_KEY_BYTES, copied
	// the attachment directory; NULL: "<path>.blobs" for a file database, none for ":memory:"
	// (blob calls then fail with BRS_ERR_STATE)
	const char *blob_dir;
	// the wall clock in ms since the epoch; NULL: brs_wall_ms() (tests inject their own)
	uint64_t (*wall_ms)(void *arg);
	void *clock_arg;
};

// open or create; a new database gets a random device id (brs_device_new). BRS_ERR_VERSION if
// the database was written by a newer version, BRS_ERR_CRYPTO if it was made with another
// master key (a keyed check value is kept in it)
int brs_store_open(const struct brs_store_cfg_t *cfg, brs_store_t **out);
// flushes open documents (brs_store_flush) and closes them
void brs_store_close(brs_store_t *s);

uint64_t brs_store_device(const brs_store_t *s);
// the version vector of applied ops (own included)
int brs_store_applied(brs_store_t *s, brs_vv_t *out);
// the database handle, for tools and tests (do not write to it)
struct sqlite3 *brs_store_db(brs_store_t *s);

// derived data and CRDT state of open documents are written lazily while the user types: write
// them now. The platform calls it when typing pauses (~1 s) and before going to background
int brs_store_flush(brs_store_t *s);
// how long a note stays in "Recently Deleted" before brs_store_maintain() purges it
#define BRS_STORE_TRASH_DAYS 30

// housekeeping: purge notes that have been in the trash for BRS_STORE_TRASH_DAYS; *purged (may
// be NULL) = how many. Call it now and then (at start, once a day)
int brs_store_maintain(brs_store_t *s, size_t *purged);

// small settings of the layers above (device name, sync configuration): kept in the database,
// not synced. get: BRS_ERR_NOTFOUND if not set
int brs_store_kv_get(brs_store_t *s, const char *key, brs_buf_t *out);
int brs_store_kv_set(brs_store_t *s, const char *key, const void *value, size_t len);


/* =========================================================
 * change notifications
 * ========================================================= */

enum brs_store_obj_t {
	BRS_OBJ_NOTE = 1,  // created, edited, moved, pinned, trashed, restored; its derived data
	BRS_OBJ_NOTE_GONE, // purged
	BRS_OBJ_FOLDER,	   // created, renamed, reordered, deleted, merged, or its note count
					   // changed (zero id: the default folder)
	BRS_OBJ_TAGS,	   // the set of tags or their counts changed (id zero)
	BRS_OBJ_BLOB,	   // added, or its encrypted file arrived
};

struct brs_store_event_t {
	enum brs_store_obj_t obj;
	brs_id_t id;
	bool remote; // in a transaction that applied ops of another device (sync)
};

// called after each committed change, once per object and transaction. The callback may read
// and write the store (not close it): the events of a write it makes are delivered at once,
// before the rest of the first transaction's
typedef void (*brs_store_event_cb)(void *arg, const struct brs_store_event_t *ev);
void brs_store_set_listener(brs_store_t *s, brs_store_event_cb cb, void *arg);


/* =========================================================
 * folders
 *
 * Flat. The default folder ("Notes", named by the UI) has the zero id: it always exists, cannot
 * be renamed, moved or deleted. Two live folders whose names fold equal (brs_norm_fold) are
 * merged: the one with the greater id into the other (docs/design.md §3), and its notes show
 * in the survivor. Locally, creating or renaming to a taken name is refused instead.
 * ========================================================= */

struct brs_folder_info_t {
	brs_id_t id;
	const char *name; // "" for the default folder
	int64_t order;	  // folders are listed by (order, id)
	uint32_t notes;	  // notes in it, not counting the trash
};

typedef int (*brs_store_folder_cb)(void *arg, const struct brs_folder_info_t *f);

// the default folder first, then the live folders by (order, id); cb returning non-zero stops
// (that value is returned)
int brs_store_folders(brs_store_t *s, brs_store_folder_cb cb, void *arg);
// BRS_ERR_CONFLICT if a live folder has this name (folded); BRS_ERR_INVALID for an empty name
// or bad UTF-8. The new folder goes to the end
int brs_store_folder_create(brs_store_t *s, const char *name, brs_id_t *out);
int brs_store_folder_rename(brs_store_t *s, const brs_id_t *id, const char *name);
// put the folder just before the live folder `before` (NULL: at the end)
int brs_store_folder_move(brs_store_t *s, const brs_id_t *id, const brs_id_t *before);
// the folder goes away, its notes to the trash
int brs_store_folder_delete(brs_store_t *s, const brs_id_t *id);


/* =========================================================
 * notes
 * ========================================================= */

struct brs_note_info_t {
	brs_id_t id;
	brs_id_t folder; // the folder it shows in (merges followed); zero: the default folder
	// created and updated as the note shows them: its own, or the dates an import set
	// (brs_store_note_set_dates) until a later edit of its text
	brs_hlc_t created;
	brs_hlc_t updated; // the last change of the content (creation, text); brs_hlc_ms() gives the time
	brs_hlc_t changed; // the last change of any kind (moved, pinned, trashed too)
	bool pinned;
	bool trashed;		 // in "Recently Deleted": trashed itself, or its folder was deleted
	uint64_t trashed_ms; // since when (wall clock ms), 0 if not in the trash
	const char *title;	 // first line with text, markers stripped; "" if empty
	const char *snippet; // plain text after the title, up to 200 code points
	uint32_t tasks_done;
	uint32_t tasks_total;
	const char *tags; // n_tags tags as written, without '#', each followed by a NUL
	size_t n_tags;
	const brs_id_t *blobs; // blobs the text links to, in text order
	size_t n_blobs;
	const brs_id_t *first_image; // the first of them that is an image (mime image/*), or NULL
};

typedef int (*brs_store_note_cb)(void *arg, const struct brs_note_info_t *n);

enum brs_note_sort_t {
	BRS_SORT_UPDATED = 0, // the last content change first
	BRS_SORT_CREATED,	  // the newest first
	BRS_SORT_TITLE,		  // alphabetical: case folded, Ukrainian order (ґ after г, є after е,
						  // і, ї after и), apostrophes ignored, untitled notes last
};

struct brs_note_filter_t {
	bool by_folder;			   // only the notes of folder (zero: the default folder)
	brs_id_t folder;		   //
	const char *tag;		   // only notes with this tag (with or without '#', compared folded)
	bool trash;				   // the notes in "Recently Deleted" instead of the live ones
	bool pinned_first;		   // pinned notes before the others
	enum brs_note_sort_t sort; // then this order (ties by id); BRS_ERR_INVALID if unknown
	size_t limit, offset;	   // limit 0: all
};

// notes in the filter's order; f may be NULL (all live notes, the last updated first)
int brs_store_notes(brs_store_t *s, const struct brs_note_filter_t *f, brs_store_note_cb cb, void *arg);
int brs_store_note_count(brs_store_t *s, const struct brs_note_filter_t *f, size_t *n);
// one note, trashed ones too; BRS_ERR_NOTFOUND if unknown or purged
int brs_store_note_get(brs_store_t *s, const brs_id_t *id, brs_store_note_cb cb, void *arg);
// a new note in folder (NULL or zero: the default folder) with text (may be empty)
int brs_store_note_create(brs_store_t *s, const brs_id_t *folder, const char *text, size_t len, brs_id_t *out);
// the whole text (the open document's if it is open)
int brs_store_note_text(brs_store_t *s, const brs_id_t *id, brs_buf_t *out);
int brs_store_note_move(brs_store_t *s, const brs_id_t *id, const brs_id_t *folder);
int brs_store_note_pin(brs_store_t *s, const brs_id_t *id, bool pinned);
int brs_store_note_trash(brs_store_t *s, const brs_id_t *id);
// out of the trash; into the default folder if its folder is gone
int brs_store_note_restore(brs_store_t *s, const brs_id_t *id);
// the dates it shows (an import, ms since 1970): created for good, updated until a later edit of
// its text (NOTE_SET DATES, last writer wins). BRS_ERR_INVALID unless 0 < created <= updated
// < 2^48, BRS_ERR_NOTFOUND if unknown or purged
int brs_store_note_set_dates(brs_store_t *s, const brs_id_t *id, uint64_t created_ms, uint64_t updated_ms);
// erase now (its id stays as a tombstone); an open document of it stops accepting edits
int brs_store_note_purge(brs_store_t *s, const brs_id_t *id);


/* =========================================================
 * tags and search
 * ========================================================= */

// tags of the live notes, sorted by their folded form; each is shown as first written (in the
// oldest note that has it)
typedef int (*brs_store_tag_cb)(void *arg, const char *tag, uint32_t notes);
int brs_store_tags(brs_store_t *s, brs_store_tag_cb cb, void *arg);

// the query language of src/search/search.h; best hits first, at most limit (0: 50). The trash
// is searched only if with_trash; hit->snippet marks matches with U+0002 ... U+0003
int brs_store_search(brs_store_t *s, const char *query, size_t len, size_t limit, bool with_trash, brs_search_cb cb, void *arg);


/* =========================================================
 * documents: a note open for editing
 *
 * At most one document per note. Local edits are ops of this device; remote ops for the note
 * (sync) change the text too and are reported to the document's listener as deltas, as are
 * the changes made by undo, redo and toggle_task. brs_doc_edit() changes are not reported:
 * the caller made them. The deltas come after the document's text has changed, in order; the
 * positions of each are in the text as the deltas before it left it, so a mirror of the text
 * that applies them one by one ends equal to brs_doc_text(). The listener must not edit or
 * close its document (the deltas after it would not fit): it posts that work for later.
 *
 * Undo and redo take back own edits only; edits of other devices stay. Edits are grouped: a
 * group ends at brs_doc_undo_boundary() or after a pause of 1 s between edits.
 * ========================================================= */

typedef struct brs_doc_t brs_doc_t;

// BRS_ERR_NOTFOUND if the note is unknown or purged, BRS_ERR_BUSY if it is open already
int brs_doc_open(brs_store_t *s, const brs_id_t *note, brs_doc_t **out);
// writes what is pending (brs_doc_flush) and frees the document
void brs_doc_close(brs_doc_t *d);
void brs_doc_note(const brs_doc_t *d, brs_id_t *out);
// remote changes, undo, redo and toggle_task as deltas, in order
void brs_doc_set_listener(brs_doc_t *d, brs_text_change_cb cb, void *arg);

// the text, valid until the next change; *len in bytes (may be NULL); NUL-terminated
const char *brs_doc_text(brs_doc_t *d, size_t *len);
// in code points
size_t brs_doc_length(brs_doc_t *d);

// delete del code points at pos, then insert ins (valid UTF-8, len bytes): one op.
// BRS_ERR_RANGE past the end, BRS_DONE if nothing changes, BRS_ERR_STATE if the note was purged
int brs_doc_edit(brs_doc_t *d, size_t pos, size_t del, const char *ins, size_t len);
// end the current undo group
void brs_doc_undo_boundary(brs_doc_t *d);
bool brs_doc_can_undo(const brs_doc_t *d);
bool brs_doc_can_redo(const brs_doc_t *d);
// take back the last group: BRS_DONE if there is none; *cursor (may be NULL) = where the
// caret goes (after the last change)
int brs_doc_undo(brs_doc_t *d, size_t *cursor);
int brs_doc_redo(brs_doc_t *d, size_t *cursor);

// positions that follow the text (cursor, selection) through remote edits
int brs_doc_anchor(brs_doc_t *d, size_t pos, int8_t assoc, struct brs_text_anchor_t *out);
int brs_doc_anchor_pos(brs_doc_t *d, const struct brs_text_anchor_t *a, size_t *pos);

// Markdown of the current text: style spans and task checkboxes (src/md/md.h), valid until
// the next change
int brs_doc_spans(brs_doc_t *d, const struct brs_md_span_t **spans, size_t *n);
int brs_doc_tasks(brs_doc_t *d, const struct brs_md_task_t **tasks, size_t *n);
// the parse itself (of brs_doc_text()), valid until the next change
int brs_doc_md(brs_doc_t *d, const brs_md_t **md);
// check or uncheck the task whose checkbox "[ ]" covers pos: one undoable edit.
// BRS_ERR_NOTFOUND if there is no checkbox there
int brs_doc_toggle_task(brs_doc_t *d, size_t pos);

// write the derived data (title, snippet, tags, tasks, links, search) and the CRDT state now
int brs_doc_flush(brs_doc_t *d);


/* =========================================================
 * blobs (attachments)
 * ========================================================= */

struct brs_blob_info_t {
	brs_id_t id;
	uint64_t size; // plaintext bytes
	const char *mime;
	const char *name;
	brs_id_t thumb; // zero if none
	uint32_t width, height;
	bool local;	   // the encrypted file is here
	bool uploaded; // it is on the storage (uploaded or downloaded from there)
	bool cached;   // a decrypted copy is in the cache: brs_store_blob_open() returns at once
};

typedef int (*brs_store_blob_cb)(void *arg, const struct brs_blob_info_t *b);
typedef void (*brs_store_id_fn)(void *arg, const brs_id_t *id);

// encrypt the file at path into the blob directory and record it (a BLOB_ADD op); the same
// content twice gives the same id and BRS_DONE. thumb (another blob, may be NULL), width and
// height come from the caller. The note links it with ![name](blob:<hex>) in its text
int brs_store_blob_add(brs_store_t *s, const char *path, const char *mime, const char *name, const brs_id_t *thumb, uint32_t width,
		uint32_t height, brs_id_t *out);
// the same from memory (a thumbnail made by the UI)
int brs_store_blob_add_mem(brs_store_t *s, const void *data, size_t len, const char *mime, const char *name, const brs_id_t *thumb,
		uint32_t width, uint32_t height, brs_id_t *out);
// metadata; BRS_ERR_NOTFOUND if no BLOB_ADD is known
int brs_store_blob_get(brs_store_t *s, const brs_id_t *id, brs_store_blob_cb cb, void *arg);
// the path of the decrypted file, made in the cache on first use (the whole file is decrypted
// then, in this call: a large one is better opened off the main thread, see .cached);
// BRS_ERR_MISSING if the encrypted file has not been downloaded yet
int brs_store_blob_open(brs_store_t *s, const brs_id_t *id, brs_buf_t *path);
// linked from a note (or the thumbnail of one that is) and not here
int brs_store_blobs_wanted(brs_store_t *s, brs_store_id_fn fn, void *arg);
// here and not uploaded yet
int brs_store_blobs_to_upload(brs_store_t *s, brs_store_id_fn fn, void *arg);
// drop the decrypted copies, all of them, or the least recently opened ones until the cache
// holds at most max_bytes. Paths returned before point to nothing then (open files stay
// readable)
int brs_store_blob_cache_clear(brs_store_t *s);
int brs_store_blob_cache_trim(brs_store_t *s, uint64_t max_bytes);


/* =========================================================
 * the op stream and sync
 * ========================================================= */

// the functions the sync engine needs (src/sync/sync.h), ctx = s
void brs_store_host(brs_store_t *s, struct brs_sync_host_t *out);

// the same, callable directly (tests, tools). Own ops after `after`, made durable first (a WAL
// checkpoint when there are new ones): an op that went to the storage is never lost here.
// BRS_ERR_CONFLICT while the stream is forked (brs_store_diverged), or if `after` passes own
// ops this database never handed out nor compared (it came back from a backup and wrote
// before it synced: the storage has other ops under those seqs); the fork is recorded then
int brs_store_own_ops(brs_store_t *s, uint64_t after, brs_op_emit_cb emit, void *arg);
// ops in each device's order, one transaction: BRS_ERR_MISSING if an op does not follow the
// last applied one of its device or its text needs ops not applied yet, BRS_ERR_CORRUPT /
// BRS_ERR_VERSION for an op that cannot be read; nothing is applied then. Own ops come back
// from the storage too: those this database has are compared byte for byte, the ones after
// them are ops it lost (a restored backup) and are applied like any other device's, so new
// ops take later seqs. BRS_ERR_CONFLICT if the storage has another op under an own seq (the
// database came back from a backup and wrote new ops before it synced), or goes on after own
// ops that were neither handed out nor compared: the stream forked, which is recorded
// (brs_store_diverged); nothing of the batch is applied
int brs_store_apply(brs_store_t *s, const struct brs_op_t *ops, size_t n);
// snapshots; both BRS_ERR_CONFLICT while the stream is forked. An import that covers own ops
// this database neither handed out nor compared records a fork too
int brs_store_snapshot_export(brs_store_t *s, brs_buf_t *out, brs_vv_t *covers);
int brs_store_snapshot_import(brs_store_t *s, const uint8_t *data, size_t len, const brs_vv_t *covers);

// whether this device's stream forked (kept across restarts until brs_store_rehome). Syncing
// under this device id is refused then: own_ops, apply and snapshots give BRS_ERR_CONFLICT
int brs_store_diverged(brs_store_t *s, bool *diverged);
// leave a forked stream: the own ops from the fork point on (made here only) are taken out,
// a new device id is chosen (*new_device) and they are made again under it, seqs from 1, with
// their stamps; the ops the storage has under the old id then come in like another device's,
// so every edit made here stays. Documents open on notes these ops touched are loaded again
// (their listener hears the whole text as one change, their undo history goes); NOTE events
// for the notes. The sync engine must be made again for the new id. BRS_ERR_STATE if the
// stream has not forked
int brs_store_rehome(brs_store_t *s, uint64_t *new_device);

#endif // BRS_STORE_STORE_H
