#include <time.h>

#include "md/edit.h"
#include "test.h"
#include "util/utf8.h"


/* =========================================================
 * the editing commands
 *
 * A case is the text before with the selection marked and the text after with the new one:
 * "¦" a caret, "«" and "»" the ends of a selection. NULL after: BRS_DONE.
 * ========================================================= */

#define CARET "\xc2\xa6"
#define SEL_A "\xc2\xab"
#define SEL_B "\xc2\xbb"

enum { NEWLINE = 100, INDENT, OUTDENT };

static char TEXT[1 << 16];
static size_t TLEN;
static uint32_t SA, SB;

// take the selection marks out of a case into TEXT, SA and SB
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

static int call(int op, const char *text, size_t len, uint32_t sa, uint32_t sb, struct brs_md_edit_t *edit, brs_buf_t *ins) {
	switch (op) {
	case NEWLINE:
		return brs_md_newline(text, len, sa, edit, ins);
	case INDENT:
		return brs_md_indent(text, len, sa, sb, edit, ins);
	case OUTDENT:
		return brs_md_outdent(text, len, sa, sb, edit, ins);
	default:
		return brs_md_toggle(text, len, sa, sb, (enum brs_md_format_t)op, edit, ins);
	}
}

// the text after the edit, its bytes [0, *len)
static char *apply(const char *text, size_t len, const struct brs_md_edit_t *ed, const brs_buf_t *ins, size_t *out_len) {
	static char out[1 << 17];
	const size_t a = brs_utf8_offset(text, len, ed->pos), b = brs_utf8_offset(text, len, ed->pos + ed->del);
	memcpy(out, text, a);
	if (ins->len)
		memcpy(out + a, ins->data, ins->len);
	memcpy(out + a + ins->len, text + b, len - b);
	*out_len = a + ins->len + len - b;
	return out;
}

// the result of op on a case, marked the same way; "DONE", or "error N"
static const char *run(int op, const char *in) {
	static char res[1 << 17];
	static brs_buf_t ins;
	unmark(in);
	struct brs_md_edit_t ed;
	ins.len		 = 0;
	const int rc = call(op, TEXT, TLEN, SA, SB, &ed, &ins);
	if (rc == BRS_DONE)
		return "DONE";
	if (rc < 0) {
		snprintf(res, sizeof res, "error %d", rc);
		return res;
	}
	size_t len;
	const char *out = apply(TEXT, TLEN, &ed, &ins, &len);
	if (!brs_utf8_valid(out, len))
		return "invalid UTF-8";
	const size_t ncp = brs_utf8_count(out, len);
	if (ed.sel_start > ed.sel_end || ed.sel_end > ncp)
		return "selection out of bounds";
	const size_t a = brs_utf8_offset(out, len, ed.sel_start), b = brs_utf8_offset(out, len, ed.sel_end);
	if (a == b)
		snprintf(res, sizeof res, "%.*s" CARET "%.*s", (int)a, out, (int)(len - a), out + a);
	else
		snprintf(res, sizeof res, "%.*s" SEL_A "%.*s" SEL_B "%.*s", (int)a, out, (int)(b - a), out + a, (int)(len - b), out + b);
	return res;
}

#define NL(in, out) CHECK_EQ_STR(run(NEWLINE, in), (out) ? (out) : "DONE")
#define IND(in, out) CHECK_EQ_STR(run(INDENT, in), (out) ? (out) : "DONE")
#define OUT(in, out) CHECK_EQ_STR(run(OUTDENT, in), (out) ? (out) : "DONE")
#define TOG(f, in, out) CHECK_EQ_STR(run(BRS_MD_FORMAT_##f, in), (out) ? (out) : "DONE")


/* =========================================================
 * Return
 * ========================================================= */

