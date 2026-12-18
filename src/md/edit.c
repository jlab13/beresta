#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utf8proc.h>

#include "md/edit.h"
#include "md/md_int.h"
#include "util/utf8.h"


/* =========================================================
 * Markdown editing commands
 *
 * Every command first finds the block structure of the whole text, line by line as CommonMark
 * does: the open containers (block quotes, list items) are matched from the outside in, new
 * ones start, a line that matches fewer may continue a paragraph lazily. So each line knows its
 * containers with the bytes of their markers. A command then collects changes (a byte range and
 * its new text each) and emit() makes them the one edit: from the first change to the last, less
 * what the old and the new text have in common at both ends.
 *
 * Positions are bytes inside, code points only at the API.
 * ========================================================= */

#define NONE UINT32_MAX

enum { BOX_ROOT, BOX_QUOTE, BOX_ITEM };

enum { SEG_NEW, SEG_CONT, SEG_LAZY };

enum { L_BLANK, L_TEXT, L_HEADING, L_SETEXT, L_BREAK, L_FENCE, L_CODE, L_FENCE_END, L_INDENTED };

// a container: the document (box 0), a block quote or a list item
struct box {
	uint8_t type;
	uint8_t bullet; // item: '-', '+' or '*'; 0 if ordered
	uint8_t delim;	// ordered: '.' or ')'
	int8_t task;	// item: -1 without a checkbox, 0 "[ ]", 1 "[x]"
	uint8_t ndigits;
	uint32_t parent;
	uint32_t line;	// its first line
	uint32_t last;	// its last line that is not blank
	uint32_t prev;	// item: the item before it in its list, NONE for the first
	uint32_t child; // while parsing: its last item, NONE once a block of another kind follows
	// item, bytes of its first line: indentation [ind, mark), marker [mark, mark_end), white space
	// [mark_end, body), the checkbox at task_pos, the text from text
	uint32_t ind, mark, mark_end, body, task_pos, text;
	uint32_t rcol;	// item: columns of its indentation
	uint32_t width; // item: columns from its indentation to its content: what a continuation line needs
	uint32_t num;	// ordered: the number
	// indent and outdent
	bool sel, done;
	int32_t delta;
	uint32_t newnum;
};

// a container on a line: the bytes of its marker ("> ", "  - ") on its first line, of its
// indentation on a continuation line; empty on a lazy line
struct seg {
	uint32_t box;
	uint32_t a, b;
	uint8_t how;
};

struct line {
	uint32_t start, end, next; // the content [start, end), the line break [end, next)
	uint32_t body;			   // past the container markers
	uint32_t text;			   // where the text starts: past white space, the checkbox, the '#'s
	uint32_t hash;			   // ATX heading: its '#'s
	uint32_t seg, nseg;		   // its containers in ed.segs, outer first
	uint32_t item;			   // the innermost item that starts on the line, NONE if none
	uint32_t ctx;			   // the innermost container with a marker or indentation on the line
	uint32_t ctx_child;		   // ctx's last item before the line (numbers of new items)
	uint8_t kind;
	uint8_t level; // heading level: ATX, or setext on the text line
	bool blank;	   // nothing but white space past the markers
};

// replace del bytes at pos with len bytes at ins of ed.ins; seq keeps the order of changes at a
// position (an insertion before a replacement there)
struct chg {
	uint32_t pos, del;
	uint32_t ins, len;
	uint32_t seq;
};

struct ed {
	const uint8_t *s;
	uint32_t len;
	MD_VEC(struct line) lines;
	MD_VEC(struct box) boxes;
	MD_VEC(struct seg) segs;
	MD_VEC(uint32_t) open; // open containers while parsing, outer first (the document not included)
	MD_VEC(struct chg) chg;
	brs_buf_t ins; // the texts of the changes
	brs_buf_t tmp;
	bool para;	// the innermost block is a paragraph the next line may continue
	bool fence; // in fenced code
	uint8_t fence_ch;
	uint32_t fence_len;
};


/* =========================================================
 * characters
 * ========================================================= */

static bool is_ws(uint8_t c) { return c == ' ' || c == '\t'; }

// c is one of the characters of set (never NUL)
static bool in_set(uint8_t c, const char *set) { return c && strchr(set, c); }

static uint32_t col_after(uint8_t c, uint32_t col) { return c == '\t' ? (col + 4) & ~3u : col + 1; }

static bool is_blank(const uint8_t *s, uint32_t p, uint32_t end) {
	while (p < end && is_ws(s[p]))
		p++;
	return p >= end;
}

// skip white space as long as the column stays within limit
static void ws_max(const uint8_t *s, uint32_t end, uint32_t *p, uint32_t *col, uint32_t limit) {
	while (*p < end && is_ws(s[*p]) && col_after(s[*p], *col) <= limit)
		*col = col_after(s[(*p)++], *col);
}

// skip white space until the column reaches need (a tab may go past it)
static void ws_need(const uint8_t *s, uint32_t end, uint32_t *p, uint32_t *col, uint32_t need) {
	while (*p < end && *col < need && is_ws(s[*p]))
		*col = col_after(s[(*p)++], *col);
}

struct marker {
	uint32_t end;
	uint32_t num;
	uint8_t bullet, delim, ndigits;
};

// a list item marker at q < end: "-", "+", "*" or 1-9 digits and "." or ")"; then white space
static bool list_marker(const uint8_t *s, uint32_t q, uint32_t end, struct marker *m) {
	memset(m, 0, sizeof *m);
	uint32_t r = q;
	if (s[r] == '-' || s[r] == '+' || s[r] == '*')
		m->bullet = s[r++];
	else {
		while (r < end && r - q < 10 && s[r] >= '0' && s[r] <= '9')
			m->num = m->num * 10 + (uint32_t)(s[r++] - '0');
		if (r == q || r - q > 9 || r >= end || (s[r] != '.' && s[r] != ')'))
			return false;
		m->ndigits = (uint8_t)(r - q);
		m->delim   = s[r++];
	}
	if (r < end && !is_ws(s[r]))
		return false;
	m->end = r;
	return true;
}

// three or more of '-', '*' or '_' and white space only
static bool thematic(const uint8_t *s, uint32_t q, uint32_t end) {
	const uint8_t c = s[q];
	if (c != '-' && c != '*' && c != '_')
		return false;
	uint32_t n = 0;
	for (uint32_t r = q; r < end; r++)
		if (s[r] == c)
			n++;
		else if (!is_ws(s[r]))
			return false;
	return n >= 3;
}

// the level of an ATX heading at q, 0 if none
static uint32_t atx(const uint8_t *s, uint32_t q, uint32_t end) {
	uint32_t r = q;
	while (r < end && s[r] == '#' && r - q < 7)
		r++;
	return r - q <= 6 && (r == end || is_ws(s[r])) ? r - q : 0;
}

// the length of an opening code fence at q, 0 if none
static uint32_t fence_open(const uint8_t *s, uint32_t q, uint32_t end) {
	const uint8_t c = s[q];
	if (c != '`' && c != '~')
		return 0;
	uint32_t r = q;
	while (r < end && s[r] == c)
		r++;
	if (r - q < 3)
		return 0;
	if (c == '`')
		for (uint32_t i = r; i < end; i++)
			if (s[i] == '`')
				return 0;
	return r - q;
}

// the level a setext underline at q gives, 0 if none
static uint8_t setext(const uint8_t *s, uint32_t q, uint32_t end) {
	const uint8_t c = s[q];
	if (c != '=' && c != '-')
		return 0;
	uint32_t r = q;
	while (r < end && s[r] == c)
		r++;
	return is_blank(s, r, end) ? (c == '=' ? 1 : 2) : 0;
}


/* =========================================================
 * the block structure
 * ========================================================= */

static int box_push(struct ed *e, const struct box *b, uint32_t *idx) {
	BRS_TRY(MD_RESERVE(&e->boxes, 1));
	*idx					 = (uint32_t)e->boxes.n;
	e->boxes.v[e->boxes.n++] = *b;
	return BRS_OK;
}

static int seg_push(struct ed *e, uint32_t box, uint32_t a, uint32_t b, uint8_t how) {
	BRS_TRY(MD_RESERVE(&e->segs, 1));
	e->segs.v[e->segs.n++] = (struct seg){box, a, b, how};
	return BRS_OK;
}

static int open_push(struct ed *e, uint32_t box) {
	BRS_TRY(MD_RESERVE(&e->open, 1));
	e->open.v[e->open.n++] = box;
	return BRS_OK;
}

static uint32_t top(const struct ed *e) { return e->open.n ? e->open.v[e->open.n - 1] : 0; }

// the containers from the k-th on end, and a paragraph in them
static void close_from(struct ed *e, size_t k) {
	if (e->open.n > k) {
		e->open.n = k;
		e->para	  = false;
	}
}

static int split_lines(struct ed *e) {
	const uint8_t *s = e->s;
	uint32_t p		 = 0;
	for (;;) {
		BRS_TRY(MD_RESERVE(&e->lines, 1));
		struct line *L = &e->lines.v[e->lines.n++];
		memset(L, 0, sizeof *L);
		L->start = p;
		while (p < e->len && s[p] != '\n' && s[p] != '\r')
			p++;
		L->end = p;
		if (p < e->len)
			p += s[p] == '\r' && p + 1 < e->len && s[p + 1] == '\n' ? 2 : 1;
		L->next = p;
		if (L->end == e->len)
			return BRS_OK;
	}
}

static int line_done(struct ed *e, uint32_t li, uint32_t body) {
	struct line *L = &e->lines.v[li];
	L->body		   = body;
	L->nseg		   = (uint32_t)e->segs.n - L->seg;
	L->blank	   = is_blank(e->s, body, L->end);
	L->ctx		   = 0;
	for (uint32_t k = L->nseg; k-- > 0;)
		if (e->segs.v[L->seg + k].how != SEG_LAZY) {
			L->ctx = e->segs.v[L->seg + k].box;
			break;
		}
	L->ctx_child = e->boxes.v[L->ctx].child;
	if (!L->blank) {
		for (uint32_t k = 0; k < L->nseg; k++)
			e->boxes.v[e->segs.v[L->seg + k].box].last = li;
		// a block in the innermost container: an item after it starts another list
		e->boxes.v[top(e)].child = NONE;
	}
	return BRS_OK;
}

// a new list item at q (its marker m), the line's content so far at p, column col
static int item_start(struct ed *e, uint32_t li, uint32_t p, uint32_t col, uint32_t q, uint32_t c, const struct marker *m, uint32_t *bi,
		uint32_t *body_out, uint32_t *bodyc_out) {
	const uint8_t *s   = e->s;
	const uint32_t end = e->lines.v[li].end;
	const uint32_t mc  = c + (m->end - q);
	uint32_t body = m->end, bc = mc;
	ws_need(s, end, &body, &bc, UINT32_MAX);
	if (body >= end || bc - mc > 4) {
		// no text yet, or indented code in the item: the content starts a column after the marker
		body = m->end;
		bc	 = body < end ? col_after(s[body++], mc) : mc + 1;
	}
	const uint32_t parent = top(e);
	struct box x		  = {
			.type	  = BOX_ITEM,
			.bullet	  = m->bullet,
			.delim	  = m->delim,
			.task	  = -1,
			.ndigits  = m->ndigits,
			.parent	  = parent,
			.line	  = li,
			.last	  = li,
			.prev	  = e->boxes.v[parent].child,
			.child	  = NONE,
			.ind	  = p,
			.mark	  = q,
			.mark_end = m->end,
			.body	  = body,
			.task_pos = NONE,
			.text	  = body,
			.rcol	  = c - col,
			.width	  = bc - col,
			.num	  = m->num,
	};
	if (body + 3 <= end && s[body] == '[' && in_set(s[body + 1], " xX") && s[body + 2] == ']' && (body + 3 == end || is_ws(s[body + 3]))) {
		x.task	   = s[body + 1] != ' ';
		x.task_pos = body;
		x.text	   = body + 3;
		while (x.text < end && is_ws(s[x.text]))
			x.text++;
	}
	BRS_TRY(box_push(e, &x, bi));
	e->boxes.v[parent].child = *bi;
	*body_out				 = body;
	*bodyc_out				 = bc;
	return BRS_OK;
}

