#ifndef BERESTA_NOTELIST_NOTE_ROW_H
#define BERESTA_NOTELIST_NOTE_ROW_H

/* =========================================================
 * BerestaNoteRow: a row of the note list (docs/ui.md §4.1)
 *
 *   [pin] Title                    2/5   [thumb]
 *   14:05  the snippet, dimmed …          [ 42 ]
 *   [folder] Work                         [    ]
 *
 * The list fills it in on bind: the date, the third line (a folder, or the days left in the
 * trash; NULL in a folder's list) and the thumbnail are the list's to work out.
 *
 * One widget that draws all of it (no labels or images inside): its height comes from the fonts
 * alone and its texts are shaped only when it is drawn, so the two hundred rows GtkListView keeps
 * cost little until they are on screen.
 * ========================================================= */

#include <gtk/gtk.h>

#include "core/model.h"

G_BEGIN_DECLS

#define BERESTA_TYPE_NOTE_ROW (beresta_note_row_get_type())
G_DECLARE_FINAL_TYPE(BerestaNoteRow, beresta_note_row, BERESTA, NOTE_ROW, GtkWidget)

GtkWidget *beresta_note_row_new(GtkListItem *item);
// the row goes to another list item (NULL: to none, and it forgets its note)
void beresta_note_row_set_item(BerestaNoteRow *self, GtkListItem *item);
// info NULL: no third line
void beresta_note_row_show(BerestaNoteRow *self, BerestaNote *note, const char *date, const char *info, const char *info_icon,
		GdkPaintable *thumbnail);
// the note shown (no reference), NULL before the first bind
BerestaNote *beresta_note_row_get_note(BerestaNoteRow *self);
// the list item the row is the child of
GtkListItem *beresta_note_row_get_item(BerestaNoteRow *self);
// the text the row shows, for the tests: "title|tasks|detail markup|info"
char *beresta_note_row_describe(BerestaNoteRow *self);

G_END_DECLS

#endif // BERESTA_NOTELIST_NOTE_ROW_H
