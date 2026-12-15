#ifndef BRS_MD_MD_H
#define BRS_MD_MD_H

#include "util/buf.h"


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
 * ========================================================= */

enum brs_md_kind_t {
	BRS_MD_HEADING = 1,	   // a heading line, level 1..6 in level (ATX and setext)
	BRS_MD_MARKER,		   // syntax characters to dim: # * _ ~ ` > - + 1. [ ] ( ) | ``` and the like
	BRS_MD_EMPHASIS,	   // *x* _x_
	BRS_MD_STRONG,		   // **x** __x__
	BRS_MD_STRIKE,		   // ~~x~~
	BRS_MD_CODE,		   // `x` (inline code)
	BRS_MD_CODE_BLOCK,	   // fenced or indented code block, the whole block; info string in level = 0
	BRS_MD_LINK,		   // link text of [text](url) and autolinks
	BRS_MD_URL,			   // the destination of a link or an image, and bare URLs
	BRS_MD_IMAGE,		   // ![alt](url): the whole image; a blob link is also in brs_md_blobs()
	BRS_MD_QUOTE,		   // a block quote, the whole block
	BRS_MD_LIST_MARKER,	   // - * + 1. of a list item
	BRS_MD_TASK,		   // the checkbox [ ] or [x] of a task item; level 1 if checked
	BRS_MD_TASK_DONE,	   // the text of a checked task item (shown struck through / dimmed)
	BRS_MD_TABLE,		   // a whole pipe table
	BRS_MD_TABLE_HEADER,   // the header row
	BRS_MD_TABLE_DELIM,	   // the delimiter row |---|:--:|
	BRS_MD_TABLE_CELL,	   // one cell (without its pipes); level = column index
	BRS_MD_THEMATIC_BREAK, // --- *** ___
	BRS_MD_TAG,			   // #tag, the # included
	BRS_MD_HTML,		   // raw HTML (shown as code)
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

brs_md_t *brs_md_new(void);
void brs_md_free(brs_md_t *m);

// parse the whole text (valid UTF-8); the results below stay valid until the next parse
int brs_md_parse(brs_md_t *m, const char *utf8, size_t len);

// style spans, sorted by start, then by end descending (outer before inner); spans nest or
// are disjoint
const struct brs_md_span_t *brs_md_spans(const brs_md_t *m, size_t *n);
// task checkboxes in text order
const struct brs_md_task_t *brs_md_tasks(const brs_md_t *m, size_t *n);
// the title: the first line with text, markers and leading/trailing white space stripped,
// at most 200 code points (cut at a code point boundary); empty if the note has no text
int brs_md_title(const brs_md_t *m, brs_buf_t *out);
// the text without markup, for the search index and the snippet in the note list: markers
// dropped, link destinations and blob links dropped, code kept, one space for a line break run
int brs_md_plain(const brs_md_t *m, brs_buf_t *out);
// tags in text order, as written, without the '#', each followed by a NUL in out; the count
// in *n. Not normalized: the store folds case and normalization
int brs_md_tags(const brs_md_t *m, brs_buf_t *out, size_t *n);
// ids of the blobs the text links to (![..](blob:<hex>) and [..](blob:<hex>)), 32 lowercase hex
// each followed by a NUL, in text order without duplicates, the count in *n
int brs_md_blobs(const brs_md_t *m, brs_buf_t *out, size_t *n);

#endif // BRS_MD_MD_H