TEST(test_newline_lists) {
	NL("- a¦", "- a\n- ¦");
	NL("* a¦", "* a\n* ¦");
	NL("+ a¦", "+ a\n+ ¦");
	NL("-   a¦", "-   a\n-   ¦");
	NL("1. a¦", "1. a\n2. ¦");
	NL("9) a¦", "9) a\n10) ¦");
	NL("007. a¦", "007. a\n008. ¦");
	NL("999999999. a¦", "999999999. a\n999999999. ¦");
	NL("  - a¦", "  - a\n  - ¦");
	NL("- a\n  - b¦", "- a\n  - b\n  - ¦");
	NL("1. a\n   1. b¦", "1. a\n   1. b\n   2. ¦");
	// the text after the caret goes into the new item
	NL("- ab¦cd", "- ab\n- ¦cd");
	NL("1. ¦ab", "1. \n2. ¦ab");
	// the caret in the markers: a plain line break
	NL("-¦ a", NULL);
	NL("¦- a", NULL);
	NL("  ¦- a", NULL);
	// not lists
	NL("* * *¦", NULL);
	NL("- - -¦", NULL);
	NL("-a¦", NULL);
	NL("1.a¦", NULL);
	NL("1234567890. a¦", NULL);
	// a list interrupts a paragraph only at 1
	NL("text\n2. a¦", NULL);
	NL("text\n1. a¦", "text\n1. a\n2. ¦");
	NL("text\n- a¦", "text\n- a\n- ¦");
	// a continuation line keeps its indentation; a lazy one has none
	NL("- a\n  b¦", "- a\n  b\n  ¦");
	NL("- a\n\n  b¦", "- a\n\n  b\n  ¦");
	NL("- a\nb¦", NULL);
	// a heading or a code block in an item
	NL("- # T¦", "- # T\n- ¦");
	// an item written after a paragraph is one already ("- " may not interrupt it in CommonMark)
	NL("text\n- ¦", "text\n¦");
	NL("| a | b |¦", NULL);
}

TEST(test_newline_tasks_quotes) {
	NL("- [ ] a¦", "- [ ] a\n- [ ] ¦");
	NL("- [x] a¦", "- [x] a\n- [ ] ¦");
	NL("1. [X] a¦", "1. [X] a\n2. [ ] ¦");
	NL("- ¦[x] a", "- [x] \n- [ ] ¦a");
	NL("- [ ] ¦a", "- [ ] \n- [ ] ¦a");
	NL("> a¦", "> a\n> ¦");
	NL(">a¦", ">a\n>¦");
	NL("> > a¦", "> > a\n> > ¦");
	NL("> a\n> b¦", "> a\n> b\n> ¦");
	NL("> a\nb¦", NULL);
	NL("> - a¦", "> - a\n> - ¦");
	NL("> 1. [ ] a¦", "> 1. [ ] a\n> 2. [ ] ¦");
	NL("- > a¦", "- > a\n  > ¦");
	NL("1. > a¦", "1. > a\n   > ¦");
	NL("- - a¦", "- - a\n  - ¦");
	NL("  > a¦", "  > a\n  > ¦");
}

TEST(test_newline_ends) {
	// an empty item ends the list; a nested one becomes the next item of its parent's list
	NL("- a\n- ¦", "- a\n\n¦");
	NL("- ¦", "¦");
	NL("-¦", "¦");
	NL("a\n-¦", NULL); // a setext underline
	NL("- a\n- [ ] ¦", "- a\n\n¦");
	NL("- a\n- [ ]¦", "- a\n\n¦");
	NL("- a\n-   ¦  ", "- a\n\n¦");
	// a blank line, so the next text is not the item's (lazily, struck through after a done task)
	NL("- [x] done\n- [ ] ¦", "- [x] done\n\n¦");
	NL("- a\n\n- ¦", "- a\n\n¦");
	NL("- a\n- ¦\n- c", "- a\n\n¦\n- c");
	NL("- a\n  ```\n  x\n  ```\n- ¦", "- a\n  ```\n  x\n  ```\n¦");
	NL("- a\n  - ¦", "- a\n- ¦");
	NL("1. a\n   - b\n   - ¦", "1. a\n   - b\n2. ¦");
	NL("1. a\n   1. ¦", "1. a\n2. ¦");
	NL("- [x] a\n  - [ ] ¦", "- [x] a\n- [ ] ¦");
	NL("- a\n  - b\n    - ¦", "- a\n  - b\n  - ¦");
	NL("- - ¦", "- ¦");
	// an empty quote line ends the quote, one level at a time
	NL("> a\n> ¦", "> a\n\n¦");
	NL("> a\n>¦", "> a\n\n¦");
	NL("> a\n>\n> ¦", "> a\n>\n¦");
	NL("> a\n> > ¦", "> a\n> ¦");
	NL("> - a\n> - ¦", "> - a\n>\n> ¦");
	NL("> - a\n>\n> ¦", "> - a\n>\n¦");
	NL("> - a\n>¦", "> - a\n\n¦");
	NL("> > ¦", "> ¦");
	NL("> - ¦", "> ¦");
	NL("> - a\n>   - ¦", "> - a\n> - ¦");
	NL("- > ¦", "- ¦");
}