static int parse_line(struct ed *e, uint32_t li) {
	const uint8_t *s   = e->s;
	struct line *L	   = &e->lines.v[li];
	const uint32_t end = L->end;
	// col is where the next container measures its indentation from, pc the column of p: past it
	// when a tab is only partly the indentation of a container (CommonMark's partial tabs)
	uint32_t p = L->start, col = 0, pc = 0, bi;
	size_t matched = 0;
	L->seg		   = (uint32_t)e->segs.n;
	L->item		   = NONE;

	// the open containers go on: a quote with its '>', an item with enough indentation or a blank line
	for (; matched < e->open.n; matched++) {
		bi		   = e->open.v[matched];
		uint32_t q = p, c = pc, next;
		if (e->boxes.v[bi].type == BOX_QUOTE) {
			ws_max(s, end, &q, &c, col + 3);
			if (q >= end || s[q] != '>')
				break;
			c++;
			if (++q < end && is_ws(s[q]))
				c = col_after(s[q++], c);
			next = c;
		} else if (!is_blank(s, p, end)) {
			next = col + e->boxes.v[bi].width;
			ws_need(s, end, &q, &c, next);
			if (c < next)
				break;
		} else
			next = col;
		BRS_TRY(seg_push(e, bi, p, q, SEG_CONT));
		p	= q;
		pc	= c;
		col = next;
	}
	const bool all = matched == e->open.n;

	// fenced code goes on as long as its containers do
	if (e->fence && all) {
		uint32_t q = p, c = pc, r;
		ws_max(s, end, &q, &c, col + 3);
		for (r = q; r < end && s[r] == e->fence_ch;)
			r++;
		L->kind	 = r - q >= e->fence_len && is_blank(s, r, end) ? L_FENCE_END : L_CODE;
		L->text	 = q;
		e->fence = L->kind == L_CODE;
		return line_done(e, li, p);
	}
	e->fence = false;

	// new containers
	size_t nnew = 0;
	for (;;) {
		uint32_t q = p, c = pc;
		ws_max(s, end, &q, &c, col + 3);
		if (q >= end || is_ws(s[q]))
			break;
		struct marker m;
		if (s[q] == '>') {
			if (!nnew)
				close_from(e, matched);
			const struct box b		   = {.type = BOX_QUOTE, .parent = top(e), .line = li, .last = li, .prev = NONE, .child = NONE};
			e->boxes.v[b.parent].child = NONE;
			BRS_TRY(box_push(e, &b, &bi));
			c++;
			if (++q < end && is_ws(s[q]))
				c = col_after(s[q++], c);
		} else if (list_marker(s, q, end, &m) && !thematic(s, q, end)) {
			// a list may interrupt a paragraph only at 1, and not with a marker alone ("-" may be a
			// setext underline); CommonMark wants text after it too, but "- " is the item being written
			if (e->para && all && !nnew && (m.end == end || (!m.bullet && m.num != 1)))
				break;
			if (!nnew)
				close_from(e, matched);
			BRS_TRY(item_start(e, li, p, col, q, c, &m, &bi, &q, &c));
			L		= &e->lines.v[li];
			L->item = bi;
		} else
			break;
		BRS_TRY(seg_push(e, bi, p, q, SEG_NEW));
		BRS_TRY(open_push(e, bi));
		p	= q;
		col = pc = c;
		nnew++;
		e->para = false;
	}

	// a line that matched fewer containers continues their paragraph, unless it starts a block
	if (!all && !nnew) {
		uint32_t q = p, c = pc;
		ws_need(s, end, &q, &c, UINT32_MAX);
		const bool text = q < end && (c - col >= 4 || (!fence_open(s, q, end) && !atx(s, q, end) && !thematic(s, q, end)));
		if (e->para && text) {
			for (size_t k = matched; k < e->open.n; k++)
				BRS_TRY(seg_push(e, e->open.v[k], p, p, SEG_LAZY));
		} else
			close_from(e, matched);
	}

	// the leaf block
	uint32_t q = p, c = pc, n;
	ws_need(s, end, &q, &c, UINT32_MAX);
	L->text = q;
	if (q >= end) {
		L->kind = L_BLANK;
		e->para = false;
	} else if (c - col >= 4)
		L->kind = e->para ? L_TEXT : L_INDENTED;
	else if ((n = fence_open(s, q, end))) {
		L->kind		 = L_FENCE;
		e->fence	 = true;
		e->fence_ch	 = s[q];
		e->fence_len = n;
		e->para		 = false;
	} else if (e->para && all && !nnew && (n = setext(s, q, end))) {
		L->kind					 = L_SETEXT;
		e->lines.v[li - 1].level = (uint8_t)n;
		e->para					 = false;
	} else if (thematic(s, q, end)) {
		L->kind = L_BREAK;
		e->para = false;
	} else if ((n = atx(s, q, end))) {
		L->kind	 = L_HEADING;
		L->level = (uint8_t)n;
		L->hash	 = q;
		for (q += n; q < end && is_ws(s[q]);)
			q++;
		L->text = q;
		e->para = false;
	} else {
		L->kind = L_TEXT;
		e->para = true;
	}
	if (L->item != NONE && e->boxes.v[L->item].task >= 0 && L->kind == L_TEXT)
		L->text = e->boxes.v[L->item].text;
	return line_done(e, li, p);
}

static void ed_free(struct ed *e) {
	free(e->lines.v);
	free(e->boxes.v);
	free(e->segs.v);
	free(e->open.v);
	free(e->chg.v);
	brs_buf_free(&e->ins);
	brs_buf_free(&e->tmp);
}

static int ed_init(struct ed *e, const char *text, size_t len) {
	memset(e, 0, sizeof *e);
	if (!text && len)
		return BRS_ERR_INVALID;
	if (len >= UINT32_MAX)
		return BRS_ERR_RANGE;
	if (len && !brs_utf8_valid(text, len))
		return BRS_ERR_INVALID;
	e->s				  = (const uint8_t *)(text ? text : "");
	e->len				  = (uint32_t)len;
	const struct box root = {.type = BOX_ROOT, .parent = NONE, .prev = NONE, .child = NONE};
	uint32_t bi;
	BRS_TRY(box_push(e, &root, &bi));
	BRS_TRY(split_lines(e));
	for (uint32_t li = 0; li < e->lines.n; li++)
		BRS_TRY(parse_line(e, li));
	return BRS_OK;
}


/* =========================================================
 * positions
 * ========================================================= */

static int byte_of(const struct ed *e, uint32_t cp, uint32_t *b) {
	uint32_t n = 0;
	for (uint32_t i = 0; i < e->len; i++)
		if ((e->s[i] & 0xc0) != 0x80) {
			if (n == cp) {
				*b = i;
				return BRS_OK;
			}
			n++;
		}
	if (n != cp)
		return BRS_ERR_RANGE;
	*b = e->len;
	return BRS_OK;
}

static uint32_t cps(const uint8_t *s, uint32_t a, uint32_t b) {
	uint32_t n = 0;
	for (uint32_t i = a; i < b; i++)
		n += (s[i] & 0xc0) != 0x80;
	return n;
}

// the columns of [start, p) of a line
static uint32_t col_of(const struct ed *e, uint32_t start, uint32_t p) {
	uint32_t c = 0;
	for (uint32_t i = start; i < p; i++)
		if ((e->s[i] & 0xc0) != 0x80)
			c = col_after(e->s[i], c);
	return c;
}

static uint32_t line_of(const struct ed *e, uint32_t b) {
	size_t lo = 0, hi = e->lines.n;
	while (hi - lo > 1) {
		const size_t mid = lo + (hi - lo) / 2;
		if (e->lines.v[mid].start <= b)
			lo = mid;
		else
			hi = mid;
	}
	return (uint32_t)lo;
}

// the lines of a selection: the line of a through the line of b, not a line b only starts
static void sel_lines(const struct ed *e, uint32_t a, uint32_t b, uint32_t *l0, uint32_t *l1) {
	*l0 = line_of(e, a);
	*l1 = line_of(e, b);
	if (*l1 > *l0 && b == e->lines.v[*l1].start)
		(*l1)--;
}

static const struct seg *seg_of(const struct ed *e, const struct line *L, uint32_t box) {
	for (uint32_t k = 0; k < L->nseg; k++)
		if (e->segs.v[L->seg + k].box == box)
			return &e->segs.v[L->seg + k];
	return NULL;
}

static bool code_line(const struct line *L) {
	return L->kind == L_FENCE || L->kind == L_CODE || L->kind == L_FENCE_END || L->kind == L_INDENTED;
}

// the line break an inserted one copies: line li's, or on the last line the one before it; LF if
// the text has none
static void line_brk(const struct ed *e, uint32_t li, const char **brk, uint32_t *n) {
	const struct line *B = e->lines.v[li].next > e->lines.v[li].end || !li ? &e->lines.v[li] : &e->lines.v[li - 1];
	*brk				 = B->next > B->end ? (const char *)e->s + B->end : "\n";
	*n					 = B->next > B->end ? B->next - B->end : 1;
}


/* =========================================================
 * changes and the edit
 * ========================================================= */

static int change(struct ed *e, uint32_t pos, uint32_t del, const void *text, size_t len) {
	BRS_TRY(MD_RESERVE(&e->chg, 1));
	const size_t at = e->ins.len;
	BRS_TRY(brs_buf_append(&e->ins, text, len));
	e->chg.v[e->chg.n] = (struct chg){pos, del, (uint32_t)at, (uint32_t)len, (uint32_t)e->chg.n};
	e->chg.n++;
	return BRS_OK;
}

static int change_str(struct ed *e, uint32_t pos, uint32_t del, const char *str) { return change(e, pos, del, str, strlen(str)); }

// the text built in e->tmp
static int change_tmp(struct ed *e, uint32_t pos, uint32_t del) { return change(e, pos, del, e->tmp.data, e->tmp.len); }

static int put_spaces(brs_buf_t *b, uint32_t n) {
	while (n--)
		BRS_TRY(brs_buf_put_u8(b, ' '));
	return BRS_OK;
}

static int insert_spaces(struct ed *e, uint32_t pos, uint32_t n) {
	brs_buf_reset(&e->tmp);
	BRS_TRY(put_spaces(&e->tmp, n));
	return change_tmp(e, pos, 0);
}

// take n columns of the white space in [lo, anchor) of line L away, the nearest to anchor first
static int remove_cols(struct ed *e, const struct line *L, uint32_t lo, uint32_t anchor, uint32_t n) {
	uint32_t r = anchor;
	while (r > lo && is_ws(e->s[r - 1]))
		r--;
	const uint32_t ca = col_of(e, L->start, anchor), target = ca > n ? ca - n : 0;
	uint32_t q = r, c = col_of(e, L->start, r);
	while (q < anchor && c < target)
		c = col_after(e->s[q++], c);
	if (c <= target || q == r)
		return q < anchor ? change(e, q, anchor - q, NULL, 0) : BRS_OK;
	// a tab across the target column goes, spaces make up for it
	const uint32_t cp = col_of(e, L->start, q - 1);
	brs_buf_reset(&e->tmp);
	BRS_TRY(put_spaces(&e->tmp, target - cp));
	return change_tmp(e, q - 1, anchor - (q - 1));
}

// a selection end: a byte of the old text, on which side of a change right there it stays, and
// code points to add after
struct pin {
	uint32_t pos;
	bool after;
	uint32_t plus;
};

static uint32_t map_pin(const struct ed *e, struct pin pin) {
	int64_t delta = 0;
	for (size_t i = 0; i < e->chg.n; i++) {
		const struct chg *c = &e->chg.v[i];
		if (pin.pos < c->pos || (pin.pos == c->pos && (c->del || !pin.after)))
			break;
		const uint32_t ins = cps(e->ins.data, c->ins, c->ins + c->len);
		if (pin.pos < c->pos + c->del)
			return (uint32_t)(cps(e->s, 0, c->pos) + delta + ins + pin.plus);
		delta += (int64_t)ins - cps(e->s, c->pos, c->pos + c->del);
	}
	return (uint32_t)(cps(e->s, 0, pin.pos) + delta + pin.plus);
}

static int chg_cmp(const void *pa, const void *pb) {
	const struct chg *a = pa, *b = pb;
	if (a->pos != b->pos)
		return a->pos < b->pos ? -1 : 1;
	return a->seq < b->seq ? -1 : a->seq > b->seq;
}

// the changes as one edit, the selection mapped through them
static int emit(struct ed *e, struct pin sa, struct pin sb, struct brs_md_edit_t *edit, brs_buf_t *out) {
	if (e->chg.n > 1)
		qsort(e->chg.v, e->chg.n, sizeof *e->chg.v, chg_cmp);
	// none should overlap; one that does is left out
	size_t n = 0;
	for (size_t i = 0; i < e->chg.n; i++)
		if (!n || e->chg.v[i].pos >= e->chg.v[n - 1].pos + e->chg.v[n - 1].del)
			e->chg.v[n++] = e->chg.v[i];
	e->chg.n				 = n;
	struct brs_md_edit_t res = {0, 0, map_pin(e, sa), map_pin(e, sb)};
	if (res.sel_end < res.sel_start)
		res.sel_end = res.sel_start;
	const size_t out0 = out->len;
	if (!n) {
		res.pos = res.sel_start;
		BRS_TRY(brs_buf_cstr(out));
		*edit = res;
		return BRS_OK;
	}
	const uint32_t a = e->chg.v[0].pos, b = e->chg.v[n - 1].pos + e->chg.v[n - 1].del;
	uint32_t cur = a;
	int rc		 = brs_buf_reserve(out, 0);
	for (size_t i = 0; i < n && rc >= 0; i++) {
		const struct chg *c = &e->chg.v[i];
		rc					= brs_buf_append(out, e->s + cur, c->pos - cur);
		if (rc >= 0)
			rc = brs_buf_append(out, e->ins.data + c->ins, c->len);
		cur = c->pos + c->del;
	}
	if (rc < 0) {
		out->len = out0;
		return rc;
	}
	// what the old and the new text have in common at both ends is no change
	uint8_t *nw			  = out->data + out0;
	const uint32_t oldlen = b - a, newlen = (uint32_t)(out->len - out0);
	uint32_t k = 0, j = 0;
	while (k < oldlen && k < newlen && e->s[a + k] == nw[k])
		k++;
	while (k > 0 && ((k < oldlen && (e->s[a + k] & 0xc0) == 0x80) || (k < newlen && (nw[k] & 0xc0) == 0x80)))
		k--;
	while (j < oldlen - k && j < newlen - k && e->s[b - 1 - j] == nw[newlen - 1 - j])
		j++;
	while (j > 0 && (e->s[b - j] & 0xc0) == 0x80)
		j--;
	memmove(nw, nw + k, newlen - k - j);
	out->len = out0 + newlen - k - j;
	res.pos	 = cps(e->s, 0, a + k);
	res.del	 = cps(e->s, a + k, b - j);
	BRS_TRY(brs_buf_cstr(out));
	*edit = res;
	return BRS_OK;
}


/* =========================================================
 * markers
 * ========================================================= */

static uint32_t next_num(const struct box *x) { return x->num < 999999999 ? x->num + 1 : x->num; }

// a number as the item writes it: leading zeros kept
static int put_num(const struct ed *e, const struct box *x, uint32_t num, brs_buf_t *t) {
	const int pad = x->ndigits > 1 && e->s[x->mark] == '0' ? x->ndigits : 1;
	return brs_buf_printf(t, "%0*u", pad, (unsigned)num);
}

static int put_marker(const struct ed *e, const struct box *x, uint32_t num, brs_buf_t *t) {
	if (x->bullet)
		return brs_buf_put_u8(t, x->bullet);
	BRS_TRY(put_num(e, x, num, t));
	return brs_buf_put_u8(t, x->delim);
}

