#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <utf8proc.h>

#include "md/edit.h"
#include "md/html.h"
#include "md/md_int.h"


/* =========================================================
 * HTML -> Markdown (see html.h)
 *
 * Two passes. The first reads the HTML into lines ("paras"): each a list of runs (text of one
 * look: bold, italic, strike, code, a link) with what the open elements made of it (heading,
 * list item, quote, table cell). White space collapses as browsers collapse it; <br> ends a line
 * (the last one in a block shows nothing), an empty line is one a <br> ended. The second pass
 * writes the lines as Markdown, as BRSMarkdownFromAttributedString in the macOS app did: marks
 * around the words, spaces outside; a plain character escaped only where it could pair; a run of
 * code lines a fence; list items at the content column of their parent; a table aligned.
 * ========================================================= */

#define MAX_DEPTH 256 // open elements; deeper start tags are ignored
#define MAX_QUOTE 16
#define MAX_LIST 32
#define MAX_COLS 64
#define MAX_ROWS 4096
#define MAX_NUM 999999999 // the largest number of an ordered list item CommonMark reads

// U+00A0 inside the first pass: kept apart from the white space that collapses, a space in the end
#define NBSP 0x01

enum { S_BOLD = 1, S_ITALIC = 2, S_STRIKE = 4, S_CODE = 8, S_IMAGE = 16, S_MARKS = 15 };

enum { K_TEXT, K_BLANK, K_HEADING, K_HR, K_TABLE, K_IMAGE };

enum { CELL_NONE = -1, CELL_DROPPED = -2 };


/* ==== entities ==== */

struct entity {
	const char *name;
	uint32_t cp;
};

// the named character references of HTML 4 and &apos;, sorted (strcmp) for the binary search
static const struct entity entities[] = {
		{"AElig",	 0xC6  },
		{"Aacute",	 0xC1  },
		{"Acirc",	 0xC2  },
		{"Agrave",	 0xC0  },
		{"Alpha",	 0x391 },
		{"Aring",	 0xC5  },
		{"Atilde",	 0xC3  },
		{"Auml",	 0xC4  },
		{"Beta",	 0x392 },
		{"Ccedil",	 0xC7  },
		{"Chi",		 0x3A7 },
		{"Dagger",	 0x2021},
		{"Delta",	 0x394 },
		{"ETH",		 0xD0  },
		{"Eacute",	 0xC9  },
		{"Ecirc",	 0xCA  },
		{"Egrave",	 0xC8  },
		{"Epsilon",	 0x395 },
		{"Eta",		 0x397 },
		{"Euml",	 0xCB  },
		{"Gamma",	 0x393 },
		{"Iacute",	 0xCD  },
		{"Icirc",	 0xCE  },
		{"Igrave",	 0xCC  },
		{"Iota",	 0x399 },
		{"Iuml",	 0xCF  },
		{"Kappa",	 0x39A },
		{"Lambda",	 0x39B },
		{"Mu",		 0x39C },
		{"Ntilde",	 0xD1  },
		{"Nu",		 0x39D },
		{"OElig",	 0x152 },
		{"Oacute",	 0xD3  },
		{"Ocirc",	 0xD4  },
		{"Ograve",	 0xD2  },
		{"Omega",	 0x3A9 },
		{"Omicron",	 0x39F },
		{"Oslash",	 0xD8  },
		{"Otilde",	 0xD5  },
		{"Ouml",	 0xD6  },
		{"Phi",		 0x3A6 },
		{"Pi",		 0x3A0 },
		{"Prime",	 0x2033},
		{"Psi",		 0x3A8 },
		{"Rho",		 0x3A1 },
		{"Scaron",	 0x160 },
		{"Sigma",	 0x3A3 },
		{"THORN",	 0xDE  },
		{"Tau",		 0x3A4 },
		{"Theta",	 0x398 },
		{"Uacute",	 0xDA  },
		{"Ucirc",	 0xDB  },
		{"Ugrave",	 0xD9  },
		{"Upsilon",	 0x3A5 },
		{"Uuml",	 0xDC  },
		{"Xi",		 0x39E },
		{"Yacute",	 0xDD  },
		{"Yuml",	 0x178 },
		{"Zeta",	 0x396 },
		{"aacute",	 0xE1  },
		{"acirc",	 0xE2  },
		{"acute",	 0xB4  },
		{"aelig",	 0xE6  },
		{"agrave",	 0xE0  },
		{"alefsym",	 0x2135},
		{"alpha",	 0x3B1 },
		{"amp",		 0x26  },
		{"and",		 0x2227},
		{"ang",		 0x2220},
		{"apos",	 0x27  },
		{"aring",	 0xE5  },
		{"asymp",	 0x2248},
		{"atilde",	 0xE3  },
		{"auml",	 0xE4  },
		{"bdquo",	 0x201E},
		{"beta",	 0x3B2 },
		{"brvbar",	 0xA6  },
		{"bull",	 0x2022},
		{"cap",		 0x2229},
		{"ccedil",	 0xE7  },
		{"cedil",	 0xB8  },
		{"cent",	 0xA2  },
		{"chi",		 0x3C7 },
		{"circ",	 0x2C6 },
		{"clubs",	 0x2663},
		{"cong",	 0x2245},
		{"copy",	 0xA9  },
		{"crarr",	 0x21B5},
		{"cup",		 0x222A},
		{"curren",	 0xA4  },
		{"dArr",	 0x21D3},
		{"dagger",	 0x2020},
		{"darr",	 0x2193},
		{"deg",		 0xB0  },
		{"delta",	 0x3B4 },
		{"diams",	 0x2666},
		{"divide",	 0xF7  },
		{"eacute",	 0xE9  },
		{"ecirc",	 0xEA  },
		{"egrave",	 0xE8  },
		{"empty",	 0x2205},
		{"emsp",	 0x2003},
		{"ensp",	 0x2002},
		{"epsilon",	 0x3B5 },
		{"equiv",	 0x2261},
		{"eta",		 0x3B7 },
		{"eth",		 0xF0  },
		{"euml",	 0xEB  },
		{"euro",	 0x20AC},
		{"exist",	 0x2203},
		{"fnof",	 0x192 },
		{"forall",	 0x2200},
		{"frac12",	 0xBD  },
		{"frac14",	 0xBC  },
		{"frac34",	 0xBE  },
		{"frasl",	 0x2044},
		{"gamma",	 0x3B3 },
		{"ge",		 0x2265},
		{"gt",		 0x3E  },
		{"hArr",	 0x21D4},
		{"harr",	 0x2194},
		{"hearts",	 0x2665},
		{"hellip",	 0x2026},
		{"iacute",	 0xED  },
		{"icirc",	 0xEE  },
		{"iexcl",	 0xA1  },
		{"igrave",	 0xEC  },
		{"image",	 0x2111},
		{"infin",	 0x221E},
		{"int",		 0x222B},
		{"iota",	 0x3B9 },
		{"iquest",	 0xBF  },
		{"isin",	 0x2208},
		{"iuml",	 0xEF  },
		{"kappa",	 0x3BA },
		{"lArr",	 0x21D0},
		{"lambda",	 0x3BB },
		{"lang",	 0x2329},
		{"laquo",	 0xAB  },
		{"larr",	 0x2190},
		{"lceil",	 0x2308},
		{"ldquo",	 0x201C},
		{"le",		 0x2264},
		{"lfloor",	 0x230A},
		{"lowast",	 0x2217},
		{"loz",		 0x25CA},
		{"lrm",		 0x200E},
		{"lsaquo",	 0x2039},
		{"lsquo",	 0x2018},
		{"lt",		 0x3C  },
		{"macr",	 0xAF  },
		{"mdash",	 0x2014},
		{"micro",	 0xB5  },
		{"middot",	 0xB7  },
		{"minus",	 0x2212},
		{"mu",		 0x3BC },
		{"nabla",	 0x2207},
		{"nbsp",	 0xA0  },
		{"ndash",	 0x2013},
		{"ne",		 0x2260},
		{"ni",		 0x220B},
		{"not",		 0xAC  },
		{"notin",	 0x2209},
		{"nsub",	 0x2284},
		{"ntilde",	 0xF1  },
		{"nu",		 0x3BD },
		{"oacute",	 0xF3  },
		{"ocirc",	 0xF4  },
		{"oelig",	 0x153 },
		{"ograve",	 0xF2  },
		{"oline",	 0x203E},
		{"omega",	 0x3C9 },
		{"omicron",	 0x3BF },
		{"oplus",	 0x2295},
		{"or",		 0x2228},
		{"ordf",	 0xAA  },
		{"ordm",	 0xBA  },
		{"oslash",	 0xF8  },
		{"otilde",	 0xF5  },
		{"otimes",	 0x2297},
		{"ouml",	 0xF6  },
		{"para",	 0xB6  },
		{"part",	 0x2202},
		{"permil",	 0x2030},
		{"perp",	 0x22A5},
		{"phi",		 0x3C6 },
		{"pi",		 0x3C0 },
		{"piv",		 0x3D6 },
		{"plusmn",	 0xB1  },
		{"pound",	 0xA3  },
		{"prime",	 0x2032},
		{"prod",	 0x220F},
		{"prop",	 0x221D},
		{"psi",		 0x3C8 },
		{"quot",	 0x22  },
		{"rArr",	 0x21D2},
		{"radic",	 0x221A},
		{"rang",	 0x232A},
		{"raquo",	 0xBB  },
		{"rarr",	 0x2192},
		{"rceil",	 0x2309},
		{"rdquo",	 0x201D},
		{"real",	 0x211C},
		{"reg",		 0xAE  },
		{"rfloor",	 0x230B},
		{"rho",		 0x3C1 },
		{"rlm",		 0x200F},
		{"rsaquo",	 0x203A},
		{"rsquo",	 0x2019},
		{"sbquo",	 0x201A},
		{"scaron",	 0x161 },
		{"sdot",	 0x22C5},
		{"sect",	 0xA7  },
		{"shy",		 0xAD  },
		{"sigma",	 0x3C3 },
		{"sigmaf",	 0x3C2 },
		{"sim",		 0x223C},
		{"spades",	 0x2660},
		{"sub",		 0x2282},
		{"sube",	 0x2286},
		{"sum",		 0x2211},
		{"sup",		 0x2283},
		{"sup1",	 0xB9  },
		{"sup2",	 0xB2  },
		{"sup3",	 0xB3  },
		{"supe",	 0x2287},
		{"szlig",	 0xDF  },
		{"tau",		 0x3C4 },
		{"there4",	 0x2234},
		{"theta",	 0x3B8 },
		{"thetasym", 0x3D1 },
		{"thinsp",	 0x2009},
		{"thorn",	 0xFE  },
		{"tilde",	 0x2DC },
		{"times",	 0xD7  },
		{"trade",	 0x2122},
		{"uArr",	 0x21D1},
		{"uacute",	 0xFA  },
		{"uarr",	 0x2191},
		{"ucirc",	 0xFB  },
		{"ugrave",	 0xF9  },
		{"uml",		 0xA8  },
		{"upsih",	 0x3D2 },
		{"upsilon",	 0x3C5 },
		{"uuml",	 0xFC  },
		{"weierp",	 0x2118},
		{"xi",		 0x3BE },
		{"yacute",	 0xFD  },
		{"yen",		 0xA5  },
		{"yuml",	 0xFF  },
		{"zeta",	 0x3B6 },
		{"zwj",		 0x200D},
		{"zwnj",	 0x200C},
};

