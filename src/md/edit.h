#ifndef BRS_MD_EDIT_H
#define BRS_MD_EDIT_H

#include "util/buf.h"


/* =========================================================
 * Markdown editing commands, the same in every UI
 *
 * Pure functions over the text of a note (UTF-8) with positions in code points. Each one works
 * out a single replacement and where the selection goes after it, or returns BRS_DONE when the
 * UI should do what it does anyway (insert the line break, the tab) or there is nothing to do.
 * The UI makes the replacement as an edit of the user and then sets the selection.
 *
 * The block structure is CommonMark's: block quotes, list items with their content column,
 * fenced code, lazy continuation lines. Lines end at LF, CRLF or a lone CR; an inserted line
 * break copies the one of the current line (of the line before it on the last line), LF if the
 * text has none.
 *
 * Results: BRS_OK with *edit set and the inserted text appended to ins (a NUL after it, not
 * counted); BRS_DONE with nothing set; BRS_ERR_INVALID if the text is not UTF-8,
 * BRS_ERR_RANGE for a position past the end or sel_start > sel_end (and for 4 GiB of text),
 * BRS_ERR_NOMEM.
 * ========================================================= */

// replace del code points at pos with the text appended to ins; then select
// [sel_start, sel_end) of the new text (a caret if equal). An edit may change nothing (del 0, no
// text): Tab in a list item that cannot go deeper must not insert a tab either
struct brs_md_edit_t {
	uint32_t pos;
	uint32_t del;
	uint32_t sel_start;
	uint32_t sel_end;
};

enum brs_md_format_t {
	BRS_MD_FORMAT_BOLD = 1, // **x**
	BRS_MD_FORMAT_ITALIC,	// *x*
	BRS_MD_FORMAT_STRIKE,	// ~~x~~
	BRS_MD_FORMAT_CODE,		// `x`
	BRS_MD_FORMAT_HEADING,	// the heading level of the lines: none, #, ##, ###, none again
	BRS_MD_FORMAT_TASK,		// "- [ ] " items
	BRS_MD_FORMAT_BULLET,	// "- " items
	BRS_MD_FORMAT_NUMBERED, // "1. " items
	BRS_MD_FORMAT_QUOTE,	// "> " lines
};

// Return at the caret. In a list item: a new item after it with the text after the caret ("- ",
// "* ", "+ " as written, "1." -> "2." with the same delimiter, a checkbox unchecked; the items
// after it keep their numbers); in a block quote: "> " again; inside a container on a line of
// its own (a continuation line) or an indented line: the same markers and indentation. On an
// item with no text the item ends instead: a nested one becomes the next item of its parent's
// list, a top-level one loses its marker; an empty quote line loses its ">". If the text typed
// there next would continue the paragraph above lazily (and look part of it: struck through
// after a done task), a blank line comes first ("- a\n- " -> "- a\n\n"). In fenced code only
// the container markers and the indentation of the line are kept. BRS_DONE where a plain line
// break is right (a line without containers or indentation, the caret inside the markers)
int brs_md_newline(const char *text, size_t len, uint32_t caret, struct brs_md_edit_t *edit, brs_buf_t *ins);

// Tab / Shift-Tab on the list items of the lines of the selection (the line of sel_start through
// the line of sel_end, not a line the selection only touches at its start); an item with its
// nested blocks and continuation lines. Indent makes an item the last child of the item before
// it, at the column of that item's content (or of its children); outdent makes it the item after
// its parent. An ordered item takes the number after its new previous sibling (1 when it starts
// a list); later items keep theirs. Several items move together: siblings stay siblings.
// BRS_DONE when no line of the selection is in a list item; an empty edit when the items cannot
// move (the first item of a list, a top-level item)
int brs_md_indent(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, struct brs_md_edit_t *edit, brs_buf_t *ins);
int brs_md_outdent(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, struct brs_md_edit_t *edit, brs_buf_t *ins);

// Bold, italic, strike-through, code: wrap the selection (without its white space), on each
// line of it apart, in the markers and select the text inside; unwrap it if every line already
// is, the markers inside the selection or just outside it (also with other markers between:
// toggling bold in "~~**x**~~"). With no selection: the pair with the caret between, or an empty
// pair around the caret removed.
// Heading, task, bullet, numbered, quote: on every line of the selection (blank and code lines
// left out, unless the selection is on one line). Heading: the level of the first line cycles and
// all lines get it. The others: if every line already is one, the marker goes (a bullet's with
// the checkbox of a task; an ordered item keeps its number); otherwise the other lines become one
// (a heading line loses its '#'s, an item its other marker or checkbox, numbers count on from
// the item before). BRS_DONE if there is nothing to change
int brs_md_toggle(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, enum brs_md_format_t format,
		struct brs_md_edit_t *edit, brs_buf_t *ins);

#endif // BRS_MD_EDIT_H
