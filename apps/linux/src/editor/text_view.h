#ifndef BERESTA_EDITOR_TEXT_VIEW_H
#define BERESTA_EDITOR_TEXT_VIEW_H

/* =========================================================
 * BerestaTextView: the text field of a note (docs/ui.md §5.1, §5.2, §5.5, §5.6)
 *
 * A GtkTextView that draws what tags cannot (docs/ui.md §5.1): under the text the background of
 * code blocks, the bar of quotes and the line of rules; over it the circles of checkboxes (their
 * brackets are transparent) and the date of the last edit above the text. Shows the pointing
 * hand over a link while Ctrl is held (also when Ctrl goes down or up with the mouse still and the
 * focus elsewhere in the window). It never edits the text: the editor does.
 * ========================================================= */

#include <gtk/gtk.h>

#include "editor/style.h"

G_BEGIN_DECLS

#define BERESTA_TYPE_TEXT_VIEW (beresta_text_view_get_type())
G_DECLARE_FINAL_TYPE(BerestaTextView, beresta_text_view, BERESTA, TEXT_VIEW, GtkTextView)

GtkWidget *beresta_text_view_new(GtkTextBuffer *buffer);
// the tags it draws by (not owned; NULL before the editor made them)
void beresta_text_view_set_style(BerestaTextView *self, BerestaEditorStyle *style);
// the row above the text ("" for none)
void beresta_text_view_set_date(BerestaTextView *self, const char *date);

// the checkbox whose circle (+3 px around) holds the point (widget coordinates): the offset of its
// "[", or -1
int beresta_text_view_checkbox_at(BerestaTextView *self, double x, double y);
// the address a Ctrl+click at the point (widget coordinates) opens (http, https, mailto), or NULL
char *beresta_text_view_link_at(BerestaTextView *self, double x, double y);
// the address of the link at a character (the text of [text](url) opens its url), or NULL
char *beresta_text_view_link_at_iter(BerestaTextView *self, const GtkTextIter *iter);

G_END_DECLS

#endif // BERESTA_EDITOR_TEXT_VIEW_H
