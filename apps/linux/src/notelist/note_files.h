#ifndef BERESTA_NOTELIST_NOTE_FILES_H
#define BERESTA_NOTELIST_NOTE_FILES_H

/* =========================================================
 * Markdown files of the note list (docs/ui.md §4.10): export a note to a file, several to a
 * folder, import files as notes. What the dialogs do, without the dialogs
 * ========================================================= */

#include <gio/gio.h>

#include "core/library.h"

G_BEGIN_DECLS

// the note's Markdown as it is, UTF-8, over the file (the save dialog asked)
gboolean beresta_note_list_export_note(BerestaLibrary *library, const char *id, GFile *file, GError **error);
// a file each in dir: "Title.md", "Title 2.md", … never over a file there; the others are
// written even if one fails, the first error is told
gboolean beresta_note_list_export_notes(BerestaLibrary *library, const char *const *ids, GFile *dir, GError **error);
// a new note in folder for each file (GFile) of files, in order; the ids made. Files that fail
// are skipped, the first error is told
GPtrArray *beresta_note_list_import_files(BerestaLibrary *library, GListModel *files, const char *folder, GError **error);

G_END_DECLS

#endif // BERESTA_NOTELIST_NOTE_FILES_H
