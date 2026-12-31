#ifndef BERESTA_CORE_LIBRARY_H
#define BERESTA_CORE_LIBRARY_H

/* =========================================================
 * BerestaLibrary: the library of notes (brs_lib_t) for the app
 *
 * Lives on the main thread, like every text view (docs/api.md §3). Wraps the list calls of the
 * core into value objects (core/model.h) and turns the core's change events into one "changed"
 * signal per turn of the main loop, before the frame is drawn. The editor and sync use the
 * brs_lib_t handle themselves.
 *
 * Signals:
 *   changed (const BerestaChanges *changes): what changed since the last turn, own or synced
 *   edited: the user typed in a note (sync plans a round ~2 s later)
 *   remote-changes: a step of sync (or anything else not typed in the view) changed open
 *     notes: editors ask for their spans and attachments again
 * ========================================================= */

#include <glib-object.h>

#include <beresta/beresta.h>

#include "core/model.h"

G_BEGIN_DECLS

typedef struct {
	GHashTable *notes;		 // ids (a set) of notes created, changed, moved, pinned, trashed, restored
	GHashTable *gone;		 // notes purged
	GHashTable *folders;	 // folders ("" the default one) created, renamed, moved, deleted, or their counts
	GHashTable *attachments; // attachments that arrived and can be shown
	gboolean tags;			 // the tags or their counts changed
} BerestaChanges;

#define BERESTA_TYPE_LIBRARY (beresta_library_get_type())
G_DECLARE_FINAL_TYPE(BerestaLibrary, beresta_library, BERESTA, LIBRARY, GObject)

// $XDG_DATA_HOME/beresta/library.db (attachments next to it)
char *beresta_library_default_path(void);
// a device name for the other devices: the host name
char *beresta_library_device_name(void);

// creates the database if missing (and its directory)
BerestaLibrary *beresta_library_open(const char *path, const uint8_t key[BRS_KEY_LEN], GError **error);
// the first run: opens (or makes) the library with a key that is not kept yet, and keeps the key
// (core/keyring.h) only once it has opened it. A key that does not open a library already there
// (BRS_ERR_CRYPTO) is not kept: it would be loaded at every start, each ending in an error
BerestaLibrary *beresta_library_open_and_keep_key(const char *path, const uint8_t key[BRS_KEY_LEN], GError **error);
// stops sync, saves open notes and closes; later calls fail with BRS_ERR_STATE
void beresta_library_close(BerestaLibrary *self);

brs_lib_t *beresta_library_get_handle(BerestaLibrary *self);
const char *beresta_library_get_path(BerestaLibrary *self);
// the master key (BRS_KEY_LEN bytes): for the recovery key and pairing
const uint8_t *beresta_library_get_key(BerestaLibrary *self);


/* ==== folders ==== */

// BerestaFolder, the default one first
GPtrArray *beresta_library_folders(BerestaLibrary *self);
char *beresta_library_create_folder(BerestaLibrary *self, const char *name, GError **error);
gboolean beresta_library_rename_folder(BerestaLibrary *self, const char *id, const char *name, GError **error);
// before NULL: at the end
gboolean beresta_library_move_folder(BerestaLibrary *self, const char *id, const char *before, GError **error);
// its notes go to the trash
gboolean beresta_library_delete_folder(BerestaLibrary *self, const char *id, GError **error);


/* ==== notes ==== */

// BerestaNote of a query (NULL: all live notes), limit 0: all
GPtrArray *beresta_library_notes(BerestaLibrary *self, const struct brs_note_query_t *query, guint limit, guint offset);
guint beresta_library_note_count(BerestaLibrary *self, const struct brs_note_query_t *query);
// NULL if unknown or purged
BerestaNote *beresta_library_note(BerestaLibrary *self, const char *id);
// TRUE if a list above (folders, notes, their count, tags, a search) could not be read since
// the last call of this (the database held by another program, a disk error): it came back
// empty, and who read it keeps what it shows and reads again later
gboolean beresta_library_take_read_error(BerestaLibrary *self);
// tests: the lists fail with rc (a brs_err_t; 0: read again)
void beresta_library_fail_reads(BerestaLibrary *self, int rc);
// folder NULL or "": the default one; text may be NULL
char *beresta_library_create_note(BerestaLibrary *self, const char *folder, const char *text, GError **error);
gboolean beresta_library_move_note(BerestaLibrary *self, const char *id, const char *folder, GError **error);
gboolean beresta_library_pin_note(BerestaLibrary *self, const char *id, gboolean pinned, GError **error);
gboolean beresta_library_trash_note(BerestaLibrary *self, const char *id, GError **error);
gboolean beresta_library_restore_note(BerestaLibrary *self, const char *id, GError **error);
gboolean beresta_library_purge_note(BerestaLibrary *self, const char *id, GError **error);
// the whole text as Markdown
char *beresta_library_note_text(BerestaLibrary *self, const char *id, GError **error);


/* ==== tags and search ==== */

// BerestaTag in the core's order
GPtrArray *beresta_library_tags(BerestaLibrary *self);
// BerestaNote, best first; the snippets mark matches with U+0002 ... U+0003
GPtrArray *beresta_library_search(BerestaLibrary *self, const char *query, guint limit);


/* ==== attachments ==== */

BerestaAttachment *beresta_library_attachment(BerestaLibrary *self, const char *id, GError **error);
// the decrypted file (decrypts it now unless cached)
char *beresta_library_open_attachment(BerestaLibrary *self, const char *id, GError **error);


/* ==== housekeeping (docs/api.md §14) ==== */

void beresta_library_flush(BerestaLibrary *self);
// FALSE if it could not be done now (tried again later)
gboolean beresta_library_maintain(BerestaLibrary *self);
void beresta_library_trim_cache(BerestaLibrary *self, guint64 max_bytes);


/* ==== hooks between the editor and sync ==== */

// the user typed in a note: emits "edited"
void beresta_library_note_edited(BerestaLibrary *self);
// remote changes reached open notes (sync calls it after brs_lib_sync_pump): emits "remote-changes"
void beresta_library_remote_changes_applied(BerestaLibrary *self);

G_END_DECLS

#endif // BERESTA_CORE_LIBRARY_H