// Windows-1252 for &#128; .. &#159;, as browsers read them
static const uint16_t cp1252[32] = {
		0x20AC,
		0xFFFD,
		0x201A,
		0x0192,
		0x201E,
		0x2026,
		0x2020,
		0x2021,
		0x02C6,
		0x2030,
		0x0160,
		0x2039,
		0x0152,
		0xFFFD,
		0x017D,
		0xFFFD,
		0xFFFD,
		0x2018,
		0x2019,
		0x201C,
		0x201D,
		0x2022,
		0x2013,
		0x2014,
		0x02DC,
		0x2122,
		0x0161,
		0x203A,
		0x0153,
		0xFFFD,
		0x017E,
		0x0178,
};

static bool is_alpha(uint8_t c) { return (c | 0x20) >= 'a' && (c | 0x20) <= 'z'; }

static bool is_digit(uint8_t c) { return c >= '0' && c <= '9'; }

static bool is_alnum(uint8_t c) { return is_alpha(c) || is_digit(c); }

// HTML's white space
static bool is_ws(uint8_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

static uint8_t lower(uint8_t c) { return c >= 'A' && c <= 'Z' ? (uint8_t)(c | 0x20) : c; }

static uint32_t entity_lookup(const uint8_t *s, size_t n) {
	size_t lo = 0, hi = BRS_ARRAY_SIZE(entities);
	while (lo < hi) {
		const size_t mid = (lo + hi) / 2;
		const char *e	 = entities[mid].name;
		const size_t el	 = strlen(e);
		int cmp			 = memcmp(s, e, MIN(n, el));
		if (!cmp)
			cmp = n < el ? -1 : n > el;
		if (!cmp)
			return entities[mid].cp;
		if (cmp < 0)
			hi = mid;
		else
			lo = mid + 1;
	}
	return 0;
}

// the reference at s[0] == '&': its code point and length, 0 if it is none
static size_t entity_at(const uint8_t *s, size_t n, bool attr, uint32_t *cp) {
	size_t i = 1;
	if (i < n && s[i] == '#') {
		i++;
		const bool hex = i < n && (s[i] | 0x20) == 'x';
		i += hex;
		const size_t d = i;
		uint32_t v	   = 0;
		for (; i < n; i++) {
			unsigned k;
			if (is_digit(s[i]))
				k = s[i] - '0';
			else if (hex && (s[i] | 0x20) >= 'a' && (s[i] | 0x20) <= 'f')
				k = (unsigned)(s[i] | 0x20) - 'a' + 10;
			else
				break;
			v = MIN(v * (hex ? 16u : 10u) + k, 0x110000u);
		}
		if (i == d)
			return 0;
		i += i < n && s[i] == ';';
		if (!v || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF))
			v = 0xFFFD;
		else if (v >= 0x80 && v <= 0x9F)
			v = cp1252[v - 0x80];
		*cp = v;
		return i;
	}
	while (i < n && i <= 32 && is_alnum(s[i]))
		i++;
	if (i == 1)
		return 0;
	if (i <= 32 && i < n && s[i] == ';' && (*cp = entity_lookup(s + 1, i - 1)))
		return i + 1;
	// without the semicolon only the old ones. In text one is read even with a letter right after
	// it, as browsers do ("&ltT&gt" is "<T>": imported notes kept such code as "&ltT>"); in an
	// attribute not then, nor before "=" (a query string)
	static const char *const legacy[] = {"amp", "lt", "gt", "quot", "nbsp", "copy", "reg"};
	for (size_t k = 0; k < BRS_ARRAY_SIZE(legacy); k++) {
		const size_t len = strlen(legacy[k]);
		if (len > i - 1 || memcmp(s + 1, legacy[k], len))
			continue;
		if (attr && (len < i - 1 || (i < n && s[i] == '=')))
			return 0;
		*cp = entity_lookup(s + 1, len);
		return len + 1;
	}
	return 0;
}

static int put_cp(brs_buf_t *o, uint32_t cp, bool text) {
	if (text && cp == 0xA0)
		return brs_buf_put_u8(o, NBSP);
	if ((cp < 0x20 && !is_ws((uint8_t)cp)) || cp == 0x7F)
		return BRS_OK;
	uint8_t u[4];
	const utf8proc_ssize_t k = utf8proc_encode_char((utf8proc_int32_t)cp, u);
	return brs_buf_append(o, u, (size_t)k);
}

// HTML text with its references decoded, as valid UTF-8 without control characters (a byte that
// is not UTF-8 becomes U+FFFD); text: U+00A0 becomes NBSP
static int decode(const uint8_t *s, size_t n, bool attr, brs_buf_t *o) {
	BRS_TRY(brs_buf_reserve(o, n));
	for (size_t i = 0; i < n;) {
		const uint8_t b = s[i];
		uint32_t cp;
		size_t k;
		if (b == '&' && (k = entity_at(s + i, n - i, attr, &cp))) {
			BRS_TRY(put_cp(o, cp, !attr));
			i += k;
		} else if (b < 0x80) {
			BRS_TRY(put_cp(o, b, !attr));
			i++;
		} else {
			utf8proc_int32_t c;
			const utf8proc_ssize_t len = utf8proc_iterate(s + i, (utf8proc_ssize_t)MIN(n - i, 4), &c);
			BRS_TRY(put_cp(o, len > 0 ? (uint32_t)c : 0xFFFD, !attr));
			i += len > 0 ? (size_t)len : 1;
		}
	}
	return BRS_OK;
}


/* ==== elements ==== */

enum {
	F_BLOCK = 1, // a line break before and after
	F_VOID	= 2, // no content, no end tag
	F_RAW	= 4, // its text is not HTML: skipped up to its end tag (script, style, ...)
	F_SKIP	= 8, // its content is not shown: dropped (svg, head, ...)
};

struct tag_info {
	const char *name;
	uint8_t tag;
	uint8_t flags;
};

enum {
	T_OTHER,
	T_A,
	T_ADDRESS,
	T_APPLET,
	T_AREA,
	T_ARTICLE,
	T_ASIDE,
	T_AUDIO,
	T_B,
	T_BASE,
	T_BLOCKQUOTE,
	T_BODY,
	T_BR,
	T_BUTTON,
	T_CANVAS,
	T_CAPTION,
	T_CENTER,
	T_CITE,
	T_CODE,
	T_COL,
	T_DATALIST,
	T_DD,
	T_DEL,
	T_DETAILS,
	T_DFN,
	T_DIALOG,
	T_DIR,
	T_DIV,
	T_DL,
	T_DT,
	T_EM,
	T_EMBED,
	T_FIELDSET,
	T_FIGCAPTION,
	T_FIGURE,
	T_FONT,
	T_FOOTER,
	T_FORM,
	T_H1,
	T_H2,
	T_H3,
	T_H4,
	T_H5,
	T_H6,
	T_HEAD,
	T_HEADER,
	T_HGROUP,
	T_HR,
	T_HTML,
	T_I,
	T_IFRAME,
	T_IMG,
	T_INPUT,
	T_INS,
	T_KBD,
	T_KEYGEN,
	T_LEGEND,
	T_LI,
	T_LINK,
	T_LISTING,
	T_MAIN,
	T_MATH,
	T_MENU,
	T_META,
	T_NAV,
	T_NOEMBED,
	T_NOFRAMES,
	T_NOSCRIPT,
	T_OBJECT,
	T_OL,
	T_P,
	T_PARAM,
	T_PICTURE,
	T_PLAINTEXT,
	T_PRE,
	T_S,
	T_SAMP,
	T_SCRIPT,
	T_SECTION,
	T_SELECT,
	T_SOURCE,
	T_SPAN,
	T_STRIKE,
	T_STRONG,
	T_STYLE,
	T_SUMMARY,
	T_SVG,
	T_TABLE,
	T_TBODY,
	T_TD,
	T_TEMPLATE,
	T_TEXTAREA,
	T_TFOOT,
	T_TH,
	T_THEAD,
	T_TITLE,
	T_TR,
	T_TRACK,
	T_TT,
	T_U,
	T_UL,
	T_VAR,
	T_VIDEO,
	T_WBR,
	T_XMP,
};

