#include <stdlib.h>
#include <string.h>

#include <utf8proc.h>

#include "md/md_int.h"
#include "util/utf8.h"


/* =========================================================
 * tags and bare URLs: neither grammar knows them, so they are found in the text outside the
 * opaque ranges (code, HTML, link destinations), and cut where a span starts or ends, so they
 * always nest in the spans of the trees
 * ========================================================= */

static int u32_cmp(const void *pa, const void *pb) {
	const uint32_t a = *(const uint32_t *)pa, b = *(const uint32_t *)pb;
	return a < b ? -1 : a > b;
}

int md_prepare_scan(brs_md_t *m) {
	md_ranges_merge(&m->hidden, false);
	md_ranges_merge(&m->opaque, true);
	m->bounds.n = 0;
	BRS_TRY(MD_RESERVE(&m->bounds, 2 * m->raw.n));
	for (size_t i = 0; i < m->raw.n; i++) {
		m->bounds.v[m->bounds.n++] = m->raw.v[i].start;
		m->bounds.v[m->bounds.n++] = m->raw.v[i].end;
	}
	if (m->bounds.n) // qsort's array is nonnull in glibc, even when empty
		qsort(m->bounds.v, m->bounds.n, sizeof *m->bounds.v, u32_cmp);
	return BRS_OK;
}

// the first span boundary after p, or UINT32_MAX
static uint32_t next_bound(const brs_md_t *m, uint32_t p) {
	size_t lo = 0, hi = m->bounds.n;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (m->bounds.v[mid] <= p)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo < m->bounds.n ? m->bounds.v[lo] : UINT32_MAX;
}

static bool is_space(uint32_t cp) {
	if (cp < 0x80)
		return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\v' || cp == '\f';
	const utf8proc_category_t k = utf8proc_category((utf8proc_int32_t)cp);
	return k == UTF8PROC_CATEGORY_ZS || k == UTF8PROC_CATEGORY_ZL || k == UTF8PROC_CATEGORY_ZP;
}

static bool is_letter(uint32_t cp) {
	if (cp < 0x80)
		return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
	const utf8proc_category_t k = utf8proc_category((utf8proc_int32_t)cp);
	return k >= UTF8PROC_CATEGORY_LU && k <= UTF8PROC_CATEGORY_LO;
}

// letters, digits, '_', '-', '/' (design §3); combining marks too, so a tag typed in NFD
// ("й" as и + U+0306) is not cut in the middle of a letter
static bool is_tag_char(uint32_t cp) {
	if (cp < 0x80)
		return is_letter(cp) || (cp >= '0' && cp <= '9') || cp == '_' || cp == '-' || cp == '/';
	const utf8proc_category_t k = utf8proc_category((utf8proc_int32_t)cp);
	return (k >= UTF8PROC_CATEGORY_LU && k <= UTF8PROC_CATEGORY_ME) || k == UTF8PROC_CATEGORY_ND;
}

// a tag or a bare URL starts a word: at the start of a line, after white space, after one of
// extra, or right after a block marker or a pipe ("|#tag|", ">#tag")
static bool may_start(const brs_md_t *m, uint32_t p, const char *extra) {
	if (p == 0)
		return true;
	const uint8_t *s = m->text.data;
	uint32_t q		 = p - 1;
	while (q > 0 && (s[q] & 0xc0) == 0x80)
		q--;
	uint32_t cp = 0;
	if (!brs_utf8_decode(s + q, p - q, &cp))
		return false;
	if (is_space(cp) || (cp && cp < 0x80 && strchr(extra, (int)cp)))
		return true;
	return md_in_sep(m, q);
}


/* =========================================================
 * bare URLs (GFM extended autolinks, simplified)
 * ========================================================= */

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

static bool is_alnum(uint8_t x) { return (x >= '0' && x <= '9') || (x >= 'a' && x <= 'z') || (x >= 'A' && x <= 'Z'); }

// the length of "http://", "https://" or "www." at s, 0 if none
static uint32_t url_prefix(const uint8_t *s, uint32_t n) {
	if (n >= 7 && ascii_ieq(s, "http://", 7))
		return 7;
	if (n >= 8 && ascii_ieq(s, "https://", 8))
		return 8;
	if (n >= 4 && ascii_ieq(s, "www.", 4))
		return 4;
	return 0;
}

