#ifndef BRS_SEARCH_NORM_H
#define BRS_SEARCH_NORM_H

#include "util/buf.h"


/* =========================================================
 * text normalization (utf8proc)
 *
 * Text that comes from macOS, PDFs or the web may be in NFD (й as и + U+0306); SQLite's
 * unicode61 tokenizer then drops the combining mark and "йод" no longer matches. Ukrainian
 * also writes its apostrophe in three ways (' ’ ʼ): unicode61 splits words at the first two
 * and keeps the third. Everything the search sees goes through brs_norm_search().
 * ========================================================= */

// Each appends to out and returns BRS_OK; s must be valid UTF-8 (a NUL in it is a character):
// BRS_ERR_INVALID otherwise, and out is left as it was.

// NFC of s, appended to out
int brs_norm_nfc(const char *s, size_t len, brs_buf_t *out);
// NFC, then case folding: the key under which tags and folder names compare equal ("Робота",
// "РОБОТА" and the NFD forms give "робота"; й and ї stay distinct from и and і)
int brs_norm_fold(const char *s, size_t len, brs_buf_t *out);
// NFC, then every apostrophe (U+0027, U+2019, U+02BC, U+0060, U+00B4) between two letters
// becomes U+02BC (a letter for unicode61, so "м'ята" stays one word), and a U+02BC that is not
// between two letters becomes U+0027 (a separator: "ʼслово" is the word "слово", as "'слово" is)
int brs_norm_search(const char *s, size_t len, brs_buf_t *out);

#endif // BRS_SEARCH_NORM_H