// the white space between an item's marker and its content (one space if none)
static int put_spacing(const struct ed *e, const struct box *x, brs_buf_t *t) {
	if (x->body == x->mark_end)
		return brs_buf_put_u8(t, ' ');
	return brs_buf_append(t, e->s + x->mark_end, x->body - x->mark_end);
}

static int renumber(struct ed *e, uint32_t bi, uint32_t num) {
	const struct box *x = &e->boxes.v[bi];
	if (x->bullet || num == x->num)
		return BRS_OK;
	brs_buf_reset(&e->tmp);
	BRS_TRY(put_num(e, x, num, &e->tmp));
	return change_tmp(e, x->mark, x->mark_end - 1 - x->mark);
}

// move the lines of item bi by delta columns: its first line (if first) at the marker, the others
// after its own indentation. White space is taken from the indentation of box lo on (the parent
// when the item moves out of it)
static int shift_lines(struct ed *e, uint32_t bi, int32_t delta, uint32_t lo, bool first) {
	const struct box x = e->boxes.v[bi];
	for (uint32_t li = first ? x.line : x.line + 1; delta && li <= x.last; li++) {
		const struct line *L = &e->lines.v[li];
		const struct seg *g	 = seg_of(e, L, bi);
		if (!g || g->how == SEG_LAZY || (L->blank && g->how != SEG_NEW))
			continue;
		const uint32_t anchor = g->how == SEG_NEW ? x.mark : g->b;
		if (delta > 0)
			BRS_TRY(insert_spaces(e, anchor, (uint32_t)delta));
		else {
			const struct seg *lg = seg_of(e, L, lo);
			BRS_TRY(remove_cols(e, L, lg && lg->how != SEG_LAZY ? lg->a : g->a, anchor, (uint32_t)-delta));
		}
	}
	return BRS_OK;
}


/* =========================================================
 * Return
 * ========================================================= */

// the container markers of line L for the line after it: quotes and continuation indentation
// as they are, an item that starts on L as white space of its width; or, if next, the
// innermost item as the marker of the item after it
static int prefix(const struct ed *e, const struct line *L, bool next, brs_buf_t *t) {
	for (uint32_t k = 0; k < L->nseg; k++) {
		const struct seg *g = &e->segs.v[L->seg + k];
		const struct box *x = &e->boxes.v[g->box];
		if (g->how == SEG_LAZY)
			continue;
		if (g->how == SEG_CONT || x->type == BOX_QUOTE) {
			BRS_TRY(brs_buf_append(t, e->s + g->a, g->b - g->a));
			continue;
		}
		BRS_TRY(brs_buf_append(t, e->s + x->ind, x->mark - x->ind));
		if (next && k + 1 == L->nseg) {
			BRS_TRY(put_marker(e, x, next_num(x), t));
			BRS_TRY(put_spacing(e, x, t));
			if (x->task >= 0)
				BRS_TRY(brs_buf_append(t, "[ ] ", 4));
		} else {
			BRS_TRY(put_spaces(t, x->mark_end - x->mark));
			BRS_TRY(put_spacing(e, x, t));
		}
	}
	return BRS_OK;
}

// whether text typed on line li, its containers before seg k kept, would continue the paragraph
// of the line before lazily: a paragraph in a container the line leaves
static bool lazy_after(const struct ed *e, uint32_t li, uint32_t k) {
	if (!li)
		return false;
	const struct line *P = &e->lines.v[li - 1], *L = &e->lines.v[li];
	if (P->kind != L_TEXT || !P->nseg)
		return false;
	const uint32_t box = e->segs.v[P->seg + P->nseg - 1].box;
	for (uint32_t i = 0; i < k; i++)
		if (e->segs.v[L->seg + i].box == box)
			return false;
	return true;
}

// Return on an item or a quote line with no text (g its innermost container written on it): the
// container ends there. If the text typed next would continue the paragraph above lazily (and
// be styled as part of it), a blank line comes first
static int end_container(struct ed *e, uint32_t li, const struct seg *g, const char *brk, size_t brk_len, struct brs_md_edit_t *edit,
		brs_buf_t *out) {
	const struct line *L  = &e->lines.v[li];
	const struct pin pin  = {L->end, true, 0};
	const struct box *x	  = &e->boxes.v[g->box];
	const struct seg *pg  = g > &e->segs.v[L->seg] ? g - 1 : NULL;
	const struct box *par = pg ? &e->boxes.v[pg->box] : NULL;
	brs_buf_t *t		  = &e->tmp;
	brs_buf_reset(t);
	if (x->type == BOX_ITEM && par && par->type == BOX_ITEM && pg->how == SEG_CONT) {
		// a nested item becomes the item after its parent
		BRS_TRY(brs_buf_append(t, e->s + par->ind, par->mark - par->ind));
		BRS_TRY(put_marker(e, par, next_num(par), t));
		BRS_TRY(put_spacing(e, par, t));
		if (par->task >= 0)
			BRS_TRY(brs_buf_append(t, "[ ] ", 4));
		BRS_TRY(change_tmp(e, pg->a, L->end - pg->a));
	} else if (lazy_after(e, li, (uint32_t)(g - &e->segs.v[L->seg]))) {
		// the outer markers on a blank line, then again for the text
		uint32_t r = g->a;
		while (r > L->start && is_ws(e->s[r - 1]))
			r--;
		BRS_TRY(brs_buf_append(t, e->s + L->start, r - L->start));
		BRS_TRY(brs_buf_append(t, brk, brk_len));
		BRS_TRY(brs_buf_append(t, e->s + L->start, g->a - L->start));
		BRS_TRY(change_tmp(e, L->start, L->end - L->start));
	} else
		BRS_TRY(change(e, g->a, L->end - g->a, NULL, 0));
	return emit(e, pin, pin, edit, out);
}

static int newline(struct ed *e, uint32_t caret, struct brs_md_edit_t *edit, brs_buf_t *out) {
	uint32_t b;
	BRS_TRY(byte_of(e, caret, &b));
	const uint32_t li	 = line_of(e, b);
	const struct line *L = &e->lines.v[li];
	if (b > L->end) // between CR and LF
		b = L->end;
	if (b < L->body)
		return BRS_DONE;
	const char *brk;
	uint32_t brk_len;
	line_brk(e, li, &brk, &brk_len);
	brs_buf_t *t = &e->tmp;
	brs_buf_reset(t);
	BRS_TRY(brs_buf_append(t, brk, brk_len));

	// the innermost container written on the line (an item goes on over a blank line unwritten)
	const struct seg *g = NULL;
	for (uint32_t k = L->nseg; k-- > 0 && !g;)
		if (e->segs.v[L->seg + k].how == SEG_NEW ||
				(e->segs.v[L->seg + k].how == SEG_CONT && e->segs.v[L->seg + k].b > e->segs.v[L->seg + k].a))
			g = &e->segs.v[L->seg + k];
	const struct box *x = g ? &e->boxes.v[g->box] : NULL;
	const bool code		= L->kind == L_FENCE || L->kind == L_CODE;
	// in the checkbox: as at the start of the text (a new task before this one)
	if (L->item != NONE && b < e->boxes.v[L->item].text)
		b = e->boxes.v[L->item].text;
	if (!code && g && (g->how == SEG_NEW || (g->how == SEG_CONT && x->type == BOX_QUOTE))) {
		// an item or a quote: the next one, or the end of an empty one
		if (is_blank(e->s, g->how == SEG_NEW && x->type == BOX_ITEM ? x->text : L->body, L->end))
			return end_container(e, li, g, brk, brk_len, edit, out);
		BRS_TRY(prefix(e, L, true, t));
	} else {
		// the containers and the indentation go on
		BRS_TRY(prefix(e, L, false, t));
		uint32_t q = L->body;
		while (q < b && is_ws(e->s[q]))
			q++;
		BRS_TRY(brs_buf_append(t, e->s + L->body, q - L->body));
		if (t->len == brk_len)
			return BRS_DONE;
	}
	BRS_TRY(change_tmp(e, b, 0));
	const struct pin pin = {b, true, 0};
	return emit(e, pin, pin, edit, out);
}


/* =========================================================
 * Tab and Shift-Tab
 * ========================================================= */

// mark the items of the lines l0 to l1: the outermost one starting on each line, and the one the
// first line is in; not one in another marked. False if there is none
static bool mark_items(struct ed *e, uint32_t l0, uint32_t l1) {
	struct box *bx = e->boxes.v;
	bool any	   = false;
	for (uint32_t li = l0; li <= l1; li++) {
		const struct line *L = &e->lines.v[li];
		uint32_t found		 = NONE;
		for (uint32_t k = 0; k < L->nseg; k++) {
			const struct seg *g = &e->segs.v[L->seg + k];
			if (bx[g->box].type != BOX_ITEM)
				continue;
			if (g->how == SEG_NEW) {
				found = g->box;
				break;
			}
			if (li == l0)
				found = g->box;
		}
		if (found != NONE)
			bx[found].sel = any = true;
	}
	// an item in another one moves with it
	for (uint32_t bi = 1; bi < e->boxes.n; bi++)
		if (bx[bi].sel)
			for (uint32_t p = bx[bi].parent; p != NONE && bx[bi].sel; p = bx[p].parent)
				if (bx[p].sel)
					bx[bi].sel = false;
	return any;
}

static int indent(struct ed *e, uint32_t sa, uint32_t sb, bool deeper, struct brs_md_edit_t *edit, brs_buf_t *out) {
	uint32_t l0, l1;
	sel_lines(e, sa, sb, &l0, &l1);
	if (!mark_items(e, l0, l1))
		return BRS_DONE;
	struct box *bx = e->boxes.v;
	for (uint32_t bi = 1; bi < e->boxes.n; bi++) {
		struct box *x = &bx[bi];
		if (!x->sel)
			continue;
		const struct box *prev = x->prev != NONE ? &bx[x->prev] : NULL;
		int32_t delta		   = 0;
		uint32_t num = x->num, lo = bi;
		if (deeper) {
			if (prev && prev->done) {
				// the item before it moved: it follows, as its sibling
				delta = prev->delta;
				num	  = prev->newnum + 1;
			} else if (prev) {
				// the last child of the item before it, at the column of that one's content or children
				const struct box *c = prev->child != NONE ? &bx[prev->child] : NULL;
				delta				= (int32_t)(prev->width + (c ? c->rcol : 0)) - (int32_t)x->rcol;
				num					= c && !c->bullet ? c->num + 1 : 1;
			}
		} else {
			const struct box *par = &bx[x->parent];
			const struct seg *pg  = seg_of(e, &e->lines.v[x->line], x->parent);
			if (par->type == BOX_ITEM && pg && pg->how == SEG_CONT) {
				// the item after its parent
				delta = (int32_t)par->rcol - (int32_t)(par->width + x->rcol);
				lo	  = x->parent;
				if (prev && prev->done && prev->delta)
					num = prev->newnum + 1;
				else if (!par->bullet && !x->bullet && par->delim == x->delim)
					num = next_num(par);
			}
		}
		x->done	  = true;
		x->delta  = delta;
		x->newnum = num;
		if (delta) {
			BRS_TRY(shift_lines(e, bi, delta, lo, true));
			BRS_TRY(renumber(e, bi, num));
		}
	}
	const struct pin pa = {sa, true, 0}, pb = {sb, true, 0};
	return emit(e, pa, pb, edit, out);
}


/* =========================================================
 * bold, italic, strike-through, code
 * ========================================================= */

// a run of one marker character
struct run {
	uint32_t a, b;
	uint8_t ch;
};

#define RUNS 4

// the runs of characters of set next to from, going left (down to lim) or right (up to lim),
// the nearest first
static int runs(const uint8_t *s, uint32_t from, uint32_t lim, bool left, const char *set, struct run *r) {
	int n	   = 0;
	uint32_t p = from;
	while (n < RUNS && (left ? p > lim : p < lim)) {
		const uint8_t ch = left ? s[p - 1] : s[p];
		if (!in_set(ch, set))
			break;
		uint32_t q = p;
		if (left) {
			while (q > lim && s[q - 1] == ch)
				q--;
			r[n++] = (struct run){q, p, ch};
		} else {
			while (q < lim && s[q] == ch)
				q++;
			r[n++] = (struct run){p, q, ch};
		}
		p = q;
	}
	return n;
}

// the pair of runs around a text that makes the format (other markers may lie between): its
// index, and in *k how many characters of each run are its markers; -1 if none
static int find_pair(enum brs_md_format_t f, const struct run *l, int nl, const struct run *r, int nr, uint32_t *k) {
	for (int i = 0; i < nl && i < nr; i++) {
		if (l[i].ch != r[i].ch)
			return -1;
		const uint32_t m = MIN(l[i].b - l[i].a, r[i].b - r[i].a);
		const bool emph	 = l[i].ch == '*' || l[i].ch == '_';
		*k				 = f == BRS_MD_FORMAT_BOLD ? 2 : f == BRS_MD_FORMAT_ITALIC ? 1 : m;
		if ((f == BRS_MD_FORMAT_BOLD && emph && m >= 2) || (f == BRS_MD_FORMAT_ITALIC && emph && (m == 1 || m == 3)) ||
				(f == BRS_MD_FORMAT_STRIKE && l[i].ch == '~' && m <= 2) || f == BRS_MD_FORMAT_CODE)
			return i;
	}
	return -1;
}

