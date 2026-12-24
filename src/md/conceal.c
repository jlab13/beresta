#include <stdlib.h>
#include <string.h>

#include "md/md_int.h"


/* =========================================================
 * the formatted view: hidden ranges and editing around them (md.h)
 *
 * Everything here works in bytes over the copy of the parsed text (conceal_b, runs); the API
 * converts code points at its edges.
 * ========================================================= */

int md_conceal_push(brs_md_t *m, uint32_t start, uint32_t end, uint8_t kind, uint8_t role, uint32_t keep_start, uint32_t keep_end) {
	BRS_TRY(MD_RESERVE(&m->conceal_b, 1));
	m->conceal_b.v[m->conceal_b.n++] = (struct brs_md_conceal_t){start, end, keep_start, keep_end, kind, role};
	return BRS_OK;
}

static int conceal_cmp(const void *pa, const void *pb) {
	const struct brs_md_conceal_t *a = pa, *b = pb;
	if (a->start != b->start)
		return a->start < b->start ? -1 : 1;
	return a->end > b->end ? -1 : a->end < b->end;
}

int md_conceal_finish(brs_md_t *m, uint32_t (*cp)(const brs_md_t *, uint32_t)) {
	struct brs_md_conceal_t *v = m->conceal_b.v;
	const size_t n			   = m->conceal_b.n;
	if (n)
		qsort(v, n, sizeof *v, conceal_cmp);
	m->runs.n = 0;
	for (size_t i = 0; i < n; i++)
		BRS_TRY(md_range_push(&m->runs, v[i].start, v[i].end, 0));
	md_ranges_merge(&m->runs, true);
	BRS_TRY(MD_RESERVE(&m->conceal, n));
	for (size_t i = 0; i < n; i++) {
		struct brs_md_conceal_t c = v[i];
		c.start					  = cp(m, c.start);
		c.end					  = cp(m, c.end);
		c.keep_start			  = cp(m, c.keep_start);
		c.keep_end				  = cp(m, c.keep_end);
		m->conceal.v[i]			  = c;
	}
	m->conceal.n = n;
	return BRS_OK;
}


/* =========================================================
 * positions
 * ========================================================= */

static uint32_t to_cp(const brs_md_t *m, uint32_t b) {
	const uint8_t *s = m->text.data;
	uint32_t cp		 = m->cpidx.v[b / 64];
	for (uint32_t i = b & ~(uint32_t)63; i < b; i++)
		cp += (s[i] & 0xc0) != 0x80;
	return cp;
}

// the byte offset of code point cp; BRS_ERR_RANGE past the end
static int to_byte(const brs_md_t *m, uint32_t cp, uint32_t *out) {
	const size_t nblk = m->cpidx.n;
	if (!nblk)
		return cp == 0 ? (*out = 0, BRS_OK) : BRS_ERR_RANGE;
	size_t lo = 0, hi = nblk; // the last block that starts at or before cp
	while (hi - lo > 1) {
		const size_t mid = lo + (hi - lo) / 2;
		if (m->cpidx.v[mid] <= cp)
			lo = mid;
		else
			hi = mid;
	}
	const uint8_t *s = m->text.data;
	const size_t len = m->text.len;
	uint32_t c		 = m->cpidx.v[lo];
	size_t i		 = lo * 64;
	for (; i < len; i++) {
		if ((s[i] & 0xc0) != 0x80) {
			if (c == cp)
				break;
			c++;
		}
	}
	if (i == len && c != cp)
		return BRS_ERR_RANGE;
	*out = (uint32_t)i;
	return BRS_OK;
}

static bool is_break(uint8_t c) { return c == '\n' || c == '\r'; }

static uint32_t line_start(const brs_md_t *m, uint32_t i) {
	const uint8_t *s = m->text.data;
	while (i > 0 && !is_break(s[i - 1]))
		i--;
	return i;
}

// where the line break of the line of byte i starts (the end of the text on the last line)
static uint32_t line_end(const brs_md_t *m, uint32_t i) {
	const uint8_t *s = m->text.data;
	while (i < m->text.len && !is_break(s[i]))
		i++;
	return i;
}

// the hidden run [*a, *b) with *a <= p <= *b (touching p from either side); false if none
static bool run_at(const brs_md_t *m, uint32_t p, uint32_t *a, uint32_t *b) {
	const struct md_range *r = m->runs.v;
	size_t lo = 0, hi = m->runs.n; // the first run that ends at or after p
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (r[mid].end < p)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo == m->runs.n || r[lo].start > p)
		return false;
	*a = r[lo].start;
	*b = r[lo].end;
	return true;
}

static bool passes(uint8_t role) { return role == BRS_MD_ROLE_PREFIX || role == BRS_MD_ROLE_CLOSE_OUT || role == BRS_MD_ROLE_BLOCK_OPEN; }

