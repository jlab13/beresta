#include <string.h>

#include <utf8proc.h>

#include "md/md_int.h"
#include "util/id.h"
#include "util/utf8.h"


/* =========================================================
 * the two tree-sitter passes
 *
 * tree-sitter-markdown parses in two grammars: the block grammar over the whole text, then the
 * inline grammar over each `inline` node (and table cell) of the block tree, with the node's
 * children (the block continuations: "> " and indentation of the following lines) left out of
 * the included ranges. Both walks are iterative: nesting depth comes from the text.
 * ========================================================= */

struct ctx {
	brs_md_t *m;
	const uint8_t *s;
	uint32_t len;
	TSTreeCursor aux;  // the children of one node; never used by two loops at once
	TSTreeCursor icur; // the walk of an inline tree
	// the inline node that starts at adj_start is parsed up to adj_end (an ATX heading without its
	// closing sequence), or not at all if adj_skip (the "[ ]" of an empty task item)
	bool adj;
	bool adj_skip;
	uint32_t adj_start;
	uint32_t adj_end;
	// the last strikethrough: "~~x~~" parses as two nested ones, shown as one
	uint32_t strike_start;
	uint32_t strike_end;
};

static bool is_ws(uint8_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static uint32_t trim_end(const struct ctx *c, uint32_t a, uint32_t b) {
	while (b > a && is_ws(c->s[b - 1]))
		b--;
	return b;
}

// the text without the line break md_tree_parse() may add for the parser
static uint32_t clip(const struct ctx *c, uint32_t x) { return MIN(x, (uint32_t)c->m->text.len); }

static int span(struct ctx *c, uint32_t a, uint32_t b, enum brs_md_kind_t kind, uint16_t level) {
	return md_raw_push(c->m, clip(c, a), clip(c, b), kind, level);
}

static int hide(struct ctx *c, uint32_t a, uint32_t b, bool sep) { return md_range_push(&c->m->hidden, clip(c, a), clip(c, b), sep); }

static int opaque(struct ctx *c, uint32_t a, uint32_t b) { return md_range_push(&c->m->opaque, clip(c, a), clip(c, b), 0); }

// syntax to dim and to leave out of plain text; sep: it separates words there (block markers)
static int marker(struct ctx *c, uint32_t a, uint32_t b, bool sep) {
	BRS_TRY(span(c, a, b, BRS_MD_MARKER, 0));
	return hide(c, a, b, sep);
}

// a range the formatted view hides (md.h), kept within the text
static int conceal(struct ctx *c, uint32_t a, uint32_t b, enum brs_md_conceal_kind_t kind, enum brs_md_conceal_role_t role, uint32_t ka,
		uint32_t kb) {
	a = clip(c, a);
	b = clip(c, b);
	return a < b ? md_conceal_push(c->m, a, b, (uint8_t)kind, (uint8_t)role, clip(c, ka), clip(c, kb)) : BRS_OK;
}

// past the spaces and tabs at i
static uint32_t skip_blank(const struct ctx *c, uint32_t i) {
	const uint32_t len = clip(c, c->len);
	while (i < len && (c->s[i] == ' ' || c->s[i] == '\t'))
		i++;
	return i;
}

// where the line break before the line of byte i starts (0 on the first line)
static uint32_t break_before(const struct ctx *c, uint32_t i) {
	while (i > 0 && c->s[i - 1] != '\n' && c->s[i - 1] != '\r')
		i--;
	if (i == 0)
		return 0;
	i--;
	if (c->s[i] == '\n' && i > 0 && c->s[i - 1] == '\r')
		i--;
	return i;
}

// the end of the line of byte i, after its line break
static uint32_t line_after(const struct ctx *c, uint32_t i) {
	const uint32_t len = clip(c, c->len);
	while (i < len && c->s[i] != '\n' && c->s[i] != '\r')
		i++;
	if (i < len && c->s[i] == '\r' && i + 1 < len && c->s[i + 1] == '\n')
		i++;
	return MIN(len, i + 1);
}

// the '>' of block quotes in a block quote marker or a block continuation; the formatted view
// hides it with one space after it
static int quote_markers(struct ctx *c, uint32_t a, uint32_t b) {
	for (uint32_t i = a; i < b; i++)
		if (c->s[i] == '>') {
			BRS_TRY(marker(c, i, i + 1, true));
			const uint32_t end = i + 1 < clip(c, c->len) && (c->s[i + 1] == ' ' || c->s[i + 1] == '\t') ? i + 2 : i + 1;
			BRS_TRY(conceal(c, i, end, BRS_MD_HIDE, BRS_MD_ROLE_PREFIX, 0, 0));
		}
	return BRS_OK;
}

// the end of a block without the white space and the block continuations at its end: the
// prefixes of the next line ("> ", indentation) belong to the outer blocks, not to this one
static uint32_t block_end(const struct ctx *c, TSNode n) {
	const uint32_t start = ts_node_start_byte(n);
	uint32_t end		 = ts_node_end_byte(n);
	for (;;) {
		TSNode next = {{0}, NULL, NULL};
		for (uint32_t i = ts_node_child_count(n); i-- > 0;) {
			const TSNode ch	 = ts_node_child(n, i);
			const uint32_t a = ts_node_start_byte(ch), b = ts_node_end_byte(ch);
			if (b < end)
				break; // the block ends with text or a line break after its last child
			if (a == b)
				continue;
			if (ts_node_symbol(ch) == c->m->bs.continuation) {
				end = a;
				continue;
			}
			next = ch;
			break;
		}
		if (ts_node_is_null(next) || !ts_node_is_named(next) || ts_node_symbol(next) == c->m->bs.inline_)
			break;
		n = next;
	}
	return trim_end(c, start, MAX(start, end));
}

static bool ascii_ieq(const uint8_t *s, const char *lit, size_t n) {
	for (size_t i = 0; i < n; i++) {
		uint8_t x = s[i];
		if (x >= 'A' && x <= 'Z')
			x = (uint8_t)(x - 'A' + 'a');
		if (x != (uint8_t)lit[i])
			return false;
	}
	return true;
}

static bool is_hex(uint8_t x) { return (x >= '0' && x <= '9') || (x >= 'a' && x <= 'f') || (x >= 'A' && x <= 'F'); }

// the byte offset of the hex digits if the link destination [a, b) is "blob:" and 32 hex digits,
// maybe in <>; UINT32_MAX if not
static uint32_t blob_hex(const struct ctx *c, uint32_t a, uint32_t b) {
	if (b - a >= 2 && c->s[a] == '<' && c->s[b - 1] == '>') {
		a++;
		b--;
	}
	if (b - a != 5 + BRS_ID_HEX_LEN || !ascii_ieq(c->s + a, "blob:", 5))
		return UINT32_MAX;
	for (uint32_t i = a + 5; i < b; i++)
		if (!is_hex(c->s[i]))
			return UINT32_MAX;
	return a + 5;
}

static int blob_link(struct ctx *c, uint32_t a, uint32_t b) {
	const uint32_t hex = blob_hex(c, a, b);
	if (hex == UINT32_MAX)
		return BRS_OK;
	BRS_TRY(MD_RESERVE(&c->m->blobs, 1));
	c->m->blobs.v[c->m->blobs.n++] = hex;
	return BRS_OK;
}

// an attachment link [a, e) to the blob whose hex starts at byte hex (UINT32_MAX: none)
static int blob_ref(struct ctx *c, uint32_t a, uint32_t e, uint32_t hex, bool image) {
	if (hex == UINT32_MAX)
		return BRS_OK;
	BRS_TRY(MD_RESERVE(&c->m->refs, 1));
	struct brs_md_blob_ref_t *r = &c->m->refs.v[c->m->refs.n++];
	r->start					= a;
	r->end						= e;
	r->image					= image;
	for (uint32_t i = 0; i < BRS_ID_HEX_LEN; i++) {
		const uint8_t x = c->s[hex + i];
		r->id[i]		= (char)(x >= 'A' && x <= 'F' ? x - 'A' + 'a' : x);
	}
	r->id[BRS_ID_HEX_LEN] = 0;
	return BRS_OK;
}


/* =========================================================
 * link reference definitions
 * ========================================================= */

// CommonMark matches labels case-insensitively with white space runs collapsed; a 64-bit hash of
// the normalized label stands for it (a collision only styles a reference as a link)
static uint64_t label_hash(const uint8_t *s, uint32_t a, uint32_t b) {
	const uint64_t prime = 1099511628211ULL;
	uint64_t h			 = 14695981039346656037ULL;
	bool space = false, any = false;
	for (uint32_t i = a; i < b;) {
		uint32_t cp;
		size_t n = brs_utf8_decode(s + i, b - i, &cp);
		if (n == 0) {
			cp = s[i];
			n  = 1;
		}
		i += (uint32_t)n;
		if (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r') {
			space = any;
			continue;
		}
		if (space)
			h = (h ^ ' ') * prime;
		space = false;
		any	  = true;
		cp	  = (uint32_t)utf8proc_tolower((utf8proc_int32_t)cp);
		for (int k = 0; k < 4; k++)
			h = (h ^ (cp >> (8 * k) & 0xff)) * prime;
	}
	return h;
}

static int label_cmp(const void *pa, const void *pb) {
	const struct md_label *a = pa, *b = pb;
	if (a->hash != b->hash)
		return a->hash < b->hash ? -1 : 1;
	return a->pos < b->pos ? -1 : a->pos > b->pos;
}

// the first definition of the label [a, b), or NULL
static const struct md_label *label_find(const struct ctx *c, uint32_t a, uint32_t b) {
	if (a >= b || !c->m->labels.n)
		return NULL;
	const uint64_t h		 = label_hash(c->s, a, b);
	const struct md_label *v = c->m->labels.v;
	size_t lo = 0, hi = c->m->labels.n;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (v[mid].hash < h)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo < c->m->labels.n && v[lo].hash == h ? &v[lo] : NULL;
}

// definitions may follow their use, so they are collected first; they live in container blocks only
static int collect_labels(struct ctx *c, TSNode root) {
	const struct md_bsyms *bs = &c->m->bs;
	TSTreeCursor cur		  = ts_tree_cursor_new(root);
	int rc					  = BRS_OK;
	for (;;) {
		const TSNode n	 = ts_tree_cursor_current_node(&cur);
		const TSSymbol t = ts_node_symbol(n);
		bool descend =
				t == bs->document || t == bs->section || t == bs->block_quote || t == bs->list || t == bs->list_item || ts_node_is_error(n);
		if (t == bs->linkdef) {
			descend			  = false;
			struct md_label l = {0, ts_node_start_byte(n), UINT32_MAX};
			bool named		  = false;
			ts_tree_cursor_reset(&c->aux, n);
			if (ts_tree_cursor_goto_first_child(&c->aux))
				do {
					const TSNode ch	  = ts_tree_cursor_current_node(&c->aux);
					const TSSymbol cs = ts_node_symbol(ch);
					const uint32_t a = ts_node_start_byte(ch), b = ts_node_end_byte(ch);
					if (cs == bs->link_label && !named && b - a >= 2) {
						l.hash = label_hash(c->s, a + 1, b - 1);
						named  = true;
					} else if (cs == bs->link_dest)
						l.blob = blob_hex(c, a, b);
				} while (ts_tree_cursor_goto_next_sibling(&c->aux));
			if (named && (rc = MD_RESERVE(&c->m->labels, 1)) >= 0)
				c->m->labels.v[c->m->labels.n++] = l;
			if (rc < 0)
				break;
		}
		if (descend && ts_tree_cursor_goto_first_child(&cur))
			continue;
		while (!ts_tree_cursor_goto_next_sibling(&cur))
			if (!ts_tree_cursor_goto_parent(&cur))
				goto done;
	}
done:
	ts_tree_cursor_delete(&cur);
	if (c->m->labels.n > 1)
		qsort(c->m->labels.v, c->m->labels.n, sizeof *c->m->labels.v, label_cmp);
	return rc;
}


/* =========================================================
 * inline nodes
 * ========================================================= */

// a link or an image: [text](dest "title"), [text][label], [text][], [text], with ! for images.
// A reference form is a link only if its label is defined; otherwise it stays text
static int link(struct ctx *c, TSNode n, bool image, bool *descend) {
	const struct md_isyms *is = &c->m->is;
	const uint32_t a = ts_node_start_byte(n), e = ts_node_end_byte(n);
	uint32_t marks[8][2], nmarks				= 0;
	uint32_t text_a = 0, text_b = 0, label_a = 0, label_b = 0, dest_a = 0, dest_b = 0, title_a = 0, title_b = 0;
	bool text = false, label = false, dest = false, title = false, paren = false;
	ts_tree_cursor_reset(&c->aux, n);
	if (ts_tree_cursor_goto_first_child(&c->aux))
		do {
			const TSNode ch	  = ts_tree_cursor_current_node(&c->aux);
			const TSSymbol t  = ts_node_symbol(ch);
			const uint32_t ca = ts_node_start_byte(ch), ce = ts_node_end_byte(ch);
			if (t == is->link_text || t == is->image_desc) {
				text   = true;
				text_a = ca;
				text_b = ce;
			} else if (t == is->link_label) {
				label	= true;
				label_a = ca;
				label_b = ce;
			} else if (t == is->link_dest) {
				dest   = true;
				dest_a = ca;
				dest_b = ce;
			} else if (t == is->link_title) {
				title	= true;
				title_a = ca;
				title_b = ce;
			} else if (t == is->bang || t == is->lbracket || t == is->rbracket || t == is->lparen || t == is->rparen) {
				paren |= t == is->lparen;
				if (nmarks < 8) {
					marks[nmarks][0] = ca;
					marks[nmarks][1] = ce;
					nmarks++;
				}
			}
		} while (ts_tree_cursor_goto_next_sibling(&c->aux));

	const struct md_label *def = NULL;
	if (!paren && label)
		def = label_find(c, label_a + 1, label_b > label_a ? label_b - 1 : label_a);
	else if (!paren && text)
		def = label_find(c, text_a, text_b);
	if (!paren && !def)
		return BRS_OK;
	const uint32_t hex = paren ? (dest ? blob_hex(c, dest_a, dest_b) : UINT32_MAX) : def->blob;
	BRS_TRY(blob_ref(c, a, e, hex, image));
	// the formatted view shows the text of the link alone (an attachment is drawn instead)
	if (hex == UINT32_MAX && text && text_a < text_b) {
		BRS_TRY(conceal(c, a, text_a, BRS_MD_HIDE, BRS_MD_ROLE_OPEN, text_a, text_b));
		BRS_TRY(conceal(c, text_b, e, BRS_MD_HIDE, BRS_MD_ROLE_CLOSE_OUT, text_a, text_b));
	}
	// attachments side by side are separate things: their names in the plain text (the list's
	// preview, the search) get a space between them, as words
	if (hex != UINT32_MAX && e < c->len && (c->s[e] == '[' || (c->s[e] == '!' && e + 1 < c->len && c->s[e + 1] == '[')))
		BRS_TRY(hide(c, e - 1, e, true));

	if (image)
		BRS_TRY(span(c, a, e, BRS_MD_IMAGE, 0));
	else if (text)
		BRS_TRY(span(c, text_a, text_b, BRS_MD_LINK, 0));
	for (uint32_t i = 0; i < nmarks; i++)
		BRS_TRY(marker(c, marks[i][0], marks[i][1], false));
	if (label)
		BRS_TRY(marker(c, label_a, label_b, false));
	if (title) {
		BRS_TRY(marker(c, title_a, title_b, false));
		BRS_TRY(opaque(c, title_a, title_b));
	}
	if (dest) {
		BRS_TRY(span(c, dest_a, dest_b, BRS_MD_URL, 0));
		BRS_TRY(opaque(c, dest_a, dest_b));
		BRS_TRY(blob_link(c, dest_a, dest_b));
	}
	// plain text keeps the link text (the alt text of an image) only
	if (text) {
		BRS_TRY(hide(c, a, text_a, false));
		BRS_TRY(hide(c, text_b, e, false));
	} else
		BRS_TRY(hide(c, a, e, false));
	*descend = text;
	return BRS_OK;
}

// an emphasis delimiter: hidden with what its emphasis, strong emphasis or strike-through holds
// between the delimiters at both ends
static int conceal_delim(struct ctx *c, TSNode n, uint32_t a, uint32_t e) {
	const struct md_isyms *is = &c->m->is;
	const TSNode p			  = ts_node_parent(n);
	if (ts_node_is_null(p))
		return BRS_OK;
	const TSSymbol pt = ts_node_symbol(p);
	if (pt != is->emphasis && pt != is->strong && pt != is->strike)
		return BRS_OK;
	uint32_t ka = ts_node_start_byte(p), kb = ts_node_end_byte(p);
	const uint32_t nc = ts_node_child_count(p);
	for (uint32_t i = 0; i < nc; i++) {
		const TSNode ch = ts_node_child(p, i);
		if (ts_node_symbol(ch) != is->emph_delim || ts_node_start_byte(ch) != ka)
			break;
		ka = ts_node_end_byte(ch);
	}
	for (uint32_t i = nc; i-- > 0;) {
		const TSNode ch = ts_node_child(p, i);
		if (ts_node_symbol(ch) != is->emph_delim || ts_node_end_byte(ch) != kb)
			break;
		kb = ts_node_start_byte(ch);
	}
	if (ka >= kb)
		return BRS_OK;
	return conceal(c, a, e, BRS_MD_HIDE, a < ka ? BRS_MD_ROLE_OPEN : BRS_MD_ROLE_CLOSE, ka, kb);
}

static int inline_node(struct ctx *c, TSNode n, bool *descend) {
	const struct md_isyms *is = &c->m->is;
	const uint32_t a = ts_node_start_byte(n), e = ts_node_end_byte(n);
	*descend = true;
	if (!ts_node_is_named(n)) {
		*descend = false;
		return BRS_OK;
	}
	const TSSymbol t = ts_node_symbol(n);
	if (t == is->emphasis)
		return span(c, a, e, BRS_MD_EMPHASIS, 0);
	if (t == is->strong)
		return span(c, a, e, BRS_MD_STRONG, 0);
	if (t == is->strike) {
		if (a == c->strike_start + 1 && e + 1 == c->strike_end)
			return BRS_OK;
		c->strike_start = a;
		c->strike_end	= e;
		return span(c, a, e, BRS_MD_STRIKE, 0);
	}
	if (t == is->emph_delim) {
		*descend = false;
		BRS_TRY(marker(c, a, e, false));
		return conceal_delim(c, n, a, e);
	}
	if (t == is->code_span) {
		*descend = false;
		BRS_TRY(span(c, a, e, BRS_MD_CODE, 0));
		BRS_TRY(opaque(c, a, e));
		uint32_t open_a = 0, open_b = 0, close_a = 0, close_b = 0;
		bool first = true;
		ts_tree_cursor_reset(&c->aux, n);
		if (ts_tree_cursor_goto_first_child(&c->aux))
			do {
				const TSNode ch = ts_tree_cursor_current_node(&c->aux);
				if (ts_node_symbol(ch) == is->code_delim) {
					close_a = ts_node_start_byte(ch);
					close_b = ts_node_end_byte(ch);
					BRS_TRY(marker(c, close_a, close_b, false));
					if (first) {
						open_a = close_a;
						open_b = close_b;
						first  = false;
					}
				}
			} while (ts_tree_cursor_goto_next_sibling(&c->aux));
		if (!first && open_b < close_a) {
			BRS_TRY(conceal(c, open_a, open_b, BRS_MD_HIDE, BRS_MD_ROLE_OPEN, open_b, close_a));
			BRS_TRY(conceal(c, close_a, close_b, BRS_MD_HIDE, BRS_MD_ROLE_CLOSE_OUT, open_b, close_a));
		}
		return BRS_OK;
	}
	if (t == is->inline_link || t == is->shortcut_link || t == is->full_ref_link || t == is->collapsed_ref_link)
		return link(c, n, false, descend);
	if (t == is->image)
		return link(c, n, true, descend);
	if ((t == is->uri_autolink || t == is->email_autolink) && e - a >= 2) {
		*descend = false;
		BRS_TRY(marker(c, a, a + 1, false));
		BRS_TRY(span(c, a + 1, e - 1, BRS_MD_LINK, 0));
		BRS_TRY(marker(c, e - 1, e, false));
		BRS_TRY(opaque(c, a, e));
		if (t != is->uri_autolink || blob_hex(c, a + 1, e - 1) == UINT32_MAX) {
			BRS_TRY(conceal(c, a, a + 1, BRS_MD_HIDE, BRS_MD_ROLE_OPEN, a + 1, e - 1));
			BRS_TRY(conceal(c, e - 1, e, BRS_MD_HIDE, BRS_MD_ROLE_CLOSE_OUT, a + 1, e - 1));
		}
		if (t != is->uri_autolink)
			return BRS_OK;
		BRS_TRY(blob_ref(c, a, e, blob_hex(c, a + 1, e - 1), false));
		return blob_link(c, a + 1, e - 1);
	}
	if (t == is->html_tag) {
		*descend = false;
		BRS_TRY(span(c, a, e, BRS_MD_HTML, 0));
		BRS_TRY(hide(c, a, e, true));
		return opaque(c, a, e);
	}
	if (t == is->escape || t == is->hard_break) {
		*descend = false;
		if (c->s[a] != '\\')
			return BRS_OK;
		BRS_TRY(marker(c, a, a + 1, false));
		// the escaped character (or the line break of a hard break) keeps the backslash
		return e > a + 1 ? conceal(c, a, a + 1, BRS_MD_HIDE, BRS_MD_ROLE_OPEN, a + 1, e) : BRS_OK;
	}
	// the parts of a link that is no link (an undefined reference) are text
	if (t == is->link_dest || t == is->link_title || t == is->link_label)
		*descend = false;
	return BRS_OK;
}

static int walk_inline(struct ctx *c, TSNode root) {
	ts_tree_cursor_reset(&c->icur, root);
	for (;;) {
		bool descend   = true;
		const TSNode n = ts_tree_cursor_current_node(&c->icur);
		BRS_TRY(inline_node(c, n, &descend));
		// only named nodes are handled here: no need to visit the punctuation of plain text
		if (descend && ts_node_named_child_count(n) && ts_tree_cursor_goto_first_child(&c->icur))
			continue;
		while (!ts_tree_cursor_goto_next_sibling(&c->icur))
			if (!ts_tree_cursor_goto_parent(&c->icur))
				return BRS_OK;
	}
}

static int add_range(struct ctx *c, uint32_t a, TSPoint pa, uint32_t b, TSPoint pb) {
	if (a >= b)
		return BRS_OK;
	BRS_TRY(MD_RESERVE(&c->m->ranges, 1));
	c->m->ranges.v[c->m->ranges.n++] = (TSRange){pa, pb, a, b};
	return BRS_OK;
}

// the point of byte b, from the point p of byte a on the same text
static TSPoint point_at(const struct ctx *c, uint32_t a, TSPoint p, uint32_t b) {
	for (uint32_t i = a; i < b; i++)
		if (c->s[i] == '\n') {
			p.row++;
			p.column = 0;
		} else
			p.column++;
	return p;
}

// where to end a piece of inline content that must not pass lim: after the last line break in
// its second half, else after the last space there outside code spans and brackets (counted from
// a: an even number of backticks, as many '[' as ']'), else after any space there, else at a
// code point before lim
static uint32_t cut_at(const struct ctx *c, uint32_t a, uint32_t lim) {
	const uint8_t *s	= c->s;
	const uint32_t half = a + (lim - a) / 2;
	for (uint32_t i = lim; i > half; i--)
		if (s[i - 1] == '\n')
			return i;
	uint32_t ticks = 0;
	int32_t depth  = 0;
	for (uint32_t i = a; i < lim; i++) {
		ticks += s[i] == '`';
		depth += (s[i] == '[') - (s[i] == ']');
	}
	uint32_t any = 0;
	for (uint32_t i = lim; i > half; i--) {
		const uint8_t x = s[i - 1];
		if ((x == ' ' || x == '\t') && !any)
			any = i;
		if ((x == ' ' || x == '\t') && ticks % 2 == 0 && depth == 0)
			return i;
		ticks -= x == '`';
		depth -= (x == '[') - (x == ']');
	}
	if (any)
		return any;
	uint32_t i = lim;
	while (i > a + 1 && (s[i] & 0xc0) == 0x80)
		i--;
	return i;
}

/* =========================================================
 * what one parse leaves for the next
 * ========================================================= */

static uint64_t fnv1a(const uint8_t *s, size_t len) {
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < len; i++)
		h = (h ^ s[i]) * 1099511628211ull;
	return h;
}