// GFM: trailing punctuation is not part of the URL, nor a ')' without its '(', nor an entity
static uint32_t url_trim(const uint8_t *s, uint32_t a, uint32_t b) {
	uint32_t open = 0, close = 0;
	for (uint32_t i = a; i < b; i++) {
		open += s[i] == '(';
		close += s[i] == ')';
	}
	while (b > a) {
		const uint8_t x = s[b - 1];
		if (strchr("?!.,:*_~'\"", x))
			b--;
		else if (x == ')' && close > open) {
			b--;
			close--;
		} else if (x == ';') {
			uint32_t k = b - 1;
			while (k > a && is_alnum(s[k - 1]))
				k--;
			if (k == b - 1 || k == a || s[k - 1] != '&')
				break;
			b = k - 1;
		} else
			break;
	}
	return b;
}

static int scan_urls(brs_md_t *m, uint32_t a, uint32_t b, void *arg) {
	struct md_ranges *found = arg;
	const uint8_t *s		= m->text.data;
	for (uint32_t p = a; p < b; p++) {
		const uint8_t x = s[p] | 0x20;
		if (x != 'h' && x != 'w')
			continue;
		const uint32_t pre = url_prefix(s + p, b - p);
		if (!pre || p + pre >= b || !(is_alnum(s[p + pre]) || s[p + pre] >= 0x80) || !may_start(m, p, "*_~("))
			continue;
		uint32_t q = p + pre;
		while (q < b) {
			uint32_t cp;
			const size_t n = brs_utf8_decode(s + q, b - q, &cp);
			if (!n || is_space(cp) || cp == '<')
				break;
			q += (uint32_t)n;
		}
		q = MIN(url_trim(s, p + pre, q), next_bound(m, p));
		if (q <= p + pre)
			continue;
		BRS_TRY(md_raw_push(m, p, q, BRS_MD_URL, 0));
		BRS_TRY(md_range_push(found, p, q, 0));
		p = q - 1;
	}
	return BRS_OK;
}


/* =========================================================
 * tags
 * ========================================================= */

static int scan_tags(brs_md_t *m, uint32_t a, uint32_t b) {
	const uint8_t *s = m->text.data;
	for (uint32_t p = a; p < b; p++) {
		if (s[p] != '#' || !may_start(m, p, "("))
			continue;
		const uint32_t lim = MIN(b, next_bound(m, p));
		uint32_t q		   = p + 1;
		bool letter		   = false;
		while (q < lim) {
			uint32_t cp;
			const size_t n = brs_utf8_decode(s + q, lim - q, &cp);
			if (!n || !is_tag_char(cp))
				break;
			q += (uint32_t)n;
		}
		while (q > p + 1 && (s[q - 1] == '/' || s[q - 1] == '-'))
			q--;
		for (uint32_t i = p + 1; i < q && !letter;) {
			uint32_t cp;
			const size_t n = brs_utf8_decode(s + i, q - i, &cp);
			if (!n)
				break;
			letter = is_letter(cp);
			i += (uint32_t)n;
		}
		if (!letter)
			continue;
		BRS_TRY(md_raw_push(m, p, q, BRS_MD_TAG, 0));
		BRS_TRY(md_range_push(&m->tags, p + 1, q, 0));
		p = q - 1;
	}
	return BRS_OK;
}

// call fn on every gap between the opaque ranges
static int each_gap(brs_md_t *m, int (*fn)(brs_md_t *, uint32_t, uint32_t, void *), void *arg) {
	uint32_t pos = 0;
	for (size_t i = 0; i < m->opaque.n; i++) {
		if (pos < m->opaque.v[i].start)
			BRS_TRY(fn(m, pos, m->opaque.v[i].start, arg));
		pos = MAX(pos, m->opaque.v[i].end);
	}
	return pos < m->text.len ? fn(m, pos, (uint32_t)m->text.len, arg) : BRS_OK;
}

static int tags_gap(brs_md_t *m, uint32_t a, uint32_t b, void *arg) {
	(void)arg;
	return scan_tags(m, a, b);
}

int md_scan(brs_md_t *m) {
	// URLs first: they become opaque, so no tag starts in one
	struct md_ranges found = {NULL, 0, 0};
	int rc				   = each_gap(m, scan_urls, &found);
	for (size_t i = 0; rc >= 0 && i < found.n; i++)
		rc = md_range_push(&m->opaque, found.v[i].start, found.v[i].end, 0);
	free(found.v);
	BRS_TRY(rc);
	md_ranges_merge(&m->opaque, true);
	return each_gap(m, tags_gap, NULL);
}
