#include <time.h>

#include "md/edit.h"
#include "md/md.h"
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

enum { NEWLINE = 100, INDENT, OUTDENT, LINE_BREAK, MOVE_UP, MOVE_DOWN, RULE, TABLE, LINK, TABLE_OP = 200 };

// the size of the table TABLE inserts
static unsigned COLS = 2, ROWS = 2;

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
	if (op > TABLE_OP)
		return brs_md_table(text, len, sa, sb, (enum brs_md_table_op_t)(op - TABLE_OP), edit, ins);
	switch (op) {
	case NEWLINE:
		return brs_md_newline(text, len, sa, edit, ins);
	case INDENT:
		return brs_md_indent(text, len, sa, sb, edit, ins);
	case OUTDENT:
		return brs_md_outdent(text, len, sa, sb, edit, ins);
	case LINE_BREAK:
		return brs_md_line_break(text, len, sa, edit, ins);
	case MOVE_UP:
	case MOVE_DOWN:
		return brs_md_move_item(text, len, sa, sb, op == MOVE_DOWN, edit, ins);
	case RULE:
		return brs_md_insert_rule(text, len, sa, edit, ins);
	case TABLE:
		return brs_md_insert_table(text, len, sa, COLS, ROWS, edit, ins);
	case LINK:
		return brs_md_link(text, len, sa, sb, edit, ins);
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
#define LB(in, out) CHECK_EQ_STR(run(LINE_BREAK, in), (out) ? (out) : "DONE")
#define UP(in, out) CHECK_EQ_STR(run(MOVE_UP, in), (out) ? (out) : "DONE")
#define DOWN(in, out) CHECK_EQ_STR(run(MOVE_DOWN, in), (out) ? (out) : "DONE")
#define RUL(in, out) CHECK_EQ_STR(run(RULE, in), (out) ? (out) : "DONE")
#define TAB(c, r, in, out)                                                                                                                 \
	do {                                                                                                                                   \
		COLS = (c);                                                                                                                        \
		ROWS = (r);                                                                                                                        \
		CHECK_EQ_STR(run(TABLE, in), (out) ? (out) : "DONE");                                                                              \
	} while (0)
#define LNK(in, out) CHECK_EQ_STR(run(LINK, in), (out) ? (out) : "DONE")
#define TBL(op, in, out) CHECK_EQ_STR(run(TABLE_OP + BRS_MD_TABLE_##op, in), (out) ? (out) : "DONE")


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

/* =========================================================
 * paragraph styles: title, headings, body, code blocks
 * ========================================================= */

TEST(test_set_heading) {
	TOG(TITLE, "Title¦", "# Title¦");
	TOG(TITLE, "¦Title", "# ¦Title");
	TOG(TITLE, "¦", "# ¦");
	TOG(HEADING2, "Title¦", "## Title¦");
	TOG(HEADING3, "Title¦", "### Title¦");
	// the level is set, not cycled: a line that has it stays
	TOG(TITLE, "# Title¦", "# Title¦");
	TOG(HEADING2, "## Title¦", "## Title¦");
	TOG(TITLE, "## Title¦", "# Title¦");
	TOG(HEADING3, "# Title¦", "### Title¦");
	TOG(HEADING2, "# T #¦", "## T #¦");
	TOG(TITLE, "Ti¦tle\n===", "Ti¦tle\n===");
	TOG(HEADING2, "Ti¦tle\n===", "## Ti¦tle");
	TOG(TITLE, "Title¦\n---\nx", "# Title¦\nx");
	// a list item or a quote line made a heading stops being one
	TOG(TITLE, "- item¦", "# item¦");
	TOG(TITLE, "¦- item", "# ¦item");
	TOG(TITLE, "- [x] done¦", "# done¦");
	TOG(HEADING2, "1. one¦", "## one¦");
	TOG(TITLE, "> quote¦", "# quote¦");
	TOG(TITLE, "> - a¦", "# a¦");
	TOG(TITLE, "- a\n  - b¦", "- a\n# b¦");
	TOG(TITLE, "- a\n  more¦", "- a\n# more¦");
	TOG(HEADING2, "- # a¦", "## a¦");
	TOG(TITLE, "> a\nlazy¦", "> a\n# lazy¦");
	// every line of the selection; blank lines lose their markers, code stays
	TOG(TITLE, "«a\nb»", "«# a\n# b»");
	TOG(TITLE, "«> a\n>\n> b»", "«# a\n\n# b»");
	TOG(HEADING2, "«- a\n- b\n\n```\nx\n```»", "«## a\n## b\n\n```\nx\n```»");
	TOG(HEADING3, "«# a\nb»\nc", "«### a\n### b»\nc");
	TOG(TITLE, "a\n«b\n»c", "a\n«# b\n»c");
	TOG(TITLE, "```\nx¦\n```", NULL);
	TOG(TITLE, "---¦", NULL);
	// Unicode, CRLF
	TOG(TITLE, "- Заголовок 🙂¦", "# Заголовок 🙂¦");
	TOG(HEADING3, "a\r\n«- b\r\n- c»", "a\r\n«### b\r\n### c»");
}

TEST(test_set_body) {
	TOG(BODY, "# Title¦", "Title¦");
	TOG(BODY, "### T ###¦", "T¦");
	TOG(BODY, "## ¦", "¦");
	TOG(BODY, "Ti¦tle\n---\nx", "Ti¦tle\nx");
	TOG(BODY, "- a¦", "a¦");
	TOG(BODY, "- [ ] task¦", "task¦");
	TOG(BODY, "10. a¦", "a¦");
	TOG(BODY, "> q¦", "q¦");
	TOG(BODY, "> > - [x] q¦", "q¦");
	TOG(BODY, "> ¦", "¦");
	TOG(BODY, "- ¦", "¦");
	// a plain line stays as it is
	TOG(BODY, "plain¦", "plain¦");
	TOG(BODY, "  plain¦", "  plain¦");
	TOG(BODY, "¦", "¦");
	TOG(BODY, "```\nx¦\n```", NULL);
	TOG(BODY, "«- a\n  - b\n- c»", "«a\nb\nc»");
	TOG(BODY, "«- a\n\n- b»", "«a\n\nb»");
	TOG(BODY, "«> a\n>\n> b»", "«a\n\nb»");
	TOG(BODY, "«# a\n- b\n> c»", "«a\nb\nc»");
	// not continuing a paragraph in a container lazily, nor taking the line after it in
	TOG(BODY, "- a\n- b¦", "- a\n\nb¦");
	TOG(BODY, "> a\n> b¦", "> a\n\nb¦");
	TOG(BODY, "- a\n  b¦", "- a\n\nb¦");
	TOG(BODY, "1. a¦\n2. b", "a¦\n\n2. b");
	TOG(BODY, "1. a\n2. b¦\n3. c", "1. a\n\nb¦\n\n3. c");
	TOG(BODY, "- a¦\n- b", "a¦\n- b");
	TOG(BODY, "# a¦\n---", "a¦\n\n---");
	TOG(BODY, "# a¦\n- ", "a¦\n\n- ");
	TOG(BODY, "# a¦\nb", "a¦\nb");
	TOG(BODY, "- a\n«- b\n- c»\n3. d", "- a\n\n«b\nc»\n\n3. d");
	// Unicode, CRLF
	TOG(BODY, "- a\r\n- b¦\r\n", "- a\r\n\r\nb¦\r\n");
	TOG(BODY, "«# Привіт\r\n- 🙂»", "«Привіт\r\n🙂»");
}

TEST(test_code_block) {
	TOG(CODE_BLOCK, "a¦", "```\na¦\n```");
	TOG(CODE_BLOCK, "¦a", "```\n¦a\n```");
	TOG(CODE_BLOCK, "¦", "```\n¦\n```");
	TOG(CODE_BLOCK, "«a\nb»", "```\n«a\nb»\n```");
	TOG(CODE_BLOCK, "x\n«a\nb»\ny", "x\n```\n«a\nb»\n```\ny");
	TOG(CODE_BLOCK, "«a\n»b", "```\n«a»\n```\nb");
	// out of the block it is in
	TOG(CODE_BLOCK, "```\n«a\nb»\n```", "«a\nb»");
	TOG(CODE_BLOCK, "```py\na¦\n```", "a¦");
	TOG(CODE_BLOCK, "x\n```\na¦\n```\ny", "x\na¦\ny");
	TOG(CODE_BLOCK, "```\na¦", "a¦");
	TOG(CODE_BLOCK, "```¦\na\n```", "¦a");
	TOG(CODE_BLOCK, "«```\na\n```»", "«a»");
	TOG(CODE_BLOCK, "```\n```¦", "¦");
	TOG(CODE_BLOCK, "x\n```\n```¦", "x¦");
	TOG(CODE_BLOCK, "~~~\na¦\n~~~", "a¦");
	// across a block and other lines: into a longer fence
	TOG(CODE_BLOCK, "«a\n```\nb\n```»", "````\n«a\n```\nb\n```»\n````");
	TOG(CODE_BLOCK, "«```\na\n```\nb»", "````\n«```\na\n```\nb»\n````");
	// in the containers all the lines are in
	TOG(CODE_BLOCK, "> a¦", "> ```\n> a¦\n> ```");
	TOG(CODE_BLOCK, "> «a\n>\n> b»", "> ```\n> «a\n>\n> b»\n> ```");
	TOG(CODE_BLOCK, "- a\n  b¦", "- a\n  ```\n  b¦\n  ```");
	TOG(CODE_BLOCK, "- a\n\n  «b\n\n  c»", "- a\n\n  ```\n  «b\n\n  c»\n  ```");
	TOG(CODE_BLOCK, "> - a\n>   b¦", "> - a\n>   ```\n>   b¦\n>   ```");
	TOG(CODE_BLOCK, "- a¦", "```\n- a¦\n```");
	TOG(CODE_BLOCK, "«- a\n- b»", "```\n«- a\n- b»\n```");
	TOG(CODE_BLOCK, "> «a\nlazy»", "```\n> «a\nlazy»\n```");
	TOG(CODE_BLOCK, "> ```\n> a¦\n> ```", "> a¦");
	TOG(CODE_BLOCK, "- ```\n  x¦\n  ```", "- x¦");
	TOG(CODE_BLOCK, "- ```\n  ```¦", "- ¦");
	TOG(CODE_BLOCK, "- a\n  ```\n  x¦\n  ```\n- b", "- a\n  x¦\n- b");
	// Unicode, CRLF, the last line
	TOG(CODE_BLOCK, "🙂 «код»", "```\n🙂 «код»\n```");
	TOG(CODE_BLOCK, "«a\r\nb»", "```\r\n«a\r\nb»\r\n```");
	TOG(CODE_BLOCK, "x\r\n«a»\r\n", "x\r\n```\r\n«a»\r\n```\r\n");
	TOG(CODE_BLOCK, "```\r\na¦\r\n```\r\n", "a¦\r\n");
	// and back
	const char *cases[] = {"«a\nb»", "x\n«a»\ny", "> «a\n> b»", "- a\n  «b»", "«a\r\nb»", "¦", "«```\nx\n```\ny»"};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(cases); i++) {
		char once[256];
		snprintf(once, sizeof once, "%s", run(BRS_MD_FORMAT_CODE_BLOCK, cases[i]));
		CHECK_EQ_STR(run(BRS_MD_FORMAT_CODE_BLOCK, once), cases[i]);
	}
}