static void piece_free(struct md_piece *p) {
	if (p->tree)
		ts_tree_delete(p->tree);
	free(p->key);
	*p = (struct md_piece){0};
}

void md_tree_forget(brs_md_t *m) {
	if (m->btree)
		ts_tree_delete(m->btree);
	m->btree = NULL;
	brs_buf_reset(&m->btext);
	for (size_t i = 0; i < m->kept.n; i++)
		piece_free(&m->kept.v[i]);
	for (size_t i = 0; i < m->made.n; i++)
		piece_free(&m->made.v[i]);
	m->kept.n = m->made.n = m->index.n = 0;
}

// before the inline pass: the pieces of the last parse can be found by their content
static int pieces_begin(brs_md_t *m) {
	m->made.n	= 0;
	size_t size = 16;
	while (size < 2 * m->kept.n)
		size *= 2;
	m->index.n = 0;
	BRS_TRY(MD_RESERVE(&m->index, size));
	m->index.n = size;
	memset(m->index.v, 0, size * sizeof *m->index.v);
	for (size_t i = 0; i < m->kept.n; i++) {
		size_t at = m->kept.v[i].hash & (size - 1);
		while (m->index.v[at])
			at = (at + 1) & (size - 1);
		m->index.v[at] = (uint32_t)i + 1;
	}
	return BRS_OK;
}

