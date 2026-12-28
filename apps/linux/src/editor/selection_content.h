#ifndef BERESTA_EDITOR_SELECTION_CONTENT_H
#define BERESTA_EDITOR_SELECTION_CONTENT_H

/* =========================================================
 * the selected text of a buffer as clipboard content, the hidden text in it too
 *
 * GTK's own content of a text buffer (copy, cut, the primary selection, a drag) leaves out
 * invisible text: attachment links, and all the markup in the formatted view (docs/ui.md §5.1: copying gives
 * Markdown). This one is read when asked for, as the primary selection changes at every move.
 * ========================================================= */

#include <gtk/gtk.h>

G_BEGIN_DECLS

// the text of the selection, NULL if there is none
char *beresta_selection_text(GtkTextBuffer *buffer);
// content that is the buffer's selection at the time it is read (the buffer is not kept alive)
GdkContentProvider *beresta_selection_content_new(GtkTextBuffer *buffer);

G_END_DECLS

#endif // BERESTA_EDITOR_SELECTION_CONTENT_H