// the markers that wrap [a, b): a code span takes more backticks than it holds, and a space
// before or after a backtick at its end
static int wrap(struct ed *e, enum brs_md_format_t f, uint32_t a, uint32_t b) {
	const char *mark = f == BRS_MD_FORMAT_BOLD ? "**" : f == BRS_MD_FORMAT_ITALIC ? "*" : f == BRS_MD_FORMAT_STRIKE ? "~~" : "`";
	if (f != BRS_MD_FORMAT_CODE) {
		BRS_TRY(change_str(e, a, 0, mark));
		return change_str(e, b, 0, mark);
	}
	uint32_t longest = 0, run = 0;
	for (uint32_t i = a; i < b; i++) {
		run		= e->s[i] == '`' ? run + 1 : 0;
		longest = MAX(longest, run);
	}
	const bool pad = a < b && (e->s[a] == '`' || e->s[b - 1] == '`');
	brs_buf_reset(&e->tmp);
	for (uint32_t i = 0; i <= longest; i++)
		BRS_TRY(brs_buf_put_u8(&e->tmp, '`'));
	if (pad)
		BRS_TRY(brs_buf_put_u8(&e->tmp, ' '));
	BRS_TRY(change_tmp(e, a, 0));
	brs_buf_reset(&e->tmp);
	if (pad)
		BRS_TRY(brs_buf_put_u8(&e->tmp, ' '));
	for (uint32_t i = 0; i <= longest; i++)
		BRS_TRY(brs_buf_put_u8(&e->tmp, '`'));
	return change_tmp(e, b, 0);
}

// a piece of the selection on one line
struct piece {
	uint32_t a, b;	 // the text to wrap
	uint32_t ca, cb; // inside the markers in the selection
	struct run l, r; // the runs of the markers found
	uint32_t k;
	bool on;
};

static int toggle_inline(struct ed *e, enum brs_md_format_t f, uint32_t sa, uint32_t sb, struct brs_md_edit_t *edit, brs_buf_t *out) {
	const char *set = f == BRS_MD_FORMAT_CODE ? "`" : "*_~";
	struct run l[RUNS], r[RUNS];
	uint32_t k;
	if (sa == sb) {
		const struct line *L = &e->lines.v[line_of(e, sa)];
		const uint32_t b	 = MIN(sa, L->end);
		if (code_line(L) || b < L->body)
			return BRS_DONE;
		const int i = find_pair(f, l, runs(e->s, b, L->body, true, set, l), r, runs(e->s, b, L->end, false, set, r), &k);
		if (i >= 0) {
			// an empty pair around the caret goes
			BRS_TRY(change(e, l[i].b - k, k, NULL, 0));
			BRS_TRY(change(e, r[i].a, k, NULL, 0));
			const struct pin pin = {b, false, 0};
			return emit(e, pin, pin, edit, out);
		}
		BRS_TRY(wrap(e, f, b, b));
		const struct pin pin = {b, false, cps(e->ins.data, e->chg.v[0].ins, e->chg.v[0].ins + e->chg.v[0].len)};
		return emit(e, pin, pin, edit, out);
	}

	uint32_t l0, l1;
	sel_lines(e, sa, sb, &l0, &l1);
	struct piece *pc = malloc((size_t)(l1 - l0 + 1) * sizeof *pc);
	if (!pc)
		return BRS_ERR_NOMEM;
	size_t n = 0;
	bool all = true;
	for (uint32_t li = l0; li <= l1; li++) {
		const struct line *L = &e->lines.v[li];
		if (L->kind != L_TEXT && L->kind != L_HEADING)
			continue;
		struct piece p = {.a = MAX(sa, L->text), .b = MIN(sb, L->end)};
		while (p.a < p.b && is_ws(e->s[p.a]))
			p.a++;
		while (p.b > p.a && is_ws(e->s[p.b - 1]))
			p.b--;
		if (p.a >= p.b)
			continue;
		for (p.ca = p.a; p.ca < p.b && in_set(e->s[p.ca], set);)
			p.ca++;
		for (p.cb = p.b; p.cb > p.ca && in_set(e->s[p.cb - 1], set);)
			p.cb--;
		const int i = find_pair(f, l, runs(e->s, p.ca, L->body, true, set, l), r, runs(e->s, p.cb, L->end, false, set, r), &p.k);
		if ((p.on = i >= 0)) {
			p.l = l[i];
			p.r = r[i];
		}
		all &= p.on;
		pc[n++] = p;
	}
	int rc = n ? BRS_OK : BRS_DONE;
	for (size_t i = 0; i < n && rc == BRS_OK; i++) {
		struct piece *p = &pc[i];
		if (all) {
			rc = change(e, p->l.b - p->k, p->k, NULL, 0);
			if (rc >= 0)
				rc = change(e, p->r.a, p->k, NULL, 0);
		} else if (!p->on) {
			rc	  = wrap(e, f, p->a, p->b);
			p->ca = p->a;
			p->cb = p->b;
		}
	}
	if (rc == BRS_OK) {
		const struct pin pa = {pc[0].ca, true, 0}, pb = {pc[n - 1].cb, false, 0};
		rc = emit(e, pa, pb, edit, out);
	}
	free(pc);
	return rc;
}


/* =========================================================
 * headings, tasks, lists, quotes
 * ========================================================= */

// a marker in front of the text of a line that is no item: a heading's '#'s go
static int line_marker(struct ed *e, const struct line *L, const char *mark) {
	if (L->kind == L_HEADING)
		return change_str(e, L->hash, L->text - L->hash, mark);
	return change_str(e, L->text, 0, mark);
}

static int remove_checkbox(struct ed *e, const struct box *x) { return change(e, x->task_pos, x->text - x->task_pos, NULL, 0); }

// an item's marker replaced: the lines after it keep their place in it
static int replace_marker(struct ed *e, uint32_t bi, const char *mark) {
	const struct box *x = &e->boxes.v[bi];
	const int32_t delta = (int32_t)strlen(mark) - (int32_t)(x->mark_end - x->mark);
	BRS_TRY(change_str(e, x->mark, x->mark_end - x->mark, mark));
	return shift_lines(e, bi, delta, bi, false);
}

// the closing '#'s of an ATX heading go
static int remove_closing(struct ed *e, const struct line *L) {
	uint32_t r = L->end, h;
	while (r > L->text && is_ws(e->s[r - 1]))
		r--;
	for (h = r; h > L->text && e->s[h - 1] == '#';)
		h--;
	if (h < r && h > L->text && is_ws(e->s[h - 1])) {
		while (h > L->text && is_ws(e->s[h - 1]))
			h--;
		return change(e, h, L->end - h, NULL, 0);
	}
	return BRS_OK;
}

static int heading(struct ed *e, uint32_t li, uint8_t level) {
	const struct line *L = &e->lines.v[li];
	const char *hashes	 = "### ";
	if (L->level == level)
		return BRS_OK;
	if (L->kind == L_HEADING) {
		if (level)
			return change(e, L->hash, L->level, hashes + 3 - level, level);
		BRS_TRY(change(e, L->hash, L->text - L->hash, NULL, 0));
		return remove_closing(e, L);
	}
	if (L->level) // setext: its underline goes
		BRS_TRY(change(e, L->end, e->lines.v[li + 1].end - L->end, NULL, 0));
	return level ? change(e, L->text, 0, hashes + 3 - level, (size_t)level + 1) : BRS_OK;
}

// the numbers of the lists a toggle makes, by parent container: the last one and its delimiter
// (another delimiter would start another list)
struct counter {
	uint32_t key, num;
	char delim;
};

// the counter of key; a new one counts on from item before (if ordered)
static struct counter *counter(const struct ed *e, struct counter *c, size_t *n, uint32_t key, uint32_t before) {
	for (size_t i = 0; i < *n; i++)
		if (c[i].key == key)
			return &c[i];
	const struct box *b = before != NONE && !e->boxes.v[before].bullet ? &e->boxes.v[before] : NULL;
	c[*n]				= (struct counter){key, b ? b->num : 0, b ? (char)b->delim : '.'};
	return &c[(*n)++];
}

static bool is_format(const struct ed *e, const struct line *L, enum brs_md_format_t f) {
	const struct box *x = L->item != NONE ? &e->boxes.v[L->item] : NULL;
	switch (f) {
	case BRS_MD_FORMAT_TASK:
		return x && x->task >= 0;
	// '*' and '+' are bullets (Notes' "•"), '-' dashes ("–"): two kinds of list, as in Notes and
	// for CommonMark too (another marker starts another list)
	case BRS_MD_FORMAT_BULLET:
		return x && x->bullet && x->bullet != '-' && x->task < 0;
	case BRS_MD_FORMAT_DASHED:
		return x && x->bullet == '-' && x->task < 0;
	case BRS_MD_FORMAT_NUMBERED:
		return x && !x->bullet && x->task < 0;
	default: {
		const struct seg *g = L->nseg ? &e->segs.v[L->seg] : NULL;
		return g && g->how != SEG_LAZY && e->boxes.v[g->box].type == BOX_QUOTE;
	}
	}
}

static int toggle_lines(struct ed *e, enum brs_md_format_t f, uint32_t sa, uint32_t sb, struct brs_md_edit_t *edit, brs_buf_t *out) {
	uint32_t l0, l1;
	sel_lines(e, sa, sb, &l0, &l1);
	const bool single = l0 == l1, quote = f == BRS_MD_FORMAT_QUOTE;
	// a quote takes every line but blank ones at the ends; the others text lines only
	if (quote && !single) {
		while (l0 < l1 && e->lines.v[l0].kind == L_BLANK)
			l0++;
		while (l1 > l0 && e->lines.v[l1].kind == L_BLANK)
			l1--;
	}
	uint32_t *lines		= malloc((size_t)(l1 - l0 + 1) * sizeof *lines);
	struct counter *cnt = malloc((size_t)(l1 - l0 + 1) * sizeof *cnt);
	size_t n = 0, ncnt = 0;
	bool all = true;
	int rc	 = lines && cnt ? BRS_OK : BRS_ERR_NOMEM;
	for (uint32_t li = l0; li <= l1 && rc >= 0; li++) {
		const struct line *L = &e->lines.v[li];
		if (!quote && (code_line(L) || L->kind == L_SETEXT || L->kind == L_BREAK || (L->kind == L_BLANK && !single)))
			continue;
		lines[n++] = li;
		all &= f == BRS_MD_FORMAT_HEADING || is_format(e, L, f);
	}
	if (!n && rc >= 0)
		rc = BRS_DONE;
	const uint8_t level = n ? e->lines.v[lines[0]].level : 0;
	for (size_t i = 0; i < n && rc == BRS_OK; i++) {
		const uint32_t li	 = lines[i];
		const struct line *L = &e->lines.v[li];
		const uint32_t bi	 = L->item;
		const struct box *x	 = bi != NONE ? &e->boxes.v[bi] : NULL;
		if (f == BRS_MD_FORMAT_HEADING) {
			rc = heading(e, li, level >= 3 ? 0 : (uint8_t)(level + 1));
			continue;
		}
		if (all) {
			// every line is one: the markers go
			if (quote) {
				const struct seg *g = &e->segs.v[L->seg];
				rc					= change(e, g->a, g->b - g->a, NULL, 0);
			} else if (f == BRS_MD_FORMAT_TASK && !x->bullet)
				rc = remove_checkbox(e, x);
			else
				rc = change(e, x->mark, (f == BRS_MD_FORMAT_TASK ? x->text : x->body) - x->mark, NULL, 0);
			continue;
		}
		if (f == BRS_MD_FORMAT_NUMBERED && x && !x->bullet) {
			// an ordered item keeps its number, and the ones after count on from it
			struct counter *c = counter(e, cnt, &ncnt, x->parent, NONE);
			c->num			  = x->num;
			c->delim		  = (char)x->delim;
			if (x->task >= 0)
				rc = remove_checkbox(e, x);
			continue;
		}
		if (is_format(e, L, f))
			continue;
		if (quote)
			rc = change_str(e, L->start, 0, L->kind == L_BLANK && !single ? ">" : "> ");
		else if (f == BRS_MD_FORMAT_TASK)
			rc = x ? change_str(e, x->body, 0, x->body == x->mark_end ? " [ ] " : "[ ] ") : line_marker(e, L, "- [ ] ");
		else if ((f == BRS_MD_FORMAT_BULLET || f == BRS_MD_FORMAT_DASHED) && !x)
			rc = line_marker(e, L, f == BRS_MD_FORMAT_DASHED ? "- " : "* ");
		else if (f == BRS_MD_FORMAT_BULLET || f == BRS_MD_FORMAT_DASHED) {
			// a task loses its checkbox; an item of the other kind (or ordered) changes its marker
			const char *mark = f == BRS_MD_FORMAT_DASHED ? "-" : "*";
			rc				 = x->task >= 0 ? remove_checkbox(e, x) : BRS_OK;
			if (rc >= 0 && x->bullet != (uint8_t)mark[0] && !(f == BRS_MD_FORMAT_BULLET && x->bullet == '+'))
				rc = replace_marker(e, bi, mark);
		} else {
			// numbered: from the number of the item before (in the text or made here) on
			struct counter *c = counter(e, cnt, &ncnt, x ? x->parent : L->ctx, x ? x->prev : L->ctx_child);
			c->num			  = MIN(c->num + 1, 999999999u);
			char mark[16];
			snprintf(mark, sizeof mark, x ? "%u%c" : "%u%c ", (unsigned)c->num, c->delim);
			if (!x)
				rc = line_marker(e, L, mark);
			else {
				rc = x->task >= 0 ? remove_checkbox(e, x) : BRS_OK;
				if (rc >= 0)
					rc = replace_marker(e, bi, mark);
			}
		}
	}
	if (rc == BRS_OK) {
		const struct pin pa = {sa, sa == sb, 0}, pb = {sb, true, 0};
		rc = e->chg.n ? emit(e, pa, pb, edit, out) : BRS_DONE;
	}
	free(lines);
	free(cnt);
	return rc;
}


/* =========================================================
 * title, headings, body
 * ========================================================= */

// whether line N, after a plain paragraph line, would join that paragraph: a setext underline,
// a list marker with nothing after it, an ordered item that may not interrupt a paragraph
static bool joins(const struct ed *e, const struct line *N) {
	const uint8_t *s = e->s;
	uint32_t q = N->start, c = 0;
	ws_max(s, N->end, &q, &c, 3);
	if (q >= N->end)
		return false;
	if (setext(s, q, N->end))
		return true;
	struct marker m;
	if (!list_marker(s, q, N->end, &m) || thematic(s, q, N->end))
		return false;
	return is_blank(s, m.end, N->end) || (!m.bullet && m.num != 1);
}

