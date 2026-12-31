#include <stdlib.h>
#include <string.h>

#include "md/md_int.h"
#include "util/id.h"
#include "util/utf8.h"

const TSLanguage *tree_sitter_markdown(void);
const TSLanguage *tree_sitter_markdown_inline(void);

// the longest title in code points
#define TITLE_MAX 200


/* =========================================================
 * arrays and ranges
 * ========================================================= */

int md_grow(void *pv, size_t *cap, size_t need, size_t elem) {
	if (need <= *cap)
		return BRS_OK;
	size_t n = *cap ? *cap : 16;
	while (n < need) {
		if (n > SIZE_MAX / 2)
			return BRS_ERR_NOMEM;
		n *= 2;
	}
	if (n > SIZE_MAX / elem)
		return BRS_ERR_NOMEM;
	// the array pointer is read and written through memcpy: pv is the address of a T *, not a void *
	void *v;
	memcpy(&v, pv, sizeof v);
	void *p = realloc(v, n * elem);
	if (!p)
		return BRS_ERR_NOMEM;
	memcpy(pv, &p, sizeof p);
	*cap = n;
	return BRS_OK;
}

int md_range_push(struct md_ranges *r, uint32_t start, uint32_t end, uint32_t sep) {
	if (start >= end)
		return BRS_OK;
	BRS_TRY(MD_RESERVE(r, 1));
	r->v[r->n++] = (struct md_range){start, end, sep};
	return BRS_OK;
}

int md_raw_push(brs_md_t *m, uint32_t start, uint32_t end, enum brs_md_kind_t kind, uint16_t level) {
	if (start >= end)
		return BRS_OK;
	BRS_TRY(MD_RESERVE(&m->raw, 1));
	m->raw.v[m->raw.n] = (struct md_raw_span){start, end, (uint16_t)kind, level, (uint32_t)m->raw.n};
	m->raw.n++;
	return BRS_OK;
}

static int range_cmp(const void *pa, const void *pb) {
	const struct md_range *a = pa, *b = pb;
	if (a->start != b->start)
		return a->start < b->start ? -1 : 1;
	return a->end > b->end ? -1 : a->end < b->end;
}

void md_ranges_merge(struct md_ranges *r, bool adjacent) {
	if (r->n < 2)
		return;
	qsort(r->v, r->n, sizeof *r->v, range_cmp);
	size_t k = 0;
	for (size_t i = 1; i < r->n; i++) {
		struct md_range *last	 = &r->v[k];
		const struct md_range *x = &r->v[i];
		if (x->start < last->end || (adjacent && x->start == last->end)) {
			last->end = MAX(last->end, x->end);
			last->sep |= x->sep;
		} else
			r->v[++k] = *x;
	}
	r->n = k + 1;
}

// the index of the range that contains p in sorted disjoint ranges, or n
static size_t range_find(const struct md_range *v, size_t n, uint32_t p) {
	size_t lo = 0, hi = n;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (v[mid].end <= p)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo < n && v[lo].start <= p ? lo : n;
}

bool md_in_sep(const brs_md_t *m, uint32_t p) {
	const size_t i = range_find(m->hidden.v, m->hidden.n, p);
	return i < m->hidden.n && m->hidden.v[i].sep;
}


/* =========================================================
 * lifecycle
 * ========================================================= */

static TSSymbol sym(const TSLanguage *lang, const char *name, bool named, bool *ok) {
	const TSSymbol s = ts_language_symbol_for_name(lang, name, (uint32_t)strlen(name), named);
	if (s == 0)
		*ok = false;
	return s;
}