static const struct tag_info tags[] = {
		{"a",		   T_A,			 0				 },
		{"address",	   T_ADDRESS,	 F_BLOCK		 },
		{"applet",	   T_APPLET,	 F_SKIP			 },
		{"area",	   T_AREA,		 F_VOID			 },
		{"article",	   T_ARTICLE,	 F_BLOCK		 },
		{"aside",	   T_ASIDE,		 F_BLOCK		 },
		{"audio",	   T_AUDIO,		 F_SKIP			 },
		{"b",		   T_B,			 0				 },
		{"base",	   T_BASE,		 F_VOID			 },
		{"blockquote", T_BLOCKQUOTE, F_BLOCK		 },
		{"body",	   T_BODY,		 F_BLOCK		 },
		{"br",		   T_BR,		 F_VOID			 },
		{"button",	   T_BUTTON,	 F_SKIP			 },
		{"canvas",	   T_CANVAS,	 F_SKIP			 },
		{"caption",	   T_CAPTION,	 F_BLOCK		 },
		{"center",	   T_CENTER,	 F_BLOCK		 },
		{"cite",	   T_CITE,		 0				 },
		{"code",	   T_CODE,		 0				 },
		{"col",		   T_COL,		 F_VOID			 },
		{"datalist",   T_DATALIST,	 F_SKIP			 },
		{"dd",		   T_DD,		 F_BLOCK		 },
		{"del",		   T_DEL,		 0				 },
		{"details",	   T_DETAILS,	 F_BLOCK		 },
		{"dfn",		   T_DFN,		 0				 },
		{"dialog",	   T_DIALOG,	 F_BLOCK		 },
		{"dir",		   T_DIR,		 F_BLOCK		 },
		{"div",		   T_DIV,		 F_BLOCK		 },
		{"dl",		   T_DL,		 F_BLOCK		 },
		{"dt",		   T_DT,		 F_BLOCK		 },
		{"em",		   T_EM,		 0				 },
		{"embed",	   T_EMBED,		 F_VOID			 },
		{"fieldset",   T_FIELDSET,	 F_BLOCK		 },
		{"figcaption", T_FIGCAPTION, F_BLOCK		 },
		{"figure",	   T_FIGURE,	 F_BLOCK		 },
		{"font",	   T_FONT,		 0				 },
		{"footer",	   T_FOOTER,	 F_BLOCK		 },
		{"form",	   T_FORM,		 F_BLOCK		 },
		{"h1",		   T_H1,		 F_BLOCK		 },
		{"h2",		   T_H2,		 F_BLOCK		 },
		{"h3",		   T_H3,		 F_BLOCK		 },
		{"h4",		   T_H4,		 F_BLOCK		 },
		{"h5",		   T_H5,		 F_BLOCK		 },
		{"h6",		   T_H6,		 F_BLOCK		 },
		{"head",	   T_HEAD,		 F_SKIP			 },
		{"header",	   T_HEADER,	 F_BLOCK		 },
		{"hgroup",	   T_HGROUP,	 F_BLOCK		 },
		{"hr",		   T_HR,		 F_BLOCK | F_VOID},
		{"html",	   T_HTML,		 F_BLOCK		 },
		{"i",		   T_I,			 0				 },
		{"iframe",	   T_IFRAME,	 F_RAW			 },
		{"img",		   T_IMG,		 F_VOID			 },
		{"input",	   T_INPUT,		 F_VOID			 },
		{"ins",		   T_INS,		 0				 },
		{"kbd",		   T_KBD,		 0				 },
		{"keygen",	   T_KEYGEN,	 F_VOID			 },
		{"legend",	   T_LEGEND,	 F_BLOCK		 },
		{"li",		   T_LI,		 F_BLOCK		 },
		{"link",	   T_LINK,		 F_VOID			 },
		{"listing",	   T_LISTING,	 F_BLOCK		 },
		{"main",	   T_MAIN,		 F_BLOCK		 },
		{"math",	   T_MATH,		 F_SKIP			 },
		{"menu",	   T_MENU,		 F_BLOCK		 },
		{"meta",	   T_META,		 F_VOID			 },
		{"nav",		   T_NAV,		 F_BLOCK		 },
		{"noembed",	   T_NOEMBED,	 F_RAW			 },
		{"noframes",   T_NOFRAMES,	 F_RAW			 },
		{"noscript",   T_NOSCRIPT,	 F_RAW			 },
		{"object",	   T_OBJECT,	 F_SKIP			 },
		{"ol",		   T_OL,		 F_BLOCK		 },
		{"p",		   T_P,			 F_BLOCK		 },
		{"param",	   T_PARAM,		 F_VOID			 },
		{"picture",	   T_PICTURE,	 F_SKIP			 },
		{"plaintext",  T_PLAINTEXT,	 F_RAW			 },
		{"pre",		   T_PRE,		 F_BLOCK		 },
		{"s",		   T_S,			 0				 },
		{"samp",	   T_SAMP,		 0				 },
		{"script",	   T_SCRIPT,	 F_RAW			 },
		{"section",	   T_SECTION,	 F_BLOCK		 },
		{"select",	   T_SELECT,	 F_SKIP			 },
		{"source",	   T_SOURCE,	 F_VOID			 },
		{"span",	   T_SPAN,		 0				 },
		{"strike",	   T_STRIKE,	 0				 },
		{"strong",	   T_STRONG,	 0				 },
		{"style",	   T_STYLE,		 F_RAW			 },
		{"summary",	   T_SUMMARY,	 F_BLOCK		 },
		{"svg",		   T_SVG,		 F_SKIP			 },
		{"table",	   T_TABLE,		 F_BLOCK		 },
		{"tbody",	   T_TBODY,		 F_BLOCK		 },
		{"td",		   T_TD,		 F_BLOCK		 },
		{"template",   T_TEMPLATE,	 F_SKIP			 },
		{"textarea",   T_TEXTAREA,	 F_RAW			 },
		{"tfoot",	   T_TFOOT,		 F_BLOCK		 },
		{"th",		   T_TH,		 F_BLOCK		 },
		{"thead",	   T_THEAD,		 F_BLOCK		 },
		{"title",	   T_TITLE,		 F_RAW			 },
		{"tr",		   T_TR,		 F_BLOCK		 },
		{"track",	   T_TRACK,		 F_VOID			 },
		{"tt",		   T_TT,		 0				 },
		{"u",		   T_U,			 0				 },
		{"ul",		   T_UL,		 F_BLOCK		 },
		{"var",		   T_VAR,		 0				 },
		{"video",	   T_VIDEO,		 F_SKIP			 },
		{"wbr",		   T_WBR,		 F_VOID			 },
		{"xmp",		   T_XMP,		 F_RAW			 },
};

static const struct tag_info *tag_lookup(const uint8_t *s, size_t n) {
	size_t lo = 0, hi = BRS_ARRAY_SIZE(tags);
	while (lo < hi) {
		const size_t mid = (lo + hi) / 2;
		const char *e	 = tags[mid].name;
		const size_t el	 = strlen(e);
		int cmp			 = memcmp(s, e, MIN(n, el));
		if (!cmp)
			cmp = n < el ? -1 : n > el;
		if (!cmp)
			return &tags[mid];
		if (cmp < 0)
			hi = mid;
		else
			lo = mid + 1;
	}
	return NULL;
}

static bool is_list(uint8_t t) { return t == T_UL || t == T_OL || t == T_MENU || t == T_DIR; }

static bool is_heading(uint8_t t) { return t >= T_H1 && t <= T_H6; }

static bool is_cell(uint8_t t) { return t == T_TD || t == T_TH; }

static bool is_section(uint8_t t) { return t == T_TBODY || t == T_THEAD || t == T_TFOOT; }


/* ==== the first pass: lines ==== */

struct run {
	uint32_t off, len; // in conv.text
	uint32_t link;	   // its offset + 1 in conv.links, 0 for none
	uint8_t style;
};

struct para {
	uint32_t run0, nrun;
	int32_t cell;	// its index in conv.cells, CELL_NONE outside a table, CELL_DROPPED
	uint32_t table; // K_TABLE: its index in conv.tables
	int64_t num;	// an ordered item's number
	uint16_t depth; // of lists
	uint8_t kind;	// K_*
	uint8_t level;	// a heading's
	uint8_t quote;	// block quotes around it
	uint8_t task;	// 0, 1 "[ ]", 2 "[x]"
	bool marker;	// the first line of a list item: its marker goes before it
	bool ordered;	// the marker's list
	bool pre;		// white space as it is
};

struct cell {
	uint32_t row, col;
};

struct table {
	int64_t row; // -1 before the first row
	uint32_t col;
	uint32_t end; // past the last para of its cells (they come right after its K_TABLE para)
};

// an open element and the context it makes for its content (a copy of its parent's, changed)
struct frame {
	uint8_t tag, flags;
	uint8_t style, h, quote;
	bool pre;
	uint16_t lists, nested; // open lists; tables inside the cell (their cells are lines of it)
	int32_t table, cell;	// the table and cell the content goes to, -1 if none
	uint32_t link;
	// the element's own
	bool ordered, used; // a list: ordered; an item: its marker given
	uint8_t task;
	int64_t num; // a list: its next number; an item: its number
};

struct attr {
	const uint8_t *p;
	size_t n;
	bool set;
};

enum { A_HREF, A_SRC, A_STYLE, A_START, A_VALUE, A_TYPE, A_CHECKED, A_COLSPAN, A_ARIA_CHECKED, A_N };

static const char *const attr_names[A_N] = {"href", "src", "style", "start", "value", "type", "checked", "colspan", "aria-checked"};

struct conv {
	const uint8_t *s;
	size_t n;
	brs_md_html_image_cb images;
	void *arg;
	struct frame st[MAX_DEPTH];
	size_t depth;
	brs_buf_t text, links, tmp, val;
	MD_VEC(struct run) runs;
	MD_VEC(struct para) paras;
	MD_VEC(struct cell) cells;
	MD_VEC(struct table) tables;
	bool line;	  // the last para is a line still open
	bool pending; // collapsed white space before the next text of the line
	bool skip_lf; // a line feed right after <pre> is not content
	uint8_t skip; // dropping content up to the end of this element, skip_n of them open
	uint32_t skip_n;
	uint32_t nimages;
	char ph[24]; // the prefix of the image placeholders
};

static struct frame *top(struct conv *c) { return &c->st[c->depth - 1]; }

static struct para *last_para(struct conv *c) { return &c->paras.v[c->paras.n - 1]; }

static int new_para(struct conv *c, uint8_t kind) {
	BRS_TRY(MD_RESERVE(&c->paras, 1));
	const struct frame *f = top(c);
	struct para p		  = {.run0 = (uint32_t)c->runs.n, .cell = f->cell, .kind = kind, .pre = f->pre};
	if (f->cell == CELL_NONE) {
		p.quote = f->quote;
		if (f->lists) {
			// the marker of the item goes to its first line; a list wins over a heading inside
			p.depth			   = MIN(f->lists, MAX_LIST);
			const bool content = kind == K_TEXT || kind == K_IMAGE;
			for (size_t i = c->depth; content && i-- > 1;) {
				struct frame *g = &c->st[i];
				if (is_list(g->tag))
					break;
				if (g->tag == T_LI) {
					if (!g->used) {
						g->used	  = true;
						p.marker  = true;
						p.ordered = g->ordered;
						p.num	  = g->num;
						p.task	  = g->task;
					}
					break;
				}
			}
		} else if (f->h && kind == K_TEXT) {
			p.kind	= K_HEADING;
			p.level = f->h;
		}
	}
	c->paras.v[c->paras.n++] = p;
	return BRS_OK;
}

static bool is_space(uint8_t b) { return b == ' ' || b == '\t' || b == '\n' || b == '\r' || b == '\f'; }

