#ifndef BRS_MD_MD_H
#define BRS_MD_MD_H

#include "md/edit.h"
#include "util/buf.h"
#include "util/id.h"


/* =========================================================
 * Markdown of a note: style spans for the editor and what the core derives from the text
 *
 * Dialect: CommonMark + GFM (pipe tables, task lists, strikethrough, autolinks), plus #tags
 * and attachment links (blob:<32 hex>). Parsed with tree-sitter-markdown (the block grammar,
 * then the inline grammar over the inline nodes). The editor shows the source with its markers
 * (level "a" of docs/design.md): spans say how each range looks, the text itself never
 * changes here.
 *
 * All positions are code point offsets into the text given to brs_md_parse(), [start, end).
 * Block spans (headings, code blocks, quotes, tables, ...) end at the end of their last line,
 * without the line break. Every syntax character is in a MARKER span; the kinds that are all
 * syntax (LIST_MARKER, TASK, TABLE_DELIM, THEMATIC_BREAK) hold a MARKER of the same range, so a
 * UI that only dims markers dims them all.
 *
 * Tags (design §3): '#' at the start of a line, after white space, after '(' or right after a
 * block marker ("> #a", "|#a|"); then letters (any Unicode letter), digits, '_', '-', '/' (and
 * combining marks); at least one letter; a trailing '/' or '-' is not part of the tag. Never in
 * code, HTML, link destinations or URLs. "# x" is a heading, "##x" no tag.
 *
 * One brs_md_t is used by one thread at a time.
 * ========================================================= */

enum brs_md_kind_t {
	BRS_MD_HEADING = 1,	   // a heading, level 1..6 in level: an ATX line or a setext text and underline
	BRS_MD_MARKER,		   // syntax to dim: # * _ ~ ` > - + 1. [ ] ( ) ! < > | ``` \ "title", info strings, ...
	BRS_MD_EMPHASIS,	   // *x* _x_
	BRS_MD_STRONG,		   // **x** __x__
	BRS_MD_STRIKE,		   // ~~x~~ ~x~
	BRS_MD_CODE,		   // `x` (inline code)
	BRS_MD_CODE_BLOCK,	   // fenced or indented code block (or front matter), the whole block; level 0
	BRS_MD_LINK,		   // the text of a link ([text](url), [text][ref] with ref defined) and autolinks <url>
	BRS_MD_URL,			   // the destination of a link, an image or a definition, and bare http(s):// and www. URLs
	BRS_MD_IMAGE,		   // ![alt](url): the whole image; a blob link is also in brs_md_blobs()
	BRS_MD_QUOTE,		   // a block quote, the whole block
	BRS_MD_LIST_MARKER,	   // - * + 1. 1) of a list item
	BRS_MD_TASK,		   // the checkbox [ ] or [x] of a task item (also of "- [ ]" with no text yet); level 1 if checked
	BRS_MD_TASK_DONE,	   // the text (first paragraph) of a checked task item (shown struck through / dimmed)
	BRS_MD_TABLE,		   // a whole pipe table
	BRS_MD_TABLE_HEADER,   // the header row
	BRS_MD_TABLE_DELIM,	   // the delimiter row |---|:--:|
	BRS_MD_TABLE_CELL,	   // one cell (without its pipes and white space); level = column index, empty cells counted
	BRS_MD_THEMATIC_BREAK, // --- *** ___
	BRS_MD_TAG,			   // #tag, the # included
	BRS_MD_HTML,		   // raw HTML, inline tags and HTML blocks (shown as code)
};

struct brs_md_span_t {
	uint32_t start;
	uint32_t end;
	uint16_t kind;	// enum brs_md_kind_t
	uint16_t level; // heading level, task checked flag, table column; 0 otherwise
};

// a task item checkbox: pos is the code point between the brackets (' ' or 'x'/'X'), so
// toggling is "delete 1 at pos, insert 'x' or ' '"
struct brs_md_task_t {
	uint32_t pos;
	bool checked;
};

typedef struct brs_md_t brs_md_t;

// NULL if out of memory
brs_md_t *brs_md_new(void);
void brs_md_free(brs_md_t *m);

// parse the whole text; the results below stay valid until the next parse (the text is copied,
// the caller may free it). BRS_ERR_INVALID if the text is not valid UTF-8, BRS_ERR_RANGE from
// 4 GiB; after an error the results are empty
int brs_md_parse(brs_md_t *m, const char *utf8, size_t len);
// a parser remembers its last parse and parses the next text as a change of the last one: a note
// that is typed in costs a fraction of a whole parse at each key (the results are the same). One
// that parses unrelated texts in turn (the notes of a sync) turns that off: nothing to gain, and
// the memory of the last one would stay. On by default
void brs_md_set_reuse(brs_md_t *m, bool reuse);

// style spans, sorted by start, then by end descending (outer before inner; of two spans with
// the same range the more general kind first: LIST_MARKER before its MARKER); spans nest or are
// disjoint
const struct brs_md_span_t *brs_md_spans(const brs_md_t *m, size_t *n);
// task checkboxes in text order
const struct brs_md_task_t *brs_md_tasks(const brs_md_t *m, size_t *n);

// The functions below append to out (a NUL follows the title and the plain text, not counted in
// out->len).

