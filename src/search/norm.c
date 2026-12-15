#include <stdlib.h>
#include <string.h>

#include <utf8proc.h>

#include "search/norm.h"


/* =========================================================
 * utf8proc mapping
 * ========================================================= */

static int map_err(utf8proc_ssize_t rc) {
	switch (rc) {
	case UTF8PROC_ERROR_NOMEM:
		return BRS_ERR_NOMEM;
	case UTF8PROC_ERROR_OVERFLOW:
		return BRS_ERR_RANGE;
	default:
		return BRS_ERR_INVALID;
	}
}

static bool is_ascii(const char *s, size_t len) {
	for (size_t i = 0; i < len; i++)
		if ((unsigned char)s[i] & 0x80)
			return false;
	return true;
}

// s mapped by utf8proc with opts, appended to out; out is left as it was on an error
static int map(const char *s, size_t len, utf8proc_option_t opts, brs_buf_t *out) {
	if (!s && len)
		return BRS_ERR_INVALID;
	if (len == 0)
		return BRS_OK;
	if (len > PTRDIFF_MAX)
		return BRS_ERR_RANGE;
	utf8proc_uint8_t *dst = NULL;
	// no UTF8PROC_NULLTERM: a NUL inside s is a character like any other
	const utf8proc_ssize_t n = utf8proc_map((const utf8proc_uint8_t *)s, (utf8proc_ssize_t)len, &dst, opts);
	if (n < 0)
		return map_err(n);
	const int rc = brs_buf_append(out, dst, (size_t)n);
	utf8proc_free(dst);
	return rc;
}

int brs_norm_nfc(const char *s, size_t len, brs_buf_t *out) {
	// ASCII is NFC already, and most text is mostly ASCII or mostly not: a cheap scan saves
	// utf8proc's two passes and its allocation
	if (s && is_ascii(s, len))
		return brs_buf_append(out, s, len);
	return map(s, len, UTF8PROC_STABLE | UTF8PROC_COMPOSE, out);
}

int brs_norm_fold(const char *s, size_t len, brs_buf_t *out) {
	// utf8proc folds each character, then decomposes and recomposes the result, so Й, й and
	// и + U+0306 all end up as the precomposed й
	return map(s, len, UTF8PROC_STABLE | UTF8PROC_COMPOSE | UTF8PROC_CASEFOLD, out);
}


/* =========================================================
 * apostrophes
 * ========================================================= */

#define APOSTROPHE 0x02bc // MODIFIER LETTER APOSTROPHE: category Lm, a token character for unicode61

static bool is_apostrophe(utf8proc_int32_t c) { return c == '\'' || c == 0x2019 || c == APOSTROPHE || c == '`' || c == 0x00b4; }

static bool is_letter(utf8proc_int32_t c) {
	// U+02BC is a letter to Unicode, but here it is one of the apostrophes being decided on
	const utf8proc_category_t cat = utf8proc_category(c);
	return cat >= UTF8PROC_CATEGORY_LU && cat <= UTF8PROC_CATEGORY_LO && c != APOSTROPHE;
}

static bool is_mark(utf8proc_int32_t c) {
	const utf8proc_category_t cat = utf8proc_category(c);
	return cat >= UTF8PROC_CATEGORY_MN && cat <= UTF8PROC_CATEGORY_ME;
}

// s (valid UTF-8, NFC) appended to out with every apostrophe between two letters made U+02BC
// and every other U+02BC made U+0027, so a word is the same token whichever apostrophe it was
// typed with, and ʼ at a word's edge does not glue a quote mark to the word
static int fix_apostrophes(const uint8_t *s, size_t len, brs_buf_t *out) {
	BRS_TRY(brs_buf_reserve(out, len));
	size_t copied	  = 0;	   // s[0..copied) is in out already
	bool after_letter = false; // the last character that is not a mark was a letter (й́ is still a letter)
	for (size_t i = 0; i < len;) {
		utf8proc_int32_t c;
		const utf8proc_ssize_t n = utf8proc_iterate(s + i, (utf8proc_ssize_t)(len - i), &c);
		if (n <= 0)
			return BRS_ERR_INVALID;
		if (is_apostrophe(c)) {
			utf8proc_int32_t next = -1;
			if (i + (size_t)n < len && utf8proc_iterate(s + i + n, (utf8proc_ssize_t)(len - i - (size_t)n), &next) <= 0)
				next = -1;
			const utf8proc_int32_t want = after_letter && next >= 0 && is_letter(next) ? APOSTROPHE : c == APOSTROPHE ? '\'' : c;
			if (want != c) {
				uint8_t enc[4];
				BRS_TRY(brs_buf_append(out, s + copied, i - copied));
				BRS_TRY(brs_buf_append(out, enc, (size_t)utf8proc_encode_char(want, enc)));
				copied = i + (size_t)n;
			}
			after_letter = false;
		} else if (is_letter(c))
			after_letter = true;
		else if (!is_mark(c))
			after_letter = false;
		i += (size_t)n;
	}
	return brs_buf_append(out, s + copied, len - copied);
}

int brs_norm_search(const char *s, size_t len, brs_buf_t *out) {
	const size_t start = out->len;
	brs_buf_t nfc	   = BRS_BUF_INIT;
	int rc			   = brs_norm_nfc(s, len, &nfc);
	if (rc >= 0)
		rc = fix_apostrophes(nfc.data, nfc.len, out);
	brs_buf_free(&nfc);
	if (rc < 0)
		out->len = start;
	return rc;
}
