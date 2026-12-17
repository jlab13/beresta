#ifndef BERESTA_WINDOW_MAIN_WINDOW_H
#define BERESTA_WINDOW_MAIN_WINDOW_H

/* =========================================================
 * the main window (docs/ui.md §2.1): three columns, the sidebar (AdwOverlaySplitView) and the
 * list with the editor (AdwNavigationSplitView), each an AdwToolbarView with its own header.
 * Narrow, the columns fold: the sidebar over the list (< 860 sp), then the list and the note
 * as pages (< 560 sp). It wires the parts together and routes the actions of the keys to the
 * part that has the focus (app/actions.h). Closing it quits the app.
 * ========================================================= */

#include <adwaita.h>

#include "core/library.h"
#include "sync/sync.h"

G_BEGIN_DECLS

#define BERESTA_TYPE_MAIN_WINDOW (beresta_main_window_get_type())
G_DECLARE_FINAL_TYPE(BerestaMainWindow, beresta_main_window, BERESTA, MAIN_WINDOW, AdwApplicationWindow)

// sync may be NULL (tests)
GtkWidget *beresta_main_window_new(GtkApplication *app, BerestaLibrary *library, BerestaSync *sync);

G_END_DECLS

#endif // BERESTA_WINDOW_MAIN_WINDOW_H