static int set_lines(struct ed *e, enum brs_md_format_t f, uint32_t sa, uint32_t sb, struct brs_md_edit_t *edit, brs_buf_t *out) {
	uint32_t l0, l1;
	sel_lines(e, sa, sb, &l0, &l1);
	const uint32_t level = f == BRS_MD_FORMAT_TITLE ? 1 : f == BRS_MD_FORMAT_HEADING2 ? 2 : f == BRS_MD_FORMAT_HEADING3 ? 3 : 0;
	const bool single	 = l0 == l1;
	bool any = false, underline = false;
	uint32_t first = NONE, last = NONE, caret = sa; // the first and last line made a paragraph
	for (uint32_t li = l0; li <= l1; li++) {
		const struct line *L = &e->lines.v[li];
		if (code_line(L) || L->kind == L_SETEXT || L->kind == L_BREAK)
			continue;
		if (L->blank && !single) {
			// a blank line between: its container markers go with the others
			if (L->end > L->start)
				BRS_TRY(change(e, L->start, L->end - L->start, NULL, 0));
			continue;
		}
		any = true;
		// the style it has already: a heading of the level, a plain paragraph line
		if (L->body == L->start && (level ? L->level == level : !L->level && L->kind != L_HEADING))
			continue;
		brs_buf_reset(&e->tmp);
		for (uint32_t i = 0; i < level; i++)
			BRS_TRY(brs_buf_put_u8(&e->tmp, '#'));
		if (level)
			BRS_TRY(brs_buf_put_u8(&e->tmp, ' '));
		// the containers' markers and indentation, a checkbox, '#'s: everything before the text
		BRS_TRY(change_tmp(e, L->start, L->text - L->start));
		if (L->kind == L_HEADING && !level)
			BRS_TRY(remove_closing(e, L));
		const bool setext_text = L->kind == L_TEXT && L->level && li + 1 < e->lines.n;
		if (setext_text)
			BRS_TRY(change(e, L->end, e->lines.v[li + 1].end - L->end, NULL, 0));
		if (sa == sb && sa >= L->start && sa < L->text)
			caret = L->text;
		if (!level) {
			first	  = first == NONE ? li : first;
			last	  = li;
			underline = setext_text;
		}
	}
	if (!any && !e->chg.n)
		return BRS_DONE;
	if (first != NONE) {
		// a body line must not continue a paragraph in a container lazily, nor take the line after
		// it in: a blank line between
		const char *brk;
		uint32_t n;
		const struct line *P = first ? &e->lines.v[first - 1] : NULL;
		if (P && P->kind == L_TEXT && P->nseg) {
			line_brk(e, first - 1, &brk, &n);
			BRS_TRY(change(e, P->end, 0, brk, n));
		}
		if (!underline && last + 1 < e->lines.n && joins(e, &e->lines.v[last + 1])) {
			line_brk(e, last, &brk, &n);
			BRS_TRY(change(e, e->lines.v[last].end, 0, brk, n));
		}
	}
	if (sa == sb) {
		const struct pin pin = {caret, level != 0, 0};
		return emit(e, pin, pin, edit, out);
	}
	const struct pin pa = {sa, false, 0}, pb = {sb, false, 0};
	return emit(e, pa, pb, edit, out);
}


/* =========================================================
 * code blocks
 * ========================================================= */

// the opening fence of the fenced block line li is in (or is a fence line of), NONE if none
static uint32_t fence_of(const struct ed *e, uint32_t li) {
	const struct line *v = e->lines.v;
	if (v[li].kind == L_FENCE_END)
		li--;
	while (li > 0 && v[li].kind == L_CODE)
		li--;
	return v[li].kind == L_FENCE ? li : NONE;
}

// lines a to b go, with one line break
static int delete_lines(struct ed *e, uint32_t a, uint32_t b) {
	const struct line *A = &e->lines.v[a], *B = &e->lines.v[b];
	if (B->next > B->end)
		return change(e, A->start, B->next - A->start, NULL, 0);
	if (a)
		return change(e, e->lines.v[a - 1].end, B->end - e->lines.v[a - 1].end, NULL, 0);
	return change(e, A->start, B->end - A->start, NULL, 0);
}

// a container starts on the line: its marker must stay
static bool starts_container(const struct ed *e, const struct line *L) {
	for (uint32_t k = 0; k < L->nseg; k++)
		if (e->segs.v[L->seg + k].how == SEG_NEW)
			return true;
	return false;
}

// the fence lines of the block opened on line f go
static int unwrap(struct ed *e, uint32_t f) {
	const uint32_t n = (uint32_t)e->lines.n;
	uint32_t end	 = f + 1;
	while (end < n && e->lines.v[end].kind == L_CODE)
		end++;
	const bool closed	 = end < n && e->lines.v[end].kind == L_FENCE_END;
	const struct line *F = &e->lines.v[f];
	if (!starts_container(e, F)) {
		if (closed && end == f + 1)
			return delete_lines(e, f, end);
		BRS_TRY(delete_lines(e, f, f));
	} else if (f + 1 < n && e->lines.v[f + 1].kind == L_CODE) {
		// the first code line comes up after the markers
		BRS_TRY(change(e, F->text, e->lines.v[f + 1].body - F->text, NULL, 0));
	} else
		BRS_TRY(change(e, F->text, F->end - F->text, NULL, 0));
	return closed ? delete_lines(e, end, end) : BRS_OK;
}

// lines l0 to l1 into a fence, inside the containers that go on through all of them (an item that
// starts on l0 is not one: its marker stays on its line)
static int wrap_lines(struct ed *e, uint32_t l0, uint32_t l1, uint32_t sa, uint32_t sb, struct brs_md_edit_t *edit, brs_buf_t *out) {
	const struct line *L0 = &e->lines.v[l0], *L1 = &e->lines.v[l1];
	uint32_t k = 0;
	for (bool ok = true; ok && k < L0->nseg; k += ok) {
		const struct seg *g = &e->segs.v[L0->seg + k];
		// a quote may start on the first line: its marker goes on the fence line, then again
		ok = g->how == SEG_CONT || (g->how == SEG_NEW && e->boxes.v[g->box].type == BOX_QUOTE);
		for (uint32_t li = l0 + 1; ok && li <= l1; li++) {
			const struct line *L = &e->lines.v[li];
			ok					 = k < L->nseg && e->segs.v[L->seg + k].box == g->box && e->segs.v[L->seg + k].how == SEG_CONT;
		}
	}
	// longer than a fence among the lines
	uint32_t ticks = 3;
	for (uint32_t li = l0; li <= l1; li++) {
		const struct line *L = &e->lines.v[li];
		uint32_t r			 = L->text;
		while (r < L->end && e->s[r] == '`')
			r++;
		if (r - L->text >= ticks)
			ticks = r - L->text + 1;
	}
	brs_buf_t pfx = BRS_BUF_INIT, *t = &e->tmp;
	int rc = brs_buf_reserve(&pfx, 0);
	for (uint32_t i = 0; i < k && rc >= 0; i++) {
		const struct seg *g = &e->segs.v[L0->seg + i];
		rc					= g->b > g->a ? brs_buf_append(&pfx, e->s + g->a, g->b - g->a) : put_spaces(&pfx, e->boxes.v[g->box].width);
	}
	const char *brk;
	uint32_t nb;
	const uint32_t at = k ? e->segs.v[L0->seg + k - 1].b : L0->start;
	struct pin pa = {MAX(sa, at), true, 0}, pb = {MIN(MAX(sb, at), L1->end), false, 0};
	brs_buf_reset(t);
	line_brk(e, l0, &brk, &nb);
	for (uint32_t i = 0; i < ticks && rc >= 0; i++)
		rc = brs_buf_put_u8(t, '`');
	if (rc >= 0)
		rc = brs_buf_append(t, brk, nb);
	if (rc >= 0)
		rc = brs_buf_append(t, pfx.data, pfx.len);
	const uint32_t open = cps(t->data, 0, (uint32_t)t->len);
	if (rc >= 0 && at == L1->end) {
		// an empty line: the fences around it in one insertion
		pa = pb = (struct pin){at, false, open};
	} else if (rc >= 0) {
		rc = change_tmp(e, at, 0);
		brs_buf_reset(t);
		if (sa == sb)
			pa = pb = (struct pin){pa.pos, pa.pos == at, 0};
	}
	line_brk(e, l1, &brk, &nb);
	if (rc >= 0)
		rc = brs_buf_append(t, brk, nb);
	if (rc >= 0)
		rc = brs_buf_append(t, pfx.data, pfx.len);
	for (uint32_t i = 0; i < ticks && rc >= 0; i++)
		rc = brs_buf_put_u8(t, '`');
	if (rc >= 0)
		rc = change_tmp(e, L1->end, 0);
	brs_buf_free(&pfx);
	return rc < 0 ? rc : emit(e, pa, pb, edit, out);
}

static int code_block(struct ed *e, uint32_t sa, uint32_t sb, struct brs_md_edit_t *edit, brs_buf_t *out) {
	uint32_t l0, l1;
	sel_lines(e, sa, sb, &l0, &l1);
	const uint32_t f = fence_of(e, l0);
	if (f == NONE || fence_of(e, l1) != f)
		return wrap_lines(e, l0, l1, sa, sb, edit, out);
	BRS_TRY(unwrap(e, f));
	const struct pin pa = {sa, true, 0}, pb = {sb, sa == sb, 0};
	return emit(e, pa, pb, edit, out);
}


/* =========================================================
 * Shift-Return
 * ========================================================= */

static int line_break(struct ed *e, uint32_t caret, struct brs_md_edit_t *edit, brs_buf_t *out) {
	uint32_t b;
	BRS_TRY(byte_of(e, caret, &b));
	const uint32_t li	 = line_of(e, b);
	const struct line *L = &e->lines.v[li];
	if (b > L->end) // between CR and LF
		b = L->end;
	if (b < L->body)
		return BRS_DONE;
	if (L->item != NONE && b < e->boxes.v[L->item].text)
		b = e->boxes.v[L->item].text;
	const char *brk;
	uint32_t n;
	line_brk(e, li, &brk, &n);
	brs_buf_t *t = &e->tmp;
	brs_buf_reset(t);
	BRS_TRY(brs_buf_append(t, brk, n));
	BRS_TRY(prefix(e, L, false, t));
	if (t->len == n)
		return BRS_DONE;
	BRS_TRY(change_tmp(e, b, 0));
	const struct pin pin = {b, true, 0};
	return emit(e, pin, pin, edit, out);
}


/* =========================================================
 * moving list items
 * ========================================================= */

// the ancestor of bi (or bi) whose parent is box, NONE if box does not hold it
static uint32_t child_of(const struct ed *e, uint32_t bi, uint32_t box) {
	for (uint32_t x = bi; x != NONE; x = e->boxes.v[x].parent)
		if (e->boxes.v[x].parent == box)
			return x;
	return NONE;
}

// the item after each in its list (from the links back)
static uint32_t *next_items(const struct ed *e) {
	uint32_t *nx = malloc(e->boxes.n * sizeof *nx);
	if (!nx)
		return NULL;
	for (size_t i = 0; i < e->boxes.n; i++)
		nx[i] = NONE;
	for (uint32_t bi = 1; bi < e->boxes.n; bi++)
		if (e->boxes.v[bi].type == BOX_ITEM && e->boxes.v[bi].prev != NONE)
			nx[e->boxes.v[bi].prev] = bi;
	return nx;
}

// the edit that turns e's text into b[0, blen), the selection [sel_start, sel_end) of the new text
static int diff_edit(const struct ed *e, const uint8_t *b, uint32_t blen, uint32_t sel_start, uint32_t sel_end, struct brs_md_edit_t *edit,
		brs_buf_t *out) {
	const uint8_t *a = e->s;
	uint32_t k = 0, j = 0;
	while (k < e->len && k < blen && a[k] == b[k])
		k++;
	while (k > 0 && ((k < e->len && (a[k] & 0xc0) == 0x80) || (k < blen && (b[k] & 0xc0) == 0x80)))
		k--;
	while (j < e->len - k && j < blen - k && a[e->len - 1 - j] == b[blen - 1 - j])
		j++;
	while (j > 0 && (a[e->len - j] & 0xc0) == 0x80)
		j--;
	BRS_TRY(brs_buf_append(out, b + k, blen - k - j));
	BRS_TRY(brs_buf_cstr(out));
	*edit = (struct brs_md_edit_t){cps(a, 0, k), cps(a, k, e->len - j), sel_start, sel_end};
	return BRS_OK;
}

// the items Q (in their new order) take the places P of the list (n of each): the indentation
// of the place, so the structure stays as it was, and an ordered one the number as written at the
// next ordered place; the lines in them move along. Made where they are, before they move
static int fit_items(struct ed *e, const uint32_t *P, const uint32_t *Q, uint32_t n) {
	const struct box *bx = e->boxes.v;
	for (uint32_t i = 0, on = 0; i < n; i++) {
		const struct box *b	 = &bx[Q[i]];
		const int32_t ind	 = (int32_t)bx[P[i]].rcol - (int32_t)b->rcol;
		const struct line *L = &e->lines.v[b->line];
		// the indentation first: an insertion before the replacement of the digits
		if (ind > 0)
			BRS_TRY(insert_spaces(e, b->mark, (uint32_t)ind));
		else if (ind < 0)
			BRS_TRY(remove_cols(e, L, b->ind, b->mark, (uint32_t)-ind));
		int32_t width = 0;
		while (!b->bullet && on < n && bx[P[on]].bullet)
			on++;
		if (!b->bullet && on < n) {
			const struct box *p = &bx[P[on++]];
			const uint32_t len = p->mark_end - 1 - p->mark, cur = b->mark_end - 1 - b->mark;
			if (len != cur || memcmp(e->s + p->mark, e->s + b->mark, len)) {
				BRS_TRY(change(e, b->mark, cur, e->s + p->mark, len));
				width = (int32_t)len - (int32_t)cur;
			}
		}
		BRS_TRY(shift_lines(e, Q[i], ind + width, Q[i], false));
	}
	return BRS_OK;
}