// the open line ends: trimmed (outside pre), all white space it is a blank line
static void end_line(struct conv *c) {
	if (!c->line)
		return;
	c->line		   = false;
	c->pending	   = false;
	struct para *p = last_para(c);
	if (p->kind == K_IMAGE)
		return;
	struct run *r = &c->runs.v[p->run0];
	bool blank	  = true;
	for (uint32_t i = 0; i < p->nrun && blank; i++)
		for (uint32_t k = 0; k < r[i].len && blank; k++)
			blank = is_space(c->text.data[r[i].off + k]);
	if (blank) {
		p->kind	  = K_BLANK;
		p->nrun	  = 0;
		c->runs.n = p->run0;
		return;
	}
	if (p->pre)
		return;
	// the line's runs are the last ones: the empty ones at its start go at once
	uint32_t drop = 0;
	while (drop < p->nrun) {
		while (r[drop].len && c->text.data[r[drop].off] == ' ')
			r[drop].off++, r[drop].len--;
		if (r[drop].len)
			break;
		drop++;
	}
	if (drop) {
		memmove(r, r + drop, (p->nrun - drop) * sizeof *r);
		p->nrun -= drop;
		c->runs.n -= drop;
	}
	while (p->nrun && c->text.data[r[p->nrun - 1].off + r[p->nrun - 1].len - 1] == ' ')
		if (!--r[p->nrun - 1].len) {
			p->nrun--;
			c->runs.n--;
		}
}

static int put(struct conv *c, const uint8_t *s, size_t n, uint8_t style, uint32_t link) {
	if (c->text.len + n > UINT32_MAX)
		return BRS_ERR_RANGE;
	struct para *p = last_para(c);
	struct run *r  = c->runs.n > p->run0 ? &c->runs.v[c->runs.n - 1] : NULL;
	if (!r || r->style != style || r->link != link) {
		BRS_TRY(MD_RESERVE(&c->runs, 1));
		r  = &c->runs.v[c->runs.n++];
		*r = (struct run){.off = (uint32_t)c->text.len, .style = style, .link = link};
		p->nrun++;
	}
	BRS_TRY(brs_buf_reserve(&c->text, n));
	for (size_t i = 0; i < n; i++)
		c->text.data[c->text.len++] = s[i] == NBSP ? ' ' : s[i];
	r->len += (uint32_t)n;
	return BRS_OK;
}

// a line to put text in: the open one, or a new one (after a picture, which is a line of its own)
static int text_line(struct conv *c) {
	if (c->line && last_para(c)->kind == K_IMAGE)
		end_line(c);
	if (!c->line) {
		BRS_TRY(new_para(c, K_TEXT));
		c->line = true;
	}
	return BRS_OK;
}

static int put_text(struct conv *c, const uint8_t *s, size_t n) {
	const struct frame *f = top(c);
	BRS_TRY(text_line(c));
	// a collapsed space belongs to the text before it, outside a link that starts or ends at it
	const struct para *p = last_para(c);
	if (c->pending && p->nrun) {
		const struct run *r = &c->runs.v[c->runs.n - 1];
		BRS_TRY(put(c, (const uint8_t *)" ", 1, r->style, r->link == f->link ? r->link : 0));
	}
	c->pending = false;
	return put(c, s, n, f->style, f->link);
}

// <br>, or a line feed in pre: the open line ends; with none open, an empty line. In a heading
// (one line in Markdown) a space
static int line_break(struct conv *c) {
	const struct frame *f = top(c);
	if (f->cell == CELL_DROPPED)
		return BRS_OK;
	if (f->h && !f->lists && f->cell == CELL_NONE) {
		c->pending = true;
		return BRS_OK;
	}
	if (c->line) {
		end_line(c);
		return BRS_OK;
	}
	return new_para(c, K_BLANK);
}

// the start or end of a block
static void block_break(struct conv *c) {
	end_line(c);
	c->pending = false;
	c->skip_lf = false;
}

static int add_text(struct conv *c, const uint8_t *s, size_t n) {
	const struct frame *f = top(c);
	if (c->skip || f->cell == CELL_DROPPED)
		return BRS_OK;
	size_t i = 0;
	if (f->pre) {
		if (c->skip_lf && n) {
			i += s[0] == '\r';
			i += i < n && s[i] == '\n';
		}
		c->skip_lf = false;
		while (i < n) {
			if (s[i] == '\n' || s[i] == '\r') {
				i += s[i] == '\r' && i + 1 < n && s[i + 1] == '\n';
				i++;
				BRS_TRY(line_break(c));
				continue;
			}
			size_t j = i;
			while (j < n && s[j] != '\n' && s[j] != '\r')
				j++;
			BRS_TRY(put_text(c, s + i, j - i));
			i = j;
		}
		return BRS_OK;
	}
	c->skip_lf = false;
	while (i < n) {
		if (is_ws(s[i])) {
			c->pending = true;
			i++;
			continue;
		}
		size_t j = i;
		while (j < n && !is_ws(s[j]))
			j++;
		BRS_TRY(put_text(c, s + i, j - i));
		i = j;
	}
	return BRS_OK;
}


/* ==== attributes ==== */

// an attribute's value decoded into c->val (a NUL after it); false if it is not there
static bool attr_value(struct conv *c, const struct attr *a) {
	brs_buf_reset(&c->val);
	if (!a->set)
		return false;
	if (decode(a->p, a->n, true, &c->val) < 0 || brs_buf_cstr(&c->val) < 0) {
		brs_buf_reset(&c->val);
		return false;
	}
	return true;
}

static int64_t attr_int(struct conv *c, const struct attr *a, int64_t none, int64_t lo, int64_t hi) {
	if (!attr_value(c, a))
		return none;
	const char *p = (const char *)c->val.data;
	while (is_ws((uint8_t)*p))
		p++;
	const bool neg = *p == '-';
	p += *p == '-' || *p == '+';
	if (!is_digit((uint8_t)*p))
		return none;
	int64_t v = 0;
	for (; is_digit((uint8_t)*p); p++)
		v = MIN(v * 10 + (*p - '0'), (int64_t)MAX_NUM + 1);
	v = neg ? -v : v;
	return MAX(lo, MIN(v, hi));
}

static bool has_word(const char *s, size_t n, const char *w) {
	const size_t k = strlen(w);
	for (size_t i = 0; i + k <= n; i++)
		if (!memcmp(s + i, w, k))
			return true;
	return false;
}

// what a style attribute says of the look
struct css {
	uint8_t set, clear;
	bool pre, hidden;
};

static void css_parse(const char *s, size_t n, struct css *css) {
	size_t i = 0;
	while (i < n) {
		size_t e = i;
		while (e < n && s[e] != ';')
			e++;
		size_t colon = i;
		while (colon < e && s[colon] != ':')
			colon++;
		if (colon < e) {
			size_t a = i, b = colon, va = colon + 1, vb = e;
			while (a < b && is_ws((uint8_t)s[a]))
				a++;
			while (b > a && is_ws((uint8_t)s[b - 1]))
				b--;
			while (va < vb && is_ws((uint8_t)s[va]))
				va++;
			const char *v  = s + va;
			const size_t m = vb - va;
#define PROP(name) (b - a == sizeof(name) - 1 && !memcmp(s + a, name, sizeof(name) - 1))
			if (PROP("font-weight")) {
				const int w = is_digit((uint8_t)*v) ? atoi(v) : 0;
				if (has_word(v, m, "bold") || w >= 600)
					css->set |= S_BOLD, css->clear &= (uint8_t)~S_BOLD;
				else if (has_word(v, m, "normal") || has_word(v, m, "lighter") || (w > 0 && w < 600))
					css->clear |= S_BOLD, css->set &= (uint8_t)~S_BOLD;
			} else if (PROP("font-style")) {
				if (has_word(v, m, "italic") || has_word(v, m, "oblique"))
					css->set |= S_ITALIC, css->clear &= (uint8_t)~S_ITALIC;
				else if (has_word(v, m, "normal"))
					css->clear |= S_ITALIC, css->set &= (uint8_t)~S_ITALIC;
			} else if (PROP("text-decoration") || PROP("text-decoration-line")) {
				if (has_word(v, m, "line-through"))
					css->set |= S_STRIKE;
			} else if (PROP("font-family")) {
				static const char *const mono[] = {"mono", "courier", "menlo", "monaco", "consolas", "source code"};
				bool code						= false;
				for (size_t k = 0; k < BRS_ARRAY_SIZE(mono); k++)
					code |= has_word(v, m, mono[k]);
				if (code)
					css->set |= S_CODE, css->clear &= (uint8_t)~S_CODE;
				else if (!has_word(v, m, "inherit") && !has_word(v, m, "initial") && !has_word(v, m, "unset") && !has_word(v, m, "var("))
					css->clear |= S_CODE, css->set &= (uint8_t)~S_CODE;
			} else if (PROP("white-space")) {
				css->pre = has_word(v, m, "pre") && !has_word(v, m, "pre-line");
			} else if (PROP("display")) {
				css->hidden = has_word(v, m, "none");
			}
#undef PROP
		}
		i = e + 1;
	}
}

// an href Markdown keeps: http(s) and mailto, trimmed, tabs and line breaks dropped (as browsers
// do); its offset + 1 in
// c->links, 0 for none (a fragment, javascript:, a relative address: the text only)
static int link_of(struct conv *c, const struct attr *a, uint32_t *link) {
	*link = 0;
	if (!attr_value(c, a))
		return BRS_OK;
	const uint8_t *v = c->val.data;
	size_t n		 = c->val.len;
	while (n && is_ws(*v))
		v++, n--;
	static const char *const schemes[] = {"http://", "https://", "mailto:"};
	bool ok							   = false;
	for (size_t k = 0; k < BRS_ARRAY_SIZE(schemes) && !ok; k++) {
		const size_t l = strlen(schemes[k]);
		ok			   = n > l;
		for (size_t i = 0; ok && i < l; i++)
			ok = lower(v[i]) == (uint8_t)schemes[k][i];
	}
	if (!ok || c->links.len + n + 1 > UINT32_MAX)
		return BRS_OK;
	while (n && is_ws(v[n - 1]))
		n--;
	*link = (uint32_t)c->links.len + 1;
	for (size_t i = 0; i < n; i++)
		if (v[i] == ' ' || !is_ws(v[i]))
			BRS_TRY(brs_buf_put_u8(&c->links, v[i]));
	return brs_buf_put_u8(&c->links, 0);
}


/* ==== pictures ==== */

static int b64(uint8_t ch) {
	if (ch >= 'A' && ch <= 'Z')
		return ch - 'A';
	if (ch >= 'a' && ch <= 'z')
		return ch - 'a' + 26;
	if (is_digit(ch))
		return ch - '0' + 52;
	if (ch == '+' || ch == '-')
		return 62;
	if (ch == '/' || ch == '_')
		return 63;
	return -1;
}

