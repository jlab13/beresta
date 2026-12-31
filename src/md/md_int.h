#ifndef BRS_MD_MD_INT_H
#define BRS_MD_MD_INT_H

#include <tree_sitter/api.h>

#include "md/md.h"


/* =========================================================
 * internals of src/md shared by md.c (API, post-processing), tree.c (the two tree-sitter passes)
 * and scan.c (tags and bare URLs found in the text)
 *
 * The passes collect everything in byte offsets; md.c sorts and cleans the spans up and converts
 * them to code points at the end of brs_md_parse().
 * ========================================================= */

// the most bytes of inline content parsed at once (see parse_inline() in tree.c)
#define MD_INLINE_CHUNK 2048

// a growable array; MD_RESERVE makes room for k more elements
#define MD_VEC(T)                                                                                                                          \
	struct {                                                                                                                               \
		T *v;                                                                                                                              \
		size_t n;                                                                                                                          \
		size_t cap;                                                                                                                        \
	}
#define MD_RESERVE(vec, k) ((vec)->n + (k) <= (vec)->cap ? BRS_OK : md_grow(&(vec)->v, &(vec)->cap, (vec)->n + (k), sizeof(*(vec)->v)))

// pv points to the array pointer of an MD_VEC
int md_grow(void *pv, size_t *cap, size_t need, size_t elem);

// a byte range of the text
struct md_range {
	uint32_t start;
	uint32_t end;
	uint32_t sep; // hidden ranges: the range separates words like white space (block markers, pipes, HTML tags)
};

struct md_ranges {
	struct md_range *v;
	size_t n;
	size_t cap;
};

// a link reference definition: the hash of its normalized label, where it is (the first of equal
// labels wins), the byte offset of the hex of its blob destination or UINT32_MAX
struct md_label {
	uint64_t hash;
	uint32_t pos;
	uint32_t blob;
};

// a style span in bytes while it is collected; seq is the order of creation, so of two spans with
// the same range the outer one (made first, in a pre-order walk) comes first
struct md_raw_span {
	uint32_t start;
	uint32_t end;
	uint16_t kind;
	uint16_t level;
	uint32_t seq;
};

// node symbols of the block grammar
struct md_bsyms {
	TSSymbol inline_;
	TSSymbol paragraph;
	TSSymbol atx_heading;
	TSSymbol atx_marker[6];
	TSSymbol setext_heading;
	TSSymbol setext_u1;
	TSSymbol setext_u2;
	TSSymbol block_quote;
	TSSymbol quote_marker;
	TSSymbol continuation;
	TSSymbol list_item;
	TSSymbol list_marker[5];
	TSSymbol task_on;
	TSSymbol task_off;
	TSSymbol fenced;
	TSSymbol fence_delim;
	TSSymbol info_string;
	TSSymbol indented;
	TSSymbol html_block;
	TSSymbol thematic;
	TSSymbol linkdef;
	TSSymbol link_label;
	TSSymbol link_dest;
	TSSymbol link_title;
	TSSymbol colon;
	TSSymbol table;
	TSSymbol table_header;
	TSSymbol table_row;
	TSSymbol table_delim;
	TSSymbol table_cell;
	TSSymbol pipe;
	TSSymbol minus_meta;
	TSSymbol plus_meta;
	TSSymbol document;
	TSSymbol section;
	TSSymbol list;
};

// node symbols of the inline grammar
struct md_isyms {
	TSSymbol emphasis;
	TSSymbol strong;
	TSSymbol strike;
	TSSymbol emph_delim;
	TSSymbol code_span;
	TSSymbol code_delim;
	TSSymbol inline_link;
	TSSymbol shortcut_link;
	TSSymbol full_ref_link;
	TSSymbol collapsed_ref_link;
	TSSymbol image;
	TSSymbol link_text;
	TSSymbol image_desc;
	TSSymbol link_label;
	TSSymbol link_dest;
	TSSymbol link_title;
	TSSymbol uri_autolink;
	TSSymbol email_autolink;
	TSSymbol html_tag;
	TSSymbol escape;
	TSSymbol hard_break;
	TSSymbol lbracket;
	TSSymbol rbracket;
	TSSymbol lparen;
	TSSymbol rparen;
	TSSymbol bang;
};