// the title: the first line with text, markers and leading/trailing white space stripped,
// at most 200 code points (cut at a code point boundary); empty if the note has no text
int brs_md_title(const brs_md_t *m, brs_buf_t *out);
// the text without markup, for the search index and the snippet in the note list: markers
// dropped, link destinations and blob links dropped, code kept, one space for a line break run
// (and for block markers, pipes and HTML tags)
int brs_md_plain(const brs_md_t *m, brs_buf_t *out);
// tags in text order, as written, without the '#', each followed by a NUL in out; the count
// in *n. Not normalized: the store folds case and normalization; only byte-equal repeats are
// left out
int brs_md_tags(const brs_md_t *m, brs_buf_t *out, size_t *n);
// ids of the blobs the text links to (![..](blob:<hex>), [..](blob:<hex>), <blob:hex> and
// "[ref]: blob:<hex>" definitions), 32 lowercase hex each followed by a NUL, in text order
// without duplicates, the count in *n
int brs_md_blobs(const brs_md_t *m, brs_buf_t *out, size_t *n);

// an attachment link where the editor draws the attachment in place of the text
struct brs_md_blob_ref_t {
	uint32_t start;				 // the whole link: ![alt](blob:<hex>), [text](blob:<hex>), [text][ref] or ![alt][ref]
	uint32_t end;				 // whose definition is a blob, <blob:<hex>>
	char id[BRS_ID_HEX_LEN + 1]; // lowercase hex and a NUL
	bool image;					 // ![...]
};

// the attachment links in text order (by start, an outer link before an image inside it), every
// occurrence; definitions are not links. Valid until the next parse
const struct brs_md_blob_ref_t *brs_md_blob_refs(const brs_md_t *m, size_t *n);


/* =========================================================
 * the formatted view (docs/ui.md §5.1): the text stays the same, its markup is not drawn
 *
 * The parse says which ranges of the text the view hides and what each one is to the text
 * around it. A view hides the union of the ranges (they may nest: the "> " of a quote inside the
 * hidden line break before a closing fence). Not hidden: ordered list numbers, task boxes and
 * thematic breaks (the view draws them), HTML, link reference definitions, attachment links
 * (the view draws the attachment), table pipes (the view draws a grid over them).
 *
 * The functions below edit as the formatted view does: the caret never stands inside hidden
 * text, typed text goes where it continues the formatting of the text before it, and deleting
 * visible text takes markup with it only when nothing of what it formats is left. Positions are
 * code points; results as in md/edit.h.
 * ========================================================= */

enum brs_md_conceal_kind_t {
	BRS_MD_HIDE = 1, // not drawn
	BRS_MD_BULLET,	 // a "*" or "+" list marker and the white space after it: "•" for the marker
	BRS_MD_DASH,	 // a "-" list marker and the white space after it: "–" for the marker
	BRS_MD_BOX,		 // a task box and the white space after it: drawn by the view, laid out as text
	BRS_MD_LINE,	 // not drawn, a whole line with a line break: the line it leaves empty takes no room
};

enum brs_md_conceal_role_t {
	BRS_MD_ROLE_OPEN = 1,	// opens inline formatting (**, `, [, <, the \ of an escape): text typed at it goes before it
	BRS_MD_ROLE_CLOSE,		// closes formatting that typing continues (**, ~~, a closing fence, a setext underline): before it
	BRS_MD_ROLE_CLOSE_OUT,	// closes formatting that typing does not continue (](url), `, >): after it
	BRS_MD_ROLE_PREFIX,		// a block marker at the start of a line (#, >, a list marker): after it
	BRS_MD_ROLE_BLOCK_OPEN, // an opening fence line with its line break: after it
};

struct brs_md_conceal_t {
	uint32_t start;
	uint32_t end;
	// what the markup formats (not for PREFIX): it goes when all of this is deleted
	uint32_t keep_start;
	uint32_t keep_end;
	uint8_t kind; // enum brs_md_conceal_kind_t
	uint8_t role; // enum brs_md_conceal_role_t
};

// the hidden ranges, sorted by start, then by end descending. Valid until the next parse
const struct brs_md_conceal_t *brs_md_conceal(const brs_md_t *m, size_t *n);

// where text typed at pos goes: pos itself unless it touches hidden text; then the place in that
// hidden run that the roles give (inside bold that ends there, after the markers of a line)
uint32_t brs_md_insert_point(const brs_md_t *m, uint32_t pos);

// replace the visible text of [start, end) with ins (UTF-8, ins_len bytes) in the text of the
// last parse, as typing or deleting in the formatted view. Hidden text in the range stays unless
// what it formats goes entirely; typed text keeps the formatting of the start of the range and
// goes to its insertion point. Lines joined by the deletion take the block markers of the first
// one, unless the range starts at the start of a line (a deleted line takes its markers with it).
// The caret goes after ins. BRS_DONE if nothing changes
int brs_md_type(const brs_md_t *m, uint32_t start, uint32_t end, const char *ins, size_t ins_len, struct brs_md_edit_t *edit,
		brs_buf_t *out);

// Backspace at the caret: at the start of the text of a block whose markers are hidden (a heading,
// a list item, a quote, a code block) the block goes: a nested item moves out a level, anything
// else becomes body text (BRS_OK with the edit). Otherwise BRS_DONE and *pos is where the
// character to delete ends: before the hidden text right before the caret; the UI deletes the
// character (grapheme) before *pos with brs_md_type()
int brs_md_backspace(const brs_md_t *m, uint32_t caret, struct brs_md_edit_t *edit, brs_buf_t *out, uint32_t *pos);

#endif // BRS_MD_MD_H