/* =========================================================
 * Shift-Return
 * ========================================================= */

TEST(test_line_break) {
	LB("- a¦", "- a\n  ¦");
	LB("- ab¦cd", "- ab\n  ¦cd");
	LB("* a¦", "* a\n  ¦");
	LB("-   a¦", "-   a\n    ¦");
	LB("1. a¦", "1. a\n   ¦");
	LB("10. a¦", "10. a\n    ¦");
	LB("- [ ] a¦", "- [ ] a\n  ¦");
	LB("- ¦[x] a", "- [x] \n  ¦a");
	LB("> a¦", "> a\n> ¦");
	LB(">a¦", ">a\n>¦");
	LB("> > a¦", "> > a\n> > ¦");
	LB("> - a¦", "> - a\n>   ¦");
	LB("- > a¦", "- > a\n  > ¦");
	LB("- a\n  - b¦", "- a\n  - b\n    ¦");
	LB("- - a¦", "- - a\n    ¦");
	LB("- a\n  more¦", "- a\n  more\n  ¦");
	LB("- ¦", "- \n  ¦");
	LB("-\ta¦", "-\ta\n \t¦");
	// no container: the view's line break
	LB("a¦", NULL);
	LB("# T¦", NULL);
	LB("¦", NULL);
	LB("- a\nlazy¦", NULL);
	LB("- a\n\n¦", NULL);
	LB("-¦ a", NULL);
	LB("¦- a", NULL);
	LB("```\nx¦\n```", NULL);
	LB("> ```\n> x¦", "> ```\n> x\n> ¦");
	// Unicode, CRLF
	LB("- Привіт 🙂¦", "- Привіт 🙂\n  ¦");
	LB("> 🙂¦🙂", "> 🙂\n> ¦🙂");
	LB("- a\r\n- b¦\r\n", "- a\r\n- b\r\n  ¦\r\n");
	LB("- a\r\n- b¦", "- a\r\n- b\r\n  ¦");
}


/* =========================================================
 * moving list items
 * ========================================================= */