// a picture from a data: URL ("data:image/png;base64,...") to the caller, and its placeholder
// line; anything else is dropped
static int add_image(struct conv *c, const struct attr *src) {
	const struct frame *f = top(c);
	if (!c->images || f->cell != CELL_NONE || (f->h && !f->lists) || !attr_value(c, src))
		return BRS_OK;
	const char *v = (const char *)c->val.data;
	size_t n	  = c->val.len;
	while (n && is_ws((uint8_t)*v))
		v++, n--;
	if (n < 5 || strncasecmp(v, "data:", 5))
		return BRS_OK;
	size_t comma = 5;
	while (comma < n && v[comma] != ',')
		comma++;
	size_t semi = 5;
	while (semi < comma && v[semi] != ';')
		semi++;
	char mime[64];
	size_t ml = 0;
	for (size_t i = 5; i < semi; i++) {
		const uint8_t ch = lower((uint8_t)v[i]);
		if (is_ws(ch))
			continue;
		if (ml + 1 >= sizeof mime || !(is_alnum(ch) || ch == '/' || ch == '.' || ch == '+' || ch == '-'))
			return BRS_OK;
		mime[ml++] = (char)ch;
	}
	mime[ml]	= 0;
	bool base64 = false;
	for (size_t i = semi; i + 7 <= comma; i++)
		base64 |= !strncasecmp(v + i, ";base64", 7);
	if (comma >= n || !base64 || strncmp(mime, "image/", 6) || ml == 6)
		return BRS_OK;
	brs_buf_reset(&c->tmp);
	BRS_TRY(brs_buf_reserve(&c->tmp, (n - comma) / 4 * 3 + 3));
	uint32_t acc = 0, bits = 0;
	for (size_t i = comma + 1; i < n && v[i] != '='; i++) {
		const int d = b64((uint8_t)v[i]);
		if (d < 0)
			continue;
		acc = (acc << 6) | (uint32_t)d;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			c->tmp.data[c->tmp.len++] = (uint8_t)(acc >> bits);
		}
	}
	if (!c->tmp.len)
		return BRS_OK;
	char ph[64];
	snprintf(ph, sizeof ph, "%s%" PRIu32 "END", c->ph, c->nimages);
	const struct brs_md_html_image_t image = {.mime = mime, .data = c->tmp.data, .len = c->tmp.len, .placeholder = ph};
	const int rc						   = c->images(c->arg, &image);
	if (rc)
		return rc;
	c->nimages++;
	end_line(c);
	BRS_TRY(new_para(c, K_IMAGE));
	c->line = true;
	return put(c, (const uint8_t *)ph, strlen(ph), S_IMAGE, 0);
}


/* ==== the stack of open elements ==== */

static void pop_to(struct conv *c, size_t i) {
	while (c->depth > i) {
		const struct frame *f = top(c);
		if (f->flags & F_BLOCK)
			block_break(c);
		if (f->tag == T_TABLE && f->table >= 0 && c->st[c->depth - 2].table != f->table)
			c->tables.v[f->table].end = (uint32_t)c->paras.n;
		c->depth--;
	}
}

// the innermost open element that is a target, unless a boundary is nearer: closed with the
// elements inside it. Targets and boundaries are bit sets of tags (each test a function)
static bool close_in_scope(struct conv *c, bool (*target)(uint8_t), bool (*boundary)(uint8_t)) {
	for (size_t i = c->depth; i-- > 1;) {
		const uint8_t t = c->st[i].tag;
		if (target(t)) {
			pop_to(c, i);
			return true;
		}
		if (boundary(t))
			return false;
	}
	return false;
}

static bool is_p(uint8_t t) { return t == T_P; }

static bool is_li(uint8_t t) { return t == T_LI; }

static bool is_dt_dd(uint8_t t) { return t == T_DT || t == T_DD; }

static bool is_tr(uint8_t t) { return t == T_TR; }

static bool is_table(uint8_t t) { return t == T_TABLE; }

static bool is_row_part(uint8_t t) { return is_cell(t) || t == T_TR; }

// HTML's "button scope", which closing a p does not cross
static bool p_scope(uint8_t t) { return t == T_TABLE || is_cell(t) || t == T_CAPTION || t == T_HTML; }

static bool li_scope(uint8_t t) { return is_list(t) || t == T_TABLE || is_cell(t) || t == T_BLOCKQUOTE; }

static bool dl_scope(uint8_t t) { return t == T_DL || t == T_TABLE || is_cell(t); }

static bool cell_scope(uint8_t t) { return t == T_TABLE || t == T_TR; }

static bool other_scope(uint8_t t) { return t == T_TABLE || is_cell(t) || t == T_CAPTION; }

static bool no_scope(uint8_t t) {
	(void)t;
	return false;
}

static int start_table(struct conv *c, struct frame *f) {
	if (f->cell != CELL_NONE || f->table >= 0) {
		// in a cell: its rows and cells are lines of that cell
		f->nested++;
		return BRS_OK;
	}
	if (c->tables.n >= INT32_MAX)
		return BRS_ERR_RANGE;
	BRS_TRY(MD_RESERVE(&c->tables, 1));
	c->tables.v[c->tables.n] = (struct table){.row = -1, .end = UINT32_MAX};
	BRS_TRY(new_para(c, K_TABLE));
	last_para(c)->table = (uint32_t)c->tables.n;
	f->table			= (int32_t)c->tables.n++;
	f->cell				= CELL_NONE;
	f->nested			= 0;
	f->lists			= 0;
	f->h				= 0;
	return BRS_OK;
}

static int start_cell(struct conv *c, struct frame *f, int64_t span) {
	if (f->table < 0 || f->nested || f->cell != CELL_NONE)
		return BRS_OK;
	struct table *t	   = &c->tables.v[f->table];
	t->row			   = MAX(t->row, 0);
	const uint32_t col = t->col;
	t->col			   = (uint32_t)MIN((int64_t)t->col + span, MAX_COLS + 1);
	if (t->row >= MAX_ROWS || col >= MAX_COLS) {
		f->cell = CELL_DROPPED;
		return BRS_OK;
	}
	if (c->cells.n >= INT32_MAX)
		return BRS_ERR_RANGE;
	BRS_TRY(MD_RESERVE(&c->cells, 1));
	c->cells.v[c->cells.n] = (struct cell){(uint32_t)t->row, col};
	f->cell				   = (int32_t)c->cells.n++;
	return BRS_OK;
}

static int on_start(struct conv *c, const struct tag_info *info, struct attr *a, bool self_closing) {
	const uint8_t tag	= info ? info->tag : T_OTHER;
	const uint8_t flags = info ? info->flags : 0;
	if (c->skip) {
		// a document without </head>: the body's first element ends it
		static const uint8_t head[] = {T_META, T_LINK, T_TITLE, T_STYLE, T_SCRIPT, T_BASE, T_NOSCRIPT, T_TEMPLATE, T_OTHER};
		bool in_head				= c->skip == T_HEAD;
		for (size_t k = 0; in_head && k < sizeof head; k++)
			in_head = tag != head[k];
		if (c->skip == T_HEAD && in_head)
			c->skip = 0, c->skip_n = 0;
		else {
			c->skip_n += tag == c->skip && !self_closing;
			return BRS_OK;
		}
	}
	struct css css = {0};
	if (a[A_STYLE].set && attr_value(c, &a[A_STYLE])) {
		for (size_t i = 0; i < c->val.len; i++)
			c->val.data[i] = lower(c->val.data[i]);
		css_parse((const char *)c->val.data, c->val.len, &css);
	}
	if (flags & F_VOID) {
		if (css.hidden)
			return BRS_OK;
		switch (tag) {
		case T_BR:
			return line_break(c);
		case T_IMG:
			return add_image(c, &a[A_SRC]);
		case T_HR:
			block_break(c);
			if (top(c)->cell == CELL_NONE)
				BRS_TRY(new_para(c, K_HR));
			return BRS_OK;
		case T_INPUT:
			// a checkbox before the text of an item makes it a task
			if (attr_value(c, &a[A_TYPE]) && !strcasecmp((const char *)c->val.data, "checkbox") && !c->line)
				for (size_t i = c->depth; i-- > 1 && !is_list(c->st[i].tag);)
					if (c->st[i].tag == T_LI) {
						if (!c->st[i].used)
							c->st[i].task = a[A_CHECKED].set ? 2 : 1;
						break;
					}
			return BRS_OK;
		default:
			return BRS_OK;
		}
	}
	if ((flags & F_SKIP) || (css.hidden && tag != T_OTHER && !self_closing)) {
		if (!self_closing || !(flags & F_SKIP)) {
			c->skip	  = tag;
			c->skip_n = 1;
		}
		return BRS_OK;
	}

	// the ends HTML implies
	if (tag == T_LI)
		close_in_scope(c, is_li, li_scope);
	else if (tag == T_DT || tag == T_DD)
		close_in_scope(c, is_dt_dd, dl_scope);
	else if (is_cell(tag))
		close_in_scope(c, is_cell, cell_scope);
	else if (tag == T_TR || is_section(tag)) {
		close_in_scope(c, is_cell, cell_scope);
		close_in_scope(c, is_tr, is_table);
	}
	if (flags & F_BLOCK)
		close_in_scope(c, is_p, p_scope);
	if (is_heading(tag) && is_heading(top(c)->tag))
		pop_to(c, c->depth - 1);
	if (flags & F_BLOCK)
		block_break(c);
	if (c->depth >= MAX_DEPTH)
		return BRS_OK;

	struct frame *f = &c->st[c->depth];
	*f				= c->st[c->depth - 1];
	f->tag			= tag;
	f->flags		= flags;
	f->ordered = f->used = false;
	f->task				 = 0;
	f->num				 = 0;
	c->depth++;
	switch (tag) {
	case T_B:
	case T_STRONG:
	case T_TH:
		f->style |= S_BOLD;
		break;
	case T_I:
	case T_EM:
	case T_CITE:
	case T_VAR:
	case T_DFN:
		f->style |= S_ITALIC;
		break;
	case T_S:
	case T_STRIKE:
	case T_DEL:
		f->style |= S_STRIKE;
		break;
	case T_CODE:
	case T_TT:
	case T_KBD:
	case T_SAMP:
		f->style |= S_CODE;
		break;
	case T_PRE:
	case T_LISTING:
		f->style |= S_CODE;
		f->pre	   = true;
		c->skip_lf = true;
		break;
	case T_A:
		BRS_TRY(link_of(c, &a[A_HREF], &f->link));
		break;
	case T_BLOCKQUOTE:
		f->quote = (uint8_t)MIN(f->quote + 1, MAX_QUOTE);
		break;
	case T_UL:
	case T_OL:
	case T_MENU:
	case T_DIR:
		f->lists   = (uint16_t)MIN(f->lists + 1, UINT16_MAX);
		f->ordered = tag == T_OL;
		f->num	   = tag == T_OL ? attr_int(c, &a[A_START], 1, 0, MAX_NUM) : 1;
		break;
	case T_LI: {
		f->lists = MAX(f->lists, 1);
		for (size_t i = c->depth - 1; i-- > 1;)
			if (is_list(c->st[i].tag)) {
				struct frame *l = &c->st[i];
				f->ordered		= l->ordered;
				f->num			= attr_int(c, &a[A_VALUE], l->num, 0, MAX_NUM);
				l->num			= MIN(f->num + 1, MAX_NUM);
				break;
			}
		if (attr_value(c, &a[A_ARIA_CHECKED]))
			f->task = !strcasecmp((const char *)c->val.data, "true") ? 2 : !strcasecmp((const char *)c->val.data, "false") ? 1 : 0;
		break;
	}
	case T_TABLE:
		BRS_TRY(start_table(c, f));
		break;
	case T_TR:
		if (f->table >= 0 && !f->nested && f->cell == CELL_NONE) {
			c->tables.v[f->table].row = MIN(c->tables.v[f->table].row + 1, MAX_ROWS);
			c->tables.v[f->table].col = 0;
		}
		break;
	case T_TD:
		BRS_TRY(start_cell(c, f, attr_int(c, &a[A_COLSPAN], 1, 1, MAX_COLS)));
		break;
	default:
		if (is_heading(tag))
			f->h = (uint8_t)(tag - T_H1 + 1);
		break;
	}
	if (tag == T_TH)
		BRS_TRY(start_cell(c, f, attr_int(c, &a[A_COLSPAN], 1, 1, MAX_COLS)));
	f->style = (uint8_t)((f->style & ~css.clear) | css.set);
	f->pre |= css.pre;
	return BRS_OK;
}