TEST(test_newline_code) {
	// indentation stays, in code and out of it
	NL("    code¦", "    code\n    ¦");
	NL("  text¦", "  text\n  ¦");
	NL("  te¦xt", "  te\n  ¦xt");
	NL("   ¦", "   \n   ¦");
	NL("abc¦", NULL);
	NL("# Title¦", NULL);
	NL("¦", NULL);
	// fenced code: only the indentation, no list or quote of its own
	NL("```\n  x¦\n```", "```\n  x\n  ¦\n```");
	NL("```\n- x¦\n```", NULL);
	NL("```\n> x¦", NULL);
	NL("~~~\n\tx¦\n~~~", "~~~\n\tx\n\t¦\n~~~");
	NL("```py¦", NULL);
	NL("- ```py¦", "- ```py\n  ¦");
	NL("- ```\n  code¦\n  ```", "- ```\n  code\n  ¦\n  ```");
	NL("- ```\n    code¦\n  ```", "- ```\n    code\n    ¦\n  ```");
	NL("> ```\n> code¦", "> ```\n> code\n> ¦");
	NL("> ```\n> - x¦\n> ```", "> ```\n> - x\n> ¦\n> ```");
	// after the closing fence the list goes on as before
	NL("```\nx\n```¦", NULL);
	NL("```\nx\n```\n- a¦", "```\nx\n```\n- a\n- ¦");
	// a list inside the fence is code
	NL("```\n- a\n```\n- b¦", "```\n- a\n```\n- b\n- ¦");
}

TEST(test_newline_text) {
	// code points: Ukrainian and an emoji
	NL("- Привіт 🙂¦", "- Привіт 🙂\n- ¦");
	NL("- При¦віт", "- При\n- ¦віт");
	NL("> 🙂🙂¦ 🙂", "> 🙂🙂\n> ¦ 🙂");
	NL("1. один\n2. два¦", "1. один\n2. два\n3. ¦");
	// CRLF: the break of the line, or of the line before it on the last line
	NL("- a\r\n- b¦\r\n", "- a\r\n- b\r\n- ¦\r\n");
	NL("- a\r\n- b¦", "- a\r\n- b\r\n- ¦");
	NL("- a\r¦\n", "- a\r\n- ¦\r\n");
	NL("- a\r\n- ¦\r\nx", "- a\r\n\r\n¦\r\nx");
	NL("- a\r- b¦", "- a\r- b\r- ¦");
	// tabs
	NL("-\ta¦", "-\ta\n-\t¦");
	NL("\t- a¦", "\t- a\n\t¦"); // indented code
	NL("- a\n\t- ¦", "- a\n- ¦");
	NL("- a\n\tb¦", "- a\n\tb\n\t¦");
}


/* =========================================================
 * Tab and Shift-Tab
 * ========================================================= */

TEST(test_indent) {
	IND("- a\n- b¦", "- a\n  - b¦");
	IND("- a\n- ¦b", "- a\n  - ¦b");
	IND("- a\n¦- b", "- a\n  ¦- b");
	IND("1. a\n2. b¦", "1. a\n   1. b¦");
	IND("10. a\n11. b¦", "10. a\n    1. b¦");
	IND("-   a\n-   b¦", "-   a\n    -   b¦");
	IND("- a\n  - b\n- c¦", "- a\n  - b\n  - c¦");
	IND("1. a\n   1. b\n2. c¦", "1. a\n   1. b\n   2. c¦");
	IND("- a\n   - b\n- c¦", "- a\n   - b\n   - c¦");
	IND("- [ ] a\n- [ ] b¦", "- [ ] a\n  - [ ] b¦");
	IND("- a\n\n- b¦", "- a\n\n  - b¦");
	// the first item of a list cannot go deeper: no change, and no tab either
	IND("- a¦", "- a¦");
	IND("- a\n  - b¦", "- a\n  - b¦");
	IND("text\n\n- a¦", "text\n\n- a¦");
	// not in a list
	IND("abc¦", NULL);
	IND("# T¦", NULL);
	IND("> a¦", NULL);
	// the item moves with what is in it
	IND("- a\n- b¦\n  - c\n  more", "- a\n  - b¦\n    - c\n    more");
	IND("- a\n- b¦\n  ```\n  x\n  ```", "- a\n  - b¦\n    ```\n    x\n    ```");
	IND("- a\n- b¦\n\n  para\n- c", "- a\n  - b¦\n\n    para\n- c");
	IND("- a\n- b¦\nlazy", "- a\n  - b¦\nlazy");
	// the caret on a continuation line moves its item
	IND("- a\n- b\n  more¦", "- a\n  - b\n    more¦");
	IND("- a\n- b\nlazy¦", "- a\n  - b\nlazy¦");
	// siblings selected move together and stay siblings
	IND("- a\n«- b\n- c»", "- a\n  «- b\n  - c»");
	IND("1. a\n«2. b\n3. c»", "1. a\n   «1. b\n   2. c»");
	IND("«- a\n- b»", "«- a\n- b»");
	IND("- a\n«- b\n  - c»", "- a\n  «- b\n    - c»");
	// in a quote, with tabs, CRLF, Unicode
	IND("> - a\n> - b¦", "> - a\n>   - b¦");
	IND("-\ta\n-\tb¦", "-\ta\n    -\tb¦");
	IND("- a\n\t- b\n- c¦", "- a\n\t- b\n    - c¦");
	IND("- a\r\n- b¦\r\n", "- a\r\n  - b¦\r\n");
	IND("- один\n- два 🙂¦", "- один\n  - два 🙂¦");
}

