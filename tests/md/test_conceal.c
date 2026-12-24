#include "md/md.h"
#include "test.h"
#include "util/utf8.h"


/* =========================================================
 * the formatted view: what it hides, where typing goes, what deleting takes
 *
 * A case is the text with the selection marked ("¦" a caret, "«" and "»" the ends of a selection)
 * and the result with the caret after it. The visible text drops what is hidden and draws "•" or
 * "–" for list markers.
 * ========================================================= */

#define CARET "\xc2\xa6"
#define SEL_A "\xc2\xab"
#define SEL_B "\xc2\xbb"

static brs_md_t *M;
static char TEXT[1 << 14];
static size_t TLEN;
static uint32_t SA, SB;

static void unmark(const char *in) {
	TLEN		= 0;
	uint32_t cp = 0;
	SA = SB = UINT32_MAX;
	for (const char *p = in; *p;) {
		if (!strncmp(p, CARET, 2))
			SA = SB = cp;
		else if (!strncmp(p, SEL_A, 2))
			SA = cp;
		else if (!strncmp(p, SEL_B, 2))
			SB = cp;
		else {
			cp += ((uint8_t)*p & 0xc0) != 0x80;
			TEXT[TLEN++] = *p++;
			continue;
		}
		p += 2;
	}
	TEXT[TLEN] = 0;
}

// the text as the formatted view draws it
static const char *visible(const char *text) {
	static char out[1 << 14];
	if (brs_md_parse(M, text, strlen(text)) < 0)
		return "(parse)";
	size_t n, k = 0;
	const struct brs_md_conceal_t *c = brs_md_conceal(M, &n);
	const size_t len				 = strlen(text);
	uint32_t cp						 = 0;
	for (size_t i = 0; i < len; cp++) {
		size_t w = 1;
		while (i + w < len && ((uint8_t)text[i + w] & 0xc0) == 0x80)
			w++;
		const char *draw = NULL;
		bool hidden		 = false;
		for (size_t j = 0; j < n; j++)
			if (c[j].start <= cp && cp < c[j].end) {
				if (c[j].kind == BRS_MD_HIDE || c[j].kind == BRS_MD_LINE)
					hidden = true;
				else if (cp == c[j].start && c[j].kind != BRS_MD_BOX)
					draw = c[j].kind == BRS_MD_BULLET ? "\xe2\x80\xa2" : "\xe2\x80\x93";
			}
		if (!hidden) {
			if (draw) {
				memcpy(out + k, draw, 3);
				k += 3;
			} else {
				memcpy(out + k, text + i, w);
				k += w;
			}
		}
		i += w;
	}
	out[k] = 0;
	return out;
}

#define SHOWS(text, want) CHECK_EQ_STR(visible(text), want)

// the text after an edit, with the caret marked
static const char *apply(const struct brs_md_edit_t *e, const brs_buf_t *ins) {
	static char out[1 << 14];
	const size_t a = brs_utf8_offset(TEXT, TLEN, e->pos), b = brs_utf8_offset(TEXT, TLEN, e->pos + e->del);
	char tmp[1 << 14];
	size_t k = 0;
	memcpy(tmp, TEXT, a);
	k = a;
	memcpy(tmp + k, ins->data, ins->len);
	k += ins->len;
	memcpy(tmp + k, TEXT + b, TLEN - b);
	k += TLEN - b;
	tmp[k]			= 0;
	const size_t at = brs_utf8_offset(tmp, k, e->sel_start);
	memcpy(out, tmp, at);
	memcpy(out + at, CARET, 2);
	memcpy(out + at + 2, tmp + at, k - at + 1);
	return out;
}

// type ins over the selection of the case (an empty ins deletes it); NULL want: BRS_DONE
static const char *typed(const char *marked, const char *ins) {
	unmark(marked);
	if (brs_md_parse(M, TEXT, TLEN) < 0)
		return "(parse)";
	struct brs_md_edit_t e;
	brs_buf_t out = BRS_BUF_INIT;
	const int rc  = brs_md_type(M, SA, SB, ins, strlen(ins), &e, &out);
	const char *r = rc == BRS_OK ? apply(&e, &out) : rc == BRS_DONE ? "(done)" : "(error)";
	brs_buf_free(&out);
	return r;
}