static int on_end(struct conv *c, const struct tag_info *info) {
	const uint8_t tag	= info ? info->tag : T_OTHER;
	const uint8_t flags = info ? info->flags : 0;
	if (c->skip) {
		if (tag == c->skip && !--c->skip_n)
			c->skip = 0;
		return BRS_OK;
	}
	if (tag == T_BR)
		return line_break(c);
	bool (*scope)(uint8_t) = other_scope;
	if (tag == T_TABLE)
		scope = no_scope;
	else if (is_row_part(tag) || is_section(tag) || tag == T_CAPTION)
		scope = is_table;
	else if (tag == T_LI)
		scope = li_scope;
	for (size_t i = c->depth; i-- > 1;) {
		if (c->st[i].tag == tag) {
			pop_to(c, i);
			return BRS_OK;
		}
		if (scope(c->st[i].tag))
			break;
	}
	// an end tag with nothing to end: a block's still breaks the line, as </p> does
	if (flags & F_BLOCK)
		block_break(c);
	return BRS_OK;
}


/* ==== the tokenizer ==== */

// past the end tag of a raw text element (script, style, ...) from p: its content is skipped
static size_t skip_raw(const uint8_t *s, size_t n, size_t p, const char *name) {
	const size_t k = strlen(name);
	while (p < n) {
		const uint8_t *lt = memchr(s + p, '<', n - p);
		if (!lt)
			return n;
		p = (size_t)(lt - s);
		if (p + 2 + k <= n && s[p + 1] == '/' && !strncasecmp((const char *)s + p + 2, name, k) &&
				(p + 2 + k == n || is_ws(s[p + 2 + k]) || s[p + 2 + k] == '/' || s[p + 2 + k] == '>')) {
			const uint8_t *gt = memchr(s + p, '>', n - p);
			return gt ? (size_t)(gt - s) + 1 : n;
		}
		p++;
	}
	return n;
}

static const struct tag_info *name_at(const uint8_t *s, size_t n, size_t *p) {
	const size_t a = *p;
	while (*p < n && !is_ws(s[*p]) && s[*p] != '/' && s[*p] != '>')
		(*p)++;
	uint8_t name[16];
	const size_t len = *p - a;
	if (len >= sizeof name)
		return NULL;
	for (size_t k = 0; k < len; k++)
		name[k] = lower(s[a + k]);
	return tag_lookup(name, len);
}

// a start tag at s[i] == '<': the position past it (the end of the input for a tag cut short,
// which is no tag)
static size_t start_tag(struct conv *c, size_t i, int *rc) {
	const uint8_t *s			= c->s;
	const size_t n				= c->n;
	size_t p					= i + 1;
	const struct tag_info *info = name_at(s, n, &p);
	struct attr a[A_N]			= {{0}};
	bool self_closing			= false;
	for (;;) {
		while (p < n && (is_ws(s[p]) || s[p] == '/')) {
			if (s[p] == '/')
				self_closing = true;
			p++;
		}
		if (p >= n)
			return n;
		if (s[p] == '>') {
			p++;
			break;
		}
		self_closing	= false;
		const size_t an = p++;
		while (p < n && !is_ws(s[p]) && s[p] != '/' && s[p] != '>' && s[p] != '=')
			p++;
		const size_t al = p - an;
		while (p < n && is_ws(s[p]))
			p++;
		const uint8_t *vp = s + p;
		size_t vn		  = 0;
		if (p < n && s[p] == '=') {
			p++;
			while (p < n && is_ws(s[p]))
				p++;
			if (p >= n)
				return n;
			if (s[p] == '"' || s[p] == '\'') {
				const uint8_t *q = memchr(s + p + 1, s[p], n - p - 1);
				if (!q)
					return n;
				vp = s + p + 1;
				vn = (size_t)(q - vp);
				p  = (size_t)(q - s) + 1;
			} else {
				vp = s + p;
				while (p < n && !is_ws(s[p]) && s[p] != '>')
					p++;
				vn = (size_t)(s + p - vp);
			}
		}
		for (size_t k = 0; k < A_N; k++)
			if (!a[k].set && strlen(attr_names[k]) == al && !strncasecmp((const char *)s + an, attr_names[k], al))
				a[k] = (struct attr){vp, vn, true};
	}
	if (info && (info->flags & F_RAW))
		return skip_raw(s, n, p, info->name);
	*rc = on_start(c, info, a, self_closing);
	return p;
}

static size_t end_tag(struct conv *c, size_t i, int *rc) {
	size_t p					= i + 2;
	const struct tag_info *info = name_at(c->s, c->n, &p);
	const uint8_t *gt			= memchr(c->s + p, '>', c->n - p);
	if (!gt)
		return c->n;
	*rc = on_end(c, info);
	return (size_t)(gt - c->s) + 1;
}

static int text(struct conv *c, size_t a, size_t b) {
	if (c->skip || a == b)
		return BRS_OK;
	brs_buf_reset(&c->tmp);
	BRS_TRY(decode(c->s + a, b - a, false, &c->tmp));
	return add_text(c, c->tmp.data, c->tmp.len);
}

static int tokenize(struct conv *c) {
	const uint8_t *s = c->s;
	const size_t n	 = c->n;
	size_t i		 = 0;
	int rc			 = BRS_OK;
	while (i < n && rc == BRS_OK) {
		if (s[i] != '<') {
			const uint8_t *lt = memchr(s + i, '<', n - i);
			const size_t j	  = lt ? (size_t)(lt - s) : n;
			rc				  = text(c, i, j);
			i				  = j;
			continue;
		}
		const uint8_t d = i + 1 < n ? s[i + 1] : 0;
		if (is_alpha(d))
			i = start_tag(c, i, &rc);
		else if (d == '/' && i + 2 < n && is_alpha(s[i + 2]))
			i = end_tag(c, i, &rc);
		else if (d == '!' && i + 3 < n && s[i + 2] == '-' && s[i + 3] == '-') {
			// a comment: "<!-->" and "<!--->" end at once
			size_t j = i + 4;
			if (j < n && s[j] == '>')
				j++;
			else if (j + 1 < n && s[j] == '-' && s[j + 1] == '>')
				j += 2;
			else {
				for (; j + 2 < n && !(s[j] == '-' && s[j + 1] == '-' && s[j + 2] == '>'); j++) {
					const uint8_t *dash = memchr(s + j, '-', n - j);
					if (!dash) {
						j = n;
						break;
					}
					j = (size_t)(dash - s);
					if (j + 2 < n && s[j + 1] == '-' && s[j + 2] == '>')
						break;
				}
				j = j + 2 < n ? j + 3 : n;
			}
			i = j;
		} else if (d == '!' || d == '?' || d == '/') {
			// a doctype, a processing instruction, "</ x>": up to the next '>'
			const uint8_t *gt = memchr(s + i + 1, '>', n - i - 1);
			i				  = gt ? (size_t)(gt - s) + 1 : n;
		} else {
			rc = text(c, i, i + 1);
			i++;
		}
	}
	return rc;
}


/* ==== the second pass: Markdown ==== */

struct emit {
	struct conv *c;
	brs_buf_t *out;
	bool plain;		 // BRS_MD_HTML_PLAIN's text: no marks, no escapes, no fences, quotes or headings
	bool formatted;	 // something Markdown shows was written
	bool any;		 // a line was written
	bool blank_last; // the last line written is blank
	brs_buf_t label, piece, cellbuf;
	uint32_t cols[MAX_LIST]; // the content column of each open list level
	size_t ncols;
};

// the text of a line's runs [r0, r1): one piece of conv.text (runs of a line are appended in
// order, trimming only moves its ends)
static const uint8_t *slice(const struct conv *c, const struct run *r0, const struct run *r1, size_t *n) {
	if (r0 == r1) {
		*n = 0;
		return (const uint8_t *)"";
	}
	*n = (r1 - 1)->off + (r1 - 1)->len - r0->off;
	return c->text.data + r0->off;
}

static const struct run *runs_of(const struct conv *c, const struct para *p) { return c->runs.v + p->run0; }

static bool all_code(const struct conv *c, const struct para *p) {
	bool any			= false;
	const struct run *r = runs_of(c, p);
	for (uint32_t i = 0; i < p->nrun; i++) {
		bool visible = false;
		for (uint32_t k = 0; k < r[i].len && !visible; k++)
			visible = !is_space(c->text.data[r[i].off + k]);
		if (!visible)
			continue;
		if (!(r[i].style & S_CODE))
			return false;
		any = true;
	}
	return any;
}

static bool is_code(const struct conv *c, const struct para *p) {
	return (p->kind == K_TEXT || p->kind == K_HEADING) && !p->depth && all_code(c, p);
}

static int put_n(brs_buf_t *o, uint8_t ch, size_t n) {
	BRS_TRY(brs_buf_reserve(o, n));
	memset(o->data + o->len, ch, n);
	o->len += n;
	return BRS_OK;
}

static int line_start(struct emit *e, uint8_t quote) {
	e->any		  = true;
	e->blank_last = false;
	e->formatted |= quote && !e->plain;
	for (uint8_t i = 0; i < quote && !e->plain; i++)
		BRS_TRY(brs_buf_append(e->out, "> ", 2));
	return BRS_OK;
}