TEST(test_outdent) {
	OUT("- a\n  - b¦", "- a\n- b¦");
	OUT("1. a\n   1. b¦", "1. a\n2. b¦");
	OUT("1. a\n   - b¦", "1. a\n- b¦");
	OUT("- a\n  - b\n    - c¦", "- a\n  - b\n  - c¦");
	OUT("- a\n  - b¦\n  - c", "- a\n- b¦\n  - c");
	OUT("- a\n  - b¦\n    - c\n    more", "- a\n- b¦\n  - c\n  more");
	OUT("10. a\n    - b¦\n      c", "10. a\n- b¦\n  c");
	OUT("- a\n  «- b\n  - c»", "- a\n«- b\n- c»");
	OUT("1. a\n   «1. b\n   2. c»", "1. a\n«2. b\n3. c»");
	OUT("- a\n  - b\n    more¦", "- a\n- b\n  more¦");
	// a top-level item stays
	OUT("- a¦", "- a¦");
	OUT("- - a¦", "- - a¦");
	OUT("abc¦", NULL);
	OUT("> - a\n>   - b¦", "> - a\n> - b¦");
	OUT("- a\n\t- b¦", "- a\n- b¦");
	OUT("- a\r\n  - b¦\r\n", "- a\r\n- b¦\r\n");
	OUT("- один\n  - два¦", "- один\n- два¦");
	// indent and back
	const char *cases[] = {"- a\n- b¦\n  - c\n  more\n- d", "1. a\n2. b¦\n3. c", "> - a\n> - b¦\n>   x"};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(cases); i++) {
		char once[256];
		snprintf(once, sizeof once, "%s", run(INDENT, cases[i]));
		CHECK_EQ_STR(run(OUTDENT, once), cases[i]);
	}
}


/* =========================================================
 * formats
 * ========================================================= */