TEST(test_move_item) {
	UP("- a\n- b¦", "- b¦\n- a");
	DOWN("- a¦\n- b", "- b\n- a¦");
	UP("- a\n- ¦b\n- c", "- ¦b\n- a\n- c");
	DOWN("- a\n- ¦b\n- c", "- a\n- c\n- ¦b");
	// no sibling that way: no change
	UP("- a¦\n- b", "- a¦\n- b");
	DOWN("- a\n- b¦", "- a\n- b¦");
	DOWN("- a\n  - b¦\n- c", "- a\n  - b¦\n- c");
	UP("text\n\n- a¦", "text\n\n- a¦");
	UP("- a\n\npara\n\n- b¦", "- a\n\npara\n\n- b¦");
	// not in a list
	UP("a¦", NULL);
	DOWN("# T¦\n- a", NULL);
	UP("> q¦", NULL);
	// ordered: the numbers stay in order, delimiters as written
	UP("1. a\n2. b¦\n3. c", "1. b¦\n2. a\n3. c");
	DOWN("1. a¦\n2. b\n3. c", "1. b\n2. a¦\n3. c");
	UP("1) a\n2) b¦", "1) b¦\n2) a");
	UP("3. a\n7. b¦", "3. b¦\n7. a");
	UP("9. a\n   x\n10. b¦\n    y", "9. b¦\n   y\n10. a\n    x");
	DOWN("09. a¦\n10. b", "09. b\n10. a¦");
	UP("1. a\n   1. x\n2. b¦", "1. b¦\n2. a\n   1. x");
	// with what is in the item
	UP("- a\n- b¦\n  - c\n  more", "- b¦\n  - c\n  more\n- a");
	DOWN("- a¦\n  - c\n\n  para\n- b", "- b\n- a¦\n  - c\n\n  para");
	DOWN("- a¦\nlazy\n- b", "- b\n- a¦\nlazy");
	UP("- a\n- b\n  more¦", "- b\n  more¦\n- a");
	UP("- a\n- b\n  ```\n  x¦\n  ```", "- b\n  ```\n  x¦\n  ```\n- a");
	UP("- a\n\n- b¦", "- b¦\n\n- a");
	// nested lists, quotes, tasks
	DOWN("- a\n  - b¦\n  - c\n- d", "- a\n  - c\n  - b¦\n- d");
	UP("- - a\n  - b¦", "- - b¦\n  - a");
	UP("> - a\n> - b¦", "> - b¦\n> - a");
	DOWN("> 1. a¦\n> 2. b\n\nx", "> 1. b\n> 2. a¦\n\nx");
	UP("- [ ] a\n- [x] b¦", "- [x] b¦\n- [ ] a");
	// several items: siblings together, or the items around them
	DOWN("«- a\n- b»\n- c", "- c\n«- a\n- b»");
	UP("- a\n«- b\n- c»", "«- b\n- c»\n- a");
	UP("1. x\n«2. a\n3. b»", "«1. a\n2. b»\n3. x");
	UP("- x\n- a\n  «- b\n- c»", "- a\n  «- b\n- c»\n- x");
	UP("- x\n«- a\n  - b»", "«- a\n  - b»\n- x");
	// the line breaks: CRLF, the last line without one
	DOWN("- a¦\r\n- b", "- b\r\n- a¦");
	UP("- a\r\n- b¦\r\n", "- b¦\r\n- a\r\n");
	UP("- a\n- b¦\n", "- b¦\n- a\n");
	// Unicode
	UP("- один\n- два 🙂¦", "- два 🙂¦\n- один");
	DOWN("- 🙂 «од»ин\n- два", "- два\n- 🙂 «од»ин");
}


/* =========================================================
 * rules, tables, links
 * ========================================================= */

TEST(test_insert_rule) {
	RUL("¦", "---\n¦");
	RUL("text¦", "text\n\n---\n¦");
	RUL("te¦xt", "text\n\n---\n¦");
	RUL("text¦\nmore", "text\n\n---\n¦\nmore");
	RUL("text\n¦", "text\n\n---\n¦");
	RUL("a\n\n¦", "a\n\n---\n¦");
	RUL("a\n\n¦\n\nb", "a\n\n---\n¦\n\nb");
	RUL("a\n\n  ¦", "a\n\n---\n¦");
	// after a heading, a rule, a block: no blank line needed
	RUL("# T¦", "# T\n---\n¦");
	RUL("Ti¦tle\n===", "Title\n===\n---\n¦");
	RUL("```\nx\n```¦", "```\nx\n```\n---\n¦");
	// in containers
	RUL("> a¦", "> a\n>\n> ---\n> ¦");
	RUL("> a\n>¦", "> a\n>\n> ---\n> ¦");
	RUL("> ¦", "> ---\n> ¦");
	RUL("- a¦", "- a\n\n  ---\n  ¦");
	RUL("- ¦", "- \n  ---\n  ¦");
	RUL("- a\n\n¦", "- a\n\n---\n¦");
	RUL("> a\nlazy¦", "> a\nlazy\n\n---\n¦");
	// not in code
	RUL("```\nx¦\n```", NULL);
	RUL("    code¦", NULL);
	// Unicode, CRLF
	RUL("Привіт 🙂¦", "Привіт 🙂\n\n---\n¦");
	RUL("a\r\nb¦", "a\r\nb\r\n\r\n---\r\n¦");
	RUL("a¦\r\nb", "a\r\n\r\n---\r\n¦\r\nb");
}

TEST(test_insert_table) {
	TAB(2, 2, "¦", "| ¦    |     |\n| --- | --- |\n|     |     |\n|     |     |\n");
	TAB(1, 0, "text¦", "text\n\n| ¦    |\n| --- |\n");
	TAB(3, 1, "# T¦\nmore", "# T\n| ¦    |     |     |\n| --- | --- | --- |\n|     |     |     |\n\nmore");
	TAB(1, 1, "> q¦", "> q\n>\n> | ¦    |\n> | --- |\n> |     |\n> ");
	TAB(1, 1, "- a¦", "- a\n\n  | ¦    |\n  | --- |\n  |     |\n  ");
	TAB(2, 0, "a\n\n¦", "a\n\n| ¦    |     |\n| --- | --- |\n");
	TAB(1, 1, "```\n¦\n```", NULL);
	TAB(1, 1, "a\r\n¦", "a\r\n\r\n| ¦    |\r\n| --- |\r\n|     |\r\n");
	TAB(1, 1, "🙂¦", "🙂\n\n| ¦    |\n| --- |\n|     |\n");
	TAB(0, 1, "¦", "error -2");
	TAB(65, 1, "¦", "error -2");
	TAB(1, 65, "¦", "error -2");
	COLS = ROWS = 2;
}

TEST(test_link) {
	LNK("¦", "[¦]()");
	LNK("a ¦b", "a [¦]()b");
	LNK("«word»", "[word](¦)");
	LNK("a «two words» b", "a [two words](¦) b");
	LNK("a« word »b", "a [word](¦) b");
	LNK("«   »", "[¦]()   ");
	// an address goes in the parentheses
	LNK("«https://example.com/a?b=c»", "[¦](https://example.com/a?b=c)");
	LNK("see «www.example.com» there", "see [¦](www.example.com) there");
	LNK("«mailto:a@b.c»", "[¦](mailto:a@b.c)");
	LNK("«HTTP://X»", "[¦](HTTP://X)");
	LNK("«https://»", "[https://](¦)");
	LNK("«a https://x»", "[a https://x](¦)");
	LNK("«www.»", "[www.](¦)");
	// in a link already: its address selected, nothing changed
	LNK("[x](ht¦tp://a)", "[x](«http://a»)");
	LNK("[¦x](u)", "[x](«u»)");
	LNK("¦[x](u)", "[x](«u»)");
	LNK("[«x»](u)", "[x](«u»)");
	LNK("«[x](u)»", "[x](«u»)");
	LNK("[x](¦)", "[x](¦)");
	LNK("see [a [b](c)](d¦) e", "see [a [b](c)](«d») e");
	LNK("see [a [b](c¦)](d) e", "see [a [b](«c»)](d) e");
	LNK("[x](<a b>¦)", "[x](<«a b»>)");
	LNK("[x](u \"t\"¦)", "[x](«u» \"t\")");
	LNK("[x](a(b)c¦)", "[x](«a(b)c»)");
	LNK("![alt](pic.png¦)", "![alt](«pic.png»)");
	LNK("- [ ] [x](u¦)", "- [ ] [x](«u»)");
	// not links
	LNK("[x](u)¦", "[x](u)[¦]()");
	LNK("[x] (u¦)", "[x] (u[¦]())");
	LNK("\\[x](u¦)", "\\[x](u[¦]())");
	LNK("[x](u «v»", "[x](u [v](¦)");
	// across lines, in code
	LNK("«a\nb»", NULL);
	LNK("«line\n»", "[line](¦)\n");
	LNK("```\nx¦\n```", NULL);
	LNK("    co¦de", NULL);
	// Unicode, CRLF
	LNK("Привіт «світ» 🙂", "Привіт [світ](¦) 🙂");
	LNK("🙂 [🐱](у¦рл)", "🙂 [🐱](«урл»)");
	LNK("a\r\n«b»\r\n", "a\r\n[b](¦)\r\n");
}

