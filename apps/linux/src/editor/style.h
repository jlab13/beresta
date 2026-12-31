#ifndef BERESTA_EDITOR_STYLE_H
#define BERESTA_EDITOR_STYLE_H

/* =========================================================
 * the look of a note's Markdown (docs/ui.md §5.1): the core's spans as tags of the text view's
 * buffer
 *
 * The base font (the system's document font at the "font-size" setting, line height 1.2) is the
 * text view's own, by CSS, so text typed before its spans come looks plain. Every kind of span is
 * a GtkTextTag of ours ("beresta-style-*"), made in the buffer's tag table in priority order (a
 * later tag's colour wins). A restyle applies only what changed since the last one: the style
 * keeps what it applied to each character and follows the buffer's edits (the editor tells it of
 * every insertion and deletion). Wide glyphs in tables get the letter spacing that makes them a
 * whole number of monospaced cells (the core aligns tables counting them as two).
 *
 * In the formatted view the core's hidden ranges are an invisible tag. GTK lays out every line of
 * the buffer by itself, a hidden line break or not, so of a hidden line with a line break it is
 * always the line's own break that is hidden (the core may name the one before): a line that
 * is invisible with its break takes no room.
 * ========================================================= */

#include <gtk/gtk.h>

#include <beresta/beresta.h>

G_BEGIN_DECLS

// the side margins of the text (docs/ui.md §5.2); blocks and bars are drawn from them
#define BERESTA_EDITOR_MARGIN 24
#define BERESTA_EDITOR_MARGIN_TOP 40

typedef enum {
	// lowest priority first
	BERESTA_STYLE_H1,
	BERESTA_STYLE_H2,
	BERESTA_STYLE_H3,
	BERESTA_STYLE_H4,
	BERESTA_STYLE_H5,
	BERESTA_STYLE_H6,
	BERESTA_STYLE_QUOTE,
	BERESTA_STYLE_TASK_DONE,
	BERESTA_STYLE_LIST_MARKER,
	BERESTA_STYLE_HTML,
	BERESTA_STYLE_LINK, // LINK and URL: [text](url), <url>, bare URLs
	BERESTA_STYLE_HASHTAG,
	BERESTA_STYLE_EMPHASIS,
	BERESTA_STYLE_STRONG,
	BERESTA_STYLE_STRIKE,
	BERESTA_STYLE_CODE,
	BERESTA_STYLE_CODE_BLOCK,
	BERESTA_STYLE_TABLE,
	BERESTA_STYLE_TABLE_HEADER,
	BERESTA_STYLE_MARKER,
	BERESTA_STYLE_TABLE_DELIM,
	BERESTA_STYLE_RULE,
	BERESTA_STYLE_TASK,			// "[ ]": transparent, a ring drawn over it
	BERESTA_STYLE_TASK_CHECKED, // "[x]": transparent, a ticked circle drawn over it
	// the formatted view (docs/ui.md §5.1)
	BERESTA_STYLE_CLEAR,  // laid out, not seen: table pipes, rules, boxes (lines and circles are drawn over them)
	BERESTA_STYLE_BULLET, // a list marker and the white space after it: "•" drawn in its place
	BERESTA_STYLE_DASH,	  // the same with "–"
	// the first and the last line shown of a block of code whose fences are hidden: room above
	// and below, as its sides have (the fence lines gave it while they were seen)
	BERESTA_STYLE_CODE_TOP,
	BERESTA_STYLE_CODE_BOTTOM,
	BERESTA_STYLE_COLLAPSED, // a hidden line that ends the text: next to no height
	BERESTA_STYLE_HIDDEN,	 // not laid out at all
	BERESTA_STYLE_N
} BerestaStyle;

// the colours of the text and of what the text view draws (system colours: docs/ui.md §9.1)
typedef struct {
	GdkRGBA text;
	GdkRGBA secondary;
	GdkRGBA tertiary;
	GdkRGBA separator;
	GdkRGBA accent;	   // links, tags (the accent as a text colour)
	GdkRGBA accent_bg; // a checked box
	GdkRGBA accent_fg; // its tick
	GdkRGBA code_fill; // inline code
	GdkRGBA block_fill;
} BerestaEditorColors;

typedef struct _BerestaEditorStyle BerestaEditorStyle;

// the tags of view's buffer; changed(data) when the fonts or colours changed (restyle the text)
BerestaEditorStyle *beresta_editor_style_new(GtkTextView *view, GCallback changed, gpointer data);
void beresta_editor_style_free(BerestaEditorStyle *self);

// the buffer's edits (all of them, the user's and the core's), so what was applied follows the text
void beresta_editor_style_inserted(BerestaEditorStyle *self, int pos, int n);
void beresta_editor_style_deleted(BerestaEditorStyle *self, int pos, int n);
// the spans of the whole text (code points), sorted as the core gives them, and in the formatted
// view its hidden ranges (none otherwise)
void beresta_editor_style_apply(BerestaEditorStyle *self, const struct brs_span_t *spans, size_t n, const struct brs_concealed_t *hidden,
		size_t hidden_n);
// the formatted view: the markup is hidden (the "formatted-view" setting, for every window)
gboolean beresta_editor_style_formatted(BerestaEditorStyle *self);

GtkTextTag *beresta_editor_style_tag(BerestaEditorStyle *self, BerestaStyle style);
// whether style was applied at the character at offset
gboolean beresta_editor_style_has(BerestaEditorStyle *self, int offset, BerestaStyle style);
const BerestaEditorColors *beresta_editor_style_colors(BerestaEditorStyle *self);
// the base size of the text, in logical pixels (the "font-size" setting)
int beresta_editor_style_font_size(BerestaEditorStyle *self);
// the view's colours may have changed (its CSS did): the tags follow
void beresta_editor_style_check_colors(BerestaEditorStyle *self);

G_END_DECLS

#endif // BERESTA_EDITOR_STYLE_H