// after it: what this parse made (or took over) is kept, the rest of the last parse's goes
static void pieces_end(brs_md_t *m) {
	for (size_t i = 0; i < m->kept.n; i++)
		piece_free(&m->kept.v[i]);
	m->kept.n = 0;
	// made becomes kept
	struct md_piece *v = m->kept.v;
	const size_t cap   = m->kept.cap;
	m->kept.v		   = m->made.v;
	m->kept.n		   = m->made.n;
	m->kept.cap		   = m->made.cap;
	m->made.v		   = v;
	m->made.n		   = 0;
	m->made.cap		   = cap;
}

// the piece of the last parse with this key, taken out of it; tree NULL if there is none
static struct md_piece piece_take(brs_md_t *m, uint64_t hash, const uint8_t *key, size_t key_len) {
	const size_t size = m->index.n;
	for (size_t at = hash & (size - 1); m->index.v[at]; at = (at + 1) & (size - 1)) {
		struct md_piece *p = &m->kept.v[m->index.v[at] - 1];
		if (p->tree && p->hash == hash && p->key_len == key_len && !memcmp(p->key, key, key_len)) {
			const struct md_piece taken = *p;
			// the slot stays in the index (others were put after it): an empty piece matches nothing
			*p = (struct md_piece){0};
			return taken;
		}
	}
	return (struct md_piece){0};
}