// a small table and the same aligned
#define T_A "| a | b |\n|---|---|\n| 1 | 2 |"
#define T_AL "| a   | b   |\n| --- | --- |\n| 1   | 2   |"

TEST(test_table_navigate) {
	// Tab: the next cell, the next row, a new row after the last
	TBL(NEXT_CELL, "| a¦ | b |\n|---|---|\n| 1 | 2 |", "| a   | b¦   |\n| --- | --- |\n| 1   | 2   |");
	TBL(NEXT_CELL, "| ¦a | b |\n|---|---|\n| 1 | 2 |", "| a   | b¦   |\n| --- | --- |\n| 1   | 2   |");
	TBL(NEXT_CELL, "| a | b¦ |\n|---|---|\n| 1 | 2 |", "| a   | b   |\n| --- | --- |\n| 1¦   | 2   |");
	TBL(NEXT_CELL, "| a | b |\n|---|---|\n| 1 | 2¦ |", T_AL "\n| ¦    |     |");
	TBL(NEXT_CELL, "| a | b |\n|---|---|\n| 1 | 2 |¦", T_AL "\n| ¦    |     |");
	TBL(NEXT_CELL, "| a | b |\n|---|---|\n¦| 1 | 2 |", "| a   | b   |\n| --- | --- |\n| 1   | 2¦   |");
	TBL(NEXT_CELL, "| a | b¦ |\n|---|---|", "| a   | b   |\n| --- | --- |\n| ¦    |     |");
	TBL(NEXT_CELL, "| a | b¦ |\n|---|---|\n", "| a   | b   |\n| --- | --- |\n| ¦    |     |\n");
	// an empty cell: the caret after "| "
	TBL(NEXT_CELL, "| a¦ |  |\n|---|---|", "| a   | ¦    |\n| --- | --- |");
	// Shift-Tab
	TBL(PREV_CELL, "| a | b¦ |\n|---|---|\n| 1 | 2 |", "| a¦   | b   |\n| --- | --- |\n| 1   | 2   |");
	TBL(PREV_CELL, "| a | b |\n|---|---|\n| ¦1 | 2 |", "| a   | b¦   |\n| --- | --- |\n| 1   | 2   |");
	TBL(PREV_CELL, "| a | b |\n|---|---|\n| 1 | 2 |\n| ¦3 | 4 |", "| a   | b   |\n| --- | --- |\n| 1   | 2¦   |\n| 3   | 4   |");
	// in the first header cell: nothing at all (not even aligned)
	TBL(PREV_CELL, "| a¦ | b |\n|---|---|\n| 1 | 2 |", "| a¦ | b |\n|---|---|\n| 1 | 2 |");
	TBL(PREV_CELL, "¦| a | b |\n|---|---|", "¦| a | b |\n|---|---|");
	// Return: a row down in the same column, a new row after the last
	TBL(ROW_DOWN, "| a | b¦ |\n|---|---|\n| 1 | 2 |", "| a   | b   |\n| --- | --- |\n| 1   | 2¦   |");
	TBL(ROW_DOWN, "| a | b |\n|---|---|\n| 1 | 2¦ |", T_AL "\n|     | ¦    |");
	TBL(ROW_DOWN, "| a | b¦ |\n|---|---|", "| a   | b   |\n| --- | --- |\n|     | ¦    |");
	TBL(ROW_DOWN, "| a | b |\n|---|---|\n| 1¦ | 2 |\n| 3 | 4 |\n\nafter",
			"| a   | b   |\n| --- | --- |\n| 1   | 2   |\n| 3¦   | 4   |\n\nafter");
	// Shift-Return: a row up; from the header out of the table
	TBL(ROW_UP, "| a | b |\n|---|---|\n| 1 | 2¦ |", "| a   | b¦   |\n| --- | --- |\n| 1   | 2   |");
	TBL(ROW_UP, "| a | b |\n|---|---|\n| 1 | 2 |\n| 3 | ¦4 |", "| a   | b   |\n| --- | --- |\n| 1   | 2¦   |\n| 3   | 4   |");
	TBL(ROW_UP, "| a | b¦ |\n|---|---|\n| 1 | 2 |", "¦\n" T_AL);
	TBL(ROW_UP, "text\n| a | b¦ |\n|---|---|\n| 1 | 2 |", "text\n¦\n" T_AL);
	TBL(ROW_UP, "text\n\n| a | b¦ |\n|---|---|\n| 1 | 2 |", "text\n¦\n" T_AL);
	TBL(ROW_UP, "# T\n| a¦ |\n|-|", "# T\n¦\n| a   |\n| --- |");
	// the delimiter row is the header's
	TBL(NEXT_CELL, "| a | b |\n|-¦--|---|", "| a   | b¦   |\n| --- | --- |");
	TBL(ROW_DOWN, "| a | b |\n|---|¦---|\n| 1 | 2 |", "| a   | b   |\n| --- | --- |\n| 1   | 2¦   |");
	TBL(ROW_UP, "| a | b |\n|---|¦---|", "| a   | b¦   |\n| --- | --- |");
	TBL(PREV_CELL, "| a | b |\n|---|¦---|", "| a¦   | b   |\n| --- | --- |");
	// Option-Return
	TBL(LINE_BREAK, "| a¦ | b |\n|---|---|", "| a<br>¦ | b |\n|---|---|");
	TBL(LINE_BREAK, "| a«bc» | b |\n|---|---|", "| a<br>¦ | b |\n|---|---|");
	TBL(LINE_BREAK, "| a«bc | b» |\n|---|---|", "| a<br>¦bc | b |\n|---|---|");
	TBL(LINE_BREAK, "¦| a |\n|---|", "|<br>¦ a |\n|---|");
	TBL(LINE_BREAK, "| a |¦\n|---|", "| a <br>¦|\n|---|");
	TBL(LINE_BREAK, "| a |\n|-¦--|", "| a |\n|-¦--|");
	TBL(LINE_BREAK, "| a |\n|---|\n|¦", "| a |\n|---|\n|<br>¦");
}

