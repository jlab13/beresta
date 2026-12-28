#ifndef BERESTA_EDITOR_EDITOR_VIEW_H
#define BERESTA_EDITOR_EDITOR_VIEW_H

/* =========================================================
 * BerestaEditorView: the editor column of the main window, and the content of a note's own
 * window (docs/ui.md §5): its header (Format, Checklist, Attach File, the note menu) and the
 * text of one note, a mirror of the core's (docs/api.md §8).
 *
 * Registers two action groups on itself (app/actions.h): "editor" (format, tables, find, undo,
 * attachments, ...) and "note" (its note: open-in-window, export, pin, trash, restore, purge).
 *
 * Signals:
 *   focus-list: Ctrl+Return in the text (the main window moves the focus to the list)
 *   note-gone: its note was purged (here or on another device): a note window closes
 *   notify::title: the title of its note changed ("" for none: a window shows "New Note")
 * ========================================================= */

#include <adwaita.h>

#include "core/library.h"
#include "core/trash_undo.h"

G_BEGIN_DECLS

#define BERESTA_TYPE_EDITOR_VIEW (beresta_editor_view_get_type())
G_DECLARE_FINAL_TYPE(BerestaEditorView, beresta_editor_view, BERESTA, EDITOR_VIEW, AdwBin)

typedef enum {
	BERESTA_FOCUS_START,	// a new note: the caret at the start
	BERESTA_FOCUS_FROM_LIST // Return, Tab, Ctrl+3: the end the first time, else where the user left it
} BerestaFocus;

// in_window: the note's own window (no "Open in New Window", no focus-list)
GtkWidget *beresta_editor_view_new(BerestaLibrary *library, gboolean in_window);
AdwHeaderBar *beresta_editor_view_get_header(BerestaEditorView *self);
// what deletes the note and brings it back: the window's (alone, the editor has its own)
void beresta_editor_view_set_trash_undo(BerestaEditorView *self, BerestaTrashUndo *undo);
// show a note (NULL: nothing); a note in the trash is read-only
void beresta_editor_view_set_note(BerestaEditorView *self, const char *id);
const char *beresta_editor_view_get_note(BerestaEditorView *self);
// in place of the text: "N notes selected" (n >= 2)
void beresta_editor_view_show_selection_count(BerestaEditorView *self, guint n);
void beresta_editor_view_focus_text(BerestaEditorView *self, BerestaFocus where);
// the title of its note ("" if none)
const char *beresta_editor_view_get_title(BerestaEditorView *self);

// the text view of the note (for the note window and the tests)
GtkTextView *beresta_editor_view_get_text_view(BerestaEditorView *self);
// a typing key of docs/ui.md §5.4 (Return, Tab and their modifiers, Escape), as the text view's
// key controller hands it over before the text view's own handling: TRUE if taken (the tests
// call it too: GTK 4 cannot make key events)
gboolean beresta_editor_view_key(BerestaEditorView *self, guint keyval, GdkModifierType state);

G_END_DECLS

#endif // BERESTA_EDITOR_EDITOR_VIEW_H
