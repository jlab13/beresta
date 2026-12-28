#ifndef BERESTA_APP_ACTIONS_H
#define BERESTA_APP_ACTIONS_H

/* =========================================================
 * actions: who handles which, and how a key finds its handler
 *
 * The macOS app sends menu actions to the first responder. GTK has no responder chain for keys:
 * an accelerator of gtk_application_set_accels_for_action() looks its action up from the
 * window, not from the focus widget, and wins over the focus widget's own keys (Ctrl+Z, Ctrl+A
 * of GtkTextView); when the action is missing or disabled the key goes on to the focus widget.
 *
 * So every part keeps its actions in a group of its own, registered on its widget with
 * beresta_actions_register() (inserted there, for the buttons and menus inside it, which look
 * actions up from themselves). Each window inserts a router per prefix (BerestaActionRouter):
 * the router forwards to the group of the nearest ancestor of the focus widget that registered
 * that prefix, else to a fallback the window gives. Its actions exist and are enabled only as
 * the target's are, so a key falls through to the focus widget when nobody takes it.
 *
 * Insert action groups in a widget's init, before its children: a child that made its own
 * action muxer earlier keeps looking past a group inserted later (GTK 4.18).
 *
 * Prefixes and their actions (keys: docs/ui.md §6.2, set in app/application.c):
 *
 *   app.     BerestaApplication: quit, preferences, sync-now, show-recovery-key, add-device,
 *            shortcuts, about, open-note (s: a note id: its own window), font-bigger,
 *            font-smaller, font-reset, toggle-markdown (the formatted view, in every window)
 *   win.     a main window: focus-search, focus-folders, focus-list, focus-note,
 *            toggle-sidebar, fullscreen, close
 *   sidebar. the sidebar (fallback: the window's sidebar, so new-folder works from anywhere):
 *            new-folder, rename-folder, delete-folder
 *   list.    the note list (fallback: the window's list): new-note, import-markdown,
 *            sort (s: updated | created | title). Its copy, Delete, Return and Tab are keys of
 *            the list's own shortcut controller: text fields need those keys
 *   note.    the notes an action is about: the editor's note when the focus is in the editor,
 *            else the list's selection (fallback: the list): open-in-window, export, pin,
 *            trash, restore, purge
 *   editor.  the editor with the focus (no fallback: elsewhere its keys go to the focus
 *            widget; but the list and the sidebar register the window's undo and redo of
 *            deletions, core/trash_undo.h, and an empty group on their text fields): undo,
 *            redo, select-all, paste-plain, find, find-replace, find-next, find-previous,
 *            find-selection, attach-file, format-title, format-heading, format-subheading,
 *            format-body, format-monostyle, bold, italic, strikethrough, checklist,
 *            bulleted-list, dashed-list, numbered-list, quote, mark-checked, add-link,
 *            insert-divider, insert-table, table-add-row-above, table-add-row-below,
 *            table-add-column-before, table-add-column-after, table-delete-row,
 *            table-delete-column, table-align, indent, outdent, move-item-up, move-item-down,
 *            focus-list. Registered for the routers on the text view only
 *            (beresta_actions_register_lookup), so the find bar's entry keeps its own Ctrl+Z
 * ========================================================= */

#include <gtk/gtk.h>

// group's actions for the buttons and menus inside owner (inserted there) and for the routers
// of its window (found from the focus widget). Call in owner's init, before adding children
void beresta_actions_register(GtkWidget *owner, const char *prefix, GActionGroup *group);
// only for the routers: the focus inside owner finds group, owner's buttons and menus don't
// (insert the group on an ancestor for them). The editor's text view, so its find bar's entry
// keeps its own undo
void beresta_actions_register_lookup(GtkWidget *owner, const char *prefix, GActionGroup *group);
// the group registered for prefix on widget or its nearest ancestor that has one, else NULL
GActionGroup *beresta_actions_lookup(GtkWidget *widget, const char *prefix);


/* ==== the router ==== */

#define BERESTA_TYPE_ACTION_ROUTER (beresta_action_router_get_type())
G_DECLARE_FINAL_TYPE(BerestaActionRouter, beresta_action_router, BERESTA, ACTION_ROUTER, GObject)

// forwards prefix's actions of window to the focus widget's group (beresta_actions_lookup), or
// to fallback (may be NULL) when the focus has none; inserted on window as prefix
BerestaActionRouter *beresta_action_router_new(GtkWindow *window, const char *prefix, GActionGroup *fallback);
// look the target up again (the focus moved without the window noticing, e.g. a widget was replaced)
void beresta_action_router_update(BerestaActionRouter *self);

#endif // BERESTA_APP_ACTIONS_H
