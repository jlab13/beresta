#ifndef BERESTA_APP_SHORTCUTS_H
#define BERESTA_APP_SHORTCUTS_H

/* =========================================================
 * the Keyboard Shortcuts window (Ctrl+?, docs/ui.md §7.2): the keys of the actions as the app
 * set them (app/application.c), plus the keys of the text that have no action (tables, lists)
 * ========================================================= */

#include <gtk/gtk.h>

void beresta_shortcuts_present(GtkWidget *parent);

#endif // BERESTA_APP_SHORTCUTS_H