static bool resolve_block(struct md_bsyms *b, const TSLanguage *l) {
	bool ok							 = true;
	static const char *const atx[6]	 = {"atx_h1_marker", "atx_h2_marker", "atx_h3_marker", "atx_h4_marker", "atx_h5_marker",
			"atx_h6_marker"};
	static const char *const list[5] = {"list_marker_minus", "list_marker_plus", "list_marker_star", "list_marker_dot",
			"list_marker_parenthesis"};
	for (int i = 0; i < 6; i++)
		b->atx_marker[i] = sym(l, atx[i], true, &ok);
	for (int i = 0; i < 5; i++)
		b->list_marker[i] = sym(l, list[i], true, &ok);
	b->inline_		  = sym(l, "inline", true, &ok);
	b->paragraph	  = sym(l, "paragraph", true, &ok);
	b->atx_heading	  = sym(l, "atx_heading", true, &ok);
	b->setext_heading = sym(l, "setext_heading", true, &ok);
	b->setext_u1	  = sym(l, "setext_h1_underline", true, &ok);
	b->setext_u2	  = sym(l, "setext_h2_underline", true, &ok);
	b->block_quote	  = sym(l, "block_quote", true, &ok);
	b->quote_marker	  = sym(l, "block_quote_marker", true, &ok);
	b->continuation	  = sym(l, "block_continuation", true, &ok);
	b->list_item	  = sym(l, "list_item", true, &ok);
	b->task_on		  = sym(l, "task_list_marker_checked", true, &ok);
	b->task_off		  = sym(l, "task_list_marker_unchecked", true, &ok);
	b->fenced		  = sym(l, "fenced_code_block", true, &ok);
	b->fence_delim	  = sym(l, "fenced_code_block_delimiter", true, &ok);
	b->info_string	  = sym(l, "info_string", true, &ok);
	b->indented		  = sym(l, "indented_code_block", true, &ok);
	b->html_block	  = sym(l, "html_block", true, &ok);
	b->thematic		  = sym(l, "thematic_break", true, &ok);
	b->linkdef		  = sym(l, "link_reference_definition", true, &ok);
	b->link_label	  = sym(l, "link_label", true, &ok);
	b->link_dest	  = sym(l, "link_destination", true, &ok);
	b->link_title	  = sym(l, "link_title", true, &ok);
	b->colon		  = sym(l, ":", false, &ok);
	b->table		  = sym(l, "pipe_table", true, &ok);
	b->table_header	  = sym(l, "pipe_table_header", true, &ok);
	b->table_row	  = sym(l, "pipe_table_row", true, &ok);
	b->table_delim	  = sym(l, "pipe_table_delimiter_row", true, &ok);
	b->table_cell	  = sym(l, "pipe_table_cell", true, &ok);
	b->pipe			  = sym(l, "|", false, &ok);
	b->minus_meta	  = sym(l, "minus_metadata", true, &ok);
	b->plus_meta	  = sym(l, "plus_metadata", true, &ok);
	b->document		  = sym(l, "document", true, &ok);
	b->section		  = sym(l, "section", true, &ok);
	b->list			  = sym(l, "list", true, &ok);
	return ok;
}

static bool resolve_inline(struct md_isyms *s, const TSLanguage *l) {
	bool ok				  = true;
	s->emphasis			  = sym(l, "emphasis", true, &ok);
	s->strong			  = sym(l, "strong_emphasis", true, &ok);
	s->strike			  = sym(l, "strikethrough", true, &ok);
	s->emph_delim		  = sym(l, "emphasis_delimiter", true, &ok);
	s->code_span		  = sym(l, "code_span", true, &ok);
	s->code_delim		  = sym(l, "code_span_delimiter", true, &ok);
	s->inline_link		  = sym(l, "inline_link", true, &ok);
	s->shortcut_link	  = sym(l, "shortcut_link", true, &ok);
	s->full_ref_link	  = sym(l, "full_reference_link", true, &ok);
	s->collapsed_ref_link = sym(l, "collapsed_reference_link", true, &ok);
	s->image			  = sym(l, "image", true, &ok);
	s->link_text		  = sym(l, "link_text", true, &ok);
	s->image_desc		  = sym(l, "image_description", true, &ok);
	s->link_label		  = sym(l, "link_label", true, &ok);
	s->link_dest		  = sym(l, "link_destination", true, &ok);
	s->link_title		  = sym(l, "link_title", true, &ok);
	s->uri_autolink		  = sym(l, "uri_autolink", true, &ok);
	s->email_autolink	  = sym(l, "email_autolink", true, &ok);
	s->html_tag			  = sym(l, "html_tag", true, &ok);
	s->escape			  = sym(l, "backslash_escape", true, &ok);
	s->hard_break		  = sym(l, "hard_line_break", true, &ok);
	s->lbracket			  = sym(l, "[", false, &ok);
	s->rbracket			  = sym(l, "]", false, &ok);
	s->lparen			  = sym(l, "(", false, &ok);
	s->rparen			  = sym(l, ")", false, &ok);
	s->bang				  = sym(l, "!", false, &ok);
	return ok;
}

