#ifndef BERESTA_NOTELIST_NOTE_FORMAT_H
#define BERESTA_NOTELIST_NOTE_FORMAT_H

/* =========================================================
 * what a row of the note list says, and the files of export and import (docs/ui.md §4.1, §4.2,
 * §4.10): pure functions, so the tests check them without a window
 * ========================================================= */

#include <gio/gio.h>

G_BEGIN_DECLS

// the date of a row (§4.2): the time the same day ("14:05", h24 FALSE: "2:05 PM"), "Yesterday",
// the weekday within the six days before, else the short date ("17.12.26"); in local time
char *beresta_note_list_format_date(GDateTime *date, GDateTime *now, gboolean h24);
// whether times read 14:05 (the desktop's clock format, else the locale's)
gboolean beresta_note_list_clock_24h(void);
// "N days left" for a note trashed at trashed_at (ms since 1970): ⌈(trashed_at + 30 days − now) / day⌉, ≥ 0
char *beresta_note_list_format_days_left(gint64 trashed_at, gint64 now);
// Pango markup of a snippet: newlines as spaces, trimmed, the matches of a search
// (U+0002 … U+0003) bold; "No additional text" when there is none
char *beresta_note_list_snippet_markup(const char *snippet);
// the second line of a row: the date in the text's colour, two spaces, the snippet dimmed
char *beresta_note_list_detail_markup(const char *date, const char *snippet);

// "<title>.md" for an exported note: '/' and ':' as '-', at most 100 characters cut at a
// grapheme boundary (and short enough for a file system), "New Note.md" without a title
char *beresta_note_list_file_name(const char *title);
// a name like file_name in dir that is neither there nor in used ("Title 2.md", "Title 3.md", …;
// case ignored); added to used (a set of casefolded names)
char *beresta_note_list_unique_name(GFile *dir, const char *file_name, GHashTable *used);
// the text of an imported file: by its BOM, else UTF-8 if valid, else Windows-1251; "\r\n" as "\n"
char *beresta_note_list_decode_text(const char *data, gsize len);

G_END_DECLS

#endif // BERESTA_NOTELIST_NOTE_FORMAT_H