// the insertion point of the hidden run [a, b): from its start past the ranges typing goes after,
// up to the first that typing goes before. *passed: the role of the last range passed (0: none)
static uint32_t walk(const brs_md_t *m, uint32_t a, uint32_t b, uint8_t *passed) {
	const struct brs_md_conceal_t *v = m->conceal_b.v;
	uint32_t p						 = a;
	*passed							 = 0;
	for (size_t i = 0; i < m->conceal_b.n && v[i].start < b; i++) {
		if (v[i].end <= a || v[i].end <= p)
			continue; // before the run, or inside a range already passed
		if (v[i].start > p || !passes(v[i].role))
			break;
		p		= v[i].end;
		*passed = v[i].role;
	}
	return p;
}

static uint32_t insert_point(const brs_md_t *m, uint32_t p) {
	uint32_t a, b;
	uint8_t passed;
	return run_at(m, p, &a, &b) ? walk(m, a, b, &passed) : p;
}

uint32_t brs_md_insert_point(const brs_md_t *m, uint32_t pos) {
	uint32_t p;
	if (to_byte(m, pos, &p) < 0)
		return pos;
	return to_cp(m, insert_point(m, p));
}


/* =========================================================
 * typing and deleting
 * ========================================================= */

// whether range r of the hidden ones goes with the deletion of [s, e) (extended to the window
// [ws, we) over the hidden text at its ends). A block marker of a line follows the lines: the
// first line keeps its markers, the lines after it lose theirs (they join it), unless s is at the
// very start of a line and the deletion takes that whole line; the whole text takes everything.
// Other markup goes when all it formats is in the window
static bool goes(const brs_md_t *m, const struct brs_md_conceal_t *r, uint32_t s, uint32_t e, uint32_t ws, uint32_t we) {
	const uint32_t len = (uint32_t)m->text.len;
	if (ws == 0 && we >= len)
		return true;
	if (r->end <= ws || r->start >= we)
		return false;
	if (r->role != BRS_MD_ROLE_PREFIX)
		return r->keep_start >= ws && r->keep_end <= we;
	const bool at_start = s == line_start(m, s);
	const uint32_t le	= line_end(m, r->start);
	if (line_start(m, r->start) <= s) // the first line
		return at_start && r->start >= s && e > le;
	return le < e || !at_start || we >= len;
}

