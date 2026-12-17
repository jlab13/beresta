#ifndef BERESTA_EDITOR_PASTE_H
#define BERESTA_EDITOR_PASTE_H

/* =========================================================
 * what Paste puts into a note (docs/ui.md §5.8), from what the clipboard gave: pure functions,
 * the same rules as the macOS app (Editor/BRSPasteMarkdown.m, BRSEditorViewController.m)
 * ========================================================= */

#include <glib.h>

G_BEGIN_DECLS

// the clipboard's HTML as UTF-8 without a BOM: UTF-16 (a BOM, or the NUL bytes of one without),
// else UTF-8, else Windows-1252. NULL if empty
char *beresta_paste_html_utf8(const guint8 *data, gsize len);

// the text to paste from the clipboard's plain text (NULL if none) and HTML (UTF-8, NULL if
// none), before the table rule: with plain_only (Paste and Match Style) the plain text, or the
// HTML's text if there is none; else the HTML's Markdown (its last line break dropped if the
// plain text has none), or the plain text when the HTML shows nothing Markdown would. Line
// breaks become "\n". NULL: nothing to paste
char *beresta_paste_text(const char *plain, const char *html, gboolean plain_only);

// pasted Markdown that starts or ends with a table gets a blank line between it and the text it
// meets in note (as Insert Table does): a line of text next to a table would be one of its rows.
// start and end: the selection it replaces, in characters
char *beresta_paste_separated_table(const char *md, const char *note, int start, int end);

G_END_DECLS

#endif // BERESTA_EDITOR_PASTE_H
