#ifndef BRS_UTIL_UTF8_H
#define BRS_UTIL_UTF8_H

#include "util/common.h"


/* =========================================================
 * UTF-8 and the units of text positions
 *
 * The core counts positions in Unicode code points. UIKit/AppKit count in UTF-16 code units,
 * GTK in characters (code points) or bytes: these convert between the three for one string.
 * The strings are valid UTF-8 (check with brs_utf8_valid() at the boundary).
 * ========================================================= */

#define BRS_UTF8_MAX 4

// decode the code point at s[0..len): the number of bytes it takes (1..4), or 0 if the bytes
// there are not valid UTF-8 (overlong, surrogate, above U+10FFFF, truncated)
size_t brs_utf8_decode(const uint8_t *s, size_t len, uint32_t *cp);
// encode cp (a scalar value) into out: 1..4 bytes, 0 for a surrogate or above U+10FFFF
size_t brs_utf8_encode(uint32_t cp, uint8_t out[BRS_UTF8_MAX]);
bool brs_utf8_valid(const char *s, size_t len);
// the number of code points
size_t brs_utf8_count(const char *s, size_t len);
// the byte offset of code point cp, len if cp is at or past the end
size_t brs_utf8_offset(const char *s, size_t len, size_t cp);
// the number of UTF-16 code units
size_t brs_utf16_len(const char *s, size_t len);
// code point index of a UTF-16 offset; an offset inside a surrogate pair gives the code point
// of the pair
size_t brs_utf16_to_cp(const char *s, size_t len, size_t u16);
// UTF-16 offset of a code point index
size_t brs_cp_to_utf16(const char *s, size_t len, size_t cp);

#endif // BRS_UTIL_UTF8_H