brs_md_t *brs_md_new(void) {
	brs_md_t *m = calloc(1, sizeof *m);
	if (!m)
		return NULL;
	m->block = ts_parser_new();
	m->inl	 = ts_parser_new();
	if (!m->block || !m->inl || !ts_parser_set_language(m->block, tree_sitter_markdown()) ||
			!ts_parser_set_language(m->inl, tree_sitter_markdown_inline()) || !resolve_block(&m->bs, tree_sitter_markdown()) ||
			!resolve_inline(&m->is, tree_sitter_markdown_inline()) || brs_buf_cstr(&m->text) < 0) {
		brs_md_free(m);
		return NULL;
	}
	return m;
}

void brs_md_set_reuse(brs_md_t *m, bool reuse) {
	m->no_reuse = !reuse;
	if (!reuse)
		md_tree_forget(m);
}

void brs_md_free(brs_md_t *m) {
	if (!m)
		return;
	if (m->block)
		ts_parser_delete(m->block);
	if (m->inl)
		ts_parser_delete(m->inl);
	md_tree_forget(m);
	free(m->kept.v);
	free(m->made.v);
	free(m->index.v);
	brs_buf_free(&m->btext);
	brs_buf_free(&m->key);
	brs_buf_free(&m->text);
	free(m->raw.v);
	free(m->spans.v);
	free(m->tasks.v);
	free(m->hidden.v);
	free(m->opaque.v);
	free(m->tags.v);
	free(m->blobs.v);
	free(m->refs.v);
	free(m->labels.v);
	free(m->conceal_b.v);
	free(m->conceal.v);
	free(m->runs.v);
	free(m->bounds.v);
	free(m->stack.v);
	free(m->ranges.v);
	free(m->chunk.v);
	free(m->cpidx.v);
	free(m);
}


/* =========================================================
 * the parse
 * ========================================================= */

static void reset(brs_md_t *m) {
	brs_buf_reset(&m->text);
	m->raw.n	   = 0;
	m->spans.n	   = 0;
	m->tasks.n	   = 0;
	m->hidden.n	   = 0;
	m->opaque.n	   = 0;
	m->tags.n	   = 0;
	m->blobs.n	   = 0;
	m->refs.n	   = 0;
	m->labels.n	   = 0;
	m->bounds.n	   = 0;
	m->conceal_b.n = 0;
	m->conceal.n   = 0;
	m->runs.n	   = 0;
}

static int raw_cmp(const void *pa, const void *pb) {
	const struct md_raw_span *a = pa, *b = pb;
	if (a->start != b->start)
		return a->start < b->start ? -1 : 1;
	if (a->end != b->end)
		return a->end > b->end ? -1 : 1;
	return a->seq < b->seq ? -1 : a->seq > b->seq;
}