// the ranges of a piece from where the first begins, then their bytes: equal keys parse to the
// same tree but for where it stands (the inline grammar sees nothing outside its ranges)
static int piece_key(struct ctx *c, const TSRange *r, size_t n, brs_buf_t *key) {
	brs_buf_reset(key);
	const uint32_t base = r[0].start_byte;
	for (size_t i = 0; i < n; i++) {
		const uint32_t rel[2] = {r[i].start_byte - base, r[i].end_byte - base};
		BRS_TRY(brs_buf_append(key, rel, sizeof rel));
	}
	for (size_t i = 0; i < n; i++)
		BRS_TRY(brs_buf_append(key, c->s + r[i].start_byte, r[i].end_byte - r[i].start_byte));
	return BRS_OK;
}

// a tree made when its piece began at from stands at to: bytes put in or taken out before it
static void tree_move(TSTree *tree, uint32_t from, uint32_t to) {
	const TSPoint zero = {0, 0};
	TSInputEdit e	   = {.start_point = zero, .old_end_point = zero, .new_end_point = zero};
	if (to > from)
		e.new_end_byte = to - from;
	else
		e.old_end_byte = from - to;
	ts_tree_edit(tree, &e);
}

static int parse_ranges(struct ctx *c, const TSRange *r, size_t n) {
	if (!n)
		return BRS_OK;
	brs_md_t *m = c->m;
	BRS_TRY(piece_key(c, r, n, &m->key));
	const uint64_t hash = fnv1a(m->key.data, m->key.len);
	const uint32_t base = r[0].start_byte;
	struct md_piece p	= piece_take(m, hash, m->key.data, m->key.len);
	if (p.tree) {
		if (p.base != base)
			tree_move(p.tree, p.base, base);
	} else {
		if (!ts_parser_set_included_ranges(m->inl, r, (uint32_t)n))
			return BRS_OK;
		p.tree = ts_parser_parse_string(m->inl, NULL, (const char *)c->s, c->len);
		if (!p.tree)
			return BRS_ERR_NOMEM;
		p.hash = hash;
		// kept for the next parse if there is room and memory for its key
		if (!m->no_reuse && m->made.n < MD_PIECES_MAX && (p.key = malloc(m->key.len ? m->key.len : 1))) {
			memcpy(p.key, m->key.data, m->key.len);
			p.key_len = (uint32_t)m->key.len;
		}
	}
	p.base		 = base;
	const int rc = walk_inline(c, ts_tree_root_node(p.tree));
	if (p.key && MD_RESERVE(&m->made, 1) == BRS_OK)
		m->made.v[m->made.n++] = p;
	else
		piece_free(&p);
	return rc;
}

