#ifndef BRS_MD_HTML_H
#define BRS_MD_HTML_H

#include "util/buf.h"


/* =========================================================
 * HTML -> Markdown: rich text pasted from other apps and the bodies of imported notes
 *
 * A pure function over untrusted input (the clipboard, web pages, Apple Notes): a tolerant
 * tokenizer and a stack of open elements (nesting capped, implied ends as browsers have them
 * for p, li, td, tr, headings), no DOM. What it shows becomes Markdown as the macOS app's
 * AppKit path made it: headings h1 "# ", h2 "## ", h3..h6 "### "; b/strong, i/em, s/del,
 * code/tt (and CSS font-weight, font-style, line-through, a monospaced font-family) inline;
 * pre or a line wholly in code a fenced block; links http(s)/mailto; lists at the parent's
 * content column, checkboxes as tasks; blockquote "> "; hr "---"; tables aligned as the table
 * commands align them (brs_md_text_width). Pictures as data: URLs go to the caller and leave a
 * placeholder on a line of their own; scripts, styles, svg and the like are dropped.
 * ========================================================= */

// the most input taken: BRS_ERR_RANGE above
#define BRS_MD_HTML_MAX (64u << 20)

// when it is all plain (BRS_DONE), still give the text: the lines without Markdown, unescaped
#define BRS_MD_HTML_PLAIN 1u

struct brs_md_html_image_t {
	const char *mime;		 // lower case, "image/png"
	const uint8_t *data;	 // decoded bytes
	size_t len;				 // > 0
	const char *placeholder; // the text standing for it in the Markdown, on a line of its own
};

// a non-zero return stops the conversion, which returns it
typedef int (*brs_md_html_image_cb)(void *arg, const struct brs_md_html_image_t *image);

// the Markdown of html appended to out, ending in a line break (no blank lines at either end).
// BRS_DONE if it shows nothing Markdown would (or all its text is code): out unchanged then,
// unless flags has BRS_MD_HTML_PLAIN. images may be NULL: pictures are dropped. Malformed HTML
// is read as browsers would, best effort; bytes that are not UTF-8 become U+FFFD
int brs_md_html(const char *html, size_t len, unsigned flags, brs_md_html_image_cb images, void *arg, brs_buf_t *out);

#endif // BRS_MD_HTML_H