// sort the spans and make them nest: a span that starts inside another one and ends after it is
// cut at the end of the outer one (tree-sitter's error recovery and the text scanners can make
// such pairs). Adjacent markers with the same parent ("**") become one span
static int normalize(brs_md_t *m) {
	if (m->raw.n) // qsort's array is nonnull in glibc, even when empty
		qsort(m->raw.v, m->raw.n, sizeof *m->raw.v, raw_cmp);
	BRS_TRY(MD_RESERVE(&m->stack, 2 * m->raw.n));
	// the open spans, and the parent of each output span (UINT32_MAX: none); indices into raw
	uint32_t *stack = m->stack.v, *parent = m->stack.v + m->raw.n;
	size_t out = 0, depth = 0;
	for (size_t i = 0; i < m->raw.n; i++) {
		struct md_raw_span s = m->raw.v[i];
		while (depth && m->raw.v[stack[depth - 1]].end <= s.start)
			depth--;
		const uint32_t top = depth ? stack[depth - 1] : UINT32_MAX;
		if (depth && s.end > m->raw.v[top].end)
			s.end = m->raw.v[top].end;
		if (s.start >= s.end)
			continue;
		if (s.kind == BRS_MD_MARKER && out && m->raw.v[out - 1].kind == BRS_MD_MARKER && m->raw.v[out - 1].end == s.start &&
				parent[out - 1] == top) {
			m->raw.v[out - 1].end = s.end;
			stack[depth++]		  = (uint32_t)(out - 1);
			continue;
		}
		m->raw.v[out]  = s;
		parent[out]	   = top;
		stack[depth++] = (uint32_t)out;
		out++;
	}
	m->raw.n = out;
	return BRS_OK;
}

// code points before every 64th byte, so a byte offset converts with at most 63 steps
static int cp_index(brs_md_t *m) {
	const uint8_t *s  = m->text.data;
	const size_t len  = m->text.len;
	const size_t nblk = len / 64 + 1;
	m->cpidx.n		  = 0;
	BRS_TRY(MD_RESERVE(&m->cpidx, nblk));
	uint32_t cp = 0;
	for (size_t b = 0; b < nblk; b++) {
		m->cpidx.v[b]	 = cp;
		const size_t end = MIN(len, (b + 1) * 64);
		for (size_t i = b * 64; i < end; i++)
			cp += (s[i] & 0xc0) != 0x80;
	}
	m->cpidx.n = nblk;
	return BRS_OK;
}

static uint32_t to_cp(const brs_md_t *m, uint32_t b) {
	const uint8_t *s = m->text.data;
	uint32_t cp		 = m->cpidx.v[b / 64];
	for (uint32_t i = b & ~(uint32_t)63; i < b; i++)
		cp += (s[i] & 0xc0) != 0x80;
	return cp;
}

static int finish(brs_md_t *m) {
	BRS_TRY(normalize(m));
	BRS_TRY(cp_index(m));
	BRS_TRY(MD_RESERVE(&m->spans, m->raw.n));
	for (size_t i = 0; i < m->raw.n; i++) {
		const struct md_raw_span *r = &m->raw.v[i];
		m->spans.v[i]				= (struct brs_md_span_t){to_cp(m, r->start), to_cp(m, r->end), r->kind, r->level};
	}
	m->spans.n = m->raw.n;
	for (size_t i = 0; i < m->tasks.n; i++)
		m->tasks.v[i].pos = to_cp(m, m->tasks.v[i].pos);
	for (size_t i = 0; i < m->refs.n; i++) {
		m->refs.v[i].start = to_cp(m, m->refs.v[i].start);
		m->refs.v[i].end   = to_cp(m, m->refs.v[i].end);
	}
	return md_conceal_finish(m, to_cp);
}

int brs_md_parse(brs_md_t *m, const char *utf8, size_t len) {
	if (!m || (!utf8 && len))
		return BRS_ERR_INVALID;
	reset(m);
	// tree-sitter counts in uint32_t
	if (len >= UINT32_MAX)
		return BRS_ERR_RANGE;
	if (!brs_utf8_valid(utf8, len))
		return BRS_ERR_INVALID;
	int rc = brs_buf_append(&m->text, utf8, len);
	if (rc >= 0)
		rc = brs_buf_cstr(&m->text);
	if (rc >= 0)
		rc = md_tree_parse(m);
	if (rc >= 0)
		rc = md_prepare_scan(m);
	if (rc >= 0)
		rc = md_scan(m);
	if (rc >= 0)
		rc = finish(m);
	if (rc < 0) {
		reset(m);
		return rc;
	}
	return BRS_OK;
}

const struct brs_md_span_t *brs_md_spans(const brs_md_t *m, size_t *n) {
	*n = m->spans.n;
	return m->spans.v;
}

const struct brs_md_blob_ref_t *brs_md_blob_refs(const brs_md_t *m, size_t *n) {
	*n = m->refs.n;
	return m->refs.v;
}