// the second pass over one inline node (or table cell) of the block tree. Long content is parsed
// in pieces of at most MD_INLINE_CHUNK bytes cut at line breaks (or spaces): tree-sitter's GLR
// parse of the inline grammar is quadratic on long runs of ambiguous delimiters ("*a*a*a…",
// minutes for 100 KB), while realistic paragraphs fit one piece. A construct cut in two is text
static int parse_inline(struct ctx *c, TSNode n) {
	const uint32_t a = ts_node_start_byte(n);
	uint32_t b		 = ts_node_end_byte(n);
	TSPoint pb		 = ts_node_end_point(n);
	if (c->adj && c->adj_start == a) {
		c->adj = false;
		if (c->adj_skip)
			return BRS_OK;
		// a heading is one line: the point moves back by bytes in it
		if (c->adj_end < b) {
			const uint32_t back = b - c->adj_end;
			pb.column			= pb.column >= back ? pb.column - back : 0;
			b					= c->adj_end;
		}
	}
	c->m->ranges.n = 0;
	uint32_t pos   = a;
	TSPoint ppos   = ts_node_start_point(n);
	ts_tree_cursor_reset(&c->aux, n);
	if (ts_tree_cursor_goto_first_child(&c->aux))
		do {
			const TSNode ch = ts_tree_cursor_current_node(&c->aux);
			if (!ts_node_is_named(ch))
				continue;
			const uint32_t ca = ts_node_start_byte(ch), ce = ts_node_end_byte(ch);
			if (ts_node_symbol(ch) == c->m->bs.continuation)
				BRS_TRY(quote_markers(c, ca, ce));
			if (ca < b)
				BRS_TRY(add_range(c, pos, ppos, ca, ts_node_start_point(ch)));
			pos	 = ce;
			ppos = ts_node_end_point(ch);
		} while (ts_tree_cursor_goto_next_sibling(&c->aux));
	BRS_TRY(add_range(c, pos, ppos, b, pb));

	TSRange *r		= c->m->ranges.v;
	const size_t nr = c->m->ranges.n;
	size_t total	= 0;
	for (size_t i = 0; i < nr; i++)
		total += r[i].end_byte - r[i].start_byte;
	if (total <= MD_INLINE_CHUNK)
		return parse_ranges(c, r, nr);
	// pieces: whole ranges while they fit, a range cut when it alone would overflow the piece
	size_t i = 0;
	while (i < nr) {
		c->m->chunk.n = 0;
		uint32_t room = MD_INLINE_CHUNK;
		while (i < nr) {
			const uint32_t len = r[i].end_byte - r[i].start_byte;
			if (len <= room) {
				BRS_TRY(MD_RESERVE(&c->m->chunk, 1));
				c->m->chunk.v[c->m->chunk.n++] = r[i++];
				room -= len;
				continue;
			}
			// a piece at least half full ends before the range, at its line start
			if (room <= MD_INLINE_CHUNK / 2)
				break;
			const uint32_t cut = cut_at(c, r[i].start_byte, r[i].start_byte + room);
			const TSPoint pc   = point_at(c, r[i].start_byte, r[i].start_point, cut);
			BRS_TRY(MD_RESERVE(&c->m->chunk, 1));
			c->m->chunk.v[c->m->chunk.n++] = (TSRange){r[i].start_point, pc, r[i].start_byte, cut};
			r[i].start_byte				   = cut;
			r[i].start_point			   = pc;
			break;
		}
		BRS_TRY(parse_ranges(c, c->m->chunk.v, c->m->chunk.n));
	}
	return BRS_OK;
}


/* =========================================================
 * block nodes
 * ========================================================= */

