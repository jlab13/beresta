#ifndef BERESTA_NOTELIST_NOTE_LIST_H
#define BERESTA_NOTELIST_NOTE_LIST_H

/* =========================================================
 * BerestaNoteList: the list column (docs/ui.md §4): its header (Delete at the start; New Note
 * and the sort menu at the end), the search entry under it and the notes of a source, read from
 * the core a page of 100 at a time.
 *
 * Registers two action groups on itself (app/actions.h): "note" (the selected notes:
 * open-in-window, export, pin, trash, restore, purge) and "list" (sort, copy); the main window
 * routes to them when the focus is not in the editor. Remembers the order in the settings
 * ("sort-order").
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

G_BEGIN_DECLS

#define BERESTA_TYPE_NOTE_LIST (beresta_note_list_get_type())
G_DECLARE_FINAL_TYPE(BerestaNoteList, beresta_note_list, BERESTA, NOTE_LIST, AdwBin)

GtkWidget *beresta_note_list_new(BerestaLibrary *library);
// the header bar of the column: the window packs the sidebar toggle at its start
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

G_END_DECLS

#endif // BERESTA_NOTELIST_NOTE_LIST_H
