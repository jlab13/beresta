#ifndef BERESTA_NOTELIST_NOTE_PAGES_H
#define BERESTA_NOTELIST_NOTE_PAGES_H

/* =========================================================
 * BerestaNotePages: the notes of the list as a GListModel of BerestaNote (docs/ui.md §4.5)
 *
 * The notes of a source in an order, or the results of a search (up to 200, best first, read at
 * once). A source's notes are counted with one query and read a page of 100 at a time when an
 * item is asked for; the pages read always run from the top (an item far down reads the pages
 * above it too), so a change can be told against what was shown.
 *
 * reload() reads the list again after changes and tells the view only what differs from the rows
 * read so far: a note that stands where it stood keeps its object (and so its row widget, the
 * scroll anchor and the focus), and if it changed the object takes the new values and
 * "changed-in-place" tells of it; the ones that came, went or moved are spliced out and in where
 * they now are, the rows never read are replaced in one splice at the end.
 *
 * Signals:
 *   changed-in-place (BerestaNote *note): an item of the model shows other values now (no
 *     items-changed for it: the view keeps the row and only has to show it again)
 *   read-failed: the library could not be read (busy, a disk error): reload() left the list as
 *     it was, a new source or search is empty for now; reload() again later
 * ========================================================= */

#include <gio/gio.h>

#include "core/library.h"

G_BEGIN_DECLS

// the size of a page of notes read from the core
#define BERESTA_NOTE_PAGE 100
// the most results a search lists (docs/ui.md §4.4)
#define BERESTA_SEARCH_LIMIT 200

#define BERESTA_TYPE_NOTE_PAGES (beresta_note_pages_get_type())
G_DECLARE_FINAL_TYPE(BerestaNotePages, beresta_note_pages, BERESTA, NOTE_PAGES, GObject)

BerestaNotePages *beresta_note_pages_new(BerestaLibrary *library);

// another source or order: everything is replaced (the view goes back to the top)
void beresta_note_pages_set_source(BerestaNotePages *self, const BerestaSource *src, enum brs_note_order_t order);
// another order (a search keeps its own, the best first)
void beresta_note_pages_set_order(BerestaNotePages *self, enum brs_note_order_t order);
// a search over the whole library instead of the source (NULL or "": the source again), told
// as a change
void beresta_note_pages_set_search(BerestaNotePages *self, const char *query);
// reads the list again after changes of the library
void beresta_note_pages_reload(BerestaNotePages *self);

const BerestaSource *beresta_note_pages_get_source(BerestaNotePages *self);
enum brs_note_order_t beresta_note_pages_get_order(BerestaNotePages *self);
// the query of a search, NULL when the source is listed
const char *beresta_note_pages_get_search(BerestaNotePages *self);

// the note at position (no reference), reading its page if needed; NULL past the end
BerestaNote *beresta_note_pages_peek(BerestaNotePages *self, guint position);
// the position of a note among the rows read, or -1; looks first in the page of hint (where it was)
gint beresta_note_pages_find(BerestaNotePages *self, const char *id, gint hint);
// whether the note (as it is now) belongs to the source's list; FALSE while searching
gboolean beresta_note_pages_includes(BerestaNotePages *self, const BerestaNote *note);
// the position of a note, or -1: find(), then, if it belongs to the list, the pages below the ones
// read until it turns up
gint beresta_note_pages_locate(BerestaNotePages *self, const BerestaNote *note, gint hint);
// how many items have been read (for the tests: pages are read lazily)
guint beresta_note_pages_get_n_read(BerestaNotePages *self);
// whether two notes look the same in a row (title, snippet, dates, pin, tasks, folder, thumbnail)
gboolean beresta_note_pages_same_row(const BerestaNote *a, const BerestaNote *b);

G_END_DECLS

#endif // BERESTA_NOTELIST_NOTE_PAGES_H
