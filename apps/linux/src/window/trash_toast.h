#ifndef BERESTA_WINDOW_TRASH_TOAST_H
#define BERESTA_WINDOW_TRASH_TOAST_H

/* =========================================================
 * the toast after a deletion (docs/ui.md §4.8): "Note deleted" with Undo, over a window's content
 *
 * One at a time, for the latest deletion: it goes when that is undone or there is nothing left of
 * it to undo. Errors of undo and redo are shown here too, for any window that has it.
 * ========================================================= */

#include <adwaita.h>

#include "core/trash_undo.h"

G_BEGIN_DECLS

// an AdwToastOverlay around content; keeps a reference to undo
GtkWidget *beresta_trash_toast_new(BerestaTrashUndo *undo, GtkWidget *content);

G_END_DECLS

#endif // BERESTA_WINDOW_TRASH_TOAST_H
