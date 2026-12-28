#ifndef BERESTA_CORE_TRASH_UNDO_H
#define BERESTA_CORE_TRASH_UNDO_H

/* =========================================================
 * BerestaTrashUndo: undo of deleting notes (docs/ui.md §4.8), BRSTrashUndo of the Apple apps: one
 * per window, shared by its sidebar, list and editor, which delete through it
 *
 * A stack of deletions, a step for each. A step none of whose notes is in the trash any more
 * (recovered or purged by hand or on another device) is forgotten. Typing has the core's undo.
 *
 * Its action group has "undo" and "redo": the parts out of the text register it as their
 * "editor" (app/actions.h), so Ctrl+Z there is for the notes deleted.
 *
 * Signals:
 *   changed: another step is the one to undo, or there is something to redo or no more
 *   trashed: notes went to the trash (deleted, or by redo): the window takes the focus out of the
 *     text, so that the next Ctrl+Z brings them back
 *   restored (GStrv ids): undo brought them back: the window shows them
 *   failed (const GError *error): undo or redo could not change a note
 * ========================================================= */

#include <gio/gio.h>

#include "core/library.h"

G_BEGIN_DECLS

#define BERESTA_TYPE_TRASH_UNDO (beresta_trash_undo_get_type())
G_DECLARE_FINAL_TYPE(BerestaTrashUndo, beresta_trash_undo, BERESTA, TRASH_UNDO, GObject)

BerestaTrashUndo *beresta_trash_undo_new(BerestaLibrary *library);

// one step to undo; notes in the trash already are skipped. FALSE: the first error, the other
// notes are deleted all the same
gboolean beresta_trash_undo_trash(BerestaTrashUndo *self, const char *const *ids, GError **error);

gboolean beresta_trash_undo_can_undo(BerestaTrashUndo *self);
gboolean beresta_trash_undo_can_redo(BerestaTrashUndo *self);
void beresta_trash_undo_undo(BerestaTrashUndo *self);
void beresta_trash_undo_redo(BerestaTrashUndo *self);

// the step undo would take: a number of its own (0: none) and how many notes it brings back
guint beresta_trash_undo_get_step(BerestaTrashUndo *self, guint *n_notes);

GActionGroup *beresta_trash_undo_get_actions(BerestaTrashUndo *self);

G_END_DECLS

#endif // BERESTA_CORE_TRASH_UNDO_H
