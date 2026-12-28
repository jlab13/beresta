#ifndef BERESTA_NOTELIST_NOTE_LIST_H
#define BERESTA_NOTELIST_NOTE_LIST_H

/* =========================================================
 * BerestaNoteList: the list column (docs/ui.md §4): its header (Delete at the start; New Note
 * and the sort menu at the end), the search entry under it and the notes of a source, read from
 * the core a page of 100 at a time (notelist/note_pages.h).
 *
 * Registers two action groups on itself (app/actions.h): "note" (the selected notes:
 * open-in-window, export, pin, trash, restore, purge) and "list" (new-note, import-markdown,
 * sort, copy); the main window routes to them when the focus is not in the editor. The context
 * menu of a row has a group of its own ("row": the same for the notes it is about, and
 * move-to). Remembers the order in the settings ("sort-order").
 *
 * Keys of its own (a shortcut controller on the list, so text fields keep theirs): Delete and
 * BackSpace trash (in the trash: delete permanently), Return, KP_Enter and Tab go into the note,
 * Shift+Tab to the sidebar, Ctrl+C copies the notes, Shift+F10 and Menu open the context menu.
 * A double click opens the note in a window of its own.
 *
 * Signals:
 *   selection-changed: the selection changed: read beresta_note_list_get_primary() and
 *     beresta_note_list_get_n_selected()
 *   activate-note: Return, KP_Enter or Tab on the list: the focus goes to the note's text
 *   focus-sidebar: Shift+Tab on the list
 *   note-created (const char *id): New Note made and selected this note: the editor puts the
 *     focus in its text, the caret at the start
 * ========================================================= */

#include <adwaita.h>

#include "core/library.h"
#include "core/trash_undo.h"

G_BEGIN_DECLS

#define BERESTA_TYPE_NOTE_LIST (beresta_note_list_get_type())
G_DECLARE_FINAL_TYPE(BerestaNoteList, beresta_note_list, BERESTA, NOTE_LIST, AdwBin)

GtkWidget *beresta_note_list_new(BerestaLibrary *library);
// what deletes the notes and brings them back, by Ctrl+Z here too: the window's (alone, the list
// has its own)
void beresta_note_list_set_trash_undo(BerestaNoteList *self, BerestaTrashUndo *undo);
// the header bar of the column: the window packs the sidebar toggle at its start (the list
// packs its Delete button after it, once the list is in a window)
AdwHeaderBar *beresta_note_list_get_header(BerestaNoteList *self);
// show a source: clears the search, selects its first note
void beresta_note_list_set_source(BerestaNoteList *self, const BerestaSource *src);
// the note the editor shows: the last one selected (also one that left the list only by its
// text, docs/ui.md §4.6); NULL if none
const char *beresta_note_list_get_primary(BerestaNoteList *self);
guint beresta_note_list_get_n_selected(BerestaNoteList *self);
// "New Note" (Ctrl+N): in the source's folder (a tag's list: "\n#tag "); emits note-created
void beresta_note_list_new_note(BerestaNoteList *self);
// Ctrl+2
void beresta_note_list_focus(BerestaNoteList *self);
// Ctrl+Shift+F
void beresta_note_list_focus_search(BerestaNoteList *self);

/* what the window and the tests may also want */

// selects this note alone and scrolls to it (a note not in the list stays in the editor)
void beresta_note_list_select(BerestaNoteList *self, const char *id);
// reads the list again and selects those of the notes that are in it, the last one primary;
// FALSE: none is
gboolean beresta_note_list_select_listed(BerestaNoteList *self, const char *const *ids);
// inside "selection-changed": the user chose this selection (a click, the arrows), not code (the
// row that took a deleted note's place, a search)
gboolean beresta_note_list_get_picked(BerestaNoteList *self);
// the selected notes, the primary one last (NULL-terminated, never NULL)
char **beresta_note_list_get_selected(BerestaNoteList *self);
// types into the search entry ("" or NULL: the source again)
void beresta_note_list_search(BerestaNoteList *self, const char *query);
// the rows: a GListModel of BerestaNote, and its selection
GListModel *beresta_note_list_get_model(BerestaNoteList *self);
GtkSelectionModel *beresta_note_list_get_selection(BerestaNoteList *self);
// what a drag of these notes carries, and Copy puts on the clipboard (docs/ui.md §4.9): their
// ids (BERESTA_TYPE_NOTE_IDS, for the sidebar's drop targets) and their Markdown as text
GdkContentProvider *beresta_note_list_content(BerestaNoteList *self, const char *const *ids);

G_END_DECLS

#endif // BERESTA_NOTELIST_NOTE_LIST_H