TEST(test_toggle_inline) {
	TOG(BOLD, "«word»", "**«word»**");
	TOG(BOLD, "**«word»**", "«word»");
	TOG(BOLD, "«**word**»", "«word»");
	TOG(BOLD, "a «word» b", "a **«word»** b");
	TOG(BOLD, "a« word »b", "a **«word»** b");
	TOG(BOLD, "__«word»__", "«word»");
	TOG(ITALIC, "«w»", "*«w»*");
	TOG(ITALIC, "*«w»*", "«w»");
	TOG(ITALIC, "_«w»_", "«w»");
	TOG(ITALIC, "**«w»**", "***«w»***");
	TOG(ITALIC, "***«w»***", "**«w»**");
	TOG(BOLD, "***«w»***", "*«w»*");
	TOG(BOLD, "*«w»*", "***«w»***");
	TOG(STRIKE, "«w»", "~~«w»~~");
	TOG(STRIKE, "~~«w»~~", "«w»");
	TOG(STRIKE, "~«w»~", "«w»");
	// other markers between the selection and its own
	TOG(STRIKE, "~~**«w»**~~", "**«w»**");
	TOG(BOLD, "**~~«w»~~**", "~~«w»~~");
	TOG(BOLD, "~~**«w»**~~", "~~«w»~~");
	TOG(CODE, "«x»", "`«x»`");
	TOG(CODE, "`«x»`", "«x»");
	TOG(CODE, "«`x`»", "«x»");
	TOG(CODE, "``«x»``", "«x»");
	TOG(CODE, "«a`b»", "``«a`b»``");
	TOG(CODE, "«`x»", "`` «`x» ``");
	// the caret: a pair around it, or an empty pair taken away
	TOG(BOLD, "a¦b", "a**¦**b");
	TOG(BOLD, "a**¦**b", "a¦b");
	TOG(ITALIC, "a¦", "a*¦*");
	TOG(ITALIC, "**¦**", "***¦***");
	TOG(STRIKE, "a~~¦~~b", "a¦b");
	TOG(STRIKE, "~~¦~~", NULL); // a code fence
	TOG(CODE, "¦", "`¦`");
	TOG(CODE, "```\nx¦\n```", NULL);
	// every line of the selection on its own, the markers of lists and headings left out
	TOG(BOLD, "«a\nb»", "**«a**\n**b»**");
	TOG(BOLD, "**«a**\n**b»**", "«a\nb»");
	TOG(BOLD, "**«a**\nb»", "**«a**\n**b»**");
	TOG(BOLD, "«- a\n- [ ] b\n\n# c»", "- **«a**\n- [ ] **b**\n\n# **c»**");
	TOG(ITALIC, "> «a\n> b»", "> *«a*\n> *b»*");
	TOG(BOLD, "```\n«x\n```»", NULL);
	TOG(BOLD, "«   »", NULL);
	// Unicode, CRLF
	TOG(BOLD, "«Привіт 🙂»", "**«Привіт 🙂»**");
	TOG(STRIKE, "🙂 «два» 🙂", "🙂 ~~«два»~~ 🙂");
	TOG(BOLD, "«a\r\nb»", "**«a**\r\n**b»**");
	TOG(ITALIC, "a\r\n«b»\r\n", "a\r\n*«b»*\r\n");
}

TEST(test_toggle_heading) {
	TOG(HEADING, "Title¦", "# Title¦");
	TOG(HEADING, "# Title¦", "## Title¦");
	TOG(HEADING, "## Title¦", "### Title¦");
	TOG(HEADING, "### Title¦", "Title¦");
	TOG(HEADING, "#### Title¦", "Title¦");
	TOG(HEADING, "# Title #¦", "## Title #¦");
	TOG(HEADING, "### Title ###¦", "Title¦");
	TOG(HEADING, "# T¦i #", "## T¦i #");
	TOG(HEADING, "¦", "# ¦");
	TOG(HEADING, "¦Title", "# ¦Title");
	TOG(HEADING, "Ti¦tle\n===", "## Ti¦tle");
	TOG(HEADING, "Title¦\n---\nx", "### Title¦\nx");
	TOG(HEADING, "«a\nb»", "«# a\n# b»");
	TOG(HEADING, "«# a\nb\n\n## c»", "«## a\n## b\n\n## c»");
	TOG(HEADING, "- a¦", "- # a¦");
	TOG(HEADING, "> Заголовок¦", "> # Заголовок¦");
	TOG(HEADING, "```\nx¦\n```", NULL);
	TOG(HEADING, "a\r\n«b\r\nc»", "a\r\n«# b\r\n# c»");
}

