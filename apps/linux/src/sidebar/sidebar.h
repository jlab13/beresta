#ifndef BERESTA_SIDEBAR_SIDEBAR_H
#define BERESTA_SIDEBAR_SIDEBAR_H

/* =========================================================
 * BerestaSidebar: folders, tags and "Recently Deleted" (docs/ui.md §3)
 *
 * Only the list of sources: the main window puts it into the sidebar column under the header
 * (with the main menu) and above the sync status. Remembers the selected source in the
 * settings ("source"). Its own actions ("sidebar.*": rename-folder, delete-folder) work on the
 * folder of the row they are for.
 *
 * Signals:
 *   source-changed: the user (or a change of the library) selected another source; read it
 *     with beresta_sidebar_get_source()
 *   focus-list: Tab in the sidebar (the window moves the focus to the note list)
 * ========================================================= */

#include <adwaita.h>

#include "core/library.h"

G_BEGIN_DECLS

#define BERESTA_TYPE_SIDEBAR (beresta_sidebar_get_type())
G_DECLARE_FINAL_TYPE(BerestaSidebar, beresta_sidebar, BERESTA, SIDEBAR, AdwBin)

GtkWidget *beresta_sidebar_new(BerestaLibrary *library);
// never NULL: "All Notes" when nothing else
const BerestaSource *beresta_sidebar_get_source(BerestaSidebar *self);
// selects src (if it is there; else "All Notes"); emits source-changed if it changed
void beresta_sidebar_select(BerestaSidebar *self, const BerestaSource *src);
// "New Folder" (Ctrl+Shift+N): makes it, selects it and starts renaming it in place
void beresta_sidebar_new_folder(BerestaSidebar *self);
// Ctrl+1
void beresta_sidebar_focus(BerestaSidebar *self);

G_END_DECLS

#endif // BERESTA_SIDEBAR_SIDEBAR_H
