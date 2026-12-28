#ifndef BERESTA_SIDEBAR_SIDEBAR_H
#define BERESTA_SIDEBAR_SIDEBAR_H

/* =========================================================
 * BerestaSidebar: folders, tags and "Recently Deleted" (docs/ui.md §3)
 *
 * Only the list of sources: the main window puts it into the sidebar column under the header
 * (with the main menu) and above the sync status. A GtkListBox (navigation-sidebar) of two
 * collapsible sections, "Folders" (All Notes, the default "Notes", the user's folders, Recently
 * Deleted while it has notes or is selected) and "Tags" (while there are tags), each row with
 * its count. Follows the library's "changed" signal and keeps the selection; remembers the
 * selected source in the settings ("source"). Folders are created, renamed in place, reordered
 * by dragging and deleted here; notes dragged from the list (BERESTA_TYPE_NOTE_IDS) drop onto a
 * folder (moved there, restored first if trashed) or Recently Deleted (trashed).
 *
 * Actions ("sidebar.*", registered on the sidebar): new-folder; rename-folder and delete-folder
 * (s: the folder id, "" the selected folder) work on the folder of the row they are for. Keys of
 * its own shortcut controller (the list's, as text fields need them): Delete, BackSpace (delete
 * the selected folder), F2 (rename it), Tab (focus-list), Shift+F10 and Menu (context menu).
 *
 * Signals:
 *   source-changed: the user (or a change of the library) selected another source; read it
 *     with beresta_sidebar_get_source()
 *   focus-list: Tab in the sidebar (the window moves the focus to the note list)
 * ========================================================= */

#include <adwaita.h>

#include "core/library.h"
#include "core/trash_undo.h"

G_BEGIN_DECLS

#define BERESTA_TYPE_SIDEBAR (beresta_sidebar_get_type())
G_DECLARE_FINAL_TYPE(BerestaSidebar, beresta_sidebar, BERESTA, SIDEBAR, AdwBin)

// selects the source remembered in the settings (All Notes if it is gone)
GtkWidget *beresta_sidebar_new(BerestaLibrary *library);
// what deletes the notes dropped on Recently Deleted and brings them back, by Ctrl+Z here too: the
// window's (alone, the sidebar has its own)
void beresta_sidebar_set_trash_undo(BerestaSidebar *self, BerestaTrashUndo *undo);
// never NULL: "All Notes" when nothing else
const BerestaSource *beresta_sidebar_get_source(BerestaSidebar *self);
// selects src (if it is there; else "All Notes"); emits source-changed if it changed
void beresta_sidebar_select(BerestaSidebar *self, const BerestaSource *src);
// "New Folder" (Ctrl+Shift+N): makes it, selects it and starts renaming it in place (shows the
// sidebar of the AdwOverlaySplitView it is in, so the name can be typed)
void beresta_sidebar_new_folder(BerestaSidebar *self);
// Ctrl+1: the selected row gets the focus
void beresta_sidebar_focus(BerestaSidebar *self);
// the title of a source's row as the sidebar shows it ("Notes" for the default folder, "#tag"),
// NULL if there is no such row
const char *beresta_sidebar_get_title(BerestaSidebar *self, const BerestaSource *src);


/* ==== what the menus and drops do, without their dialogs (tests) ==== */

// a folder named "New Folder" (or "New Folder 2", ...), selected (source-changed), not renamed
char *beresta_sidebar_create_folder(BerestaSidebar *self, GError **error);
// BRS_ERR_CONFLICT: a folder of that name exists
gboolean beresta_sidebar_rename_folder(BerestaSidebar *self, const char *id, const char *name, GError **error);
gboolean beresta_sidebar_delete_folder(BerestaSidebar *self, const char *id, GError **error);
// before NULL: at the end
gboolean beresta_sidebar_move_folder(BerestaSidebar *self, const char *id, const char *before, GError **error);
// notes dropped onto a source: a folder takes them (out of the trash too), Recently Deleted
// trashes them; FALSE when nothing changed (other sources take nothing), with error set when a
// note could not be changed
gboolean beresta_sidebar_drop_notes(BerestaSidebar *self, const char *const *ids, const BerestaSource *on, GError **error);
// reads the library again now (it does by itself on its "changed" signal)
void beresta_sidebar_reload(BerestaSidebar *self);


/* ==== what it shows (tests) ==== */

// BerestaSource of the rows in their order, the section headers left out
GPtrArray *beresta_sidebar_get_sources(BerestaSidebar *self);
// the count a source's row shows (0 is not shown), -1 if there is no such row
int beresta_sidebar_get_count(BerestaSidebar *self, const BerestaSource *src);
// the folder being renamed in place (NULL if none) and its entry
const char *beresta_sidebar_get_renaming(BerestaSidebar *self);
GtkEditable *beresta_sidebar_get_rename_entry(BerestaSidebar *self);
// the list box of the rows (section headers are rows that cannot be selected)
GtkListBox *beresta_sidebar_get_list(BerestaSidebar *self);

G_END_DECLS

#endif // BERESTA_SIDEBAR_SIDEBAR_H