TEST(test_toggle_lists) {
	TOG(TASK, "a¦", "- [ ] a¦");
	TOG(TASK, "- [ ] a¦", "a¦");
	TOG(TASK, "- [x] a¦", "a¦");
	TOG(TASK, "- a¦", "- [ ] a¦");
	TOG(TASK, "1. a¦", "1. [ ] a¦");
	TOG(TASK, "1. [ ] a¦", "1. a¦");
	TOG(TASK, "# T¦", "- [ ] T¦");
	TOG(TASK, "¦", "- [ ] ¦");
	TOG(TASK, "- ¦", "- [ ] ¦");
	TOG(TASK, "«a\n- [ ] b»", "«- [ ] a\n- [ ] b»");
	TOG(TASK, "«- [ ] a\n- [x] b»", "«a\nb»");
	TOG(TASK, "«a\n\nb»", "«- [ ] a\n\n- [ ] b»");
	TOG(TASK, "> «a\n> b»", "> «- [ ] a\n> - [ ] b»");
	TOG(TASK, "- a\n  b¦", "- a\n  - [ ] b¦");
	TOG(BULLET, "a¦", "- a¦");
	TOG(BULLET, "- a¦", "a¦");
	TOG(BULLET, "* a¦", "a¦");
	TOG(BULLET, "1. a¦", "- a¦");
	TOG(BULLET, "- [ ] a¦", "- a¦");
	TOG(BULLET, "2. [x] a¦", "- a¦");
	TOG(BULLET, "-\ta¦", "a¦");
	TOG(BULLET, "«a\n- b\nc»", "«- a\n- b\n- c»");
	TOG(BULLET, "«- a\n- b»", "«a\nb»");
	// a marker of another width: the lines in the item keep their place in it
	TOG(BULLET, "«10. a\n    - b»", "«- a\n  - b»");
	TOG(BULLET, "10. a¦\n    more", "- a¦\n  more");
	TOG(NUMBERED, "a¦", "1. a¦");
	TOG(NUMBERED, "1. a¦", "a¦");
	TOG(NUMBERED, "«a\nb\nc»", "«1. a\n2. b\n3. c»");
	TOG(NUMBERED, "«один\nдва»", "«1. один\n2. два»");
	TOG(NUMBERED, "- a\n- b¦", "- a\n1. b¦");
	TOG(NUMBERED, "1. a\nb¦", "1. a\n2. b¦");
	TOG(NUMBERED, "1. a\n\nb¦", "1. a\n\n2. b¦");
	TOG(NUMBERED, "«1. a\n- b»", "«1. a\n2. b»");
	TOG(NUMBERED, "«- a\n  - b\n- c»", "«1. a\n   1. b\n2. c»");
	TOG(NUMBERED, "- a¦\n  more", "1. a¦\n   more");
	TOG(NUMBERED, "- [ ] a¦", "1. a¦");
	TOG(NUMBERED, "## T¦", "1. T¦");
	TOG(NUMBERED, "1. [ ] a¦", "1. a¦");
	TOG(NUMBERED, "«3. a\nb\n- c»", "«3. a\n4. b\n5. c»");
	TOG(NUMBERED, "«1) a\n\n\nb»", "«1) a\n\n\n2) b»");
	TOG(NUMBERED, "1) a\n- b¦", "1) a\n2) b¦");
	TOG(TASK, "«1. a\n2. [x] b»", "«1. [ ] a\n2. [x] b»");
	TOG(TASK, "- a\n- ¦", "- a\n- [ ] ¦");
	TOG(BULLET, "text\n¦", "text\n- ¦");
	TOG(BULLET, "text\n- ¦", "text\n¦");
	TOG(BULLET, "```\nx¦\n```", NULL);
	TOG(BULLET, "«a\r\nb»", "«- a\r\n- b»");
}

TEST(test_toggle_quote) {
	TOG(QUOTE, "a¦", "> a¦");
	TOG(QUOTE, "> a¦", "a¦");
	TOG(QUOTE, ">a¦", "a¦");
	TOG(QUOTE, "  > a¦", "a¦");
	TOG(QUOTE, "¦", "> ¦");
	TOG(QUOTE, "- a¦", "> - a¦");
	TOG(QUOTE, "- > a¦", "> - > a¦");
	TOG(QUOTE, "> > a¦", "> a¦");
	TOG(QUOTE, "«a\n\nb»", "«> a\n>\n> b»");
	TOG(QUOTE, "«> a\n>\n> b»", "«a\n\nb»");
	TOG(QUOTE, "«> a\nb»", "«> a\n> b»");
	TOG(QUOTE, "«> a\n\n> b»", "«> a\n>\n> b»");
	TOG(QUOTE, "«> a\n> b»", "«a\nb»");
	TOG(QUOTE, "«\na\n\n»", "«\n> a\n\n»");
	TOG(QUOTE, "«```\nx\n```»", "«> ```\n> x\n> ```»");
	TOG(QUOTE, "«цитата\r\n🙂»", "«> цитата\r\n> 🙂»");
}