TEST(test_table_rows_columns) {
	TBL(ADD_ROW_ABOVE, "| a | b |\n|---|---|\n| 1 | 2¦ |", "| a   | b   |\n| --- | --- |\n|     | ¦    |\n| 1   | 2   |");
	TBL(ADD_ROW_ABOVE, "| a¦ | b |\n|---|---|\n| 1 | 2 |", "| a   | b   |\n| --- | --- |\n| ¦    |     |\n| 1   | 2   |");
	TBL(ADD_ROW_BELOW, "| a | b¦ |\n|---|---|\n| 1 | 2 |", "| a   | b   |\n| --- | --- |\n|     | ¦    |\n| 1   | 2   |");
	TBL(ADD_ROW_BELOW, "| a | b |\n|---|---|\n| 1¦ | 2 |", T_AL "\n| ¦    |     |");
	TBL(ADD_ROW_BELOW, "| a | b |\n|---|---|\n| 1¦ | 2 |\n| 3 | 4 |",
			"| a   | b   |\n| --- | --- |\n| 1   | 2   |\n| ¦    |     |\n| 3   | 4   |");
	TBL(ADD_COLUMN_LEFT, "| a | b¦ |\n|---|---|\n| 1 | 2 |", "| a   | ¦    | b   |\n| --- | --- | --- |\n| 1   |     | 2   |");
	TBL(ADD_COLUMN_LEFT, "| a¦ | b |\n|:-:|--:|\n| 1 | 2 |", "| ¦    | a     | b    |\n| --- | :---: | ---: |\n|     | 1     | 2    |");
	TBL(ADD_COLUMN_RIGHT, "| a | b |\n|---|---|\n| 1 | 2¦ |", "| a   | b   |     |\n| --- | --- | --- |\n| 1   | 2   | ¦    |");
	TBL(ADD_COLUMN_RIGHT, "| a¦ | b |\n|---|---|\n| 1 | 2 |", "| a   | ¦    | b   |\n| --- | --- | --- |\n| 1   |     | 2   |");
	// delete a row: the caret to the row after, or before
	TBL(DELETE_ROW, "| a | b |\n|---|---|\n| 1 | 2¦ |\n| 3 | 4 |", "| a   | b   |\n| --- | --- |\n| 3   | 4¦   |");
	TBL(DELETE_ROW, "| a | b |\n|---|---|\n| 1 | 2 |\n| ¦3 | 4 |", "| a   | b   |\n| --- | --- |\n| 1¦   | 2   |");
	TBL(DELETE_ROW, "| a | b |\n|---|---|\n| 1 | 2¦ |\n\nx", "| a   | b¦   |\n| --- | --- |\n\nx");
	TBL(DELETE_ROW, "| a | b |\n|---|---|\n| 1 | 2 |\n| ¦3 | 4 |\n", "| a   | b   |\n| --- | --- |\n| 1¦   | 2   |\n");
	TBL(DELETE_ROW, "| a¦ | b |\n|---|---|\n| 1 | 2 |", "| a¦ | b |\n|---|---|\n| 1 | 2 |");
	TBL(DELETE_ROW, "| a | b |\n|--¦-|---|\n| 1 | 2 |", "| a | b |\n|--¦-|---|\n| 1 | 2 |");
	// delete a column: the caret to the cell after, or before
	TBL(DELETE_COLUMN, "| a¦ | b |\n|---|--:|\n| 1 | 2 |", "| b¦    |\n| ---: |\n| 2    |");
	TBL(DELETE_COLUMN, "| a | b¦ |\n|---|---|\n| 1 | 2 |", "| a¦   |\n| --- |\n| 1   |");
	TBL(DELETE_COLUMN, "| a | b |\n|---|---|\n| 1 | 2 | 3¦ |", "| a   | b   |\n| --- | --- |\n| 1   | 2¦   |");
	// the only column: the whole table goes, its containers stay
	TBL(DELETE_COLUMN, "x\n| a |\n|---|\n| 1¦ |\n\ny", "x\n¦\n\ny");
	TBL(DELETE_COLUMN, "| a¦ |\n|---|", "¦");
	TBL(DELETE_COLUMN, "> | a¦ |\n> |---|\n> | 1 |\n\nz", "> ¦\n\nz");
	TBL(DELETE_COLUMN, "- | a¦ |\n  |---|", "- ¦");
}

TEST(test_table_select) {
	TBL(SELECT, "| a¦bc | b |\n|---|---|", "| «abc» | b |\n|---|---|");
	TBL(SELECT, "| abc  ¦ | b |\n|---|---|", "| «abc»   | b |\n|---|---|");
	TBL(SELECT, "| a«b»c | b |\n|---|---|", "| «abc» | b |\n|---|---|");
	TBL(SELECT, "| «abc» | b |\n|---|---|\n| 1 | 2 |\n\nx", "«| abc | b |\n|---|---|\n| 1 | 2 |»\n\nx");
	TBL(SELECT, "«| abc | b |\n|---|---|\n| 1 | 2 |»\n\nx", NULL);
	TBL(SELECT, "«| abc | b |\n|---|---|\n| 1 | 2 |\n\nx»", NULL);
	// an empty cell has nothing to select: the table
	TBL(SELECT, "|  ¦ | b |\n|---|---|\n", "«|   | b |\n|---|---|»\n");
	// a selection across cells: the table
	TBL(SELECT, "| a« | b» |\n|---|---|", "«| a | b |\n|---|---|»");
	TBL(SELECT, "> x\n> | a | b¦ |\n> |---|---|", "> x\n> | a | «b» |\n> |---|---|");
	TBL(SELECT, "> x\n> | a | «b» |\n> |---|---|", "> x\n> «| a | b |\n> |---|---|»");
	TBL(SELECT, "| a\\|b¦ | c |\n|---|---|", "| «a\\|b» | c |\n|---|---|");
}

TEST(test_table_align) {
	TBL(ALIGN, "| a¦ | b |\n|---|---|\n| 1 | 2 |", "| a¦   | b   |\n| --- | --- |\n| 1   | 2   |");
	TBL(ALIGN, "| «ab» | c |\n|-|-|\n| 1 |", "| «ab»  | c   |\n| --- | --- |\n| 1   |     |");
	TBL(ALIGN, "| ab | c |\n|-|-|\n| 1 | «2 |\n\nx»", "| ab  | c   |\n| --- | --- |\n| 1   | «2   |\n\nx»");
	TBL(ALIGN, "a|b¦\n-|-\nc|d", "| a   | b¦   |\n| --- | --- |\n| c   | d   |");
	// alignment colons; a centered column is 5 wide at least
	TBL(ALIGN, "|a|b|c|d|\n|:-|-:|:-:|-|\n¦", NULL);
	TBL(ALIGN, "|a|b|c|d|\n|:-|-:|:-:|-|¦", "| a    | b    | c     | d   |\n| :--- | ---: | :---: | --- |¦");
	TBL(ALIGN, "| a |\n|-¦|", "| a   |\n| ---¦ |");
	TBL(ALIGN, "¦| a |\n|-|", "¦| a   |\n| --- |");
	TBL(ALIGN, "| Хто | Що |\n|:-|-:|\n| довгий текст | x¦ |",
			"| Хто          | Що   |\n| :----------- | ---: |\n| довгий текст | x¦    |");
	// wide characters count twice, a cluster once
	TBL(ALIGN, "| 中文 | x¦ |\n|-|-|\n| a | b |", "| 中文 | x¦   |\n| ---- | --- |\n| a    | b   |");
	TBL(ALIGN, "| 🙂 | x¦ |\n|-|-|\n| abcd | b |", "| 🙂   | x¦   |\n| ---- | --- |\n| abcd | b   |");
	TBL(ALIGN, "| 👍🏽👨‍👩‍👧 | x¦ |\n|-|-|\n| 🇺🇦❤️ | b |\n| é | c |",
			"| 👍🏽👨‍👩‍👧 | x¦   |\n| ---- | --- |\n| 🇺🇦❤️ | b   |\n| é    | c   |");
	// an escaped pipe stays in its cell; one in a code span ends it, as in GFM
	TBL(ALIGN, "| a \\| b | c¦ |\n|-|-|", "| a \\| b | c¦   |\n| ------ | --- |");
	TBL(ALIGN, "| `x|y`¦ |\n|-|-|", "| `x  | y`¦  |\n| --- | --- |");
	TBL(ALIGN, "| `x|y`¦ |\n|-|", NULL);
	TBL(ALIGN, "| a¦ |\n|-|\n| `x\\|y` |", "| a¦      |\n| ------ |\n| `x\\|y` |");
	// rows with fewer cells get empty ones, cells past the header's stay
	TBL(ALIGN, "| a | b¦ |\n|---|---|\n| 1 | 2 | 3 |\n| x |\n|",
			"| a   | b¦   |\n| --- | --- |\n| 1   | 2   | 3 |\n| x   |     |\n|     |     |");
	TBL(NEXT_CELL, "| a | b |\n|---|---|\n| 1 | 2¦ | 3 |\n| x |", "| a   | b   |\n| --- | --- |\n| 1   | 2   | 3¦ |\n| x   |     |");
	TBL(NEXT_CELL, "| a | b |\n|---|---|\n| 1 | 2 | 3¦ |\n| x |", "| a   | b   |\n| --- | --- |\n| 1   | 2   | 3 |\n| x¦   |     |");
	// a row without pipes is a row
	TBL(NEXT_CELL, "| a |\n|-|\nplain¦", "| a     |\n| ----- |\n| plain |\n| ¦      |");
	// aligned already: an empty edit
	TBL(ALIGN, T_AL "¦", T_AL "¦");
	// indentation before the pipes goes
	TBL(ALIGN, "  | a¦ |\n   |-|", "| a¦   |\n| --- |");
}