int brs_md_type(const brs_md_t *m, uint32_t start, uint32_t end, const char *ins, size_t ins_len, struct brs_md_edit_t *edit,
		brs_buf_t *out) {
	uint32_t s, e;
	if (start > end || (!ins && ins_len))
		return BRS_ERR_RANGE;
	BRS_TRY(to_byte(m, start, &s));
	BRS_TRY(to_byte(m, end, &e));
	const struct brs_md_conceal_t *v = m->conceal_b.v;
	const size_t n					 = m->conceal_b.n;
	const uint8_t *text				 = m->text.data;

	// the window: s back over the inline markup before it (not over a line's block markers), e on
	// over all hidden text after it
	uint32_t ws = s, we = e, a, b;
	for (bool more = true; more;) {
		more = false;
		for (size_t i = 0; i < n && v[i].start < ws; i++)
			if (v[i].end >= ws && v[i].role != BRS_MD_ROLE_PREFIX) {
				ws	 = v[i].start;
				more = true;
				break;
			}
	}
	if (run_at(m, we, &a, &b))
		we = MAX(we, b);
	// typed text keeps the formatting that opens in the hidden text right at the start
	uint32_t vis = s;
	if (ins_len && run_at(m, s, &a, &b) && a <= s)
		vis = MAX(s, b);

	bool *del = n ? calloc(n, sizeof *del) : NULL;
	if (n && !del)
		return BRS_ERR_NOMEM;
	uint32_t lo = s, hi = e, p = ins_len ? insert_point(m, s) : s;
	for (size_t i = 0; i < n; i++) {
		del[i] = goes(m, &v[i], s, e, ws, we);
		if (del[i] && ins_len && v[i].role != BRS_MD_ROLE_PREFIX)
			for (size_t k = 0; k < n; k++)
				if (v[k].role == BRS_MD_ROLE_OPEN && v[k].start >= ws && v[k].start < vis && v[k].keep_start == v[i].keep_start &&
						v[k].keep_end == v[i].keep_end) {
					del[i] = false;
					// the text goes inside the formatting it keeps
					if (v[i].role == BRS_MD_ROLE_OPEN)
						p = MAX(p, v[i].end);
					break;
				}
		if (del[i]) {
			lo = MIN(lo, v[i].start);
			hi = MAX(hi, v[i].end);
		}
	}
	lo = MIN(lo, p);
	hi = MAX(hi, p);

	// a byte goes if it is visible in [s, e) or in a range that goes, and in no range that stays
	uint8_t *gone = hi > lo ? calloc(hi - lo, 1) : NULL;
	int rc		  = hi > lo && !gone ? BRS_ERR_NOMEM : BRS_OK;
	if (rc == BRS_OK && gone) {
		for (uint32_t i = s; i < e; i++)
			gone[i - lo] = 1;
		for (size_t i = 0; i < n; i++)
			if (!del[i] && v[i].end > lo && v[i].start < hi)
				for (uint32_t k = MAX(v[i].start, lo); k < MIN(v[i].end, hi); k++)
					gone[k - lo] = 2; // stays
		for (size_t i = 0; i < n; i++)
			if (del[i])
				for (uint32_t k = v[i].start; k < v[i].end; k++)
					if (gone[k - lo] != 2)
						gone[k - lo] = 1;
	}
	free(del);
	if (rc < 0)
		return rc;
	// the replacement spans the first to the last byte that goes, and the insertion point
	uint32_t first = p, last = p;
	bool any = false;
	for (uint32_t i = lo; i < hi; i++)
		if (gone[i - lo] == 1) {
			if (!any)
				first = MIN(first, i);
			any	 = true;
			last = MAX(last, i + 1);
		}
	if (!any && !ins_len) {
		free(gone);
		return BRS_DONE;
	}
	if (!any)
		first = last = p;
	// the caret: after ins, or where s was
	const size_t base  = out->len;
	const uint32_t at  = ins_len ? p : s;
	size_t caret_bytes = 0; // bytes of out before the caret, if it is inside the replacement
	for (uint32_t i = first; i <= last && rc >= 0; i++) {
		if (i == p && ins_len)
			rc = brs_buf_append(out, ins, ins_len);
		if (i == at)
			caret_bytes = out->len - base;
		if (i < last && rc >= 0 && gone[i - lo] != 1)
			rc = brs_buf_append(out, text + i, 1);
	}
	free(gone);
	if (rc >= 0)
		rc = brs_buf_cstr(out);
	if (rc < 0)
		return rc;
	uint32_t caret_cp;
	if (at < first)
		caret_cp = to_cp(m, at);
	else if (at > last) {
		uint32_t out_cps = 0;
		for (size_t i = base; i < out->len; i++)
			out_cps += (out->data[i] & 0xc0) != 0x80;
		caret_cp = to_cp(m, at) - (to_cp(m, last) - to_cp(m, first)) + out_cps;
	} else {
		caret_cp = to_cp(m, first);
		for (size_t i = 0; i < caret_bytes; i++)
			caret_cp += (out->data[base + i] & 0xc0) != 0x80;
	}
	edit->pos		= to_cp(m, first);
	edit->del		= to_cp(m, last) - edit->pos;
	edit->sel_start = caret_cp;
	edit->sel_end	= caret_cp;
	return BRS_OK;
}


/* =========================================================
 * Backspace
 * ========================================================= */

// whether only indentation comes before byte i on its line
static bool at_line_head(const brs_md_t *m, uint32_t i) {
	const uint8_t *s = m->text.data;
	while (i > 0 && (s[i - 1] == ' ' || s[i - 1] == '\t'))
		i--;
	return i == line_start(m, i);
}

int brs_md_backspace(const brs_md_t *m, uint32_t caret, struct brs_md_edit_t *edit, brs_buf_t *out, uint32_t *pos) {
	uint32_t c, a, b;
	BRS_TRY(to_byte(m, caret, &c));
	*pos = caret;
	if (!run_at(m, c, &a, &b))
		return BRS_DONE;
	uint8_t passed;
	const uint32_t p = walk(m, a, b, &passed);
	// at the text of a block whose markers start the line (anywhere in them: it is the same place
	// on the screen): the block goes
	if ((passed == BRS_MD_ROLE_PREFIX || passed == BRS_MD_ROLE_BLOCK_OPEN) && at_line_head(m, a)) {
		const char *text = (const char *)m->text.data;
		const size_t len = m->text.len;
		const uint32_t q = to_cp(m, p);
		if (passed == BRS_MD_ROLE_BLOCK_OPEN)
			return brs_md_toggle(text, len, q, q, BRS_MD_FORMAT_CODE_BLOCK, edit, out);
		const size_t base = out->len;
		int rc			  = brs_md_outdent(text, len, q, q, edit, out);
		if (rc == BRS_OK && (edit->del || out->len > base))
			return BRS_OK;
		out->len = base;
		if (rc < 0 && rc != BRS_DONE)
			return rc;
		return brs_md_toggle(text, len, q, q, BRS_MD_FORMAT_BODY, edit, out);
	}
	*pos = to_cp(m, MIN(a, c));
	return BRS_DONE;
}