TEST(test_errors) {
	struct brs_md_edit_t ed;
	brs_buf_t ins = BRS_BUF_INIT;
	CHECK_EQ_INT(brs_md_newline("\xff", 1, 0, &ed, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_newline("ab", 2, 3, &ed, &ins), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_md_newline("🙂", 4, 2, &ed, &ins), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_md_newline("- a", 3, 3, NULL, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_newline(NULL, 1, 0, &ed, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_newline(NULL, 0, 0, &ed, &ins), BRS_DONE);
	CHECK_EQ_INT(brs_md_indent("- a", 3, 2, 1, &ed, &ins), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_md_outdent("- a", 3, 0, 4, &ed, &ins), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_md_toggle("a", 1, 0, 1, (enum brs_md_format_t)0, &ed, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_toggle("a", 1, 0, 1, (enum brs_md_format_t)(BRS_MD_FORMAT_QUOTE + 1), &ed, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(ins.len, 0);
	// the text is appended, a NUL after it
	CHECK_OK(brs_buf_append(&ins, "xyz", 3));
	CHECK_EQ_INT(brs_md_newline("- a", 3, 3, &ed, &ins), BRS_OK);
	CHECK_EQ_MEM(ins.data, ins.len, "xyz\n- ");
	CHECK_EQ_INT(ins.data[ins.len], 0);
	CHECK_EQ_INT(ed.pos, 3);
	CHECK_EQ_INT(ed.del, 0);
	CHECK_EQ_INT(ed.sel_start, 6);
	brs_buf_free(&ins);
}


/* =========================================================
 * random texts
 * ========================================================= */

static const char *const PIECES[] = {"- ", "* ", "+ ", "1. ", "2) ", "10. ", "- [ ] ", "- [x] ", "> ", ">", "  ", "    ", "\t", "# ", "## ",
		"```", "~~~", "---", "***", "===", "**", "*", "_", "__", "~~", "~", "`", "``", "[ ]", "[x]", "a", "слово", "🙂", " ", "\n", "\r\n",
		"\r", "\n\n", "x y", "|", "#tag", "\\", "[", "]", "(", ")", "!", "<", ">"};

TEST(test_fuzz) {
	uint64_t seed = test_seed(0x5eed0ed17ULL), st = seed;
	static char text[4096];
	brs_buf_t ins = BRS_BUF_INIT;
	for (int iter = 0; iter < 20000; iter++) {
		size_t len	= 0;
		const int n = (int)(test_rand(&st) % 40);
		for (int i = 0; i < n; i++) {
			const char *p  = PIECES[test_rand(&st) % BRS_ARRAY_SIZE(PIECES)];
			const size_t l = strlen(p);
			memcpy(text + len, p, l);
			len += l;
		}
		const uint32_t ncp = (uint32_t)brs_utf8_count(text, len);
		uint32_t a = (uint32_t)(test_rand(&st) % (ncp + 1)), b = (uint32_t)(test_rand(&st) % (ncp + 1));
		if (a > b) {
			const uint32_t t = a;
			a				 = b;
			b				 = t;
		}
		if (test_rand(&st) % 3 == 0)
			b = a;
		const int op			= (int)(test_rand(&st) % 12);
		const int code			= op < 9 ? op + 1 : NEWLINE + op - 9;
		struct brs_md_edit_t ed = {0};
		ins.len					= 0;
		const int rc			= call(code, text, len, a, b, &ed, &ins);
		size_t out_len;
		const char *out;
		if (rc != BRS_OK && rc != BRS_DONE)
			goto fail;
		if (rc == BRS_DONE)
			continue;
		if (ed.pos + ed.del > ncp || !brs_utf8_valid((char *)ins.data, ins.len))
			goto fail;
		out = apply(text, len, &ed, &ins, &out_len);
		if (!brs_utf8_valid(out, out_len) || ed.sel_start > ed.sel_end || ed.sel_end > brs_utf8_count(out, out_len))
			goto fail;
		continue;
	fail:
		fprintf(stderr, "  seed %llu, iteration %d: op %d [%u, %u) rc %d of \"%.*s\"\n", (unsigned long long)seed, iter, code, a, b, rc,
				(int)len, text);
		CHECK(0);
	}
	brs_buf_free(&ins);
}

// toggling a block format twice on plain lines gives them back
TEST(test_fuzz_twice) {
	uint64_t seed = test_seed(0x7015ULL), st = seed;
	static const char *const WORDS[] = {"a", "слово", "🙂", "x y", "b", "\n", "\n", "\r\n", "\n\n"};
	static char text[1024], once[4096];
	brs_buf_t ins = BRS_BUF_INIT;
	for (int iter = 0; iter < 3000; iter++) {
		size_t len	= 0;
		const int n = 1 + (int)(test_rand(&st) % 12);
		for (int i = 0; i < n; i++) {
			const char *p = WORDS[test_rand(&st) % BRS_ARRAY_SIZE(WORDS)];
			memcpy(text + len, p, strlen(p));
			len += strlen(p);
		}
		const uint32_t ncp = (uint32_t)brs_utf8_count(text, len);
		uint32_t a = (uint32_t)(test_rand(&st) % (ncp + 1)), b = (uint32_t)(test_rand(&st) % (ncp + 1));
		if (a > b) {
			const uint32_t t = a;
			a				 = b;
			b				 = t;
		}
		const int f = BRS_MD_FORMAT_TASK + (int)(test_rand(&st) % 4);
		struct brs_md_edit_t ed;
		ins.len = 0;
		int rc	= brs_md_toggle(text, len, a, b, (enum brs_md_format_t)f, &ed, &ins);
		if (rc == BRS_DONE)
			continue;
		size_t l1;
		const char *out = rc == BRS_OK ? apply(text, len, &ed, &ins, &l1) : NULL;
		if (out) {
			memcpy(once, out, l1);
			ins.len = 0;
			rc		= brs_md_toggle(once, l1, ed.sel_start, ed.sel_end, (enum brs_md_format_t)f, &ed, &ins);
		}
		size_t l2;
		const char *back = rc == BRS_OK ? apply(once, l1, &ed, &ins, &l2) : NULL;
		if (!back || l2 != len || memcmp(back, text, len)) {
			fprintf(stderr, "  seed %llu, iteration %d: format %d [%u, %u) of \"%.*s\" -> \"%.*s\" -> \"%.*s\"\n", (unsigned long long)seed,
					iter, f, a, b, (int)len, text, out ? (int)l1 : 0, out ? once : "", back ? (int)l2 : 0, back ? back : "");
			CHECK(0);
		}
	}
	brs_buf_free(&ins);
}

static double now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

// a command runs on a key press: the whole text is parsed each time
TEST(test_perf) {
	static const char *const LINES[] = {"- пункт списку з текстом 🙂\n", "  - вкладений пункт\n", "1. нумерований\n",
			"> цитата з **жирним**\n", "Звичайний абзац тексту, досить довгий, щоб бути схожим на нотатку.\n", "\n", "```\n", "код()\n",
			"```\n", "- [ ] задача\n"};
	brs_buf_t text = BRS_BUF_INIT, ins = BRS_BUF_INIT;
	for (size_t i = 0; text.len < 200 * 1024; i++)
		CHECK_OK(brs_buf_append(&text, LINES[i % BRS_ARRAY_SIZE(LINES)], strlen(LINES[i % BRS_ARRAY_SIZE(LINES)])));
	const uint32_t ncp = (uint32_t)brs_utf8_count((char *)text.data, text.len);
	struct brs_md_edit_t ed;
	const double t0 = now_ms();
	CHECK_OK(brs_md_newline((char *)text.data, text.len, ncp - 1, &ed, &ins));
	const double t1 = now_ms();
	CHECK_OK(brs_md_indent((char *)text.data, text.len, 0, ncp, &ed, &ins));
	const double t2 = now_ms();
	CHECK_OK(brs_md_toggle((char *)text.data, text.len, 0, ncp, BRS_MD_FORMAT_QUOTE, &ed, &ins));
	const double t3 = now_ms();
	CHECK_OK(brs_md_toggle((char *)text.data, text.len, 0, ncp, BRS_MD_FORMAT_BOLD, &ed, &ins));
	const double t4 = now_ms();
	fprintf(stderr, "  %zu bytes: newline %.2f ms, indent all %.2f ms, quote all %.2f ms, bold all %.2f ms\n", text.len, t1 - t0, t2 - t1,
			t3 - t2, t4 - t3);
	brs_buf_free(&text);
	brs_buf_free(&ins);
}

int main(void) {
	RUN(test_newline_lists);
	RUN(test_newline_tasks_quotes);
	RUN(test_newline_ends);
	RUN(test_newline_code);
	RUN(test_newline_text);
	RUN(test_indent);
	RUN(test_outdent);
	RUN(test_toggle_inline);
	RUN(test_toggle_heading);
	RUN(test_toggle_lists);
	RUN(test_toggle_quote);
	RUN(test_errors);
	RUN(test_fuzz);
	RUN(test_fuzz_twice);
	RUN(test_perf);
	return test_summary();
}