TEST(test_table_containers) {
	TBL(NEXT_CELL, "> | a | b |\n> |-|-|\n> | 1 | 2¦ |", "> | a   | b   |\n> | --- | --- |\n> | 1   | 2   |\n> | ¦    |     |");
	TBL(ROW_DOWN, ">| a |\n>|-|\n>| 1¦ |", ">| a   |\n>| --- |\n>| 1   |\n>| ¦    |");
	TBL(ROW_DOWN, "- | a |\n  |---|\n  | 1¦ |", "- | a   |\n  | --- |\n  | 1   |\n  | ¦    |");
	TBL(ROW_DOWN, "- x\n\n  | a |\n  |---|\n  | 1¦ |\n- y", "- x\n\n  | a   |\n  | --- |\n  | 1   |\n  | ¦    |\n- y");
	TBL(NEXT_CELL, "> - | a |\n>   |-|\n>   | 1¦ |", "> - | a   |\n>   | --- |\n>   | 1   |\n>   | ¦    |");
	TBL(ADD_COLUMN_RIGHT, "1. | a¦ |\n   |-|", "1. | a   | ¦    |\n   | --- | --- |");
	// Shift-Return out of a header that starts a container: its first line stays
	TBL(ROW_UP, "- | a¦ |\n  |-|", "- ¦\n  | a   |\n  | --- |");
	TBL(ROW_UP, "> | a¦ |\n> |-|", "> ¦\n> | a   |\n> | --- |");
	TBL(ROW_UP, "> x\n> | a¦ |\n> |-|", "> x\n> ¦\n> | a   |\n> | --- |");
	TBL(ROW_UP, "> x\n>\n> | a¦ |\n> |-|", "> x\n>¦\n> | a   |\n> | --- |");
	// a lazy line is no row
	TBL(NEXT_CELL, "> | a |\n> |-|\nlazy¦", NULL);
	TBL(NEXT_CELL, "> | a |\n> |-|\n> lazy¦", "> | a    |\n> | ---- |\n> | lazy |\n> | ¦     |");
	// line breaks: the table's
	TBL(NEXT_CELL, "| a | b |\r\n|-|-|\r\n| 1 | 2¦ |", "| a   | b   |\r\n| --- | --- |\r\n| 1   | 2   |\r\n| ¦    |     |");
	TBL(NEXT_CELL, "| a | b |\r\n|-|-|\r\n| 1 | 2¦ |\r\n", "| a   | b   |\r\n| --- | --- |\r\n| 1   | 2   |\r\n| ¦    |     |\r\n");
	TBL(ROW_UP, "x\r\n| a¦ |\r\n|-|", "x\r\n¦\r\n| a   |\r\n| --- |");
	TBL(NEXT_CELL, "| a |\r|-|\r| 1¦ |", "| a   |\r| --- |\r| 1   |\r| ¦    |");
	TBL(ALIGN, "| a |\n|-|\r\n| 1¦ |\n", "| a   |\n| --- |\r\n| 1¦   |\n");
	TBL(ADD_ROW_BELOW, "| a |\n|-|\r\n| 1¦ |\n", "| a   |\n| --- |\r\n| 1   |\n| ¦    |\n");
	// between CR and LF
	TBL(NEXT_CELL, "| a |\r\n|-|\r\n| 1 |\r¦\n", "| a   |\r\n| --- |\r\n| 1   |\r\n| ¦    |\r\n");
}

TEST(test_table_outside) {
	TBL(NEXT_CELL, "text¦", NULL);
	TBL(NEXT_CELL, "¦", NULL);
	TBL(NEXT_CELL, "x¦\n| a |\n|-|", NULL);
	TBL(NEXT_CELL, "| a |\n|-|\n\n¦", NULL);
	TBL(NEXT_CELL, "| a |\n|-|\n\nb¦", NULL);
	TBL(NEXT_CELL, "| a¦ |\n| b |", NULL);
	TBL(NEXT_CELL, "| a | b¦ |\n|---|", NULL);
	TBL(NEXT_CELL, "a¦\n---", NULL);
	TBL(NEXT_CELL, "a¦\n|-|", NULL);
	TBL(NEXT_CELL, "| a¦ |\n|-|x|", NULL);
	TBL(NEXT_CELL, "| a¦ |\n| :: |", NULL);
	TBL(NEXT_CELL, "```\n| a¦ |\n|-|\n```", NULL);
	TBL(NEXT_CELL, "    | a¦ |\n    |-|", NULL);
	TBL(NEXT_CELL, "# | a¦ |\n|-|", NULL);
	TBL(SELECT, "x¦", NULL);
	TBL(LINE_BREAK, "x¦", NULL);
	TBL(ALIGN, "x¦", NULL);
	// a table ends at a block: the list item after it is none of it
	TBL(NEXT_CELL, "| a |\n|-|\n- x¦", NULL);
	TBL(NEXT_CELL, "| a |\n|-|\n| 1¦ |\n- x", "| a   |\n| --- |\n| 1   |\n| ¦    |\n- x");
	// a header row in the middle of a paragraph (GFM: the lines before it stay a paragraph)
	TBL(NEXT_CELL, "x\n| a¦ |\n|-|", "x\n| a   |\n| --- |\n| ¦    |");
	// a later delimiter-like row is a body row
	TBL(NEXT_CELL, "| a |\n|-|\n|-¦|", "| a   |\n| --- |\n| -   |\n| ¦    |");
}

// a line of nothing but pipes and white space (after its containers)
static bool empty_row(const char *s, size_t len) {
	for (size_t i = 0; i < len;) {
		size_t j  = i;
		bool pipe = false, other = false;
		while (j < len && (s[j] == ' ' || s[j] == '>' || s[j] == '-'))
			j++;
		for (; j < len && s[j] != '\n' && s[j] != '\r'; j++) {
			pipe |= s[j] == '|';
			other |= s[j] != '|' && s[j] != ' ';
		}
		if (pipe && !other)
			return true;
		i = j + 1;
	}
	return false;
}

