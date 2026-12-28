#ifndef BERESTA_EDITOR_FIND_BAR_H
#define BERESTA_EDITOR_FIND_BAR_H

/* =========================================================
 * BerestaFindBar: Find and Replace in a note (docs/ui.md §5.13)
 *
 * A GtkSearchBar above the text: the search field, the number of the match, previous and next,
 * and (Find and Replace) a row with the replacement, Replace and Replace All. Matches are
 * highlighted while it is open (GtkSourceSearchContext of the note's buffer); case is ignored,
 * the search wraps around. The search text stays when the bar closes, so Find Next still works
 * (as the shared find string of macOS). A replacement edits the buffer, which the editor sends to
 * the core like typing; replace-begin and replace-end around it let it end the undo group.
 *
 * Signals:
 *   closed: Escape in the bar (the editor gives the text the focus back)
 *   replace-begin, replace-end: around each Replace or Replace All
 * ========================================================= */

#include <gtksourceview/gtksource.h>

G_BEGIN_DECLS

#define BERESTA_TYPE_FIND_BAR (beresta_find_bar_get_type())
G_DECLARE_FINAL_TYPE(BerestaFindBar, beresta_find_bar, BERESTA, FIND_BAR, GtkWidget)

GtkWidget *beresta_find_bar_new(GtkTextView *view);
// shows the bar (with the replace row or not) and puts the focus in its search field
void beresta_find_bar_open(BerestaFindBar *self, gboolean replace);
void beresta_find_bar_close(BerestaFindBar *self);
gboolean beresta_find_bar_is_open(BerestaFindBar *self);
// selects the next (or previous) match from the selection; FALSE if there is none or no search
// text (the editor opens the bar then)
gboolean beresta_find_bar_find(BerestaFindBar *self, gboolean backward);
// Use Selection for Find: the selected text becomes the search text (FALSE: nothing selected)
gboolean beresta_find_bar_use_selection(BerestaFindBar *self);
// replacing is off in a note that cannot be edited
void beresta_find_bar_set_editable(BerestaFindBar *self, gboolean editable);
// the formatted view: the core makes the replacements, from the last match to the first (func NULL:
// the bar edits the buffer itself). FALSE: it could not, no more of them
typedef gboolean (*BerestaReplaceFunc)(gpointer data, int start, int end, const char *with);
void beresta_find_bar_set_replace_func(BerestaFindBar *self, BerestaReplaceFunc func, gpointer data);
// the search text ("" if none)
const char *beresta_find_bar_get_text(BerestaFindBar *self);

G_END_DECLS

#endif // BERESTA_EDITOR_FIND_BAR_H