// the text of an edit made: text with del code points at pos replaced by ins
static int apply_edit(const uint8_t *s, uint32_t len, const struct brs_md_edit_t *ed, const brs_buf_t *ins, brs_buf_t *out) {
	const size_t a = brs_utf8_offset((const char *)s, len, ed->pos), b = brs_utf8_offset((const char *)s, len, ed->pos + ed->del);
	BRS_TRY(brs_buf_append(out, s, a));
	BRS_TRY(brs_buf_append(out, ins->data, ins->len));
	return brs_buf_append(out, s + b, len - b);
}

static int move_item(struct ed *e, uint32_t sa, uint32_t sb, bool down, struct brs_md_edit_t *edit, brs_buf_t *out) {
	uint32_t l0, l1;
	sel_lines(e, sa, sb, &l0, &l1);
	if (!mark_items(e, l0, l1))
		return BRS_DONE;
	const struct box *bx = e->boxes.v;
	uint32_t first = NONE, last = NONE;
	for (uint32_t bi = 1; bi < e->boxes.n; bi++)
		if (bx[bi].sel) {
			first = first == NONE ? bi : first;
			last  = bi;
		}
	// the list: of the first item, or further out until it holds all of them
	uint32_t list = bx[first].parent;
	for (uint32_t bi = first; bi < e->boxes.n; bi++)
		while (bx[bi].sel && child_of(e, bi, list) == NONE)
			list = bx[list].parent;
	uint32_t g0 = child_of(e, first, list), g1 = child_of(e, last, list);
	const struct pin pa = {sa, true, 0}, pb = {sb, true, 0};
	if (bx[g0].type != BOX_ITEM || bx[g1].type != BOX_ITEM)
		return emit(e, pa, pb, edit, out);
	uint32_t *nx = next_items(e), *P = NULL;
	if (!nx)
		return BRS_ERR_NOMEM;
	// the items from g0 on in its list, up to g1, and the one they swap with
	for (uint32_t x = g0, end = g1; x != NONE && bx[x].line <= bx[end].line; x = nx[x])
		g1 = x;
	const uint32_t other = down ? nx[g1] : bx[g0].prev;
	brs_buf_t ins1 = BRS_BUF_INIT, t1 = BRS_BUF_INIT, t2 = BRS_BUF_INIT;
	struct ed e1;
	memset(&e1, 0, sizeof e1);
	int rc = BRS_OK;
	if (other == NONE) {
		rc = emit(e, pa, pb, edit, out);
		goto done;
	}
	// A, the items first, and B after them trade places: from the indentation of the first item to
	// the end of the last line of the last one
	const uint32_t a0 = down ? g0 : other, a1 = down ? g1 : other, b0 = down ? other : g0, b1 = down ? other : g1;
	uint32_t n = 0, na = 0;
	for (uint32_t x = a0; x != NONE; x = nx[x]) {
		n++;
		na += x == a1 ? n : 0;
		if (x == b1)
			break;
	}
	if (!(P = malloc(2 * (size_t)n * sizeof *P))) {
		rc = BRS_ERR_NOMEM;
		goto done;
	}
	uint32_t *Q = P + n;
	for (uint32_t x = a0, i = 0; i < n; i++, x = nx[x])
		P[i] = x;
	for (uint32_t i = 0; i < n; i++)
		Q[i] = P[(i + na) % n];
	// first each item fits its new place, where it is
	struct brs_md_edit_t ed1;
	rc = fit_items(e, P, Q, n);
	if (rc >= 0)
		rc = emit(e, pa, pb, &ed1, &ins1);
	if (rc >= 0)
		rc = apply_edit(e->s, e->len, &ed1, &ins1, &t1);
	if (rc >= 0)
		rc = ed_init(&e1, (const char *)t1.data, t1.len);
	if (rc < 0)
		goto done;
	// then they move: the lines are the same, their prefixes before the items too
	const struct line *L = e1.lines.v;
	const uint32_t la = bx[a0].line, lb = bx[b0].line, al = bx[a1].last, bl = bx[b1].last;
	const uint32_t aa = L[la].start + (bx[a0].ind - e->lines.v[la].start), ae = L[al].end, an = L[al].next;
	const uint32_t ba = L[lb].start + (bx[b0].ind - e->lines.v[lb].start), be = L[bl].end;
	rc = brs_buf_append(&t2, t1.data, aa);
	if (rc >= 0)
		rc = brs_buf_append(&t2, t1.data + ba, be - ba);
	if (rc >= 0)
		rc = brs_buf_append(&t2, t1.data + ae, an - ae);
	if (rc >= 0)
		rc = brs_buf_append(&t2, t1.data + an, ba - an);
	if (rc >= 0)
		rc = brs_buf_append(&t2, t1.data + aa, ae - aa);
	if (rc >= 0)
		rc = brs_buf_append(&t2, t1.data + be, t1.len - be);
	if (rc < 0)
		goto done;
	// the selection goes with the moved items
	const uint32_t gs = down ? aa : ba, ge = down ? ae : be, at = down ? aa + (be - ba) + (ba - ae) : aa;
	const uint32_t s1 = (uint32_t)brs_utf8_offset((const char *)t1.data, t1.len, ed1.sel_start);
	const uint32_t s2 = (uint32_t)brs_utf8_offset((const char *)t1.data, t1.len, ed1.sel_end);
	const uint32_t p1 = at + (s1 < gs ? 0 : MIN(s1, ge) - gs), p2 = at + (s2 < gs ? 0 : MIN(s2, ge) - gs);
	rc = diff_edit(e, t2.data, (uint32_t)t2.len, cps(t2.data, 0, p1), cps(t2.data, 0, p2), edit, out);
done:
	ed_free(&e1);
	brs_buf_free(&ins1);
	brs_buf_free(&t1);
	brs_buf_free(&t2);
	free(P);
	free(nx);
	return rc;
}


/* =========================================================
 * rules and tables
 * ========================================================= */

// block, lines separated by '\n', on lines of its own at the caret: on the caret's line if it
// is blank, otherwise after it (after a blank line if it is a paragraph line); a line for the
// caret after it. In the containers of the line; the caret goes to byte at of block (past the
// end: the line after)
static int insert_block(struct ed *e, uint32_t caret, const char *block, size_t len, size_t at, struct brs_md_edit_t *edit,
		brs_buf_t *out) {
	uint32_t b;
	BRS_TRY(byte_of(e, caret, &b));
	uint32_t li			 = line_of(e, b);
	const struct line *L = &e->lines.v[li];
	if (L->kind == L_FENCE || L->kind == L_CODE || L->kind == L_INDENTED)
		return BRS_DONE;
	if (L->kind == L_TEXT && L->level && li + 1 < e->lines.n) // a setext heading: after its underline
		L = &e->lines.v[++li];
	const bool here = L->blank && L->item == NONE && !(li && e->lines.v[li - 1].kind == L_TEXT);
	const bool sep	= !here && L->kind == L_TEXT;
	const char *brk;
	uint32_t nb;
	line_brk(e, li, &brk, &nb);
	// the containers for each new line, a space after a '>'
	brs_buf_t pfx = BRS_BUF_INIT, *t = &e->tmp;
	int rc = prefix(e, L, false, &pfx);
	if (rc >= 0 && pfx.len && pfx.data[pfx.len - 1] == '>')
		rc = brs_buf_put_u8(&pfx, ' ');
	brs_buf_reset(t);
	if (rc >= 0 && sep) {
		// the blank line: the markers without the white space after them
		size_t n = pfx.len;
		while (n && is_ws(pfx.data[n - 1]))
			n--;
		rc = brs_buf_append(t, brk, nb);
		if (rc >= 0)
			rc = brs_buf_append(t, pfx.data, n);
	}
	if (rc >= 0 && !here)
		rc = brs_buf_append(t, brk, nb);
	if (rc >= 0)
		rc = brs_buf_append(t, pfx.data, pfx.len);
	size_t cat = SIZE_MAX;
	for (size_t i = 0; i < len && rc >= 0; i++) {
		if (i == at)
			cat = t->len;
		if (block[i] != '\n')
			rc = brs_buf_put_u8(t, (uint8_t)block[i]);
		else if ((rc = brs_buf_append(t, brk, nb)) >= 0)
			rc = brs_buf_append(t, pfx.data, pfx.len);
	}
	if (rc >= 0)
		rc = brs_buf_append(t, brk, nb);
	if (rc >= 0)
		rc = brs_buf_append(t, pfx.data, pfx.len);
	brs_buf_free(&pfx);
	if (rc < 0)
		return rc;
	if (cat == SIZE_MAX)
		cat = t->len;
	const uint32_t pos = here ? L->start : L->end;
	BRS_TRY(change_tmp(e, pos, here ? L->end - L->start : 0));
	const struct pin pin = {pos, false, cps(t->data, 0, (uint32_t)cat)};
	return emit(e, pin, pin, edit, out);
}


/* =========================================================
 * table commands
 *
 * A GFM pipe table: a header row with a pipe in it, a delimiter row of as many cells (dashes,
 * a colon at either end for the alignment), then rows up to a blank line or another block. All
 * of them are text lines in the same containers, none lazy; only the header may start a
 * container, as in "- | a |". A pipe after a backslash is part of the cell; one in a code span
 * ends it, as GFM and md's parser have it. A row with fewer cells has empty ones; one with more
 * keeps them as written (GFM does not show them, but they are the user's text).
 *
 * A command rewrites the whole table aligned, "| a   | bb |": a space inside each pipe, the
 * cells padded to the display width of their column, the delimiter cells dashes to it (3 at
 * least, the colons kept). The edit is the difference to the old text, so the rows a change
 * does not move are not written again.
 * ========================================================= */

enum { AL_LEFT = 1, AL_RIGHT = 2 };

struct tcell {
	uint32_t a, b;	 // the content without the white space around it, bytes of e->s; empty if a == b
	uint32_t lo, hi; // after the pipe before it (or the row's start), at the pipe after it (or the line end)
	uint32_t w;		 // the display width of the content
	uint32_t na, nb; // the content in the new table
};

struct trow {
	uint32_t li;	 // its line, NONE for a new row
	uint32_t n, n0;	 // its cells, and as written
	struct tcell *c; // room for one more than n
	uint32_t ns, ne; // in the new table: its first pipe, past its last
};

struct table {
	MD_VEC(struct trow) rows; // the header, the delimiter row, the body rows
	MD_VEC(uint8_t) align;	  // of each column
	MD_VEC(struct tcell) tmp;
	uint32_t ncols; // the header's cells
	uint32_t first, last;
};

static void table_free(struct table *t) {
	for (size_t i = 0; i < t->rows.n; i++)
		free(t->rows.v[i].c);
	free(t->rows.v);
	free(t->align.v);
	free(t->tmp.v);
}

// the columns text takes in a monospaced font: a wide character (CJK, most emoji) 2, combining
// marks nothing; per grapheme cluster, so a ZWJ sequence or a flag is one wide character
static uint32_t text_width(const uint8_t *s, uint32_t a, uint32_t b) {
	uint32_t w = 0, cw = 0;
	utf8proc_int32_t prev = -1, state = 0;
	while (a < b) {
		utf8proc_int32_t cp;
		const utf8proc_ssize_t n = utf8proc_iterate(s + a, b - a, &cp);
		if (n <= 0)
			break;
		a += (uint32_t)n;
		if (prev >= 0 && utf8proc_grapheme_break_stateful(prev, cp, &state)) {
			w += cw;
			cw = 0;
		}
		int c = utf8proc_charwidth(cp);
		if (cp == 0xfe0f || (cp >= 0x1f1e6 && cp <= 0x1f1ff) || cp == '\t') // emoji presentation, flags; a tab as a space
			c = cp == '\t' ? 1 : 2;
		cw	 = MAX(cw, (uint32_t)MAX(c, 0));
		prev = cp;
	}
	return w + cw;
}

uint32_t brs_md_text_width(const char *s, size_t len) { return len > UINT32_MAX ? 0 : text_width((const uint8_t *)s, 0, (uint32_t)len); }

// the cells of line L into t->tmp; whether it has a pipe
static int split_row(const struct ed *e, const struct line *L, struct table *t, bool *pipe) {
	const uint8_t *s = e->s;
	uint32_t p		 = L->body;
	*pipe			 = false;
	t->tmp.n		 = 0;
	while (p < L->end && is_ws(s[p]))
		p++;
	if (p < L->end && s[p] == '|') {
		*pipe = true;
		p++;
	}
	for (;;) {
		uint32_t q = p;
		while (q < L->end && !(s[q] == '|' && !(q > L->body && s[q - 1] == '\\')))
			q++;
		uint32_t a = p, b = q;
		while (a < b && is_ws(s[a]))
			a++;
		while (b > a && is_ws(s[b - 1]))
			b--;
		// white space after the last pipe is no cell
		if (q >= L->end && a == b && *pipe)
			return BRS_OK;
		BRS_TRY(MD_RESERVE(&t->tmp, 1));
		t->tmp.v[t->tmp.n++] = (struct tcell){a, b, p, q, text_width(s, a, b), 0, 0};
		if (q >= L->end)
			return BRS_OK;
		*pipe = true;
		p	  = q + 1;
	}
}

// a delimiter cell: dashes, a colon at either end
static bool delim_cell(const uint8_t *s, const struct tcell *c, uint8_t *al) {
	uint32_t a = c->a, b = c->b;
	*al = 0;
	if (a < b && s[a] == ':') {
		*al |= AL_LEFT;
		a++;
	}
	if (b > a && s[b - 1] == ':') {
		*al |= AL_RIGHT;
		b--;
	}
	if (a == b)
		return false;
	for (; a < b; a++)
		if (s[a] != '-')
			return false;
	return true;
}

static bool row_line(const struct line *L) { return L->kind == L_TEXT; }