const struct brs_md_conceal_t *brs_md_conceal(const brs_md_t *m, size_t *n) {
	*n = m->conceal.n;
	return m->conceal.v;
}

const struct brs_md_task_t *brs_md_tasks(const brs_md_t *m, size_t *n) {
	*n = m->tasks.n;
	return m->tasks.v;
}


/* =========================================================
 * plain text and title
 * ========================================================= */

static bool is_break(uint8_t c) { return c == '\n' || c == '\r'; }
static bool is_blank(uint8_t c) { return c == ' ' || c == '\t'; }

// the text of [a, b) without the hidden ranges: a run of white space with a line break or a
// separator in it becomes one space, other white space stays; nothing at the start or the end.
// *h is the first hidden range that may reach into [a, b)
static int render(const brs_md_t *m, uint32_t a, uint32_t b, size_t *h, brs_buf_t *out) {
	const uint8_t *s   = m->text.data;
	const size_t start = out->len;
	uint32_t ws		   = 0; // start of the pending white space (when ws_len)
	uint32_t ws_len	   = 0;
	bool brk		   = false;
	bool split		   = false; // hidden markup came after the pending white space
	for (uint32_t i = a; i < b;) {
		while (*h < m->hidden.n && m->hidden.v[*h].end <= i)
			(*h)++;
		if (*h < m->hidden.n && m->hidden.v[*h].start <= i) {
			brk |= m->hidden.v[*h].sep != 0;
			split = ws_len != 0;
			i	  = MIN(b, m->hidden.v[*h].end);
			continue;
		}
		const uint8_t c = s[i];
		if (is_break(c) || is_blank(c)) {
			// white space on both sides of hidden markup is no longer one run of the text
			brk |= is_break(c) || split;
			if (!ws_len && !brk)
				ws = i;
			ws_len++;
			i++;
			continue;
		}
		if (out->len > start) {
			if (brk)
				BRS_TRY(brs_buf_put_u8(out, ' '));
			else if (ws_len)
				BRS_TRY(brs_buf_append(out, s + ws, ws_len));
		}
		ws_len = 0;
		brk	   = false;
		split  = false;
		// the next hidden range or white space ends the run of ordinary bytes
		uint32_t j		   = i + 1;
		const uint32_t lim = *h < m->hidden.n ? MIN(b, m->hidden.v[*h].start) : b;
		while (j < lim && !is_break(s[j]) && !is_blank(s[j]))
			j++;
		BRS_TRY(brs_buf_append(out, s + i, j - i));
		i = j;
	}
	return BRS_OK;
}

int brs_md_plain(const brs_md_t *m, brs_buf_t *out) {
	size_t h = 0;
	BRS_TRY(render(m, 0, (uint32_t)m->text.len, &h, out));
	return brs_buf_cstr(out);
}

int brs_md_title(const brs_md_t *m, brs_buf_t *out) {
	const uint8_t *s   = m->text.data;
	const uint32_t len = (uint32_t)m->text.len;
	const size_t start = out->len;
	size_t h		   = 0;
	for (uint32_t a = 0; a < len;) {
		uint32_t b = a;
		while (b < len && !is_break(s[b]))
			b++;
		BRS_TRY(render(m, a, b, &h, out));
		if (out->len > start)
			break;
		a = b + (b < len && s[b] == '\r' && b + 1 < len && s[b + 1] == '\n' ? 2 : 1);
	}
	// at most TITLE_MAX code points, then no white space at the end
	size_t cps = 0, i = start;
	while (i < out->len && cps < TITLE_MAX) {
		i++;
		while (i < out->len && (out->data[i] & 0xc0) == 0x80)
			i++;
		cps++;
	}
	while (i > start && is_blank(out->data[i - 1]))
		i--;
	out->len = i;
	return brs_buf_cstr(out);
}


/* =========================================================
 * tags and blob links
 * ========================================================= */

// a string of the text (off, len) and its place in text order
struct md_item {
	uint32_t off;
	uint32_t len;
	uint32_t idx;
};