static int atx_heading(struct ctx *c, TSNode n) {
	const struct md_bsyms *bs = &c->m->bs;
	uint16_t level			  = 1;
	uint32_t ia = 0, ib = 0, ma = 0, mb = 0;
	bool has_inline = false;
	ts_tree_cursor_reset(&c->aux, n);
	if (ts_tree_cursor_goto_first_child(&c->aux))
		do {
			const TSNode ch	 = ts_tree_cursor_current_node(&c->aux);
			const TSSymbol t = ts_node_symbol(ch);
			for (uint16_t i = 0; i < 6; i++)
				if (t == bs->atx_marker[i]) {
					level = i + 1;
					ma	  = ts_node_start_byte(ch);
					mb	  = ts_node_end_byte(ch);
				}
			if (t == bs->inline_) {
				has_inline = true;
				ia		   = ts_node_start_byte(ch);
				ib		   = ts_node_end_byte(ch);
			}
		} while (ts_tree_cursor_goto_next_sibling(&c->aux));
	// the heading first: "#" alone is a heading and its marker, the heading outside
	BRS_TRY(span(c, ts_node_start_byte(n), block_end(c, n), BRS_MD_HEADING, level));
	BRS_TRY(marker(c, ma, mb, true));
	BRS_TRY(conceal(c, ma, skip_blank(c, mb), BRS_MD_HIDE, BRS_MD_ROLE_PREFIX, 0, 0));
	if (!has_inline)
		return BRS_OK;
	// the optional closing sequence: "# Title ##", the #s after a space at the end
	const uint32_t q = trim_end(c, ia, ib);
	uint32_t p		 = q;
	while (p > ia && c->s[p - 1] == '#')
		p--;
	if (p < q && (p == ia || c->s[p - 1] == ' ' || c->s[p - 1] == '\t')) {
		BRS_TRY(marker(c, p, q, true));
		c->adj		 = true;
		c->adj_start = ia;
		c->adj_end	 = trim_end(c, ia, p);
		c->adj_skip	 = c->adj_end == ia;
		if (!c->adj_skip)
			BRS_TRY(conceal(c, c->adj_end, q, BRS_MD_HIDE, BRS_MD_ROLE_CLOSE, ia, c->adj_end));
	}
	return BRS_OK;
}

// the formatted view hides the underline with the line break before it
static int setext_heading(struct ctx *c, TSNode n) {
	const struct md_bsyms *bs = &c->m->bs;
	uint16_t level			  = 1;
	uint32_t ta = 0, tb = 0, ua = 0, ub = 0;
	bool text = false, under = false;
	ts_tree_cursor_reset(&c->aux, n);
	if (ts_tree_cursor_goto_first_child(&c->aux))
		do {
			const TSNode ch	 = ts_tree_cursor_current_node(&c->aux);
			const TSSymbol t = ts_node_symbol(ch);
			if (t == bs->setext_u2)
				level = 2;
			if (t == bs->setext_u1 || t == bs->setext_u2) {
				under = true;
				ua	  = ts_node_start_byte(ch);
				ub	  = trim_end(c, ua, ts_node_end_byte(ch));
			} else if (t == bs->paragraph) {
				text = true;
				ta	 = ts_node_start_byte(ch);
				tb	 = trim_end(c, ta, ts_node_end_byte(ch));
			}
		} while (ts_tree_cursor_goto_next_sibling(&c->aux));
	BRS_TRY(span(c, ts_node_start_byte(n), block_end(c, n), BRS_MD_HEADING, level));
	if (text && under && ta < tb && tb <= break_before(c, ua))
		BRS_TRY(conceal(c, break_before(c, ua), ub, BRS_MD_LINE, BRS_MD_ROLE_CLOSE, ta, tb));
	return BRS_OK;
}

// the formatted view hides the fence lines of a code block with text: the opening one with its
// line break, the closing one with the line break before it
static int fenced(struct ctx *c, TSNode n, uint32_t end) {
	const struct md_bsyms *bs = &c->m->bs;
	uint32_t d[2][2], nd = 0;
	ts_tree_cursor_reset(&c->aux, n);
	if (ts_tree_cursor_goto_first_child(&c->aux))
		do {
			const TSNode ch = ts_tree_cursor_current_node(&c->aux);
			if (ts_node_symbol(ch) == bs->fence_delim && nd < 2) {
				d[nd][0] = ts_node_start_byte(ch);
				d[nd][1] = ts_node_end_byte(ch);
				nd++;
			}
		} while (ts_tree_cursor_goto_next_sibling(&c->aux));
	if (nd == 0)
		return BRS_OK;
	const uint32_t ka = line_after(c, d[0][0]);
	const uint32_t kb = nd == 2 ? break_before(c, d[1][0]) : end;
	if (ka >= kb || ka > end)
		return BRS_OK;
	BRS_TRY(conceal(c, d[0][0], ka, BRS_MD_LINE, BRS_MD_ROLE_BLOCK_OPEN, ka, kb));
	return nd == 2 ? conceal(c, kb, trim_end(c, d[1][0], d[1][1]), BRS_MD_LINE, BRS_MD_ROLE_CLOSE, ka, kb) : BRS_OK;
}

// a list marker: the formatted view draws "•" or "–" for "*", "+" and "-", and hides one before a
// task box; numbers stay. The box is the view's to draw
static int conceal_list_marker(struct ctx *c, uint32_t a, uint32_t me) {
	const uint32_t cs = skip_blank(c, me), len = clip(c, c->len);
	const uint8_t *s  = c->s;
	const bool bullet = me == a + 1 && (s[a] == '-' || s[a] == '*' || s[a] == '+');
	if (cs + 2 < len && s[cs] == '[' && s[cs + 2] == ']' && strchr(" \txX", s[cs + 1]) && (cs + 3 == len || is_ws(s[cs + 3]))) {
		if (bullet)
			BRS_TRY(conceal(c, a, cs, BRS_MD_HIDE, BRS_MD_ROLE_PREFIX, 0, 0));
		return conceal(c, cs, skip_blank(c, cs + 3), BRS_MD_BOX, BRS_MD_ROLE_PREFIX, 0, 0);
	}
	if (!bullet)
		return BRS_OK;
	return conceal(c, a, cs, s[a] == '-' ? BRS_MD_DASH : BRS_MD_BULLET, BRS_MD_ROLE_PREFIX, 0, 0);
}

// a task checkbox "[ ]" or "[x]" at [a, a + 3)
static int task(struct ctx *c, uint32_t a, uint32_t b, bool checked) {
	BRS_TRY(span(c, a, b, BRS_MD_TASK, checked));
	BRS_TRY(marker(c, a, b, true));
	BRS_TRY(MD_RESERVE(&c->m->tasks, 1));
	c->m->tasks.v[c->m->tasks.n++] = (struct brs_md_task_t){a + 1, checked};
	return BRS_OK;
}

static bool is_list_marker(const struct md_bsyms *bs, TSSymbol t) {
	for (int i = 0; i < 5; i++)
		if (t == bs->list_marker[i])
			return true;
	return false;
}

