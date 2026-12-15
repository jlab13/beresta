#include "util/utf8.h"


size_t brs_utf8_decode(const uint8_t *s, size_t len, uint32_t *cp) {
	if (len == 0)
		return 0;
	const uint8_t c = s[0];
	if (c < 0x80) {
		*cp = c;
		return 1;
	}
	size_t n;
	uint32_t v, min;
	if ((c & 0xe0) == 0xc0) {
		n	= 2;
		v	= c & 0x1f;
		min = 0x80;
	} else if ((c & 0xf0) == 0xe0) {
		n	= 3;
		v	= c & 0x0f;
		min = 0x800;
	} else if ((c & 0xf8) == 0xf0) {
		n	= 4;
		v	= c & 0x07;
		min = 0x10000;
	} else
		return 0;
	if (len < n)
		return 0;
	for (size_t i = 1; i < n; i++) {
		if ((s[i] & 0xc0) != 0x80)
			return 0;
		v = v << 6 | (s[i] & 0x3f);
	}
	if (v < min || v > 0x10ffff || (v >= 0xd800 && v <= 0xdfff))
		return 0;
	*cp = v;
	return n;
}

size_t brs_utf8_encode(uint32_t cp, uint8_t out[BRS_UTF8_MAX]) {
	if (cp < 0x80) {
		out[0] = (uint8_t)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (uint8_t)(0xc0 | cp >> 6);
		out[1] = (uint8_t)(0x80 | (cp & 0x3f));
		return 2;
	}
	if (cp >= 0xd800 && cp <= 0xdfff)
		return 0;
	if (cp < 0x10000) {
		out[0] = (uint8_t)(0xe0 | cp >> 12);
		out[1] = (uint8_t)(0x80 | (cp >> 6 & 0x3f));
		out[2] = (uint8_t)(0x80 | (cp & 0x3f));
		return 3;
	}
	if (cp > 0x10ffff)
		return 0;
	out[0] = (uint8_t)(0xf0 | cp >> 18);
	out[1] = (uint8_t)(0x80 | (cp >> 12 & 0x3f));
	out[2] = (uint8_t)(0x80 | (cp >> 6 & 0x3f));
	out[3] = (uint8_t)(0x80 | (cp & 0x3f));
	return 4;
}

bool brs_utf8_valid(const char *s, size_t len) {
	const uint8_t *p = (const uint8_t *)s;
	size_t i		 = 0;
	while (i < len) {
		uint32_t cp;
		const size_t n = brs_utf8_decode(p + i, len - i, &cp);
		if (n == 0)
			return false;
		i += n;
	}
	return true;
}

// valid UTF-8: a code point starts at every byte that is not a continuation byte
static inline bool is_lead(uint8_t c) { return (c & 0xc0) != 0x80; }

size_t brs_utf8_count(const char *s, size_t len) {
	size_t n = 0;
	for (size_t i = 0; i < len; i++)
		n += is_lead((uint8_t)s[i]);
	return n;
}

size_t brs_utf8_offset(const char *s, size_t len, size_t cp) {
	size_t i = 0;
	for (; i < len; i++) {
		if (is_lead((uint8_t)s[i])) {
			if (cp == 0)
				return i;
			cp--;
		}
	}
	return len;
}

// UTF-16 units of the code point that starts with lead byte c
static inline size_t u16_units(uint8_t c) { return (c & 0xf8) == 0xf0 ? 2 : 1; }

size_t brs_utf16_len(const char *s, size_t len) {
	size_t n = 0;
	for (size_t i = 0; i < len; i++)
		if (is_lead((uint8_t)s[i]))
			n += u16_units((uint8_t)s[i]);
	return n;
}

size_t brs_utf16_to_cp(const char *s, size_t len, size_t u16) {
	size_t cp = 0, units = 0;
	for (size_t i = 0; i < len; i++) {
		if (!is_lead((uint8_t)s[i]))
			continue;
		units += u16_units((uint8_t)s[i]);
		if (units > u16)
			return cp;
		cp++;
	}
	return cp;
}

size_t brs_cp_to_utf16(const char *s, size_t len, size_t cp) {
	size_t units = 0;
	for (size_t i = 0; i < len && cp; i++) {
		if (!is_lead((uint8_t)s[i]))
			continue;
		units += u16_units((uint8_t)s[i]);
		cp--;
	}
	return units;
}