static int item_cmp_text(const uint8_t *s, const struct md_item *a, const struct md_item *b) {
	const uint32_t n = MIN(a->len, b->len);
	const int c		 = memcmp(s + a->off, s + b->off, n);
	if (c)
		return c;
	if (a->len != b->len)
		return a->len < b->len ? -1 : 1;
	return a->idx < b->idx ? -1 : a->idx > b->idx;
}

// a merge sort, since qsort has no context argument for the text (qsort_r differs between libcs)
static void item_sort(const uint8_t *s, struct md_item *v, struct md_item *tmp, size_t n) {
	if (n < 2)
		return;
	const size_t h = n / 2;
	item_sort(s, v, tmp, h);
	item_sort(s, v + h, tmp, n - h);
	size_t i = 0, j = h, k = 0;
	while (i < h && j < n)
		tmp[k++] = item_cmp_text(s, &v[i], &v[j]) <= 0 ? v[i++] : v[j++];
	while (i < h)
		tmp[k++] = v[i++];
	while (j < n)
		tmp[k++] = v[j++];
	memcpy(v, tmp, n * sizeof *v);
}

static int idx_cmp(const void *pa, const void *pb) {
	const struct md_item *a = pa, *b = pb;
	return a->idx < b->idx ? -1 : a->idx > b->idx;
}

// append the items that differ from every earlier one (by bytes) in text order, each with a NUL
static int put_unique(const uint8_t *s, struct md_item *v, size_t n, brs_buf_t *out, size_t *count) {
	*count = 0;
	if (!n)
		return BRS_OK;
	struct md_item *tmp = malloc(n * sizeof *tmp);
	if (!tmp)
		return BRS_ERR_NOMEM;
	item_sort(s, v, tmp, n);
	size_t k = 0;
	for (size_t i = 0; i < n; i++)
		if (i == 0 || v[i].len != v[k - 1].len || memcmp(s + v[i].off, s + v[k - 1].off, v[i].len) != 0)
			v[k++] = v[i];
	free(tmp);
	qsort(v, k, sizeof *v, idx_cmp);
	for (size_t i = 0; i < k; i++) {
		BRS_TRY(brs_buf_append(out, s + v[i].off, v[i].len));
		BRS_TRY(brs_buf_put_u8(out, 0));
	}
	*count = k;
	return BRS_OK;
}

int brs_md_tags(const brs_md_t *m, brs_buf_t *out, size_t *n) {
	*n = 0;
	if (!m->tags.n)
		return BRS_OK;
	struct md_item *v = malloc(m->tags.n * sizeof *v);
	if (!v)
		return BRS_ERR_NOMEM;
	for (size_t i = 0; i < m->tags.n; i++)
		v[i] = (struct md_item){m->tags.v[i].start, m->tags.v[i].end - m->tags.v[i].start, (uint32_t)i};
	const int rc = put_unique(m->text.data, v, m->tags.n, out, n);
	free(v);
	return rc;
}

int brs_md_blobs(const brs_md_t *m, brs_buf_t *out, size_t *n) {
	*n = 0;
	if (!m->blobs.n)
		return BRS_OK;
	// compare lowercase copies, so "AB.." and "ab.." are one blob
	brs_buf_t low	  = BRS_BUF_INIT;
	struct md_item *v = malloc(m->blobs.n * sizeof *v);
	int rc			  = v ? brs_buf_reserve(&low, m->blobs.n * BRS_ID_HEX_LEN) : BRS_ERR_NOMEM;
	if (rc >= 0) {
		for (size_t i = 0; i < m->blobs.n; i++) {
			for (uint32_t j = 0; j < BRS_ID_HEX_LEN; j++) {
				uint8_t c			= m->text.data[m->blobs.v[i] + j];
				low.data[low.len++] = c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
			}
			v[i] = (struct md_item){(uint32_t)(i * BRS_ID_HEX_LEN), BRS_ID_HEX_LEN, (uint32_t)i};
		}
		rc = put_unique(low.data, v, m->blobs.n, out, n);
	}
	free(v);
	brs_buf_free(&low);
	return rc;
}