#define TYPES(marked, ins, want) CHECK_EQ_STR(typed(marked, ins), want)

// Backspace at the caret of the case: the edit, or "(done N)" with the position to delete before
static const char *backspace(const char *marked) {
	static char done[32];
	unmark(marked);
	if (brs_md_parse(M, TEXT, TLEN) < 0)
		return "(parse)";
	struct brs_md_edit_t e;
	brs_buf_t out = BRS_BUF_INIT;
	uint32_t pos;
	const int rc  = brs_md_backspace(M, SA, &e, &out, &pos);
	const char *r = "(error)";
	if (rc == BRS_OK)
		r = apply(&e, &out);
	else if (rc == BRS_DONE) {
		snprintf(done, sizeof done, "(done %u)", pos);
		r = done;
	}
	brs_buf_free(&out);
	return r;
}

#define BACKSPACES(marked, want) CHECK_EQ_STR(backspace(marked), want)

static uint32_t ipoint(const char *marked) {
	unmark(marked);
	if (brs_md_parse(M, TEXT, TLEN) < 0)
		return UINT32_MAX;
	return brs_md_insert_point(M, SA);
}


/* ==== what is hidden ==== */

TEST(hides_inline) {
	SHOWS("a **b** c", "a b c");
	SHOWS("a *b* _c_ ~~d~~ `e`", "a b c d e");
	SHOWS("***x***", "x");
	SHOWS("[text](http://x.org \"t\") and <http://y.org>", "text and http://y.org");
	SHOWS("\\*not\\* emphasis", "*not* emphasis");
	SHOWS("**", "**");							   // no emphasis: literal
	SHOWS("[](http://x.org)", "[](http://x.org)"); // a link without text stays
	SHOWS("[ref][r]\n\n[r]: http://x.org", "ref\n\n[r]: http://x.org");
	SHOWS("[undefined][nope]", "[undefined][nope]");
	SHOWS("![cat](http://x.org/cat.png)", "cat");
	SHOWS("http://bare.org", "http://bare.org");
	SHOWS("a <b>html</b>", "a <b>html</b>");
	SHOWS("#tag", "#tag");
}

TEST(hides_blocks) {
	SHOWS("# Title\nbody", "Title\nbody");
	SHOWS("## Two ##\n", "Two\n");
	SHOWS("#\n", "\n");
	SHOWS("Title\n=====\nbody", "Title\nbody");
	SHOWS("> quote\n> more", "quote\nmore");
	SHOWS("* a\n+ b\n- c", "\xe2\x80\xa2 a\n\xe2\x80\xa2 b\n\xe2\x80\x93 c");
	SHOWS("1. one\n2) two", "1. one\n2) two");
	SHOWS("- [ ] task\n- [x] done", "[ ] task\n[x] done");
	SHOWS("* a\n  * b", "\xe2\x80\xa2 a\n  \xe2\x80\xa2 b");
	SHOWS("> * a", "\xe2\x80\xa2 a");
	SHOWS("---\n", "---\n");
}

TEST(hides_code_and_tables) {
	SHOWS("a\n```c\nint x;\n```\nb", "a\nint x;\nb");
	SHOWS("```\n```\n", "```\n```\n"); // nothing inside: the fences stay
	SHOWS("```\nopen", "open");
	SHOWS("> ```\n> x\n> ```", "x");
	SHOWS("| a | b |\n|---|---|\n| 1 | 2 |", "| a | b |\n| 1 | 2 |");
}


/* ==== typing ==== */

TEST(insert_points) {
	CHECK_EQ_INT(ipoint("**b**" CARET), 3); // continues bold
	CHECK_EQ_INT(ipoint("**b" CARET "**"), 3);
	CHECK_EQ_INT(ipoint(CARET "**b**"), 0);	 // before it starts
	CHECK_EQ_INT(ipoint("[l](u)" CARET), 6); // not into the link
	CHECK_EQ_INT(ipoint("[l" CARET "](u)"), 6);
	CHECK_EQ_INT(ipoint("`c`" CARET), 3);		// not into code
	CHECK_EQ_INT(ipoint(CARET "# T"), 2);		// after the line's markers
	CHECK_EQ_INT(ipoint(CARET "> # **T**"), 4); // ... up to the bold
	CHECK_EQ_INT(ipoint("plain" CARET), 5);
}

