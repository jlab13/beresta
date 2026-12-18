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
	BRS_MD_FORMAT_BOLD = 1,	  // **x**
	BRS_MD_FORMAT_ITALIC,	  // *x*
	BRS_MD_FORMAT_STRIKE,	  // ~~x~~
	BRS_MD_FORMAT_CODE,		  // `x`
	BRS_MD_FORMAT_HEADING,	  // the heading level of the lines: none, #, ##, ###, none again
	BRS_MD_FORMAT_TASK,		  // "- [ ] " items
	BRS_MD_FORMAT_BULLET,	  // "* " items (Notes' bulleted list)
	BRS_MD_FORMAT_NUMBERED,	  // "1. " items
	BRS_MD_FORMAT_QUOTE,	  // "> " lines
	BRS_MD_FORMAT_TITLE,	  // the lines become "# " headings (set, not cycled)
	BRS_MD_FORMAT_HEADING2,	  // "## "
	BRS_MD_FORMAT_HEADING3,	  // "### "
	BRS_MD_FORMAT_BODY,		  // plain paragraphs: heading, list and quote markers go
	BRS_MD_FORMAT_CODE_BLOCK, // the lines in a ``` fence, or out of the one they are in
	BRS_MD_FORMAT_DASHED,	  // "- " items (Notes' dashed list)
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
// the item before). BRS_DONE if there is nothing to change.
// Title, heading 2 and 3, body: set the style of the lines (blank ones lose their container
// markers, code lines are left out). Each line loses its list marker (with the checkbox), its
// quote markers and the indentation of its containers, and any other heading level; a heading
// gets its '#'s. A line that has the style already stays as it is (an empty edit). A body line
// that would continue a paragraph in a container lazily, or take the line after it in (a "3."
// item, a "---" that would underline it), gets a blank line between.
// Code block: the lines go into a ``` fence on lines of their own, inside the containers all of
// them are in (longer than any fence among them); lines inside one fenced block come out of it
// instead, its fence lines removed
int brs_md_toggle(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, enum brs_md_format_t format,
		struct brs_md_edit_t *edit, brs_buf_t *ins);

// Shift-Return: a line break that stays in the current list item and block quote without
// starting a new item: the quote markers as the line has them, spaces up to the content column
// of the items. BRS_DONE when the caret's line has no container written on it (a plain line
// break is right) or the caret is inside the markers
int brs_md_line_break(const char *text, size_t len, uint32_t caret, struct brs_md_edit_t *edit, brs_buf_t *ins);

// Control-Command-Up/Down: the list items of the lines of the selection (with their nested blocks
// and continuation lines; the items of one list, the outermost level among them) swap with the
// sibling item before them (or after them, if down). The items take the places they move to:
// the indentation of the place (so the structure stays) and in an ordered list its number as
// written there, each keeping its delimiter; the selection moves with them. BRS_DONE when no line of the selection is in a list item; an
// empty edit when there is no sibling to swap with
int brs_md_move_item(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, bool down, struct brs_md_edit_t *edit,
		brs_buf_t *ins);

// A thematic break "---" on a line of its own: on the caret's line if it is blank, otherwise on
// a line after it; a blank line before it where it would follow a paragraph line (it would make a
// setext heading), and a line after it, at whose start the caret goes. In the containers of the
// caret's line. BRS_DONE in code
int brs_md_insert_rule(const char *text, size_t len, uint32_t caret, struct brs_md_edit_t *edit, brs_buf_t *ins);

// A GFM table placed like the rule: a header row of cols empty cells, the delimiter row and rows
// empty rows, aligned as the table commands write it, the caret in the first header cell.
// BRS_ERR_INVALID for cols 0 or cols or rows over BRS_MD_TABLE_MAX
#define BRS_MD_TABLE_MAX 64
int brs_md_insert_table(const char *text, size_t len, uint32_t caret, unsigned cols, unsigned rows, struct brs_md_edit_t *edit,
		brs_buf_t *ins);

// Table commands in a GFM pipe table (the one the line of sel_start is in; BRS_DONE outside one).
// All but LINE_BREAK and SELECT rewrite the table aligned: "| a   | bb |", a space inside each
// pipe, the cells padded to the display width of their column (a wide character 2), the
// delimiter cells dashes to it (3 at least) with their colons. The containers of each line are
// kept; a row with fewer cells gets empty ones, the cells past the header's stay. The edit is the
// difference to the old text, so unmoved rows are not written again. A caret going to a cell goes
// to the end of its content. The delimiter row counts as the header row
enum brs_md_table_op_t {
	BRS_MD_TABLE_NEXT_CELL = 1,	   // the cell after it; past the last of a row the first of the next, a new row after the last
	BRS_MD_TABLE_PREV_CELL,		   // the cell before it, the last of the row above; an empty edit in the first header cell
	BRS_MD_TABLE_ROW_DOWN,		   // the same column a row down, a new row after the last
	BRS_MD_TABLE_ROW_UP,		   // the same column a row up; from the header out to the line before the table (a new one if
								   // the table starts the text or follows a line that is not blank)
	BRS_MD_TABLE_LINE_BREAK,	   // "<br>" for the selection in the caret's cell (a cell is one line); an empty edit in the delimiter row
	BRS_MD_TABLE_ADD_ROW_ABOVE,	   // an empty row above the caret's (in the header: below it, nothing goes above the header)
	BRS_MD_TABLE_ADD_ROW_BELOW,	   // an empty row below the caret's
	BRS_MD_TABLE_ADD_COLUMN_LEFT,  // an empty column before the caret's ("---")
	BRS_MD_TABLE_ADD_COLUMN_RIGHT, // after it
	BRS_MD_TABLE_DELETE_ROW,	// the caret's row, the caret to the same column of the row after (or before); an empty edit in the header
	BRS_MD_TABLE_DELETE_COLUMN, // the caret's column; the table's only column: the whole table, its containers stay
	BRS_MD_TABLE_SELECT,		// select the content of the caret's cell; if it is selected or empty, the table; BRS_DONE if that is
	BRS_MD_TABLE_ALIGN,			// only align; the selection stays in the content of its cells
};

int brs_md_table(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, enum brs_md_table_op_t op, struct brs_md_edit_t *edit,
		brs_buf_t *ins);

// the columns UTF-8 text takes in a monospaced font, as the table commands count them: a wide
// character (CJK, most emoji) 2, combining marks nothing, a grapheme cluster as one character
uint32_t brs_md_text_width(const char *s, size_t len);

// Add Link: in an inline link already (the caret, or the selection inside "[x](url)"), selects
// its destination and changes nothing; otherwise a selection becomes "[text]()" with the caret in
// the parentheses, an address ("https://...", "mailto:...", "www....") "[](address)" with the
// caret in the brackets; no selection gives "[]()" with the caret in the brackets. BRS_DONE for a
// selection across lines or in code
int brs_md_link(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, struct brs_md_edit_t *edit, brs_buf_t *ins);

#endif // BRS_MD_EDIT_H
