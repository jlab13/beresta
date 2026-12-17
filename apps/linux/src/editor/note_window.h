#ifndef BERESTA_EDITOR_NOTE_WINDOW_H
#define BERESTA_EDITOR_NOTE_WINDOW_H

/* =========================================================
 * a note in a window of its own (docs/ui.md §2.4): 560 x 640, the editor's header and text, the
 * title of the note as the window's. One window per note: presenting a note already open
 * brings its window to the front. Closes itself when the note is purged.
 * ========================================================= */

#include <adwaita.h>

#include "core/library.h"

G_BEGIN_DECLS

// the note's window (made if there is none) presented; NULL if the note is gone
GtkWindow *beresta_note_window_present(GtkApplication *app, BerestaLibrary *library, const char *id);
// closes every note window (when the app quits)
void beresta_note_window_close_all(GtkApplication *app);

G_END_DECLS

#endif // BERESTA_EDITOR_NOTE_WINDOW_H