static int blank_line(struct emit *e, uint8_t quote) {
	for (uint8_t i = 0; i < quote && !e->plain; i++)
		BRS_TRY(brs_buf_append(e->out, i + 1 < quote ? "> " : ">", i + 1 < quote ? 2 : 1));
	e->blank_last = true;
	return brs_buf_put_u8(e->out, '\n');
}

static bool is_word(utf8proc_int32_t cp) {
	const utf8proc_category_t k = utf8proc_category(cp);
	return k >= UTF8PROC_CATEGORY_LU && k <= UTF8PROC_CATEGORY_NO;
}

// a letter, mark or digit ends at s[i] / starts at s[i]
static bool word_before(const uint8_t *s, size_t i) {
	if (!i)
		return false;
	size_t k = i - 1;
	while (k > 0 && i - k < 4 && (s[k] & 0xC0) == 0x80)
		k--;
	utf8proc_int32_t cp;
	return utf8proc_iterate(s + k, (utf8proc_ssize_t)(i - k), &cp) > 0 && is_word(cp);
}

static bool word_at(const uint8_t *s, size_t n, size_t i) {
	utf8proc_int32_t cp;
	return i < n && utf8proc_iterate(s + i, (utf8proc_ssize_t)MIN(n - i, 4), &cp) > 0 && is_word(cp);
}

// what would read as Markdown in plain words: emphasis and strike marks (an '_' inside a word is
// not one, a lone mark pairs with nothing: "2*3" stays as it is), code spans; '[' and ']' in a
// link's text
static int escaped(brs_buf_t *o, const uint8_t *s, size_t n, bool in_link) {
	size_t stars = 0, ticks = 0, lows = 0, tildes = 0;
	for (size_t i = 0; i < n; i++) {
		stars += s[i] == '*';
		ticks += s[i] == '`';
		lows += s[i] == '_';
		tildes += s[i] == '~';
	}
	BRS_TRY(brs_buf_reserve(o, n));
	for (size_t i = 0; i < n; i++) {
		const uint8_t ch = s[i];
		bool esc =
				(ch == '*' && stars > 1) || (ch == '`' && ticks > 1) || (ch == '~' && tildes > 1) || (in_link && (ch == '[' || ch == ']'));
		if (ch == '_' && lows > 1)
			esc = !(word_before(s, i) && word_at(s, n, i + 1));
		if (esc)
			BRS_TRY(brs_buf_put_u8(o, '\\'));
		BRS_TRY(brs_buf_put_u8(o, ch));
	}
	return BRS_OK;
}

static size_t longest_run(const uint8_t *s, size_t n, uint8_t ch) {
	size_t best = 0, cur = 0;
	for (size_t i = 0; i < n; i++) {
		cur	 = s[i] == ch ? cur + 1 : 0;
		best = MAX(best, cur);
	}
	return best;
}

static int code_span(brs_buf_t *o, const uint8_t *s, size_t n) {
	const size_t fence = longest_run(s, n, '`') + 1;
	const bool pad	   = s[0] == '`' || s[n - 1] == '`';
	BRS_TRY(put_n(o, '`', fence));
	if (pad)
		BRS_TRY(brs_buf_put_u8(o, ' '));
	BRS_TRY(brs_buf_append(o, s, n));
	if (pad)
		BRS_TRY(brs_buf_put_u8(o, ' '));
	return put_n(o, '`', fence);
}

// a run with its marks around the words, spaces outside: "** x**" would not be bold
static int render_run(struct emit *e, brs_buf_t *o, const struct run *r, uint8_t mask, bool in_link) {
	const uint8_t *s = e->c->text.data + r->off;
	const size_t n	 = r->len;
	if (e->plain)
		return brs_buf_append(o, s, n);
	size_t lead = 0, trail = n;
	while (lead < trail && is_space(s[lead]))
		lead++;
	while (trail > lead && is_space(s[trail - 1]))
		trail--;
	const uint8_t style = r->style & mask & S_MARKS;
	if (lead == trail || !style)
		return (style & S_CODE) ? brs_buf_append(o, s, n) : escaped(o, s, n, in_link);
	BRS_TRY(brs_buf_append(o, s, lead));
	if (style & S_CODE)
		BRS_TRY(code_span(o, s + lead, trail - lead));
	else {
		if (style & S_STRIKE)
			BRS_TRY(brs_buf_append(o, "~~", 2));
		if (style & S_BOLD)
			BRS_TRY(brs_buf_append(o, "**", 2));
		if (style & S_ITALIC)
			BRS_TRY(brs_buf_put_u8(o, '*'));
		BRS_TRY(escaped(o, s + lead, trail - lead, in_link));
		if (style & S_ITALIC)
			BRS_TRY(brs_buf_put_u8(o, '*'));
		if (style & S_BOLD)
			BRS_TRY(brs_buf_append(o, "**", 2));
		if (style & S_STRIKE)
			BRS_TRY(brs_buf_append(o, "~~", 2));
	}
	e->formatted = true;
	return brs_buf_append(o, s + trail, n - trail);
}

static void trim(const uint8_t **s, size_t *n) {
	while (*n && is_space(**s))
		(*s)++, (*n)--;
	while (*n && is_space((*s)[*n - 1]))
		(*n)--;
}

// the runs of a line, links as [text](url): a bare address (its text) stays as it is
static int render_inline(struct emit *e, brs_buf_t *o, const struct para *p, uint8_t mask) {
	const struct conv *c = e->c;
	const struct run *r	 = runs_of(c, p);
	for (uint32_t i = 0; i < p->nrun;) {
		const uint32_t link = r[i].link;
		uint32_t j			= i + 1;
		while (j < p->nrun && link && r[j].link == link)
			j++;
		if (!link || e->plain) {
			for (uint32_t k = i; k < j; k++)
				BRS_TRY(render_run(e, o, &r[k], mask, link != 0));
			i = j;
			continue;
		}
		brs_buf_reset(&e->label);
		for (uint32_t k = i; k < j; k++)
			BRS_TRY(render_run(e, &e->label, &r[k], mask, true));
		size_t pn, url_n;
		const uint8_t *plain = slice(c, &r[i], &r[j], &pn);
		trim(&plain, &pn);
		const char *url = (const char *)c->links.data + link - 1;
		url_n			= strlen(url);
		if (!pn || (pn == url_n && !memcmp(plain, url, pn)))
			BRS_TRY(brs_buf_append(o, e->label.data, e->label.len));
		else {
			const uint8_t *l = e->label.data;
			size_t ln		 = e->label.len;
			trim(&l, &ln);
			BRS_TRY(brs_buf_put_u8(o, '['));
			BRS_TRY(brs_buf_append(o, l, ln));
			BRS_TRY(brs_buf_append(o, "](", 2));
			for (size_t k = 0; k < url_n; k++) {
				const char *enc = url[k] == '(' ? "%28" : url[k] == ')' ? "%29" : url[k] == ' ' ? "%20" : NULL;
				BRS_TRY(enc ? brs_buf_append(o, enc, 3) : brs_buf_put_u8(o, (uint8_t)url[k]));
			}
			BRS_TRY(brs_buf_put_u8(o, ')'));
			e->formatted = true;
		}
		i = j;
	}
	return BRS_OK;
}

// the cells of the table of para ti as an aligned GFM table, the first row its header, a cell's
// lines joined with <br>, a pipe escaped; BRS_DONE if it has no cells
static int emit_table(struct emit *e, size_t ti) {
	struct conv *c		  = e->c;
	const struct para *tp = &c->paras.v[ti];
	const size_t end	  = MIN(c->tables.v[tp->table].end, c->paras.n);
	uint32_t nrows = 0, ncols = 0;
	for (size_t j = ti + 1; j < end; j++)
		if (c->paras.v[j].cell >= 0) {
			const struct cell *cl = &c->cells.v[c->paras.v[j].cell];
			nrows				  = MAX(nrows, cl->row + 1);
			ncols				  = MAX(ncols, cl->col + 1);
		}
	if (!ncols)
		return BRS_DONE;
	uint32_t *grid = calloc((size_t)nrows * ncols * 2, sizeof *grid); // offset in cellbuf, length
	uint32_t *w	   = calloc(ncols, sizeof *w);
	int rc		   = grid && w ? BRS_OK : BRS_ERR_NOMEM;
	brs_buf_reset(&e->cellbuf);
	int32_t last = -1;
	for (size_t j = ti + 1; j < end && rc >= 0; j++) {
		const struct para *q = &c->paras.v[j];
		if (q->cell < 0 || q->kind == K_BLANK)
			continue;
		const struct cell *cl = &c->cells.v[q->cell];
		uint32_t *g			  = &grid[((size_t)cl->row * ncols + cl->col) * 2];
		// a header is bold anyway
		brs_buf_reset(&e->piece);
		rc				 = render_inline(e, &e->piece, q, cl->row ? S_MARKS : S_MARKS & ~S_BOLD);
		const uint8_t *s = e->piece.data;
		size_t n		 = e->piece.len;
		trim(&s, &n);
		if (rc < 0 || !n || (g[1] && last != q->cell))
			continue;
		if (e->cellbuf.len + 4 * n + 4 > UINT32_MAX) {
			rc = BRS_ERR_RANGE;
			break;
		}
		if (g[1])
			rc = brs_buf_append(&e->cellbuf, "<br>", 4);
		else
			g[0] = (uint32_t)e->cellbuf.len;
		for (size_t k = 0; k < n && rc >= 0; k++)
			rc = s[k] == '|' ? brs_buf_append(&e->cellbuf, "\\|", 2) : brs_buf_put_u8(&e->cellbuf, s[k]);
		g[1] = (uint32_t)e->cellbuf.len - g[0];
		last = q->cell;
	}
	for (uint32_t k = 0; k < ncols && rc >= 0; k++) {
		w[k] = 3;
		for (uint32_t r = 0; r < nrows; r++) {
			const uint32_t *g = &grid[((size_t)r * ncols + k) * 2];
			w[k]			  = MAX(w[k], brs_md_text_width((const char *)e->cellbuf.data + g[0], g[1]));
		}
	}
	for (uint32_t r = 0; r <= nrows && rc >= 0; r++) {
		// the header, the delimiter row, the rest
		const uint32_t row = r < 2 ? 0 : r - 1;
		rc				   = line_start(e, tp->quote);
		if (rc >= 0)
			rc = brs_buf_put_u8(e->out, '|');
		for (uint32_t k = 0; k < ncols && rc >= 0; k++) {
			const uint32_t *g = &grid[((size_t)row * ncols + k) * 2];
			rc				  = brs_buf_put_u8(e->out, ' ');
			if (rc >= 0 && r == 1)
				rc = put_n(e->out, '-', w[k]);
			else if (rc >= 0) {
				rc = brs_buf_append(e->out, e->cellbuf.data + g[0], g[1]);
				if (rc >= 0)
					rc = put_n(e->out, ' ', w[k] - MIN(w[k], brs_md_text_width((const char *)e->cellbuf.data + g[0], g[1])));
			}
			if (rc >= 0)
				rc = brs_buf_append(e->out, " |", 2);
		}
		if (rc >= 0)
			rc = brs_buf_put_u8(e->out, '\n');
	}
	free(grid);
	free(w);
	e->formatted = true;
	return rc;
}