// tables of random cells: the commands give valid text and selections, a table stays a table,
// aligning what a command aligned changes nothing
TEST(test_fuzz_table) {
	uint64_t seed = test_seed(0x7ab1eULL), st = seed;
	static const char *const CELLS[]  = {"", "a", "слово", "🙂", "中文", "x y", "\\|", "`c`", "  ", "👍🏽", "é", "<br>", "a|b"};
	static const char *const DELIMS[] = {"-", "---", ":-", "-:", ":-:", " --- "};
	static const char *const PRE[]	  = {"", "", "> ", "- ", "  ", ">"};
	static const char *const BREAKS[] = {"\n", "\n", "\r\n"};
	static char text[4096], once[8192];
	brs_buf_t ins = BRS_BUF_INIT;
	brs_md_t *m	  = brs_md_new();
	int parsed	  = 0;
	CHECK(m);
	for (int iter = 0; iter < 5000; iter++) {
		size_t len			  = 0;
		const char *const pre = PRE[test_rand(&st) % BRS_ARRAY_SIZE(PRE)], *const br = BREAKS[test_rand(&st) % BRS_ARRAY_SIZE(BREAKS)];
		const int cols = 1 + (int)(test_rand(&st) % 4), rows = (int)(test_rand(&st) % 4);
		if (test_rand(&st) % 3 == 0)
			len += (size_t)snprintf(text + len, sizeof text - len, "before%s", test_rand(&st) % 2 ? br : "\n\n");
		for (int r = 0; r < rows + 2; r++) {
			const char *p = r && !strcmp(pre, "- ") ? "  " : pre;
			len += (size_t)snprintf(text + len, sizeof text - len, "%s", p);
			const int n		= r == 1 || r == 0 ? cols : (int)(test_rand(&st) % (unsigned)(cols + 2));
			const bool lead = r < 2 || test_rand(&st) % 4, trail = r < 2 || test_rand(&st) % 3;
			for (int c = 0; c < n; c++) {
				const char *x = r == 1 ? DELIMS[test_rand(&st) % BRS_ARRAY_SIZE(DELIMS)] : CELLS[test_rand(&st) % BRS_ARRAY_SIZE(CELLS)];
				if (r && r != 1 && !strcmp(x, "a|b"))
					x = "a";
				len += (size_t)snprintf(text + len, sizeof text - len, "%s%s", c || lead ? "|" : "", x);
			}
			if (r != 1 && n == 0)
				len += (size_t)snprintf(text + len, sizeof text - len, "|x");
			len += (size_t)snprintf(text + len, sizeof text - len, "%s%s", trail ? "|" : "", r < rows + 1 || test_rand(&st) % 2 ? br : "");
		}
		const uint32_t ncp = (uint32_t)brs_utf8_count(text, len);
		uint32_t a = (uint32_t)(test_rand(&st) % (ncp + 1)), b = (uint32_t)(test_rand(&st) % (ncp + 1));
		if (a > b) {
			const uint32_t t = a;
			a				 = b;
			b				 = t;
		}
		if (test_rand(&st) % 2)
			b = a;
		const int op			= 1 + (int)(test_rand(&st) % BRS_MD_TABLE_ALIGN);
		struct brs_md_edit_t ed = {0};
		ins.len					= 0;
		int rc					= brs_md_table(text, len, a, b, (enum brs_md_table_op_t)op, &ed, &ins);
		size_t l1				= 0;
		const char *out			= NULL;
		if (rc != BRS_OK && rc != BRS_DONE)
			goto fail;
		if (rc == BRS_DONE)
			continue;
		if (ed.pos + ed.del > ncp || !brs_utf8_valid((char *)ins.data, ins.len))
			goto fail;
		out = apply(text, len, &ed, &ins, &l1);
		if (!brs_utf8_valid(out, l1) || ed.sel_start > ed.sel_end || ed.sel_end > brs_utf8_count(out, l1))
			goto fail;
		if (op == BRS_MD_TABLE_LINE_BREAK || op == BRS_MD_TABLE_SELECT || op == BRS_MD_TABLE_DELETE_COLUMN || ed.sel_start != ed.sel_end ||
				(!ed.del && !ins.len))
			continue;
		// the caret is in the table, which is aligned (ROW_UP may have left it)
		memcpy(once, out, l1);
		ins.len = 0;
		rc		= brs_md_table(once, l1, ed.sel_start, ed.sel_end, BRS_MD_TABLE_ALIGN, &ed, &ins);
		if (rc == BRS_DONE && op == BRS_MD_TABLE_ROW_UP)
			continue;
		if (rc != BRS_OK || ed.del || ins.len)
			goto fail;
		// md's parser sees the caret in a table too (tree-sitter-markdown takes none that ends the
		// text at the delimiter row without a line break, and it starts another table at a row of
		// empty cells after a body row)
		if (l1 && once[l1 - 1] == '\n' && !empty_row(once, l1)) {
			size_t n;
			bool in = false;
			CHECK_OK(brs_md_parse(m, once, l1));
			const struct brs_md_span_t *sp = brs_md_spans(m, &n);
			for (size_t i = 0; i < n; i++)
				in |= sp[i].kind == BRS_MD_TABLE && sp[i].start <= ed.sel_start && ed.sel_start <= sp[i].end;
			if (!in)
				goto fail;
			parsed++;
		}
		continue;
	fail:
		fprintf(stderr, "  seed %llu, iteration %d: op %d [%u, %u) rc %d of \"%.*s\" -> \"%.*s\"\n", (unsigned long long)seed, iter, op, a,
				b, rc, (int)len, text, out ? (int)l1 : 0, out ? out : "");
		CHECK(0);
	}
	CHECK(parsed > 500 || (fprintf(stderr, "  %d parsed\n", parsed), 0));
	brs_md_free(m);
	brs_buf_free(&ins);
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
	CHECK_EQ_INT(brs_md_toggle("a", 1, 0, 1, (enum brs_md_format_t)(BRS_MD_FORMAT_CODE_BLOCK + 1), &ed, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_line_break("ab", 2, 3, &ed, &ins), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_md_line_break("- a", 3, 3, &ed, NULL), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_move_item("- a", 3, 3, 1, false, &ed, &ins), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_md_move_item("\xff", 1, 0, 0, true, &ed, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_insert_rule("a", 1, 2, &ed, &ins), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_md_insert_table("a", 1, 0, 0, 1, &ed, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_insert_table("a", 1, 0, BRS_MD_TABLE_MAX + 1, 1, &ed, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_insert_table("a", 1, 0, 1, BRS_MD_TABLE_MAX + 1, &ed, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_insert_table("a", 1, 5, 1, 1, &ed, &ins), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_md_link("ab", 2, 2, 1, &ed, &ins), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_md_link(NULL, 1, 0, 0, &ed, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_table("| a |\n|-|", 9, 0, 0, (enum brs_md_table_op_t)0, &ed, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_table("| a |\n|-|", 9, 0, 0, (enum brs_md_table_op_t)(BRS_MD_TABLE_ALIGN + 1), &ed, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_table("| a |\n|-|", 9, 0, 10, BRS_MD_TABLE_ALIGN, &ed, &ins), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_md_table("| a |\n|-|", 9, 2, 1, BRS_MD_TABLE_ALIGN, &ed, &ins), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_md_table("| a |\n|-|", 9, 0, 0, BRS_MD_TABLE_ALIGN, NULL, &ins), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_table("\xff", 1, 0, 0, BRS_MD_TABLE_ALIGN, &ed, &ins), BRS_ERR_INVALID);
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
		const int op			= (int)(test_rand(&st) % (BRS_MD_FORMAT_CODE_BLOCK + LINK - NEWLINE + 1));
		const int code			= op < BRS_MD_FORMAT_CODE_BLOCK ? op + 1 : NEWLINE + op - BRS_MD_FORMAT_CODE_BLOCK;
		COLS					= 1 + (unsigned)(test_rand(&st) % 4);
		ROWS					= (unsigned)(test_rand(&st) % 3);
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
		static const int FORMATS[] = {BRS_MD_FORMAT_TASK, BRS_MD_FORMAT_BULLET, BRS_MD_FORMAT_NUMBERED, BRS_MD_FORMAT_QUOTE,
				BRS_MD_FORMAT_CODE_BLOCK};
		const int f				   = FORMATS[test_rand(&st) % BRS_ARRAY_SIZE(FORMATS)];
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

// moving items down and back up gives the text back: lists of one kind (CommonMark makes another
// list of a "1." after a "-", this parser does not), their lines at the content column of their
// items (an indented line may be lazy under one item and a continuation line under another)
TEST(test_fuzz_move) {
	uint64_t seed = test_seed(0x30e1ULL), st = seed;
	static const char *const WORDS[]  = {"a", "б🙂", "[ ] t", "[x] u"};
	static const char *const BREAKS[] = {"\n", "\n", "\r\n"};
	static char text[2048], once[4096];
	brs_buf_t ins = BRS_BUF_INIT;
	int moved	  = 0;
	for (int iter = 0; iter < 5000; iter++) {
		size_t len			= 0;
		const int n			= 1 + (int)(test_rand(&st) % 10);
		const char *const b = BREAKS[test_rand(&st) % BRS_ARRAY_SIZE(BREAKS)];
		const bool ordered = test_rand(&st) % 2, quote = test_rand(&st) % 4 == 0;
		const int w = ordered ? 3 : 2;
		for (int i = 0, depth = 0; i < n; i++) {
			const int r = i ? (int)(test_rand(&st) % 10) : 0;
			if (quote)
				len += (size_t)snprintf(text + len, sizeof text - len, "> ");
			if (r < 6) {
				depth = i ? MIN((int)(test_rand(&st) % (unsigned)(depth + 2)), 2) : 0;
				len += (size_t)snprintf(text + len, sizeof text - len, "%*s", depth * w, "");
				if (ordered)
					len += (size_t)snprintf(text + len, sizeof text - len, "%d%c ", depth ? 1 : 1 + (int)(test_rand(&st) % 9),
							test_rand(&st) % 4 ? '.' : ')');
				else
					len += (size_t)snprintf(text + len, sizeof text - len, "%c ", test_rand(&st) % 4 ? '-' : '*');
				len += (size_t)snprintf(text + len, sizeof text - len, "%s", WORDS[test_rand(&st) % BRS_ARRAY_SIZE(WORDS)]);
			} else if (r < 8)
				len += (size_t)snprintf(text + len, sizeof text - len, "%*smore", (depth + 1) * w, "");
			else if (r == 9)
				len += (size_t)snprintf(text + len, sizeof text - len, "lazy");
			if (i + 1 < n || test_rand(&st) % 2)
				len += (size_t)snprintf(text + len, sizeof text - len, "%s", b);
		}
		const uint32_t ncp = (uint32_t)brs_utf8_count(text, len);
		uint32_t a = (uint32_t)(test_rand(&st) % (ncp + 1)), z = (uint32_t)(test_rand(&st) % (ncp + 1));
		if (a > z) {
			const uint32_t t = a;
			a				 = z;
			z				 = t;
		}
		if (test_rand(&st) % 3)
			z = a;
		const bool down = test_rand(&st) % 2;
		struct brs_md_edit_t ed;
		ins.len = 0;
		int rc	= brs_md_move_item(text, len, a, z, down, &ed, &ins);
		if (rc == BRS_DONE || (rc == BRS_OK && !ed.del && !ins.len))
			continue;
		// a selection across lines may take items further out than the one it ends up in
		const size_t ba = brs_utf8_offset(text, len, a), bz = brs_utf8_offset(text, len, z);
		if (rc == BRS_OK && (memchr(text + ba, '\n', bz - ba) || memchr(text + ba, '\r', bz - ba)))
			continue;
		size_t l1 = 0, l2 = 0;
		const char *out = rc == BRS_OK ? apply(text, len, &ed, &ins, &l1) : NULL;
		if (out) {
			memcpy(once, out, l1);
			ins.len = 0;
			rc		= brs_md_move_item(once, l1, ed.sel_start, ed.sel_end, !down, &ed, &ins);
		}
		const char *back = rc == BRS_OK ? apply(once, l1, &ed, &ins, &l2) : NULL;
		moved++;
		if (!back || l2 != len || memcmp(back, text, len)) {
			fprintf(stderr, "  seed %llu, iteration %d: %s [%u, %u) of \"%.*s\" -> \"%.*s\" -> \"%.*s\"\n", (unsigned long long)seed, iter,
					down ? "down" : "up", a, z, (int)len, text, out ? (int)l1 : 0, out ? once : "", back ? (int)l2 : 0, back ? back : "");
			CHECK(0);
			break;
		}
	}
	CHECK(moved > 500);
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
	CHECK_OK(brs_md_toggle((char *)text.data, text.len, 0, ncp, BRS_MD_FORMAT_TITLE, &ed, &ins));
	const double t5 = now_ms();
	CHECK_OK(brs_md_move_item((char *)text.data, text.len, ncp / 2, ncp / 2, false, &ed, &ins));
	const double t6 = now_ms();
	CHECK_OK(brs_buf_append(&text, "| a | b |\n|---|---|\n| 1 | 2 |", 29));
	CHECK_OK(brs_md_table((char *)text.data, text.len, ncp + 28, ncp + 28, BRS_MD_TABLE_NEXT_CELL, &ed, &ins));
	const double t7 = now_ms();
	fprintf(stderr,
			"  %zu bytes: newline %.2f ms, indent all %.2f ms, quote all %.2f ms, bold all %.2f ms, title all %.2f ms, move %.2f ms, "
			"table %.2f ms\n",
			text.len, t1 - t0, t2 - t1, t3 - t2, t4 - t3, t5 - t4, t6 - t5, t7 - t6);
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
	RUN(test_set_heading);
	RUN(test_set_body);
	RUN(test_code_block);
	RUN(test_line_break);
	RUN(test_move_item);
	RUN(test_insert_rule);
	RUN(test_insert_table);
	RUN(test_link);
	RUN(test_table_navigate);
	RUN(test_table_rows_columns);
	RUN(test_table_select);
	RUN(test_table_align);
	RUN(test_table_containers);
	RUN(test_table_outside);
	RUN(test_errors);
	RUN(test_fuzz);
	RUN(test_fuzz_twice);
	RUN(test_fuzz_move);
	RUN(test_fuzz_table);
	RUN(test_perf);
	return test_summary();
}