// line li goes on with the text of line li - 1 in the same containers, starting none
static bool continues(const struct ed *e, uint32_t li) {
	const struct line *P = &e->lines.v[li - 1], *L = &e->lines.v[li];
	if (!row_line(P) || !row_line(L) || P->nseg != L->nseg)
		return false;
	for (uint32_t k = 0; k < L->nseg; k++) {
		const struct seg *g = &e->segs.v[L->seg + k], *f = &e->segs.v[P->seg + k];
		if (g->box != f->box || g->how != SEG_CONT || f->how == SEG_LAZY)
			return false;
	}
	return true;
}

static int add_row(struct table *t, uint32_t at, uint32_t li, const struct tcell *c, uint32_t n) {
	const uint32_t room = MAX(n, t->ncols) + 1;
	struct tcell *v		= calloc(room, sizeof *v);
	if (!v || MD_RESERVE(&t->rows, 1) < 0) {
		free(v);
		return BRS_ERR_NOMEM;
	}
	if (n)
		memcpy(v, c, n * sizeof *c);
	memmove(&t->rows.v[at + 1], &t->rows.v[at], (t->rows.n - at) * sizeof *t->rows.v);
	// a short row gets empty cells
	t->rows.v[at] = (struct trow){li, MAX(n, t->ncols), n, v, 0, 0};
	t->rows.n++;
	return BRS_OK;
}

// the table that line li is in; BRS_DONE if none
static int find_table(const struct ed *e, uint32_t li, struct table *t) {
	const struct line *L = &e->lines.v[li];
	if (!row_line(L))
		return BRS_DONE;
	for (uint32_t k = 0; k < L->nseg; k++)
		if (e->segs.v[L->seg + k].how == SEG_LAZY)
			return BRS_DONE;
	// the lines of text it is among: the first pair of a header and a delimiter row in them starts
	// a table, which goes on to their end
	uint32_t r0 = li, r1 = li, h;
	while (r0 > 0 && continues(e, r0))
		r0--;
	while (r1 + 1 < e->lines.n && continues(e, r1 + 1))
		r1++;
	bool pipe;
	for (h = r0; h < r1; h++) {
		BRS_TRY(split_row(e, &e->lines.v[h], t, &pipe));
		const uint32_t n = (uint32_t)t->tmp.n;
		if (!pipe)
			continue;
		BRS_TRY(split_row(e, &e->lines.v[h + 1], t, &pipe));
		bool ok = pipe && t->tmp.n == n;
		for (uint32_t k = 0; ok && k < n; k++) {
			uint8_t al;
			ok = delim_cell(e->s, &t->tmp.v[k], &al);
		}
		if (ok)
			break;
	}
	if (h >= r1 || li < h)
		return BRS_DONE;
	t->first = h;
	t->last	 = r1;
	for (uint32_t l = h; l <= r1; l++) {
		BRS_TRY(split_row(e, &e->lines.v[l], t, &pipe));
		if (l == h)
			t->ncols = (uint32_t)t->tmp.n;
		BRS_TRY(add_row(t, l - h, l, t->tmp.v, (uint32_t)t->tmp.n));
	}
	BRS_TRY(MD_RESERVE(&t->align, t->ncols + 1));
	for (uint32_t k = 0; k < t->ncols; k++)
		delim_cell(e->s, &t->rows.v[1].c[k], &t->align.v[k]);
	t->align.n = t->ncols;
	return BRS_OK;
}

// the cell of byte b in row r: the one whose pipe after it is not before b
static uint32_t cell_at(const struct trow *r, uint32_t b) {
	uint32_t col = 0;
	while (col + 1 < r->n0 && b > r->c[col].hi)
		col++;
	return col;
}

static void insert_cell(struct trow *r, uint32_t at) {
	memmove(&r->c[at + 1], &r->c[at], (r->n - at) * sizeof *r->c);
	r->c[at] = (struct tcell){0};
	r->n++;
}

// an empty column at c: in every row; past the header's cells only in the rows that go that far
static void add_column(struct table *t, uint32_t c) {
	for (size_t i = 0; i < t->rows.n; i++)
		if (t->rows.v[i].n >= c)
			insert_cell(&t->rows.v[i], c);
	if (c <= t->ncols) {
		memmove(&t->align.v[c + 1], &t->align.v[c], t->ncols - c);
		t->align.v[c] = 0;
		t->align.n	  = ++t->ncols;
	}
}

static void delete_column(struct table *t, uint32_t c) {
	for (size_t i = 0; i < t->rows.n; i++) {
		struct trow *r = &t->rows.v[i];
		if (r->n > c) {
			memmove(&r->c[c], &r->c[c + 1], (r->n - c - 1) * sizeof *r->c);
			r->n--;
		}
	}
	if (c < t->ncols) {
		memmove(&t->align.v[c], &t->align.v[c + 1], t->ncols - c - 1);
		t->align.n = --t->ncols;
	}
}

static void delete_row(struct table *t, uint32_t i) {
	free(t->rows.v[i].c);
	memmove(&t->rows.v[i], &t->rows.v[i + 1], (t->rows.n - i - 1) * sizeof *t->rows.v);
	t->rows.n--;
}

static int put_n(brs_buf_t *o, uint8_t c, uint32_t n) {
	while (n--)
		BRS_TRY(brs_buf_put_u8(o, c));
	return BRS_OK;
}

// the table aligned into o, where its lines [first, last] were; up (Shift-Return out of the
// header): a new line before the header row's cells, *up_at where it starts
static int render(const struct ed *e, struct table *t, bool up, uint32_t *up_at, brs_buf_t *o) {
	const uint8_t *s	 = e->s;
	const struct line *H = &e->lines.v[t->first], *D = &e->lines.v[t->first + 1];
	uint32_t maxn = 0;
	for (size_t i = 0; i < t->rows.n; i++)
		maxn = MAX(maxn, t->rows.v[i].n);
	uint32_t *w = calloc(maxn + 1, sizeof *w);
	if (!w)
		return BRS_ERR_NOMEM;
	for (size_t i = 0; i < t->rows.n; i++)
		for (uint32_t k = 0; i != 1 && k < t->rows.v[i].n; k++)
			w[k] = MAX(w[k], t->rows.v[i].c[k].w);
	for (uint32_t k = 0; k < t->ncols; k++)
		w[k] = MAX(w[k], 3u + !!(t->align.v[k] & AL_LEFT) + !!(t->align.v[k] & AL_RIGHT));
	int rc = BRS_OK;
	for (size_t i = 0; i < t->rows.n && rc >= 0; i++) {
		struct trow *r		 = &t->rows.v[i];
		const struct line *L = r->li != NONE ? &e->lines.v[r->li] : D;
		rc					 = brs_buf_append(o, s + L->start, L->body - L->start);
		if (rc >= 0 && !i && up) {
			*up_at = (uint32_t)o->len;
			rc	   = brs_buf_append(o, s + H->end, H->next - H->end);
			if (rc >= 0)
				rc = brs_buf_append(o, s + D->start, D->body - D->start);
		}
		r->ns = (uint32_t)o->len;
		if (rc >= 0)
			rc = brs_buf_put_u8(o, '|');
		for (uint32_t k = 0; k < r->n && rc >= 0; k++) {
			struct tcell *c = &r->c[k];
			rc				= brs_buf_put_u8(o, ' ');
			c->na			= (uint32_t)o->len;
			if (i == 1) {
				const uint8_t al = t->align.v[k];
				if (rc >= 0 && (al & AL_LEFT))
					rc = brs_buf_put_u8(o, ':');
				if (rc >= 0)
					rc = put_n(o, '-', w[k] - !!(al & AL_LEFT) - !!(al & AL_RIGHT));
				if (rc >= 0 && (al & AL_RIGHT))
					rc = brs_buf_put_u8(o, ':');
				c->nb = (uint32_t)o->len;
			} else {
				if (rc >= 0)
					rc = brs_buf_append(o, s + c->a, c->b - c->a);
				c->nb = (uint32_t)o->len;
				if (rc >= 0)
					rc = put_n(o, ' ', w[k] - c->w);
			}
			if (rc >= 0)
				rc = brs_buf_append(o, " |", 2);
		}
		r->ne = (uint32_t)o->len;
		// the line break of the row, or the header's for a new or the last row
		if (rc >= 0 && i + 1 < t->rows.n) {
			const struct line *B = r->li != NONE && r->li != t->last ? L : H;
			rc					 = brs_buf_append(o, s + B->end, B->next - B->end);
		}
	}
	free(w);
	return rc;
}

// a byte of the table in the new text: the same place in the content of its cell; before the
// first pipe or after the last one, there
static uint32_t new_pos(const struct ed *e, const struct table *t, uint32_t p) {
	const struct trow *r  = &t->rows.v[line_of(e, p) - t->first];
	const uint32_t col	  = cell_at(r, p);
	const struct tcell *c = &r->c[col];
	if (r->n0 && p < r->c[0].lo)
		return r->ns;
	if (r->n0 && col + 1 == r->n0 && p > c->hi)
		return r->ne;
	if (p >= c->b) // the end stays the end (of a delimiter cell too)
		return c->nb;
	return c->na + MIN(p < c->a ? 0 : p - c->a, c->nb - c->na);
}

// the selection: the content of the caret's cell, then the whole table, then BRS_DONE
static int table_select(const struct ed *e, const struct table *t, uint32_t sa, uint32_t sb, struct brs_md_edit_t *edit, brs_buf_t *out) {
	const uint32_t li	 = line_of(e, sa);
	const struct trow *r = &t->rows.v[li - t->first];
	const uint32_t col	 = cell_at(r, sa);
	const struct line *H = &e->lines.v[t->first];
	uint32_t a = H->body, b = e->lines.v[t->last].end;
	while (a < H->end && is_ws(e->s[a]))
		a++;
	if (col < r->n0 && r->c[col].a < r->c[col].b && line_of(e, sb) == li && cell_at(r, sb) == col &&
			(sa != r->c[col].a || sb != r->c[col].b)) {
		a = r->c[col].a;
		b = r->c[col].b;
	} else if (sb > b || (sa <= a && sb >= b))
		return BRS_DONE;
	BRS_TRY(brs_buf_cstr(out));
	*edit = (struct brs_md_edit_t){cps(e->s, 0, sa), 0, cps(e->s, 0, a), cps(e->s, 0, b)};
	return BRS_OK;
}

// "<br>" for the selection in the caret's cell
static int table_break(const struct ed *e, const struct table *t, uint32_t sa, uint32_t sb, struct brs_md_edit_t *edit, brs_buf_t *out) {
	const uint32_t li	 = line_of(e, sa);
	const struct line *L = &e->lines.v[li];
	const struct trow *r = &t->rows.v[li - t->first];
	uint32_t lo = L->end, hi = L->end;
	if (r->n0) {
		const struct tcell *c = &r->c[cell_at(r, sa)];
		lo					  = c->lo;
		hi					  = c->hi;
	}
	const uint32_t a = MIN(MAX(sa, lo), hi), b = sb >= a && sb <= hi ? sb : a;
	const uint32_t at = cps(e->s, 0, a);
	if (li == t->first + 1) { // the delimiter row has no text
		BRS_TRY(brs_buf_cstr(out));
		*edit = (struct brs_md_edit_t){cps(e->s, 0, sa), 0, cps(e->s, 0, sa), cps(e->s, 0, sb)};
		return BRS_OK;
	}
	BRS_TRY(brs_buf_append(out, "<br>", 4));
	BRS_TRY(brs_buf_cstr(out));
	*edit = (struct brs_md_edit_t){at, cps(e->s, a, b), at + 4, at + 4};
	return BRS_OK;
}