// the text of a checked task is TASK_DONE. "- [ ]" with no text yet is no task item for the
// grammar (it wants a paragraph after the box), but it is one while the user types: the
// paragraph "[ ]" becomes the box
static int list_item(struct ctx *c, TSNode n) {
	const struct md_bsyms *bs = &c->m->bs;
	TSNode para				  = {{0}, NULL, NULL};
	int state				  = 0; // 0: before the box, 1: checked box seen, 2: unchecked box seen, 3: done
	ts_tree_cursor_reset(&c->aux, n);
	if (ts_tree_cursor_goto_first_child(&c->aux))
		do {
			const TSNode ch	 = ts_tree_cursor_current_node(&c->aux);
			const TSSymbol t = ts_node_symbol(ch);
			if (!ts_node_is_named(ch) || t == bs->continuation || is_list_marker(bs, t))
				continue;
			if (state == 0 && (t == bs->task_on || t == bs->task_off)) {
				state = t == bs->task_on ? 1 : 2;
				continue;
			}
			if (t == bs->paragraph && state != 2)
				para = ch;
			break;
		} while (ts_tree_cursor_goto_next_sibling(&c->aux));
	if (ts_node_is_null(para))
		return BRS_OK;
	if (state == 1)
		return span(c, ts_node_start_byte(para), block_end(c, para), BRS_MD_TASK_DONE, 0);
	const TSNode in = ts_node_named_child(para, 0);
	if (ts_node_is_null(in) || ts_node_symbol(in) != bs->inline_)
		return BRS_OK;
	const uint32_t a = ts_node_start_byte(in), b = ts_node_end_byte(in);
	const uint8_t *s = c->s;
	if (b - a != 3 || s[a] != '[' || s[a + 2] != ']' || !strchr(" \txX", s[a + 1]))
		return BRS_OK;
	c->adj		 = true;
	c->adj_skip	 = true;
	c->adj_start = a;
	return task(c, a, b, s[a + 1] == 'x' || s[a + 1] == 'X');
}

static int linkdef(struct ctx *c, TSNode n) {
	const struct md_bsyms *bs = &c->m->bs;
	const uint32_t a = ts_node_start_byte(n), e = block_end(c, n);
	BRS_TRY(hide(c, a, e, true));
	BRS_TRY(opaque(c, a, e));
	ts_tree_cursor_reset(&c->aux, n);
	if (ts_tree_cursor_goto_first_child(&c->aux))
		do {
			const TSNode ch	  = ts_tree_cursor_current_node(&c->aux);
			const TSSymbol t  = ts_node_symbol(ch);
			const uint32_t ca = ts_node_start_byte(ch), ce = ts_node_end_byte(ch);
			if (t == bs->link_label || t == bs->colon || t == bs->link_title)
				BRS_TRY(marker(c, ca, ce, true));
			else if (t == bs->link_dest) {
				BRS_TRY(span(c, ca, ce, BRS_MD_URL, 0));
				BRS_TRY(blob_link(c, ca, ce));
			} else if (t == bs->continuation)
				BRS_TRY(quote_markers(c, ca, ce));
		} while (ts_tree_cursor_goto_next_sibling(&c->aux));
	return BRS_OK;
}

// the pipes, and the cells with their column: the pipes before the cell, a leading one not
// counted ("| a || b |": b is in column 2). Pipes are counted in the text, since error recovery
// may leave one out of the tree; an escaped one is part of a cell
static int table_row(struct ctx *c, TSNode n) {
	const struct md_bsyms *bs = &c->m->bs;
	const uint32_t a = ts_node_start_byte(n), e = ts_node_end_byte(n);
	uint32_t pos = a, pipes = 0, lead = 0;
	while (pos < e && (c->s[pos] == ' ' || c->s[pos] == '\t'))
		pos++;
	lead = pos < e && c->s[pos] == '|';
	ts_tree_cursor_reset(&c->aux, n);
	bool more = ts_tree_cursor_goto_first_child(&c->aux);
	for (;;) {
		TSNode cell = {{0}, NULL, NULL};
		for (; more; more = ts_tree_cursor_goto_next_sibling(&c->aux)) {
			const TSNode ch = ts_tree_cursor_current_node(&c->aux);
			if (ts_node_symbol(ch) == bs->table_cell && ts_node_start_byte(ch) >= pos) {
				cell = ch;
				more = ts_tree_cursor_goto_next_sibling(&c->aux);
				break;
			}
		}
		// the pipes up to the cell (or the end of the row)
		const uint32_t until = ts_node_is_null(cell) ? e : ts_node_start_byte(cell);
		for (; pos < until; pos++)
			if (c->s[pos] == '|' && (pos == a || c->s[pos - 1] != '\\')) {
				pipes++;
				BRS_TRY(marker(c, pos, pos + 1, true));
			}
		if (ts_node_is_null(cell))
			return BRS_OK;
		const uint32_t ca = ts_node_start_byte(cell), ce = ts_node_end_byte(cell), col = pipes - MIN(pipes, lead);
		BRS_TRY(span(c, ca, trim_end(c, ca, ce), BRS_MD_TABLE_CELL, (uint16_t)MIN(col, UINT16_MAX)));
		pos = MAX(pos, ce);
	}
}

// front matter: shown as code, the --- or +++ lines are markers
static int metadata(struct ctx *c, uint32_t a, uint32_t e) {
	e = trim_end(c, a, e);
	BRS_TRY(span(c, a, e, BRS_MD_CODE_BLOCK, 0));
	BRS_TRY(opaque(c, a, e));
	uint32_t first = a, last = e;
	while (first < e && c->s[first] != '\n' && c->s[first] != '\r')
		first++;
	while (last > a && c->s[last - 1] != '\n' && c->s[last - 1] != '\r')
		last--;
	BRS_TRY(marker(c, a, trim_end(c, a, first), true));
	return last > first ? marker(c, last, e, true) : BRS_OK;
}

