#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
	// the line break of the line, or of the one before on the last line
	const struct line *B = L->next > L->end || !li ? L : L - 1;
	const char *brk		 = B->next > B->end ? (const char *)e->s + B->end : "\n";
	const size_t brk_len = B->next > B->end ? B->next - B->end : 1;
	brs_buf_t *t		 = &e->tmp;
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

static int indent(struct ed *e, uint32_t sa, uint32_t sb, bool deeper, struct brs_md_edit_t *edit, brs_buf_t *out) {
	uint32_t l0, l1;
	sel_lines(e, sa, sb, &l0, &l1);
	struct box *bx = e->boxes.v;
	bool any	   = false;
	// the items: the outermost one starting on each line, and the one the first line is in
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
	if (!any)
		return BRS_DONE;
	// an item in another one moves with it
	for (uint32_t bi = 1; bi < e->boxes.n; bi++)
		if (bx[bi].sel)
			for (uint32_t p = bx[bi].parent; p != NONE && bx[bi].sel; p = bx[p].parent)
				if (bx[p].sel)
					bx[bi].sel = false;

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

static int heading(struct ed *e, uint32_t li, uint8_t level) {
	const struct line *L = &e->lines.v[li];
	const char *hashes	 = "### ";
	if (L->level == level)
		return BRS_OK;
	if (L->kind == L_HEADING) {
		if (level)
			return change(e, L->hash, L->level, hashes + 3 - level, level);
		BRS_TRY(change(e, L->hash, L->text - L->hash, NULL, 0));
		// the closing '#'s too
		uint32_t r = L->end, h;
		while (r > L->text && is_ws(e->s[r - 1]))
			r--;
		for (h = r; h > L->text && e->s[h - 1] == '#';)
			h--;
		if (h < r && h > L->text && is_ws(e->s[h - 1])) {
			while (h > L->text && is_ws(e->s[h - 1]))
				h--;
			BRS_TRY(change(e, h, L->end - h, NULL, 0));
		}
		return BRS_OK;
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
	case BRS_MD_FORMAT_BULLET:
		return x && x->bullet && x->task < 0;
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
		else if (f == BRS_MD_FORMAT_BULLET && !x)
			rc = line_marker(e, L, "- ");
		else if (f == BRS_MD_FORMAT_BULLET) {
			rc = x->task >= 0 ? remove_checkbox(e, x) : BRS_OK;
			if (rc >= 0 && !x->bullet)
				rc = replace_marker(e, bi, "-");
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
	if (!edit || !ins || format < BRS_MD_FORMAT_BOLD || format > BRS_MD_FORMAT_QUOTE)
		return BRS_ERR_INVALID;
	struct ed e;
	uint32_t sa, sb;
	int rc = selection(&e, text, len, sel_start, sel_end, &sa, &sb);
	if (rc >= 0)
		rc = format <= BRS_MD_FORMAT_CODE ? toggle_inline(&e, format, sa, sb, edit, ins) : toggle_lines(&e, format, sa, sb, edit, ins);
	ed_free(&e);
	return rc;
}