TEST(typing) {
	TYPES("**b**" CARET, "x", "**bx" CARET "**");
	TYPES(CARET "# T", "x", "# x" CARET "T");
	TYPES("a «b» c", "x", "a x" CARET " c");
	// replacing formatted text keeps its formatting
	TYPES("a **«bold»** c", "x", "a **x" CARET "** c");
	TYPES("a «**bold** c»", "x", "a **x" CARET "**");
	TYPES("«[link](u)»", "x", "[x" CARET "](u)");
	TYPES("# «Title»", "x", "# x" CARET);
}


/* ==== deleting ==== */

TEST(deleting) {
	TYPES("a «b» c", "", "a " CARET " c");
	TYPES("a **«bold»** c", "", "a " CARET " c");		// nothing left of the bold: its markers go
	TYPES("a **«bo»ld** c", "", "a **" CARET "ld** c"); // they stay with text left
	TYPES("a **bo«ld** c»", "", "a **bo" CARET "**");	// the closing ** stays with "bo"
	TYPES("«[link](u)»", "", CARET);
	TYPES("x «`c`» y", "", "x " CARET " y");
	TYPES("a \\«*» b", "", "a " CARET " b");	   // the escape goes with its character
	TYPES("```\n«code»\n```\nb", "", CARET "\nb"); // a code block with nothing left goes, its line stays
	TYPES("```\n«co»de\n```", "", "```\n" CARET "de\n```");
	TYPES("«a»b", "", CARET "b");
	TYPES("«abc»", "", CARET);
	TYPES(CARET, "", "(done)");
}

TEST(deleting_lines) {
	// joined lines take the markers of the first
	TYPES("# a«b\n## c»d", "", "# a" CARET "d");
	TYPES("ab«\n# »cd", "", "ab" CARET "cd");
	TYPES("ab«\n»# cd", "", "ab" CARET "cd");
	TYPES("* a«\n* »b", "", "* a" CARET "b");
	// a whole line goes with its markers, the next keeps its own
	TYPES("«# a\n»## b", "", CARET "## b");
	TYPES("«a\n»## b", "", CARET "## b");
	TYPES("«> a\n»> b", "", CARET "> b");
	TYPES("a\n«\n»# b", "", "a\n" CARET "# b"); // an empty line goes
	// the text of a line, not the line: the markers stay
	TYPES("# «Title»", "", "# " CARET);
	TYPES("«# Title»", "", CARET);				 // the whole text
	TYPES("x\n«# Title»", "", "x\n" CARET "# "); // the UI moves the caret to its insertion point
	TYPES("«# a\n## b»", "", CARET);
}


/* ==== Backspace ==== */

TEST(backspace_blocks) {
	BACKSPACES("# " CARET "Title", CARET "Title");
	BACKSPACES("* " CARET "item", CARET "item");
	BACKSPACES("- [ ] " CARET "task", CARET "task");
	BACKSPACES("> " CARET "q", CARET "q");
	BACKSPACES("* a\n  * " CARET "b", "* a\n* " CARET "b"); // a nested item moves out first
	BACKSPACES("```\n" CARET "code\n```", CARET "code");
	BACKSPACES(CARET "# Title", CARET "Title"); // the caret before the markers is the same place
}

TEST(backspace_chars) {
	BACKSPACES("ab" CARET, "(done 2)");
	BACKSPACES("**b**" CARET, "(done 3)");
	BACKSPACES("[l](u)" CARET, "(done 2)");
	BACKSPACES("# T" CARET, "(done 3)");
	BACKSPACES(CARET "plain", "(done 0)");
	// what the UI then does: deletes the character before that
	TYPES("**«b»**", "", CARET);
}

TEST(unicode_and_crlf) {
	SHOWS("**\xc3\xa9**\r\n# \xf0\x9f\x98\x80", "\xc3\xa9\r\n\xf0\x9f\x98\x80");
	TYPES("**\xc3\xa9**" CARET, "\xf0\x9f\x98\x80", "**\xc3\xa9\xf0\x9f\x98\x80" CARET "**");
	TYPES("\xc3\xa9 **«\xc3\xa9»**", "", "\xc3\xa9 " CARET);
	TYPES("a«\r\n# »b", "", "a" CARET "b");
	SHOWS("T\r\n==\r\nx", "T\r\nx");
	SHOWS("```\r\nc\r\n```", "c");
	BACKSPACES("\xc3\xa9\r\n# " CARET "x", "\xc3\xa9\r\n" CARET "x");
}