static int block_node(struct ctx *c, TSNode n, bool *descend) {
	const struct md_bsyms *bs = &c->m->bs;
	const uint32_t a = ts_node_start_byte(n), e = ts_node_end_byte(n);
	*descend = true;
	// anonymous tokens are handled by their parents: a '|' in a code block is no pipe
	if (!ts_node_is_named(n)) {
		*descend = false;
		return BRS_OK;
	}
	const TSSymbol t = ts_node_symbol(n);
	if (t == bs->inline_ || t == bs->table_cell) {
		*descend = false;
		return parse_inline(c, n);
	}
	if (t == bs->continuation || t == bs->quote_marker) {
		*descend = false;
		return quote_markers(c, a, e);
	}
	if (t == bs->atx_heading)
		return atx_heading(c, n);
	if (t == bs->setext_heading)
		return setext_heading(c, n);
	if (t == bs->setext_u1 || t == bs->setext_u2 || t == bs->fence_delim)
		return marker(c, a, trim_end(c, a, e), true);
	if (t == bs->block_quote)
		return span(c, a, block_end(c, n), BRS_MD_QUOTE, 0);
	if (t == bs->list_item)
		return list_item(c, n);
	if (is_list_marker(bs, t)) {
		BRS_TRY(span(c, a, trim_end(c, a, e), BRS_MD_LIST_MARKER, 0));
		BRS_TRY(marker(c, a, trim_end(c, a, e), true));
		return conceal_list_marker(c, a, trim_end(c, a, e));
	}
	if (t == bs->task_on || t == bs->task_off)
		return task(c, a, e, t == bs->task_on);
	if (t == bs->fenced || t == bs->indented) {
		const uint32_t end = block_end(c, n);
		BRS_TRY(span(c, a, end, BRS_MD_CODE_BLOCK, 0));
		BRS_TRY(opaque(c, a, end));
		return t == bs->fenced ? fenced(c, n, end) : BRS_OK;
	}
	if (t == bs->info_string) {
		*descend = false;
		return marker(c, a, trim_end(c, a, e), true);
	}
	if (t == bs->html_block) {
		const uint32_t end = block_end(c, n);
		BRS_TRY(span(c, a, end, BRS_MD_HTML, 0));
		return opaque(c, a, end);
	}
	if (t == bs->thematic) {
		const uint32_t end = block_end(c, n);
		BRS_TRY(span(c, a, end, BRS_MD_THEMATIC_BREAK, 0));
		return marker(c, a, end, true);
	}
	if (t == bs->linkdef) {
		*descend = false;
		return linkdef(c, n);
	}
	if (t == bs->table)
		return span(c, a, block_end(c, n), BRS_MD_TABLE, 0);
	if (t == bs->table_header) {
		BRS_TRY(span(c, a, trim_end(c, a, e), BRS_MD_TABLE_HEADER, 0));
		return table_row(c, n);
	}
	if (t == bs->table_row)
		return table_row(c, n);
	if (t == bs->table_delim) {
		*descend = false;
		BRS_TRY(span(c, a, trim_end(c, a, e), BRS_MD_TABLE_DELIM, 0));
		BRS_TRY(marker(c, a, trim_end(c, a, e), true));
		// the formatted view draws a line under the header instead, so the row goes with its line break
		const TSNode table = ts_node_parent(n);
		if (ts_node_is_null(table) || ts_node_symbol(table) != bs->table)
			return BRS_OK;
		return conceal(c, break_before(c, a), trim_end(c, a, e), BRS_MD_LINE, BRS_MD_ROLE_CLOSE, ts_node_start_byte(table),
				block_end(c, table));
	}
	if (t == bs->minus_meta || t == bs->plus_meta) {
		*descend = false;
		return metadata(c, a, e);
	}
	return BRS_OK;
}

static int walk_block(struct ctx *c, TSNode root) {
	TSTreeCursor cur = ts_tree_cursor_new(root);
	int rc			 = BRS_OK;
	for (;;) {
		bool descend   = true;
		const TSNode n = ts_tree_cursor_current_node(&cur);
		if ((rc = block_node(c, n, &descend)) < 0)
			break;
		if (descend && ts_node_named_child_count(n) && ts_tree_cursor_goto_first_child(&cur))
			continue;
		while (!ts_tree_cursor_goto_next_sibling(&cur))
			if (!ts_tree_cursor_goto_parent(&cur))
				goto done;
	}
done:
	ts_tree_cursor_delete(&cur);
	return rc;
}

// where byte to is, counted from byte from at point p
static TSPoint point_from(const uint8_t *s, uint32_t from, TSPoint p, uint32_t to) {
	for (uint32_t i = from; i < to; i++) {
		if (s[i] == '\n') {
			p.row++;
			p.column = 0;
		} else
			p.column++;
	}
	return p;
}

// the block tree of s: the last one edited where the text differs from the last text, so that
// tree-sitter parses anew only what the change reaches; NULL if there is no memory
static TSTree *block_tree(brs_md_t *m, const uint8_t *s, uint32_t len) {
	ts_parser_set_included_ranges(m->block, NULL, 0);
	TSTree *old = m->btree;
	m->btree	= NULL;
	if (old) {
		const uint8_t *o	= m->btext.data;
		const uint32_t olen = (uint32_t)m->btext.len, most = MIN(olen, len);
		uint32_t pre = 0, suf = 0;
		while (pre < most && o[pre] == s[pre])
			pre++;
		while (suf < most - pre && o[olen - 1 - suf] == s[len - 1 - suf])
			suf++;
		if (pre == olen && olen == len)
			return old; // the same text
		TSInputEdit e	= {.start_byte = pre, .old_end_byte = olen - suf, .new_end_byte = len - suf};
		e.start_point	= point_from(s, 0, (TSPoint){0, 0}, pre);
		e.old_end_point = point_from(o, pre, e.start_point, e.old_end_byte);
		e.new_end_point = point_from(s, pre, e.start_point, e.new_end_byte);
		ts_tree_edit(old, &e);
	}
	TSTree *tree = ts_parser_parse_string(m->block, old, (const char *)s, len);
	if (old)
		ts_tree_delete(old);
	return tree;
}

int md_tree_parse(brs_md_t *m) {
	struct ctx c = {.m = m, .s = m->text.data, .len = (uint32_t)m->text.len};
	// the block grammar wants a line break at the end: a text of just "# Title" parses as an
	// error. The parser gets one in place of the NUL (brs_buf_cstr made room); spans are clipped
	// to the text
	const bool pad = c.len && m->text.data[c.len - 1] != '\n' && m->text.data[c.len - 1] != '\r';
	if (pad) {
		m->text.data[c.len] = '\n';
		c.len++;
	}
	TSTree *tree = block_tree(m, c.s, c.len);
	// kept for the next parse, with the text it is the tree of
	brs_buf_reset(&m->btext);
	if (!tree || brs_buf_append(&m->btext, c.s, c.len) < 0 || pieces_begin(m) < 0) {
		if (tree)
			ts_tree_delete(tree);
		md_tree_forget(m);
		m->text.data[m->text.len] = 0;
		return BRS_ERR_NOMEM;
	}
	m->btree		  = tree;
	const TSNode root = ts_tree_root_node(tree);
	c.aux			  = ts_tree_cursor_new(root);
	c.icur			  = ts_tree_cursor_new(root);
	int rc			  = collect_labels(&c, root);
	if (rc >= 0)
		rc = walk_block(&c, root);
	ts_tree_cursor_delete(&c.aux);
	ts_tree_cursor_delete(&c.icur);
	pieces_end(m);
	// a parse that failed leaves nothing to build on
	if (rc < 0 || m->no_reuse)
		md_tree_forget(m);
	m->text.data[m->text.len] = 0;
	return rc;
}