// the backticks of a fence around the code lines from para i on: more than any run inside
static size_t fence_len(const struct conv *c, size_t i, uint8_t quote) {
	size_t best = 0;
	for (; i < c->paras.n; i++) {
		const struct para *p = &c->paras.v[i];
		if (p->kind == K_BLANK)
			continue;
		if (p->cell != CELL_NONE || !is_code(c, p) || p->quote != quote)
			break;
		size_t n;
		const uint8_t *s = slice(c, runs_of(c, p), runs_of(c, p) + p->nrun, &n);
		best			 = MAX(best, longest_run(s, n, '`'));
	}
	return MAX(best + 1, 3);
}

static int list_item(struct emit *e, const struct para *p) {
	char marker[32] = "";
	size_t indent;
	const size_t depth = p->depth;
	if (p->marker) {
		// an item sits at the content column of its parent, where Tab puts it
		if (p->ordered)
			snprintf(marker, sizeof marker, "%lld. ", (long long)MIN(MAX(p->num, 0), MAX_NUM));
		else
			strcpy(marker, "- ");
		e->ncols = MIN(e->ncols, depth - 1);
		while (e->ncols < depth - 1) {
			e->cols[e->ncols] = e->ncols ? e->cols[e->ncols - 1] : 0;
			e->ncols++;
		}
		indent				= e->ncols ? e->cols[e->ncols - 1] : 0;
		e->cols[e->ncols++] = (uint32_t)(indent + strlen(marker));
		if (p->task)
			strcat(marker, p->task == 2 ? "[x] " : "[ ] ");
	} else {
		// a line after a <br> or a block in the item: its content column
		e->ncols = MIN(e->ncols, depth);
		while (e->ncols < depth) {
			e->cols[e->ncols] = e->ncols ? e->cols[e->ncols - 1] : 0;
			e->ncols++;
		}
		indent = e->cols[depth - 1];
	}
	BRS_TRY(line_start(e, p->quote));
	BRS_TRY(put_n(e->out, ' ', indent));
	BRS_TRY(brs_buf_append(e->out, marker, strlen(marker)));
	BRS_TRY(render_inline(e, e->out, p, S_MARKS));
	e->formatted = true;
	return brs_buf_put_u8(e->out, '\n');
}

static int emit_all(struct emit *e) {
	const struct conv *c									   = e->c;
	enum { PREV_NONE, PREV_PLAIN, PREV_LIST, PREV_OTHER } prev = PREV_NONE;
	bool fenced = false, after_table = false;
	uint8_t fence_quote = 0, prev_quote = 0;
	size_t fence = 3, blanks = 0;
	for (size_t i = 0; i < c->paras.n; i++) {
		const struct para *p = &c->paras.v[i];
		if (p->cell != CELL_NONE)
			continue;
		if (p->kind == K_BLANK) {
			blanks++;
			continue;
		}
		const bool code = !e->plain && is_code(c, p);
		if (fenced && (!code || p->quote != fence_quote || p->kind == K_TABLE)) {
			BRS_TRY(line_start(e, fence_quote));
			BRS_TRY(put_n(e->out, '`', fence));
			BRS_TRY(brs_buf_put_u8(e->out, '\n'));
			fenced = false;
		}
		const uint8_t quote = e->plain ? 0 : p->quote;
		if (p->kind == K_TABLE) {
			// a blank line around it, else a line next to it would be one of its rows
			const size_t at = e->out->len;
			const bool any = e->any, blank_last = e->blank_last;
			if (e->any && !e->blank_last)
				BRS_TRY(blank_line(e, MIN(prev_quote, quote)));
			const int rc = emit_table(e, i);
			BRS_TRY(rc);
			if (rc == BRS_DONE) {
				e->out->len	  = at;
				e->any		  = any;
				e->blank_last = blank_last;
				continue;
			}
			blanks		= 0;
			e->ncols	= 0;
			after_table = true;
			prev		= PREV_OTHER;
			prev_quote	= quote;
			continue;
		}
		if (after_table && !blanks)
			blanks = 1;
		after_table = false;
		// a line that would continue the list item or quote before it lazily
		const bool plain_line = !code && !p->depth && (p->kind == K_TEXT || p->kind == K_IMAGE);
		if (!blanks && e->any && !fenced && !e->plain) {
			if (plain_line && (prev == PREV_LIST || quote < prev_quote))
				blanks = 1;
			if (p->kind == K_HR)
				blanks = 1;
		}
		for (; blanks; blanks--)
			if (e->any)
				BRS_TRY(blank_line(e, MIN(prev_quote, quote)));
		prev_quote = quote;
		if (code) {
			if (!fenced) {
				fence = fence_len(c, i, p->quote);
				BRS_TRY(line_start(e, quote));
				BRS_TRY(put_n(e->out, '`', fence));
				BRS_TRY(brs_buf_put_u8(e->out, '\n'));
				fenced		= true;
				fence_quote = quote;
			}
			size_t n;
			const uint8_t *s = slice(c, runs_of(c, p), runs_of(c, p) + p->nrun, &n);
			BRS_TRY(line_start(e, quote));
			BRS_TRY(brs_buf_append(e->out, s, n));
			BRS_TRY(brs_buf_put_u8(e->out, '\n'));
			e->formatted = true;
			prev		 = PREV_OTHER;
			continue;
		}
		if (p->kind == K_HR) {
			if (!e->plain) {
				BRS_TRY(line_start(e, quote));
				BRS_TRY(brs_buf_append(e->out, "---\n", 4));
				e->formatted = true;
			}
			e->ncols = 0;
			prev	 = PREV_OTHER;
			continue;
		}
		if (p->depth) {
			BRS_TRY(list_item(e, p));
			prev = PREV_LIST;
			continue;
		}
		e->ncols = 0;
		BRS_TRY(line_start(e, quote));
		if (p->kind == K_HEADING && !e->plain) {
			BRS_TRY(put_n(e->out, '#', MIN(p->level, 3)));
			BRS_TRY(brs_buf_put_u8(e->out, ' '));
			brs_buf_reset(&e->piece);
			BRS_TRY(render_inline(e, &e->piece, p, S_MARKS & ~S_BOLD));
			const uint8_t *s = e->piece.data;
			size_t n		 = e->piece.len;
			trim(&s, &n);
			BRS_TRY(brs_buf_append(e->out, s, n));
			e->formatted = true;
			prev		 = PREV_OTHER;
		} else {
			BRS_TRY(render_inline(e, e->out, p, S_MARKS));
			prev = PREV_PLAIN;
		}
		BRS_TRY(brs_buf_put_u8(e->out, '\n'));
	}
	if (fenced) {
		BRS_TRY(line_start(e, fence_quote));
		BRS_TRY(put_n(e->out, '`', fence));
		BRS_TRY(brs_buf_put_u8(e->out, '\n'));
	}
	return BRS_OK;
}


/* ==== the conversion ==== */

static bool contains(const uint8_t *s, size_t n, const char *w) {
	const size_t k = strlen(w);
	for (size_t i = 0; i + k <= n; i++) {
		const uint8_t *p = memchr(s + i, w[0], n - k + 1 - i);
		if (!p)
			return false;
		i = (size_t)(p - s);
		if (!memcmp(p, w, k))
			return true;
	}
	return false;
}

// all the text there is is code (copied from an editor): pasted as it is
static bool only_code(const struct conv *c) {
	bool any = false;
	for (size_t i = 0; i < c->paras.n; i++) {
		const struct para *p = &c->paras.v[i];
		if (p->cell == CELL_DROPPED || (p->kind != K_TEXT && p->kind != K_HEADING) || !p->nrun)
			continue;
		if (!all_code(c, p))
			return false;
		any = true;
	}
	return any;
}

int brs_md_html(const char *html, size_t len, unsigned flags, brs_md_html_image_cb images, void *arg, brs_buf_t *out) {
	if (len > BRS_MD_HTML_MAX)
		return BRS_ERR_RANGE;
	if (!html && len)
		return BRS_ERR_INVALID;
	struct conv *c = calloc(1, sizeof *c);
	if (!c)
		return BRS_ERR_NOMEM;
	c->s	  = (const uint8_t *)(html ? html : "");
	c->n	  = len;
	c->images = images;
	c->arg	  = arg;
	c->depth  = 1;
	c->st[0]  = (struct frame){.table = -1, .cell = CELL_NONE};
	// a placeholder the text cannot have
	strcpy(c->ph, "BRSIMAGE");
	while (strlen(c->ph) + 1 < sizeof c->ph && contains(c->s, c->n, c->ph))
		strcat(c->ph, "X");

	int rc = tokenize(c);
	if (rc == BRS_OK) {
		pop_to(c, 1);
		block_break(c);
	}
	struct emit e	= {.c = c, .out = out};
	const size_t at = out->len;
	const bool code = !c->nimages && only_code(c);
	if (rc == BRS_OK && !code) {
		rc = emit_all(&e);
		if (rc >= 0 && !e.formatted && !c->nimages)
			rc = BRS_DONE;
	} else if (rc == BRS_OK)
		rc = BRS_DONE;
	if (rc != BRS_OK)
		out->len = at;
	if (rc == BRS_DONE && (flags & BRS_MD_HTML_PLAIN)) {
		e			= (struct emit){.c = c, .out = out, .plain = true, .label = e.label, .piece = e.piece, .cellbuf = e.cellbuf};
		const int r = emit_all(&e);
		if (r < 0) {
			out->len = at;
			rc		 = r;
		}
	}
	brs_buf_free(&e.label);
	brs_buf_free(&e.piece);
	brs_buf_free(&e.cellbuf);
	brs_buf_free(&c->text);
	brs_buf_free(&c->links);
	brs_buf_free(&c->tmp);
	brs_buf_free(&c->val);
	free(c->runs.v);
	free(c->paras.v);
	free(c->cells.v);
	free(c->tables.v);
	free(c);
	return rc;
}