static int table_cmd(struct ed *e, uint32_t sa, uint32_t sb, enum brs_md_table_op_t op, struct table *t, struct brs_md_edit_t *edit,
		brs_buf_t *out) {
	const uint32_t li = line_of(e, sa);
	const int rc	  = find_table(e, li, t);
	if (rc != BRS_OK)
		return rc;
	if (op == BRS_MD_TABLE_SELECT)
		return table_select(e, t, sa, sb, edit, out);
	if (op == BRS_MD_TABLE_LINE_BREAK)
		return table_break(e, t, sa, sb, edit, out);

	// the caret's row and cell; the delimiter row counts as the header
	const uint32_t row = li - t->first, row0 = row == 1 ? 0 : row;
	uint32_t col = cell_at(&t->rows.v[row], sa);
	// where the caret goes: a row and a cell, or one of these
	enum { TO_CELL, TO_SAME, TO_UP, TO_GONE, TO_MAP } to = TO_CELL;
	uint32_t tr = row0, tc = col;
	const uint32_t nrows = (uint32_t)t->rows.n;
	switch (op) {
	case BRS_MD_TABLE_NEXT_CELL:
		if (col + 1 < t->rows.v[row0].n) {
			tc = col + 1;
			break;
		}
		tr = row0 ? row0 + 1 : 2;
		tc = 0;
		if (tr >= nrows)
			BRS_TRY(add_row(t, tr, NONE, NULL, 0));
		break;
	case BRS_MD_TABLE_PREV_CELL:
		if (col > 0)
			tc = col - 1;
		else if (!row0)
			to = TO_SAME;
		else {
			tr = row0 == 2 ? 0 : row0 - 1;
			tc = t->rows.v[tr].n - 1;
		}
		break;
	case BRS_MD_TABLE_ROW_DOWN:
		tr = row0 ? row0 + 1 : 2;
		if (tr >= nrows)
			BRS_TRY(add_row(t, tr, NONE, NULL, 0));
		break;
	case BRS_MD_TABLE_ROW_UP:
		if (row == 1)
			tr = 0;
		else if (!row)
			to = TO_UP;
		else
			tr = row == 2 ? 0 : row - 1;
		break;
	case BRS_MD_TABLE_ADD_ROW_ABOVE:
	case BRS_MD_TABLE_ADD_ROW_BELOW:
		tr = !row0 ? 2 : op == BRS_MD_TABLE_ADD_ROW_ABOVE ? row0 : row0 + 1;
		BRS_TRY(add_row(t, tr, NONE, NULL, 0));
		break;
	case BRS_MD_TABLE_ADD_COLUMN_LEFT:
	case BRS_MD_TABLE_ADD_COLUMN_RIGHT:
		tc = op == BRS_MD_TABLE_ADD_COLUMN_LEFT ? col : col + 1;
		BRS_TRY(MD_RESERVE(&t->align, 1));
		add_column(t, tc);
		break;
	case BRS_MD_TABLE_DELETE_ROW:
		if (!row0)
			to = TO_SAME;
		else {
			delete_row(t, row0);
			tr = row0 < t->rows.n ? row0 : (row0 - 1 == 1 ? 0 : row0 - 1); // the row after, or the one before (past the delimiter row)
		}
		break;
	case BRS_MD_TABLE_DELETE_COLUMN:
		if (col < t->ncols && t->ncols == 1)
			to = TO_GONE;
		else
			delete_column(t, col);
		break;
	case BRS_MD_TABLE_ALIGN:
		to = TO_MAP;
		break;
	default:
		return BRS_ERR_INVALID;
	}
	if (to == TO_SAME) {
		BRS_TRY(brs_buf_cstr(out));
		*edit = (struct brs_md_edit_t){cps(e->s, 0, sa), 0, cps(e->s, 0, sa), cps(e->s, 0, sb)};
		return BRS_OK;
	}

	// the text with the new table, the selection in it (the cells know where they went in it)
	const struct line *H = &e->lines.v[t->first], *Z = &e->lines.v[t->last];
	const uint32_t T0 = H->start, T1 = Z->end;
	brs_buf_t *full = &e->tmp;
	brs_buf_reset(full);
	BRS_TRY(brs_buf_append(full, e->s, T0));
	uint32_t up_at = 0, a, b;
	const bool up  = to == TO_UP && (!t->first || !e->lines.v[t->first - 1].blank);
	if (to == TO_GONE)
		BRS_TRY(brs_buf_append(full, e->s + T0, H->body - T0));
	else
		BRS_TRY(render(e, t, up, &up_at, full));
	const uint32_t tlen = (uint32_t)full->len - T0;
	BRS_TRY(brs_buf_append(full, e->s + T1, e->len - T1));
	if (to == TO_GONE)
		a = b = T0 + tlen;
	else if (to == TO_UP)
		a = b = up ? up_at : e->lines.v[t->first - 1].end;
	else if (to == TO_MAP) {
		a = new_pos(e, t, sa);
		b = sb > T1 ? sb - T1 + T0 + tlen : new_pos(e, t, sb);
	} else {
		const struct trow *r = &t->rows.v[tr];
		a = b = r->c[MIN(tc, r->n - 1)].nb;
	}
	const uint8_t *nw = full->data;
	return diff_edit(e, nw, (uint32_t)full->len, cps(nw, 0, a), cps(nw, 0, b), edit, out);
}


/* =========================================================
 * links
 * ========================================================= */

// an inline link at o, its '[': the end of it and its destination [*ds, *de)
static bool inline_link(const uint8_t *s, uint32_t o, uint32_t end, uint32_t *close, uint32_t *ds, uint32_t *de) {
	uint32_t p = o + 1;
	int depth  = 0;
	for (; p < end; p++) {
		if (s[p] == '\\' && p + 1 < end)
			p++;
		else if (s[p] == '[')
			depth++;
		else if (s[p] == ']' && depth-- == 0)
			break;
	}
	if (p + 1 >= end || s[p + 1] != '(')
		return false;
	for (p += 2; p < end && is_ws(s[p]);)
		p++;
	*ds = p;
	if (p < end && s[p] == '<') {
		for (*ds = ++p; p < end && s[p] != '>' && s[p] != '<'; p++)
			if (s[p] == '\\' && p + 1 < end)
				p++;
		if (p >= end || s[p] != '>')
			return false;
		*de = p++;
	} else {
		for (depth = 0; p < end && !is_ws(s[p]); p++) {
			if (s[p] == '\\' && p + 1 < end)
				p++;
			else if (s[p] == '(')
				depth++;
			else if (s[p] == ')' && depth-- == 0)
				break;
		}
		*de = p;
	}
	// a title, then ')'
	while (p < end && is_ws(s[p]))
		p++;
	if (p < end && (s[p] == '"' || s[p] == '\'')) {
		const uint8_t q = s[p];
		for (p++; p < end && s[p] != q; p++)
			if (s[p] == '\\' && p + 1 < end)
				p++;
		for (p++; p < end && is_ws(s[p]);)
			p++;
	}
	if (p >= end || s[p] != ')')
		return false;
	*close = p + 1;
	return true;
}

// s[a, b) starts with the ASCII p, in any case
static bool starts_ci(const uint8_t *s, uint32_t a, uint32_t b, const char *p) {
	for (; *p; p++, a++)
		if (a >= b || (s[a] | 0x20) != (uint8_t)*p)
			return false;
	return true;
}

static bool is_alpha(uint8_t c) { return (c | 0x20) >= 'a' && (c | 0x20) <= 'z'; }

// an address: "scheme://..." , "mailto:...", "www...." without white space
static bool is_address(const uint8_t *s, uint32_t a, uint32_t b) {
	for (uint32_t i = a; i < b; i++)
		if (s[i] <= ' ')
			return false;
	if ((starts_ci(s, a, b, "www.") && b - a > 4) || (starts_ci(s, a, b, "mailto:") && b - a > 7))
		return true;
	uint32_t p = a;
	if (p >= b || !is_alpha(s[p]))
		return false;
	while (p < b && (is_alpha(s[p]) || (s[p] >= '0' && s[p] <= '9') || in_set(s[p], "+.-")))
		p++;
	return p + 3 < b && !memcmp(s + p, "://", 3);
}

static int add_link(struct ed *e, uint32_t sa, uint32_t sb, struct brs_md_edit_t *edit, brs_buf_t *out) {
	uint32_t l0, l1;
	sel_lines(e, sa, sb, &l0, &l1);
	const struct line *L = &e->lines.v[l0];
	if (l0 != l1 || code_line(L))
		return BRS_DONE;
	sa = MIN(sa, L->end);
	sb = MIN(sb, L->end);
	// in a link (the innermost): its destination selected, nothing changed
	uint32_t best = NONE, len = 0, ds = 0, de = 0;
	for (uint32_t o = L->body; o < L->end && o <= sa; o++) {
		uint32_t close, d0, d1;
		if (e->s[o] == '\\')
			o++;
		else if (e->s[o] == '[' && inline_link(e->s, o, L->end, &close, &d0, &d1) && sb <= close && (sa < sb || sa < close) &&
				 (best == NONE || close - o < len)) {
			best = o;
			len	 = close - o;
			ds	 = d0;
			de	 = d1;
		}
	}
	if (best != NONE) {
		const struct pin pa = {ds, true, 0}, pb = {de, true, 0};
		return emit(e, pa, pb, edit, out);
	}
	uint32_t a = sa, b = sb;
	while (a < b && is_ws(e->s[a]))
		a++;
	while (b > a && is_ws(e->s[b - 1]))
		b--;
	struct pin pin = {a, false, 1};
	if (a == b) {
		pin.pos = sa;
		BRS_TRY(change_str(e, sa, 0, "[]()"));
	} else if (is_address(e->s, a, b)) {
		BRS_TRY(change_str(e, a, 0, "[]("));
		BRS_TRY(change_str(e, b, 0, ")"));
	} else {
		BRS_TRY(change_str(e, a, 0, "["));
		BRS_TRY(change_str(e, b, 0, "]()"));
		pin = (struct pin){b, false, 2};
	}
	return emit(e, pin, pin, edit, out);
}


/* =========================================================
 * the API
 * ========================================================= */

int brs_md_newline(const char *text, size_t len, uint32_t caret, struct brs_md_edit_t *edit, brs_buf_t *ins) {
	if (!edit || !ins)
		return BRS_ERR_INVALID;
	struct ed e;
	int rc = ed_init(&e, text, len);
	if (rc >= 0)
		rc = newline(&e, caret, edit, ins);
	ed_free(&e);
	return rc;
}

static int selection(struct ed *e, const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, uint32_t *sa, uint32_t *sb) {
	BRS_TRY(ed_init(e, text, len));
	if (sel_start > sel_end)
		return BRS_ERR_RANGE;
	BRS_TRY(byte_of(e, sel_start, sa));
	return byte_of(e, sel_end, sb);
}

static int tab(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, bool deeper, struct brs_md_edit_t *edit,
		brs_buf_t *ins) {
	if (!edit || !ins)
		return BRS_ERR_INVALID;
	struct ed e;
	uint32_t sa, sb;
	int rc = selection(&e, text, len, sel_start, sel_end, &sa, &sb);
	if (rc >= 0)
		rc = indent(&e, sa, sb, deeper, edit, ins);
	ed_free(&e);
	return rc;
}

int brs_md_indent(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, struct brs_md_edit_t *edit, brs_buf_t *ins) {
	return tab(text, len, sel_start, sel_end, true, edit, ins);
}

int brs_md_outdent(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, struct brs_md_edit_t *edit, brs_buf_t *ins) {
	return tab(text, len, sel_start, sel_end, false, edit, ins);
}

int brs_md_toggle(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, enum brs_md_format_t format,
		struct brs_md_edit_t *edit, brs_buf_t *ins) {
	if (!edit || !ins || format < BRS_MD_FORMAT_BOLD || format > BRS_MD_FORMAT_DASHED)
		return BRS_ERR_INVALID;
	struct ed e;
	uint32_t sa, sb;
	int rc = selection(&e, text, len, sel_start, sel_end, &sa, &sb);
	if (rc >= 0) {
		if (format <= BRS_MD_FORMAT_CODE)
			rc = toggle_inline(&e, format, sa, sb, edit, ins);
		else if (format <= BRS_MD_FORMAT_QUOTE || format == BRS_MD_FORMAT_DASHED)
			rc = toggle_lines(&e, format, sa, sb, edit, ins);
		else if (format <= BRS_MD_FORMAT_BODY)
			rc = set_lines(&e, format, sa, sb, edit, ins);
		else if (format == BRS_MD_FORMAT_CODE_BLOCK)
			rc = code_block(&e, sa, sb, edit, ins);
	}
	ed_free(&e);
	return rc;
}

int brs_md_line_break(const char *text, size_t len, uint32_t caret, struct brs_md_edit_t *edit, brs_buf_t *ins) {
	if (!edit || !ins)
		return BRS_ERR_INVALID;
	struct ed e;
	int rc = ed_init(&e, text, len);
	if (rc >= 0)
		rc = line_break(&e, caret, edit, ins);
	ed_free(&e);
	return rc;
}

int brs_md_move_item(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, bool down, struct brs_md_edit_t *edit,
		brs_buf_t *ins) {
	if (!edit || !ins)
		return BRS_ERR_INVALID;
	struct ed e;
	uint32_t sa, sb;
	int rc = selection(&e, text, len, sel_start, sel_end, &sa, &sb);
	if (rc >= 0)
		rc = move_item(&e, sa, sb, down, edit, ins);
	ed_free(&e);
	return rc;
}

int brs_md_insert_rule(const char *text, size_t len, uint32_t caret, struct brs_md_edit_t *edit, brs_buf_t *ins) {
	if (!edit || !ins)
		return BRS_ERR_INVALID;
	struct ed e;
	int rc = ed_init(&e, text, len);
	if (rc >= 0)
		rc = insert_block(&e, caret, "---", 3, SIZE_MAX, edit, ins);
	ed_free(&e);
	return rc;
}

int brs_md_insert_table(const char *text, size_t len, uint32_t caret, unsigned cols, unsigned rows, struct brs_md_edit_t *edit,
		brs_buf_t *ins) {
	if (!edit || !ins || !cols || cols > BRS_MD_TABLE_MAX || rows > BRS_MD_TABLE_MAX)
		return BRS_ERR_INVALID;
	// "|     |     |", "| --- | --- |", then the rows like the header: aligned
	brs_buf_t t = BRS_BUF_INIT;
	int rc		= BRS_OK;
	for (unsigned r = 0; r < rows + 2 && rc >= 0; r++) {
		rc = brs_buf_append(&t, r ? "\n|" : "|", r ? 2 : 1);
		for (unsigned c = 0; c < cols && rc >= 0; c++)
			rc = brs_buf_append(&t, r == 1 ? " --- |" : "     |", 6);
	}
	struct ed e;
	memset(&e, 0, sizeof e);
	if (rc >= 0)
		rc = ed_init(&e, text, len);
	if (rc >= 0)
		rc = insert_block(&e, caret, (const char *)t.data, t.len, 2, edit, ins);
	ed_free(&e);
	brs_buf_free(&t);
	return rc;
}

int brs_md_link(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, struct brs_md_edit_t *edit, brs_buf_t *ins) {
	if (!edit || !ins)
		return BRS_ERR_INVALID;
	struct ed e;
	uint32_t sa, sb;
	int rc = selection(&e, text, len, sel_start, sel_end, &sa, &sb);
	if (rc >= 0)
		rc = add_link(&e, sa, sb, edit, ins);
	ed_free(&e);
	return rc;
}

int brs_md_table(const char *text, size_t len, uint32_t sel_start, uint32_t sel_end, enum brs_md_table_op_t op, struct brs_md_edit_t *edit,
		brs_buf_t *ins) {
	if (!edit || !ins || op < BRS_MD_TABLE_NEXT_CELL || op > BRS_MD_TABLE_ALIGN)
		return BRS_ERR_INVALID;
	struct ed e;
	struct table t;
	uint32_t sa, sb;
	memset(&t, 0, sizeof t);
	int rc = selection(&e, text, len, sel_start, sel_end, &sa, &sb);
	if (rc >= 0)
		rc = table_cmd(&e, sa, sb, op, &t, edit, ins);
	table_free(&t);
	ed_free(&e);
	return rc;
}