// random texts of Markdown pieces, random edits: in bounds, never an error
TEST(fuzz) {
	static const char *const piece[] = {"**", "*", "_", "~~", "`", "[", "](u)", "]", "<http://a.b>", "# ", "## ", "> ", "* ", "- ",
			"- [ ] ", "1. ", "```\n", "\n", "\r\n", "\xc3\xa9", "\xf0\x9f\x98\x80", "x", "yz", " ", "\\", "|", "---", "\n===\n",
			"| a | b |\n|---|---|\n", "  ", "![i](blob:0123456789abcdef0123456789abcdef)"};
	static const char *const ins[]	 = {"", "", "z", "\xc3\xa9", "\n", "**"};
	uint64_t seed = test_seed(0xc0ceaULL), st = seed;
	for (int iter = 0; iter < 8000; iter++) {
		TLEN		 = 0;
		const int np = (int)(test_rand(&st) % 24);
		for (int i = 0; i < np; i++) {
			const char *pc = piece[test_rand(&st) % BRS_ARRAY_SIZE(piece)];
			memcpy(TEXT + TLEN, pc, strlen(pc));
			TLEN += strlen(pc);
		}
		TEXT[TLEN]		   = 0;
		const uint32_t ncp = (uint32_t)brs_utf8_count(TEXT, TLEN);
		CHECK_OK(brs_md_parse(M, TEXT, TLEN));
		size_t n;
		const struct brs_md_conceal_t *c = brs_md_conceal(M, &n);
		const char *bad					 = NULL;
		for (size_t i = 0; i < n && !bad; i++) {
			if (c[i].start >= c[i].end || c[i].end > ncp || c[i].keep_start > c[i].keep_end || c[i].keep_end > ncp)
				bad = "range out of bounds";
			if (i && c[i].start < c[i - 1].start)
				bad = "not sorted";
		}
		uint32_t a = ncp ? (uint32_t)(test_rand(&st) % (ncp + 1)) : 0, b = ncp ? (uint32_t)(test_rand(&st) % (ncp + 1)) : 0;
		if (a > b) {
			const uint32_t t = a;
			a				 = b;
			b				 = t;
		}
		const char *in = ins[test_rand(&st) % BRS_ARRAY_SIZE(ins)];
		struct brs_md_edit_t e;
		brs_buf_t out = BRS_BUF_INIT;
		int rc		  = brs_md_type(M, a, b, in, strlen(in), &e, &out);
		if (rc < 0)
			bad = "type failed";
		else if (rc == BRS_OK) {
			const uint32_t after = ncp - e.del + (uint32_t)brs_utf8_count((const char *)out.data, out.len);
			if (e.pos + e.del > ncp || e.sel_start > after || e.sel_end != e.sel_start)
				bad = "type: edit out of bounds";
		}
		brs_buf_reset(&out);
		uint32_t pos;
		rc = brs_md_backspace(M, b, &e, &out, &pos);
		if (rc < 0)
			bad = "backspace failed";
		else if (rc == BRS_OK && e.pos + e.del > ncp)
			bad = "backspace: edit out of bounds";
		else if (rc == BRS_DONE && pos > b)
			bad = "backspace: position after the caret";
		brs_buf_free(&out);
		if (brs_md_insert_point(M, a) > ncp)
			bad = "insertion point out of bounds";
		if (bad)
			TEST_FAIL_("seed %llu, iteration %d: %s at [%u, %u) of \"%s\"", (unsigned long long)seed, iter, bad, a, b, TEXT);
	}
}

int main(void) {
	M = brs_md_new();
	if (!M)
		return 1;
	RUN(hides_inline);
	RUN(hides_blocks);
	RUN(hides_code_and_tables);
	RUN(insert_points);
	RUN(typing);
	RUN(deleting);
	RUN(deleting_lines);
	RUN(backspace_blocks);
	RUN(backspace_chars);
	RUN(unicode_and_crlf);
	RUN(fuzz);
	brs_md_free(M);
	return test_summary();
}