// a piece of inline content parsed before (see parse_ranges() in tree.c): its ranges and bytes
// (the key), the tree tree-sitter made of them, and where its first range began then
struct md_piece {
	uint64_t hash;
	uint8_t *key;
	uint32_t key_len;
	uint32_t base;
	TSTree *tree;
};
// the most pieces kept from one parse to the next (a note of that many paragraphs is far beyond
// what one types in)
#define MD_PIECES_MAX 8192

struct brs_md_t {
	TSParser *block;
	TSParser *inl;
	struct md_bsyms bs;
	struct md_isyms is;

	// a copy of the parsed text (NUL-terminated, never NULL), so the derived data can be made later
	brs_buf_t text;

	MD_VEC(struct md_raw_span) raw;
	MD_VEC(struct brs_md_span_t) spans;
	MD_VEC(struct brs_md_task_t) tasks;
	// what plain text and the title leave out, sorted and merged after the walk
	struct md_ranges hidden;
	// where no tag and no bare URL can be: code, HTML, link destinations and URLs; sorted, merged
	struct md_ranges opaque;
	// tag names (without the '#')
	struct md_ranges tags;
	// byte offsets of the 32 hex digits of blob links
	MD_VEC(uint32_t) blobs;
	// attachment links, in bytes until finish() converts them
	MD_VEC(struct brs_md_blob_ref_t) refs;
	// the link reference definitions, sorted by hash, then position
	MD_VEC(struct md_label) labels;
	// the formatted view's hidden ranges in bytes (sorted after the walk), the same in code points
	// for the API, and their union (sorted, merged when they touch)
	MD_VEC(struct brs_md_conceal_t) conceal_b;
	MD_VEC(struct brs_md_conceal_t) conceal;
	struct md_ranges runs;

	// what the last parse left for the next: tree-sitter is nine tenths of a parse, and a note
	// typed in is the note it was a key ago but for a few bytes. The block tree and the text it was
	// made from (the next one is parsed as an edit of it), and the trees of the inline pieces
	// (kept: the last parse's, found by their content through index; made: this parse's)
	bool no_reuse; // brs_md_set_reuse(): nothing is kept
	TSTree *btree;
	brs_buf_t btext;
	MD_VEC(struct md_piece) kept;
	MD_VEC(struct md_piece) made;
	MD_VEC(uint32_t) index;
	brs_buf_t key;

	// scratch
	MD_VEC(uint32_t) bounds;
	MD_VEC(uint32_t) stack;
	MD_VEC(TSRange) ranges;
	MD_VEC(TSRange) chunk;
	MD_VEC(uint32_t) cpidx;
};

// the block pass: block spans, then the inline pass over every inline node
int md_tree_parse(brs_md_t *m);
// forgets what was kept of the last parse
void md_tree_forget(brs_md_t *m);
// sorted, merged copies of hidden and opaque; bounds = every span start and end, sorted
int md_prepare_scan(brs_md_t *m);
// bare URLs, then tags: URL and TAG spans, tag ranges, more opaque ranges
int md_scan(brs_md_t *m);

int md_conceal_push(brs_md_t *m, uint32_t start, uint32_t end, uint8_t kind, uint8_t role, uint32_t keep_start, uint32_t keep_end);
// sorts the hidden ranges, makes their union and the code point copy (cp converts a byte offset)
int md_conceal_finish(brs_md_t *m, uint32_t (*cp)(const brs_md_t *, uint32_t));
int md_raw_push(brs_md_t *m, uint32_t start, uint32_t end, enum brs_md_kind_t kind, uint16_t level);
int md_range_push(struct md_ranges *r, uint32_t start, uint32_t end, uint32_t sep);
// sort ranges by start and merge those that overlap (adjacent ones too if adjacent)
void md_ranges_merge(struct md_ranges *r, bool adjacent);
// whether byte p lies in a hidden range that separates words
bool md_in_sep(const brs_md_t *m, uint32_t p);

#endif // BRS_MD_MD_INT_H
