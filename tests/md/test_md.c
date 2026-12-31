#include <stdlib.h>
#include <time.h>

#include "md/md.h"
#include "test.h"
#include "util/utf8.h"

static double now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

static brs_md_t *M;
static const char *T; // the text of the last parse
static size_t TLEN;

static const char *const KIND[] = {"?", "HEADING", "MARKER", "EMPHASIS", "STRONG", "STRIKE", "CODE", "CODE_BLOCK", "LINK", "URL", "IMAGE",
		"QUOTE", "LIST_MARKER", "TASK", "TASK_DONE", "TABLE", "TABLE_HEADER", "TABLE_DELIM", "TABLE_CELL", "THEMATIC_BREAK", "TAG", "HTML"};

// print the spans of the last parse (for a failing test)
static void dump(void) {
	size_t n;
	const struct brs_md_span_t *s = brs_md_spans(M, &n);
	for (size_t i = 0; i < n; i++) {
		const size_t a = brs_utf8_offset(T, TLEN, s[i].start), b = brs_utf8_offset(T, TLEN, s[i].end);
		fprintf(stderr, "    %-14s [%u,%u) %u \"%.*s\"\n", s[i].kind < BRS_ARRAY_SIZE(KIND) ? KIND[s[i].kind] : "??", s[i].start, s[i].end,
				s[i].level, (int)(b - a), T + a);
	}
}

// what is wrong with the results of the last parse, NULL if nothing: spans in bounds, sorted,
// nested; tasks on a box; title, plain text, tags and blobs well-formed
static const char *invariants(void) {
	const uint32_t ncp = (uint32_t)brs_utf8_count(T, TLEN);
	size_t n;
	const struct brs_md_span_t *s = brs_md_spans(M, &n);
	uint32_t stack[512];
	uint16_t kinds[512];
	size_t depth = 0;
	for (size_t i = 0; i < n; i++) {
		if (s[i].start >= s[i].end || s[i].end > ncp)
			return "span out of bounds or empty";
		if (s[i].kind < BRS_MD_HEADING || s[i].kind > BRS_MD_HTML)
			return "bad kind";
		if (i && (s[i].start < s[i - 1].start || (s[i].start == s[i - 1].start && s[i].end > s[i - 1].end)))
			return "spans not sorted";
		while (depth && stack[depth - 1] <= s[i].start)
			depth--;
		if (depth && s[i].end > stack[depth - 1])
			return "spans overlap";
		// no tag in code, URLs or HTML; a tag starts with '#'
		if (s[i].kind == BRS_MD_TAG) {
			if (T[brs_utf8_offset(T, TLEN, s[i].start)] != '#')
				return "tag without #";
			for (size_t k = 0; k < depth; k++)
				if (kinds[k] == BRS_MD_CODE || kinds[k] == BRS_MD_CODE_BLOCK || kinds[k] == BRS_MD_URL || kinds[k] == BRS_MD_HTML)
					return "tag in code, URL or HTML";
		}
		if (depth < BRS_ARRAY_SIZE(stack)) {
			kinds[depth]   = s[i].kind;
			stack[depth++] = s[i].end;
		}
	}
	const struct brs_md_task_t *t = brs_md_tasks(M, &n);
	for (size_t i = 0; i < n; i++) {
		if (t[i].pos == 0 || t[i].pos + 1 >= ncp || (i && t[i].pos <= t[i - 1].pos))
			return "task out of bounds or order";
		const size_t b = brs_utf8_offset(T, TLEN, t[i].pos);
		if (T[b - 1] != '[' || T[b + 1] != ']' || !strchr(" \txX", T[b]) || t[i].checked != (T[b] == 'x' || T[b] == 'X'))
			return "task not on a box";
	}
	static brs_buf_t out;
	out.len = 0;
	if (brs_md_title(M, &out) < 0 || !brs_utf8_valid((char *)out.data, out.len) || brs_utf8_count((char *)out.data, out.len) > 200)
		return "bad title";
	if (out.len && (out.data[0] == ' ' || out.data[out.len - 1] == ' ' || memchr(out.data, '\n', out.len)))
		return "title not trimmed";
	out.len = 0;
	if (brs_md_plain(M, &out) < 0 || !brs_utf8_valid((char *)out.data, out.len) || memchr(out.data, '\n', out.len) ||
			memchr(out.data, '\r', out.len))
		return "bad plain text";
	out.len = 0;
	if (brs_md_tags(M, &out, &n) < 0)
		return "tags failed";
	size_t k = 0;
	for (size_t i = 0; i < out.len; k++) {
		const size_t l = strlen((char *)out.data + i);
		if (l == 0 || !brs_utf8_valid((char *)out.data + i, l) || memchr(out.data + i, '#', l) || out.data[i + l - 1] == '/' ||
				out.data[i + l - 1] == '-')
			return "bad tag";
		i += l + 1;
	}
	if (k != n)
		return "tag count";
	out.len = 0;
	if (brs_md_blobs(M, &out, &n) < 0 || out.len != n * 33)
		return "bad blobs";
	for (size_t i = 0; i < out.len; i++)
		if (i % 33 == 32 ? out.data[i] != 0 : !strchr("0123456789abcdef", out.data[i]) || !out.data[i])
			return "blob not lowercase hex";
	for (size_t i = 0; i < n; i++)
		for (size_t j = 0; j < i; j++)
			if (!memcmp(out.data + 33 * i, out.data + 33 * j, 32))
				return "duplicate blob";
	// every attachment link is in bounds, in order, starts with its syntax and names a blob of brs_md_blobs()
	const struct brs_md_blob_ref_t *r = brs_md_blob_refs(M, &k);
	for (size_t i = 0; i < k; i++) {
		if (r[i].start >= r[i].end || r[i].end > ncp)
			return "blob ref out of bounds";
		if (i && (r[i].start < r[i - 1].start || (r[i].start == r[i - 1].start && r[i].end > r[i - 1].end)))
			return "blob refs not sorted";
		const char c = T[brs_utf8_offset(T, TLEN, r[i].start)];
		if (r[i].image ? c != '!' : c != '[' && c != '<')
			return "blob ref not on a link";
		if (strlen(r[i].id) != 32 || strspn(r[i].id, "0123456789abcdef") != 32)
			return "blob ref id not lowercase hex";
		bool found = false;
		for (size_t j = 0; j < n && !found; j++)
			found = !memcmp(out.data + 33 * j, r[i].id, 32);
		if (!found)
			return "blob ref not in blobs";
	}
	return NULL;
}

static int parse_len(const char *s, size_t len) {
	T				= s;
	TLEN			= len;
	const int rc	= brs_md_parse(M, s, len);
	const char *bad = rc < 0 ? NULL : invariants();
	if (bad) {
		fprintf(stderr, "  invariant: %s\n  text: \"%.*s\"\n", bad, (int)len, s);
		dump();
		return -100;
	}
	return rc;
}

static int parse(const char *s) { return parse_len(s, strlen(s)); }

// a span of kind over the nth occurrence of needle in the text (level < 0: any level)
static bool has(int kind, const char *needle, int nth, int level) {
	const char *p = T;
	for (int i = 0;; i++) {
		p = strstr(p, needle);
		if (!p)
			return false;
		if (i == nth)
			break;
		p++;
	}
	const uint32_t a = (uint32_t)brs_utf8_count(T, (size_t)(p - T)), b = a + (uint32_t)brs_utf8_count(needle, strlen(needle));
	size_t n;
	const struct brs_md_span_t *s = brs_md_spans(M, &n);
	for (size_t i = 0; i < n; i++)
		if (s[i].kind == kind && s[i].start == a && s[i].end == b && (level < 0 || s[i].level == level))
			return true;
	return false;
}

static size_t count(int kind) {
	size_t n, k = 0;
	const struct brs_md_span_t *s = brs_md_spans(M, &n);
	for (size_t i = 0; i < n; i++)
		k += s[i].kind == kind;
	return k;
}

// the tags of the last parse as "a,b,c"
static const char *tags(void) {
	static brs_buf_t out;
	static char str[4096];
	size_t n;
	out.len = 0;
	if (brs_md_tags(M, &out, &n) < 0)
		return "(error)";
	size_t k = 0;
	for (size_t i = 0; i < out.len && k + 1 < sizeof str; i++)
		str[k++] = out.data[i] ? (char)out.data[i] : ',';
	if (k)
		k--; // the last separator
	str[k] = 0;
	return str;
}

static const char *title(void) {
	static brs_buf_t out;
	out.len = 0;
	if (brs_md_title(M, &out) < 0)
		return "(error)";
	return (const char *)out.data;
}

static const char *plain(void) {
	static brs_buf_t out;
	out.len = 0;
	if (brs_md_plain(M, &out) < 0)
		return "(error)";
	return (const char *)out.data;
}

static const char *blobs(void) {
	static brs_buf_t out;
	static char str[4096];
	size_t n;
	out.len = 0;
	if (brs_md_blobs(M, &out, &n) < 0)
		return "(error)";
	size_t k = 0;
	for (size_t i = 0; i < out.len && k + 1 < sizeof str; i++)
		str[k++] = out.data[i] ? (char)out.data[i] : ',';
	if (k)
		k--;
	str[k] = 0;
	return str;
}

// the attachment links of the last parse: "start-end id" with i for an image, comma-separated, the
// id shortened to its first 4 hex digits
static const char *refs(void) {
	static char str[4096];
	size_t n, k = 0;
	const struct brs_md_blob_ref_t *r = brs_md_blob_refs(M, &n);
	str[0]							  = 0;
	for (size_t i = 0; i < n && k + 64 < sizeof str; i++)
		k += (size_t)snprintf(str + k, sizeof str - k, "%s%u-%u %.4s%s", i ? "," : "", r[i].start, r[i].end, r[i].id,
				r[i].image ? " i" : "");
	return str;
}

#define HAS(kind, needle) CHECK(has(kind, needle, 0, -1) || (dump(), 0))
#define HAS_N(kind, needle, nth) CHECK(has(kind, needle, nth, -1) || (dump(), 0))
#define HAS_L(kind, needle, level) CHECK(has(kind, needle, 0, level) || (dump(), 0))
#define HASNT(kind, needle) CHECK(!has(kind, needle, 0, -1) || (dump(), 0))


/* =========================================================
 * basics
 * ========================================================= */

TEST(test_empty) {
	CHECK_OK(parse(""));
	size_t n;
	brs_md_spans(M, &n);
	CHECK_EQ_INT(n, 0);
	brs_md_tasks(M, &n);
	CHECK_EQ_INT(n, 0);
	CHECK_EQ_STR(title(), "");
	CHECK_EQ_STR(plain(), "");
	CHECK_EQ_STR(tags(), "");
	CHECK_EQ_STR(blobs(), "");
	CHECK_OK(brs_md_parse(M, NULL, 0));
	CHECK_OK(parse("\n\n  \r\n\t\n"));
	CHECK_EQ_STR(title(), "");
	CHECK_EQ_STR(plain(), "");
}

TEST(test_invalid) {
	CHECK_OK(parse("# title #tag"));
	CHECK_EQ_INT(brs_md_parse(M, "a\xff #b", 6), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_parse(M, "\xd0", 1), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_md_parse(M, NULL, 3), BRS_ERR_INVALID);
	// a failed parse leaves no results of the previous one
	size_t n;
	brs_md_spans(M, &n);
	CHECK_EQ_INT(n, 0);
	CHECK_EQ_STR(title(), "");
	CHECK_EQ_STR(tags(), "");
}

TEST(test_reparse) {
	CHECK_OK(parse("# One #a\n\n- [x] t ![](blob:0123456789abcdef0123456789abcdef)\n"));
	CHECK_EQ_STR(tags(), "a");
	CHECK_EQ_STR(blobs(), "0123456789abcdef0123456789abcdef");
	CHECK_OK(parse("plain"));
	size_t n;
	brs_md_tasks(M, &n);
	CHECK_EQ_INT(n, 0);
	CHECK_EQ_INT(count(BRS_MD_HEADING), 0);
	CHECK_EQ_STR(tags(), "");
	CHECK_EQ_STR(blobs(), "");
	CHECK_EQ_STR(title(), "plain");
	// the outputs append
	brs_buf_t out = BRS_BUF_INIT;
	CHECK_OK(brs_buf_append(&out, "x:", 2));
	CHECK_OK(brs_md_title(M, &out));
	CHECK_EQ_MEM(out.data, out.len, "x:plain");
	brs_buf_free(&out);
}


/* =========================================================
 * block constructs
 * ========================================================= */

TEST(test_atx_headings) {
	CHECK_OK(parse("# One\n## Two\n### Three\n#### Four\n##### Five\n###### Six\n####### seven\n"));
	HAS_L(BRS_MD_HEADING, "# One", 1);
	HAS_L(BRS_MD_HEADING, "## Two", 2);
	HAS_L(BRS_MD_HEADING, "### Three", 3);
	HAS_L(BRS_MD_HEADING, "#### Four", 4);
	HAS_L(BRS_MD_HEADING, "##### Five", 5);
	HAS_L(BRS_MD_HEADING, "###### Six", 6);
	CHECK_EQ_INT(count(BRS_MD_HEADING), 6);
	HAS(BRS_MD_MARKER, "######");
	// the closing sequence is a marker, not part of the title
	CHECK_OK(parse("# Title ##  \ntext"));
	HAS_L(BRS_MD_HEADING, "# Title ##", 1);
	HAS_N(BRS_MD_MARKER, "##", 0);
	CHECK_EQ_STR(title(), "Title");
	CHECK_OK(parse("# Title#\n"));
	CHECK_EQ_STR(title(), "Title#");
	CHECK_OK(parse("# Title \\#"));
	CHECK_EQ_STR(title(), "Title #");
	// the whole text one heading without a line break (the block grammar alone makes it an error)
	CHECK_OK(parse("# Gone"));
	HAS_L(BRS_MD_HEADING, "# Gone", 1);
	HAS(BRS_MD_MARKER, "#");
	CHECK_EQ_STR(title(), "Gone");
	CHECK_OK(parse("## Sub *x*"));
	HAS_L(BRS_MD_HEADING, "## Sub *x*", 2);
	HAS(BRS_MD_EMPHASIS, "*x*");
	CHECK_EQ_STR(title(), "Sub x");
	CHECK_OK(parse("#"));
	HAS_L(BRS_MD_HEADING, "#", 1);
	CHECK_EQ_STR(title(), "");
	CHECK_OK(parse("```\ncode"));
	CHECK_EQ_STR(title(), "code");
	CHECK_OK(parse("#\n"));
	HAS_L(BRS_MD_HEADING, "#", 1);
	CHECK_OK(parse("# #\n"));
	CHECK_EQ_INT(count(BRS_MD_HEADING), 1);
	CHECK_EQ_STR(title(), "");
	// no space: a tag, not a heading
	CHECK_OK(parse("#tag\n"));
	CHECK_EQ_INT(count(BRS_MD_HEADING), 0);
	HAS(BRS_MD_TAG, "#tag");
	// emphasis inside a heading
	CHECK_OK(parse("## A *b* #c\n"));
	HAS_L(BRS_MD_HEADING, "## A *b* #c", 2);
	HAS(BRS_MD_EMPHASIS, "*b*");
	HAS(BRS_MD_TAG, "#c");
}

TEST(test_setext_headings) {
	CHECK_OK(parse("Title\n=====\n\nSub *x*\n---\n\ntext\n"));
	HAS_L(BRS_MD_HEADING, "Title\n=====", 1);
	HAS_L(BRS_MD_HEADING, "Sub *x*\n---", 2);
	HAS(BRS_MD_MARKER, "=====");
	HAS(BRS_MD_MARKER, "---");
	HAS(BRS_MD_EMPHASIS, "*x*");
	CHECK_EQ_INT(count(BRS_MD_THEMATIC_BREAK), 0);
	CHECK_EQ_STR(title(), "Title");
	// two lines of heading
	CHECK_OK(parse("one\ntwo\n===\n"));
	HAS_L(BRS_MD_HEADING, "one\ntwo\n===", 1);
	CHECK_EQ_STR(title(), "one");
}

TEST(test_code_blocks) {
	CHECK_OK(parse("text\n\n```c info\nint x; #not-a-tag\n**no**\n```\n\nafter #yes\n"));
	HAS(BRS_MD_CODE_BLOCK, "```c info\nint x; #not-a-tag\n**no**\n```");
	HAS(BRS_MD_MARKER, "```c info");
	HAS_N(BRS_MD_MARKER, "```", 1);
	CHECK_EQ_INT(count(BRS_MD_STRONG), 0);
	CHECK_EQ_STR(tags(), "yes");
	CHECK_EQ_STR(plain(), "text int x; #not-a-tag **no** after #yes");
	// tildes, unclosed fence runs to the end
	CHECK_OK(parse("~~~\n#a\n~~~\n```\n#b\n"));
	HAS(BRS_MD_CODE_BLOCK, "~~~\n#a\n~~~");
	HAS(BRS_MD_CODE_BLOCK, "```\n#b");
	CHECK_EQ_STR(tags(), "");
	// indented
	CHECK_OK(parse("para\n\n    code #no\n    more\n\nend"));
	HAS(BRS_MD_CODE_BLOCK, "    code #no\n    more");
	CHECK_EQ_STR(tags(), "");
	CHECK_EQ_STR(plain(), "para code #no more end");
	// the title skips the fence line
	CHECK_OK(parse("```sh\nmake all\n```\n"));
	CHECK_EQ_STR(title(), "make all");
}

TEST(test_quotes) {
	CHECK_OK(parse("> quote #q\n> line *two*\n\nafter\n"));
	HAS(BRS_MD_QUOTE, "> quote #q\n> line *two*");
	HAS_N(BRS_MD_MARKER, ">", 0);
	HAS_N(BRS_MD_MARKER, ">", 1);
	HAS(BRS_MD_EMPHASIS, "*two*");
	HAS(BRS_MD_TAG, "#q");
	CHECK_EQ_STR(title(), "quote #q");
	CHECK_EQ_STR(plain(), "quote #q line two after");
	// nested, and a list in a quote
	CHECK_OK(parse("> a\n> > b\n> > c\n> - d\n>   e\n"));
	CHECK_EQ_INT(count(BRS_MD_QUOTE), 2);
	HAS(BRS_MD_QUOTE, "> a\n> > b\n> > c\n> - d\n>   e");
	HAS(BRS_MD_QUOTE, "> b\n> > c");
	CHECK_EQ_INT(count(BRS_MD_MARKER), 8); // 7 '>' and the '-'
	HAS(BRS_MD_LIST_MARKER, "-");
	// lazy continuation
	CHECK_OK(parse("> a\nb\n\nc"));
	HAS(BRS_MD_QUOTE, "> a\nb");
	// a tag right after the marker
	CHECK_OK(parse(">#tag"));
	CHECK_EQ_STR(tags(), "tag");
}

TEST(test_lists) {
	CHECK_OK(parse("- a\n- b\n  - c\n    1. d\n    2. e\n* f\n+ g\n3) h\n"));
	HAS_N(BRS_MD_LIST_MARKER, "-", 0);
	HAS_N(BRS_MD_LIST_MARKER, "-", 1);
	HAS_N(BRS_MD_LIST_MARKER, "-", 2);
	HAS(BRS_MD_LIST_MARKER, "1.");
	HAS(BRS_MD_LIST_MARKER, "2.");
	HAS(BRS_MD_LIST_MARKER, "*");
	HAS(BRS_MD_LIST_MARKER, "+");
	HAS(BRS_MD_LIST_MARKER, "3)");
	CHECK_EQ_INT(count(BRS_MD_LIST_MARKER), 8);
	HAS(BRS_MD_MARKER, "3)");
	CHECK_EQ_STR(title(), "a");
	CHECK_EQ_STR(plain(), "a b c d e f g h");
	// tab after the marker
	CHECK_OK(parse("-\tx\n"));
	HAS(BRS_MD_LIST_MARKER, "-");
	CHECK_EQ_STR(title(), "x");
}

TEST(test_tasks) {
	const char *s = "Список 😀\n\n- [ ] купити хліб\n- [x] **зроблено** #дім\n  - [X] вкладене\n  - [ ] ні\n* [ ] зірка\n\n[ ] не задача\n";
	CHECK_OK(parse(s));
	size_t n;
	const struct brs_md_task_t *t = brs_md_tasks(M, &n);
	CHECK_EQ_INT(n, 4 + 1);
	// "Список 😀\n\n- [" is 13 code points
	CHECK_EQ_INT(t[0].pos, 13);
	CHECK(!t[0].checked);
	CHECK(t[1].checked);
	CHECK(t[2].checked);
	CHECK(!t[3].checked);
	CHECK(!t[4].checked);
	HAS_L(BRS_MD_TASK, "[ ]", 0);
	HAS_L(BRS_MD_TASK, "[x]", 1);
	HAS_L(BRS_MD_TASK, "[X]", 1);
	HAS(BRS_MD_TASK_DONE, "**зроблено** #дім");
	HAS(BRS_MD_TASK_DONE, "вкладене");
	CHECK_EQ_INT(count(BRS_MD_TASK_DONE), 2);
	CHECK_EQ_INT(count(BRS_MD_TASK), 5);
	HAS(BRS_MD_STRONG, "**зроблено**");
	HAS(BRS_MD_TAG, "#дім");
	CHECK_EQ_STR(plain(), "Список 😀 купити хліб зроблено #дім вкладене ні зірка [ ] не задача");
	// toggling: one code point at pos
	const size_t b = brs_utf8_offset(s, strlen(s), t[0].pos);
	CHECK(s[b] == ' ' && s[b - 1] == '[');
	// an item with an empty box is a task while it is typed
	CHECK_OK(parse("- [ ]\n- [x] \n- [ ] a\n"));
	t = brs_md_tasks(M, &n);
	CHECK_EQ_INT(n, 3);
	CHECK(!t[0].checked);
	CHECK(t[1].checked);
	CHECK_EQ_INT(count(BRS_MD_LINK), 0);
	CHECK_EQ_INT(count(BRS_MD_TASK_DONE), 0);
	// a tab in the box
	CHECK_OK(parse("- [\t] tab\n"));
	t = brs_md_tasks(M, &n);
	CHECK_EQ_INT(n, 1);
	CHECK_EQ_INT(t[0].pos, 3);
}

TEST(test_tables) {
	CHECK_OK(parse("| Хто | Що #ui |\n|---|:-:|\n| *a* | `b|` |\n| c || e |\nx|y\n\nafter\n"));
	HAS(BRS_MD_TABLE, "| Хто | Що #ui |\n|---|:-:|\n| *a* | `b|` |\n| c || e |\nx|y");
	HAS(BRS_MD_TABLE_HEADER, "| Хто | Що #ui |");
	HAS(BRS_MD_TABLE_DELIM, "|---|:-:|");
	HAS(BRS_MD_MARKER, "|---|:-:|");
	HAS_L(BRS_MD_TABLE_CELL, "Хто", 0);
	HAS_L(BRS_MD_TABLE_CELL, "Що #ui", 1);
	HAS_L(BRS_MD_TABLE_CELL, "*a*", 0);
	HAS(BRS_MD_EMPHASIS, "*a*");
	HAS_L(BRS_MD_TABLE_CELL, "c", 0);
	HAS_L(BRS_MD_TABLE_CELL, "e", 2);
	HAS_L(BRS_MD_TABLE_CELL, "x", 0);
	HAS_L(BRS_MD_TABLE_CELL, "y", 1);
	HAS(BRS_MD_TAG, "#ui");
	CHECK_EQ_STR(title(), "Хто Що #ui");
	// a pipe in a code span still ends the cell (GFM): "`b" and "`" are text
	HAS_L(BRS_MD_TABLE_CELL, "`b", 1);
	CHECK(has(BRS_MD_TABLE_CELL, "`", 1, 2) || (dump(), 0));
	CHECK_EQ_STR(plain(), "Хто Що #ui a `b ` c e x y after");
	// rows of empty cells are rows: a delimiter cell needs a '-' (third_party patch), else the
	// row above one would start a new table
	CHECK_OK(parse("| a | b |\n| --- | --- |\n|   | c |\n|   |   |\n"));
	HAS(BRS_MD_TABLE, "| a | b |\n| --- | --- |\n|   | c |\n|   |   |");
	CHECK_EQ_INT(count(BRS_MD_TABLE), 1);
	CHECK_EQ_INT(count(BRS_MD_TABLE_HEADER), 1);
	HAS_L(BRS_MD_TABLE_CELL, "c", 1);
	CHECK_OK(parse("a|b\n|  |  |\n"));
	CHECK_EQ_INT(count(BRS_MD_TABLE), 0);
	// a cell may start with a tag
	CHECK_OK(parse("a|b\n-|-\n#t|#u\n"));
	CHECK_EQ_STR(tags(), "t,u");
}

TEST(test_thematic_breaks) {
	CHECK_OK(parse("a\n\n---\n\n***\n\n_ _ _\n\nb\n"));
	CHECK_EQ_INT(count(BRS_MD_THEMATIC_BREAK), 3);
	HAS(BRS_MD_THEMATIC_BREAK, "---");
	HAS(BRS_MD_MARKER, "***");
	HAS(BRS_MD_THEMATIC_BREAK, "_ _ _");
	CHECK_EQ_STR(plain(), "a b");
	CHECK_OK(parse("***\n\n  Title  \n"));
	CHECK_EQ_STR(title(), "Title");
}

TEST(test_front_matter) {
	CHECK_OK(parse("---\ntitle: x #no\n---\n\nText #yes\n"));
	HAS(BRS_MD_CODE_BLOCK, "---\ntitle: x #no\n---");
	HAS_N(BRS_MD_MARKER, "---", 0);
	HAS_N(BRS_MD_MARKER, "---", 1);
	CHECK_EQ_STR(tags(), "yes");
	CHECK_EQ_STR(title(), "title: x #no");
}

TEST(test_html) {
	CHECK_OK(parse("a <b>bold</b> <!-- #c --> <span class=\"#d\">x</span> #e\n\n<div>\n#f\n</div>\n"));
	HAS(BRS_MD_HTML, "<b>");
	HAS(BRS_MD_HTML, "</b>");
	HAS(BRS_MD_HTML, "<!-- #c -->");
	HAS(BRS_MD_HTML, "<span class=\"#d\">");
	HAS(BRS_MD_HTML, "<div>\n#f\n</div>");
	CHECK_EQ_STR(tags(), "e");
	CHECK_EQ_STR(plain(), "a bold x #e <div> #f </div>");
}


/* =========================================================
 * inline constructs
 * ========================================================= */

TEST(test_emphasis) {
	CHECK_OK(parse("*a* _b_ **c** __d__ ~~e~~ ~f~ ***g*** **h *i* j** ~~k **l**~~"));
	HAS(BRS_MD_EMPHASIS, "*a*");
	HAS(BRS_MD_EMPHASIS, "_b_");
	HAS(BRS_MD_STRONG, "**c**");
	HAS(BRS_MD_STRONG, "__d__");
	HAS(BRS_MD_STRIKE, "~~e~~");
	HAS(BRS_MD_STRIKE, "~f~");
	HAS(BRS_MD_STRONG, "**h *i* j**");
	HAS(BRS_MD_EMPHASIS, "*i*");
	HAS(BRS_MD_STRIKE, "~~k **l**~~");
	HAS(BRS_MD_STRONG, "**l**");
	// "~~" is one strikethrough and one marker each side, "**" one marker
	CHECK_EQ_INT(count(BRS_MD_STRIKE), 3);
	HAS(BRS_MD_MARKER, "~~");
	HAS(BRS_MD_MARKER, "**");
	CHECK(count(BRS_MD_EMPHASIS) + count(BRS_MD_STRONG) >= 7);
	CHECK_EQ_STR(plain(), "a b c d e f g h i j k l");
	// intraword underscores are no emphasis (intraword stars are)
	CHECK_OK(parse("snake_case_name and 2*3*4"));
	CHECK_EQ_INT(count(BRS_MD_EMPHASIS), 1);
	HAS(BRS_MD_EMPHASIS, "*3*");
	// across a line break
	CHECK_OK(parse("*one\ntwo*"));
	HAS(BRS_MD_EMPHASIS, "*one\ntwo*");
	CHECK_EQ_STR(plain(), "one two");
}

TEST(test_inline_code) {
	CHECK_OK(parse("x `code #nottag *no*` and ``a ` b`` #yes"));
	HAS(BRS_MD_CODE, "`code #nottag *no*`");
	HAS(BRS_MD_CODE, "``a ` b``");
	HAS(BRS_MD_MARKER, "``");
	CHECK_EQ_INT(count(BRS_MD_EMPHASIS), 0);
	CHECK_EQ_STR(tags(), "yes");
	CHECK_EQ_STR(plain(), "x code #nottag *no* and a ` b #yes");
}

TEST(test_links) {
	CHECK_OK(parse("See [the *docs*](https://ex.com/p#anchor \"Title\") and [#x](#anchor) (#tag) [empty]()"));
	HAS(BRS_MD_LINK, "the *docs*");
	HAS(BRS_MD_EMPHASIS, "*docs*");
	HAS(BRS_MD_URL, "https://ex.com/p#anchor");
	HAS_N(BRS_MD_URL, "#anchor", 1);
	HAS(BRS_MD_LINK, "#x");
	HAS_N(BRS_MD_MARKER, "[", 0);
	HAS(BRS_MD_MARKER, "](");
	HAS(BRS_MD_MARKER, "\"Title\")");
	CHECK_EQ_STR(tags(), "tag");
	CHECK_EQ_STR(plain(), "See the docs and #x (#tag) empty");
	// reference links: only defined labels are links
	CHECK_OK(parse("[a] [b][Ref  One] [ref one][] [undefined] [x][nope]\n\n[ref one]: https://r.ex\n[A]: <https://a.ex> 'T'\n"));
	HAS(BRS_MD_LINK, "a");
	HAS(BRS_MD_LINK, "b");
	HAS(BRS_MD_MARKER, "][Ref  One]");
	HAS(BRS_MD_LINK, "ref one");
	HAS(BRS_MD_MARKER, "][]");
	HASNT(BRS_MD_LINK, "undefined");
	HASNT(BRS_MD_LINK, "x");
	HAS(BRS_MD_URL, "https://r.ex");
	HAS(BRS_MD_URL, "<https://a.ex>");
	HAS(BRS_MD_MARKER, "[ref one]:");
	CHECK_EQ_STR(tags(), "");
	CHECK_EQ_STR(plain(), "a b ref one [undefined] [x][nope]");
}

TEST(test_autolinks) {
	CHECK_OK(parse("<https://ex.com/#a> <me@ex.com> https://bare.ex/x#frag, www.ex.org. http://ex.com/a_(b)_c) #t"));
	HAS(BRS_MD_LINK, "https://ex.com/#a");
	HAS(BRS_MD_MARKER, "<");
	HAS(BRS_MD_LINK, "me@ex.com");
	HAS(BRS_MD_URL, "https://bare.ex/x#frag");
	HAS(BRS_MD_URL, "www.ex.org");
	HAS(BRS_MD_URL, "http://ex.com/a_(b)_c");
	CHECK_EQ_STR(tags(), "t");
	CHECK_EQ_STR(plain(), "https://ex.com/#a me@ex.com https://bare.ex/x#frag, www.ex.org. http://ex.com/a_(b)_c) #t");
	// a URL after white space only; a tag never starts inside one
	CHECK_OK(parse("xhttp://a.b (https://c.d/#e) *http://f.g* https://h.i/ #j"));
	HASNT(BRS_MD_URL, "http://a.b");
	HAS(BRS_MD_URL, "https://c.d/#e");
	HAS(BRS_MD_URL, "http://f.g");
	CHECK_EQ_STR(tags(), "j");
}

TEST(test_images_and_blobs) {
	CHECK_OK(parse("![Фото](blob:0123456789ABCDEF0123456789abcdef) [файл](blob:ffffffffffffffffffffffffffffffff \"t\")\n"
				   "![again](blob:0123456789abcdef0123456789ABCDEF) ![bad](blob:0123) ![bad](blob:0123456789abcdef0123456789abcdeg)\n"
				   "<blob:00000000000000000000000000000000> `![x](blob:11111111111111111111111111111111)` ![r][img]\n\n"
				   "[img]: <blob:22222222222222222222222222222222>\n"));
	HAS(BRS_MD_IMAGE, "![Фото](blob:0123456789ABCDEF0123456789abcdef)");
	HAS(BRS_MD_URL, "blob:0123456789ABCDEF0123456789abcdef");
	HAS(BRS_MD_MARKER, "![");
	HAS(BRS_MD_LINK, "файл");
	HAS(BRS_MD_IMAGE, "![r][img]");
	CHECK_EQ_STR(blobs(), "0123456789abcdef0123456789abcdef,ffffffffffffffffffffffffffffffff,00000000000000000000000000000000,"
						  "22222222222222222222222222222222");
	CHECK_EQ_STR(title(), "Фото файл");
	CHECK_EQ_STR(plain(), "Фото файл again bad bad blob:00000000000000000000000000000000 ![x](blob:11111111111111111111111111111111) r");
}

TEST(test_blob_refs) {
	// positions in code points: Cyrillic and an emoji before the links
	CHECK_OK(parse("Фото 🙂 ![кіт](blob:0123456789ABCDEF0123456789abcdef) і [звіт.pdf](<blob:ffffffffffffffffffffffffffffffff> \"t\")\n"
				   "<blob:00000000000000000000000000000000> [ref][d] ![r][img] [img] [no][nope]\n"
				   "`![x](blob:11111111111111111111111111111111)` ![bad](blob:0123) [web](https://a.b)\n\n"
				   "[img]: blob:22222222222222222222222222222222\n[d]: <blob:33333333333333333333333333333333>\n"
				   "[IMG]: blob:44444444444444444444444444444444\n"));
	CHECK_EQ_STR(refs(), "7-52 0123 i,55-110 ffff,111-150 0000,151-159 3333,160-169 2222 i,170-175 2222");
	// attachments side by side are words of their own in the plain text; other links are not
	CHECK_OK(parse("![a.png](blob:0123456789abcdef0123456789abcdef)![b.png](blob:0123456789abcdef0123456789abcdef)"
				   "[c.txt](blob:ffffffffffffffffffffffffffffffff). [x](https://a.b)[y](https://a.b)"));
	CHECK_EQ_STR(plain(), "a.png b.png c.txt. xy");
	// an image inside a link: both, the outer first
	CHECK_OK(parse("[![a](blob:0123456789abcdef0123456789abcdef)](blob:ffffffffffffffffffffffffffffffff)"));
	CHECK_EQ_STR(refs(), "0-84 ffff,1-44 0123 i");
	// a definition alone is no link to draw; CRLF counts as two code points
	CHECK_OK(parse("[a]: blob:0123456789abcdef0123456789abcdef\r\n\r\n![x][a]"));
	CHECK_EQ_STR(refs(), "46-53 0123 i");
	CHECK_EQ_STR(blobs(), "0123456789abcdef0123456789abcdef");
	CHECK_OK(parse("> - [ ] ![скан](blob:0123456789abcdef0123456789abcdef)\n> | a | ![b](blob:ffffffffffffffffffffffffffffffff) |\n"));
	CHECK_EQ_STR(refs(), "8-54 0123 i,63-106 ffff i");
	CHECK_OK(parse(""));
	CHECK_EQ_STR(refs(), "");
}

TEST(test_escapes) {
	CHECK_OK(parse("\\*not\\* \\#not a\\\nb"));
	CHECK_EQ_INT(count(BRS_MD_EMPHASIS), 0);
	CHECK_EQ_INT(count(BRS_MD_MARKER), 4);
	CHECK_EQ_STR(tags(), "");
	CHECK_EQ_STR(plain(), "*not* #not a b");
}


/* =========================================================
 * tags
 * ========================================================= */

TEST(test_tags) {
	struct {
		const char *text;
		const char *tags;
	} cases[] = {
			{"#tag",																			"tag"				  },
			{"#тег і #Тег_2 #über #日本",													   "тег,Тег_2,über,日本"},
			{"##x ###y #",																	  ""					 },
			{"# x",																			 ""					  },
			{"#1 #2024 #1a #a1",																"1a,a1"				},
			{"#a- #b/ #c/-/ #-x #/y",														   "a,b,c,-x,/y"		   },
			{"#a/b/c #a-b_c",																   "a/b/c,a-b_c"		   },
			{"x#y a.#b",																		""				   },
			{"(#p) [#q] \"#r\" **#s** {#t}",													"p"					},
			{"#x#y #z.w #v,u #m'n",															 "x,z,v,m"			 },
			{"#a #b #a #A",																	 "a,b,A"			   },
			{"line\n#first\r\n#crlf\ttab#no\t#tab",												"first,crlf,tab"		},
			{"`#code` ```#c``` <a href=\"#h\">#in</a> [l](#dest) <http://x/#y> https://z/ #ok", "in,ok"			   },
			{"\xc2\xa0#nbsp \xe3\x80\x80#ideo",												 "nbsp,ideo"		   },
			{"#йо\xcc\x86га",																   "йо\xcc\x86га"		}, // NFD й: the combining breve stays in the tag
			{"#😀 #a😀",																		"a"					},
			{"#_ #__a",																		 "__a"				 },
	};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(cases); i++) {
		CHECK_OK(parse(cases[i].text));
		if (strcmp(tags(), cases[i].tags) != 0) {
			fprintf(stderr, "  text \"%s\"\n", cases[i].text);
			CHECK_EQ_STR(tags(), cases[i].tags);
		}
	}
	// TAG spans include the '#', and stop where the tag ends
	CHECK_OK(parse("a #tag-/ b"));
	HAS(BRS_MD_TAG, "#tag");
	CHECK_EQ_INT(count(BRS_MD_TAG), 1);
}


/* =========================================================
 * title and plain text
 * ========================================================= */

TEST(test_title) {
	struct {
		const char *text;
		const char *title;
	} cases[] = {
			{"Plain first line\nsecond",							 "Plain first line" },
			{"\n\n   \t\n  Indented  \n",							  "Indented"			},
			{"# Heading *with* `code`\nbody",						  "Heading with code"},
			{"Setext\n======\n",									"Setext"			 },
			{"- [ ] Купити молоко\n- [x] b",						 "Купити молоко"	},
			{"- [x]\n- [ ] second",									"second"			},
			{"1. **First** item",								   "First item"		  },
			{"> Quoted [link](http://x.y) text",					 "Quoted link text" },
			{"| a | b |\n|---|---|\n| 1 | 2 |",						"a b"				 },
			{"---\n\nAfter break",								   "After break"		},
			{"![Alt text](blob:0123456789abcdef0123456789abcdef)",  "Alt text"		 },
			{"![](blob:0123456789abcdef0123456789abcdef)\nCaption", "Caption"			 },
			{"<https://ex.com>",									"https://ex.com"	 },
			{"#tag1 #tag2",										 "#tag1 #tag2"		 },
			{"\r\n\r\nWindows\r\nline",								"Windows"			 },
			{"[ref]: http://x.y\n\nText",							  "Text"				},
			{"***bold italic***",								   "bold italic"	   },
			{"a\\\nb",											  "a"				  },
	};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(cases); i++) {
		CHECK_OK(parse(cases[i].text));
		if (strcmp(title(), cases[i].title) != 0) {
			fprintf(stderr, "  text \"%s\"\n", cases[i].text);
			CHECK_EQ_STR(title(), cases[i].title);
		}
	}
	// at most 200 code points, cut at a code point
	char s[1024];
	size_t k = 0;
	for (int i = 0; i < 250; i++) {
		memcpy(s + k, "ї", 2);
		k += 2;
	}
	s[k] = 0;
	CHECK_OK(parse(s));
	CHECK_EQ_INT(strlen(title()), 400);
	// and no space at the cut
	memset(s, 'a', 199);
	s[199] = ' ';
	strcpy(s + 200, "tail");
	CHECK_OK(parse(s));
	CHECK_EQ_INT(strlen(title()), 199);
}

TEST(test_plain) {
	CHECK_OK(parse("# Title\n\nPara with **bold**, [link](http://x.y \"t\") and ![img](blob:0123456789abcdef0123456789abcdef).\n\n\n"
				   "- item one\n- item  two\n\n```\ncode   kept\n```\n> quote\n"));
	CHECK_EQ_STR(plain(), "Title Para with bold, link and img. item one item  two code   kept quote");
	CHECK_OK(parse("a &amp; b &#35;c"));
	CHECK_EQ_STR(plain(), "a &amp; b &#35;c");
	// white space on both sides of hidden markup becomes one space
	CHECK_OK(parse("a  ![](blob:0123456789abcdef0123456789abcdef)  b *c*\td"));
	CHECK_EQ_STR(plain(), "a b c\td");
}


/* =========================================================
 * line endings, tabs, Unicode, long lines
 * ========================================================= */

static const char *const SAMPLE =
		"# Нотатки з наради #робота\n\n"
		"Сьогодні обговорили **план** на _квартал_ і ~~старі~~ нові задачі. Див. [документ](https://example.com/doc#розділ) та "
		"https://wiki.example.org/x_(y).\n\n"
		"## Задачі\n\n- [ ] Підготувати звіт #звіт\n- [x] Надіслати листа\n  - [ ] Вкладений пункт з `кодом #ні`\n- Звичайний пункт\n\n"
		"| Хто | Що | Коли |\n|---|:-:|--:|\n| Олена | дизайн #ui | пн |\n| Петро | бекенд | вт |\n\n"
		"> Цитата з книги, яка займає\n> два рядки. #цитати\n\n"
		"```c\nint main(void) { return 0; } // #not-a-tag\n```\n\n"
		"![фото дошки](blob:0123456789abcdef0123456789ABCDEF)\n\n"
		"Емодзі 😀🎉 і текст з комою, крапкою. Ще один абзац із *курсивом* та **жирним** текстом,\nякий переходить на новий рядок.\n\n"
		"1. Перше\n2. Друге\n   1. Вкладене\n\n"
		"---\n\n"
		"Setext заголовок\n----------------\n\n"
		"Посилання на [довідку][ref] і <https://autolink.example.com>.\n\n[ref]: https://ref.example.com \"Довідка\"\n\n";

// LF to CRLF
static char *crlf(const char *s) {
	char *out = malloc(2 * strlen(s) + 1);
	size_t k  = 0;
	for (; *s; s++) {
		if (*s == '\n')
			out[k++] = '\r';
		out[k++] = *s;
	}
	out[k] = 0;
	return out;
}

TEST(test_crlf) {
	CHECK_OK(parse(SAMPLE));
	size_t n1;
	const struct brs_md_span_t *s1 = brs_md_spans(M, &n1);
	uint16_t kinds[1024];
	CHECK(n1 <= BRS_ARRAY_SIZE(kinds));
	for (size_t i = 0; i < n1; i++)
		kinds[i] = s1[i].kind;
	char title1[512], plain1[4096], tags1[512];
	snprintf(title1, sizeof title1, "%s", title());
	snprintf(plain1, sizeof plain1, "%s", plain());
	snprintf(tags1, sizeof tags1, "%s", tags());
	CHECK_EQ_STR(tags1, "робота,звіт,ui,цитати");
	CHECK_EQ_STR(title1, "Нотатки з наради #робота");
	char *w = crlf(SAMPLE);
	CHECK_OK(parse(w));
	size_t n2;
	const struct brs_md_span_t *s2 = brs_md_spans(M, &n2);
	CHECK_EQ_INT(n2, n1);
	for (size_t i = 0; i < MIN(n1, n2); i++)
		if (s2[i].kind != kinds[i]) {
			fprintf(stderr, "  span %zu: %s != %s\n", i, KIND[s2[i].kind], KIND[kinds[i]]);
			CHECK(0);
		}
	CHECK_EQ_STR(title(), title1);
	CHECK_EQ_STR(plain(), plain1);
	CHECK_EQ_STR(tags(), tags1);
	CHECK_EQ_STR(blobs(), "0123456789abcdef0123456789abcdef");
	free(w);
}

TEST(test_unicode_offsets) {
	CHECK_OK(parse("Привіт 😀 *світ* і `код` #тег 👍🏽\n"));
	// П р и в і т ␠ 😀 ␠ = 9 code points before '*'
	HAS(BRS_MD_EMPHASIS, "*світ*");
	size_t n;
	const struct brs_md_span_t *s = brs_md_spans(M, &n);
	CHECK(n >= 1);
	CHECK_EQ_INT(s[0].kind, BRS_MD_EMPHASIS);
	CHECK_EQ_INT(s[0].start, 9);
	CHECK_EQ_INT(s[0].end, 15);
	HAS(BRS_MD_CODE, "`код`");
	HAS(BRS_MD_TAG, "#тег");
	CHECK_EQ_STR(tags(), "тег");
}

TEST(test_tabs) {
	CHECK_OK(parse("\tindented code #no\n\npara\t#t1\t*em*\n\n>\tquote\n"));
	HAS(BRS_MD_CODE_BLOCK, "\tindented code #no");
	HAS(BRS_MD_EMPHASIS, "*em*");
	HAS(BRS_MD_QUOTE, ">\tquote");
	CHECK_EQ_STR(tags(), "t1");
	CHECK_EQ_STR(plain(), "indented code #no para\t#t1\tem quote");
}

TEST(test_long_line) {
	const size_t reps = 20000;
	char *s			  = malloc(reps * 12 + 1);
	size_t k		  = 0;
	for (size_t i = 0; i < reps; i++) {
		memcpy(s + k, i % 2 ? "*ab* #tag   " : "word `c` x  ", 12);
		k += 12;
	}
	s[k] = 0;
	CHECK_OK(parse_len(s, k));
	CHECK_EQ_INT(count(BRS_MD_TAG), reps / 2);
	CHECK_EQ_INT(count(BRS_MD_EMPHASIS), reps / 2);
	CHECK_EQ_INT(count(BRS_MD_CODE), reps / 2);
	CHECK_EQ_STR(tags(), "tag");
	free(s);
	// a long paragraph is parsed in pieces cut at line breaks: nothing is lost
	brs_buf_t para = BRS_BUF_INIT;
	for (int i = 0; i < 200; i++)
		CHECK_OK(brs_buf_printf(&para, "line %d with *emphasis* and [a link](http://x.y/%d) #t%d\n", i, i, i));
	CHECK(para.len > 4 * 2048);
	CHECK_OK(parse_len((const char *)para.data, para.len));
	CHECK_EQ_INT(count(BRS_MD_EMPHASIS), 200);
	CHECK_EQ_INT(count(BRS_MD_LINK), 200);
	CHECK_EQ_INT(count(BRS_MD_TAG), 200);
	// one long line: cut at spaces
	para.len = 0;
	for (int i = 0; i < 300; i++)
		CHECK_OK(brs_buf_printf(&para, "word *em* #t "));
	CHECK_OK(parse_len((const char *)para.data, para.len));
	CHECK(count(BRS_MD_EMPHASIS) >= 297);
	CHECK_EQ_INT(count(BRS_MD_TAG), 300);
	// the cuts avoid code spans and link texts
	para.len = 0;
	for (int i = 0; i < 300; i++)
		CHECK_OK(brs_buf_printf(&para, "`a b c #no d e f` [x y z](u) "));
	CHECK_OK(parse_len((const char *)para.data, para.len));
	CHECK_EQ_INT(count(BRS_MD_CODE), 300);
	CHECK_EQ_INT(count(BRS_MD_LINK), 300);
	CHECK_EQ_INT(count(BRS_MD_TAG), 0);
	brs_buf_free(&para);
	// a very long word; long runs of delimiters (parsed in pieces, see parse_inline())
	const size_t big = 300000;
	s				 = malloc(big + 1);
	memset(s, 'x', big);
	s[0]   = '#';
	s[big] = 0;
	CHECK_OK(parse_len(s, big));
	CHECK_EQ_INT(count(BRS_MD_TAG), 1);
	const char *const runs[] = {"*", "_", "*a", "a*", "**a", "~~a", "*_", "[", "![", "](", "> ", "- ", "`a", "<a ", "|"};
	for (size_t r = 0; r < BRS_ARRAY_SIZE(runs); r++) {
		const size_t n = 8000, l = strlen(runs[r]);
		for (size_t i = 0; i < n; i++)
			s[i] = runs[r][i % l];
		const double t0 = now_ms();
		CHECK_OK(parse_len(s, n));
		const double t = now_ms() - t0;
		if (t > 2000)
			fprintf(stderr, "  slow: \"%s\" x %zu: %.0f ms\n", runs[r], n / l, t);
	}
	free(s);
}


/* =========================================================
 * fuzz: random and mutated Markdown must parse to well-formed results
 * ========================================================= */

static const char *const PIECES[] = {"# ", "## ", "###### ", "#", "#тег", "#a/b", "*", "**", "_", "__", "~", "~~", "`", "``", "```",
		"```c\n", "~~~\n", "> ", ">", "- ", "* ", "+ ", "1. ", "2) ", "- [ ] ", "- [x] ", "[ ]", "[x]", "|", "| a |", "|---|", ":-:", "---",
		"***", "===", "\n", "\n", "\n\n", "\r\n", "\r", "\t", " ", "    ", "[", "]", "(", ")", "![", "](", "]: ", "<", ">", "\"", "'",
		"http://", "https://ex.com/#x", "www.", "blob:", "0123456789abcdef0123456789ABCDEF", "\\", "&amp;", "&#35;", "<b>", "</b>", "<!--",
		"-->", "<div>\n", "привіт", "світ", "😀", "👍🏽", "\xcc\x86", "\xc2\xa0", "word", "x", "1", "$", "$$", "{", "}", "---\n", "+++\n",
		"\0"};

static size_t piece(uint64_t *rng, char *out) {
	const char *p = PIECES[test_rand(rng) % BRS_ARRAY_SIZE(PIECES)];
	// "\0" is one NUL byte, the others are C strings
	const size_t n = *p ? strlen(p) : 1;
	memcpy(out, p, n);
	return n;
}

// a random code point as UTF-8 (any plane, no surrogates)
static size_t random_cp(uint64_t *rng, char *out) {
	uint32_t cp;
	do {
		const uint64_t r = test_rand(rng);
		cp				 = (uint32_t)(r % 4 == 0 ? r % 0x80 : r % 4 == 1 ? r % 0x800 : r % 4 == 2 ? r % 0x10000 : r % 0x110000);
	} while (cp >= 0xd800 && cp <= 0xdfff);
	return brs_utf8_encode(cp, (uint8_t *)out);
}

TEST(test_fuzz_random) {
	const uint64_t seed = test_seed(0x6d61726b646f776eULL);
	uint64_t rng		= seed;
	char buf[2048];
	for (int iter = 0; iter < 2000; iter++) {
		size_t len			= 0;
		const size_t target = test_rand(&rng) % 600;
		while (len + 64 < sizeof buf && len < target)
			len += test_rand(&rng) % 8 ? piece(&rng, buf + len) : random_cp(&rng, buf + len);
		const int rc = parse_len(buf, len);
		if (rc < 0) {
			fprintf(stderr, "  seed 0x%llx iteration %d: rc %d\n", (unsigned long long)seed, iter, rc);
			CHECK_OK(rc);
		}
	}
}

TEST(test_fuzz_mutate) {
	const uint64_t seed = test_seed(0x6d757461746521ULL);
	uint64_t rng		= seed;
	const size_t base	= strlen(SAMPLE);
	char *buf			= malloc(4 * base);
	size_t len			= base;
	memcpy(buf, SAMPLE, base);
	for (int iter = 0; iter < 800; iter++) {
		// mutate at a code point boundary: delete a run, insert a piece, or duplicate a run
		for (int k = 1 + (int)(test_rand(&rng) % 4); k > 0; k--) {
			size_t at = len ? test_rand(&rng) % len : 0;
			while (at < len && ((uint8_t)buf[at] & 0xc0) == 0x80)
				at++;
			const uint64_t op = test_rand(&rng) % 3;
			if (op == 0 && at < len) {
				// MIN evaluates its arguments twice: no test_rand() in it
				const size_t r = 1 + test_rand(&rng) % 16;
				size_t end	   = MIN(len, at + r);
				while (end < len && ((uint8_t)buf[end] & 0xc0) == 0x80)
					end++;
				memmove(buf + at, buf + end, len - end);
				len -= end - at;
			} else if (op == 1 && len + 64 < 4 * base) {
				char p[64];
				const size_t n = piece(&rng, p);
				memmove(buf + at + n, buf + at, len - at);
				memcpy(buf + at, p, n);
				len += n;
			} else if (len + 64 < 4 * base) {
				const size_t r = test_rand(&rng) % 48;
				size_t end	   = MIN(len, at + r);
				while (end < len && ((uint8_t)buf[end] & 0xc0) == 0x80)
					end++;
				const size_t n = end - at;
				memmove(buf + end + n, buf + end, len - end);
				memcpy(buf + end, buf + at, n);
				len += n;
			}
		}
		if (len > 3 * base) {
			len = base;
			memcpy(buf, SAMPLE, base);
		}
		const int rc = parse_len(buf, len);
		if (rc < 0) {
			fprintf(stderr, "  seed 0x%llx iteration %d: rc %d\n", (unsigned long long)seed, iter, rc);
			CHECK_OK(rc);
		}
	}
	free(buf);
}

// everything a parse gives, as bytes to compare
static void snapshot(const brs_md_t *m, brs_buf_t *out) {
	size_t n;
	const struct brs_md_span_t *spans = brs_md_spans(m, &n);
	CHECK_OK(brs_buf_append(out, spans, n * sizeof *spans));
	CHECK_OK(brs_buf_append(out, "|T", 2));
	const struct brs_md_task_t *tasks = brs_md_tasks(m, &n);
	for (size_t i = 0; i < n; i++) {
		const uint32_t t[2] = {tasks[i].pos, tasks[i].checked};
		CHECK_OK(brs_buf_append(out, t, sizeof t));
	}
	CHECK_OK(brs_buf_append(out, "|R", 2));
	const struct brs_md_blob_ref_t *refs = brs_md_blob_refs(m, &n);
	for (size_t i = 0; i < n; i++) {
		const uint32_t r[3] = {refs[i].start, refs[i].end, refs[i].image};
		CHECK_OK(brs_buf_append(out, r, sizeof r));
		CHECK_OK(brs_buf_append(out, refs[i].id, sizeof refs[i].id));
	}
	CHECK_OK(brs_buf_append(out, "|C", 2));
	const struct brs_md_conceal_t *conceal = brs_md_conceal(m, &n);
	for (size_t i = 0; i < n; i++) {
		const uint32_t c[5] = {conceal[i].start, conceal[i].end, conceal[i].keep_start, conceal[i].keep_end, (uint32_t)conceal[i].kind};
		CHECK_OK(brs_buf_append(out, c, sizeof c));
	}
	CHECK_OK(brs_buf_append(out, "|t", 2));
	CHECK_OK(brs_md_title(m, out));
	CHECK_OK(brs_buf_append(out, "|p", 2));
	CHECK_OK(brs_md_plain(m, out));
	CHECK_OK(brs_buf_append(out, "|g", 2));
	CHECK_OK(brs_md_tags(m, out, &n));
	CHECK_OK(brs_buf_append(out, "|b", 2));
	CHECK_OK(brs_md_blobs(m, out, &n));
}

// a parser that has parsed other texts before (it keeps what it can of the last parse: the
// block tree, the trees of the paragraphs that did not change) gives what a new one gives
static bool same_as_fresh(brs_md_t *kept, const char *text, size_t len) {
	brs_md_t *fresh = brs_md_new();
	if (!fresh)
		return false;
	const int rc_kept = brs_md_parse(kept, text, len), rc_fresh = brs_md_parse(fresh, text, len);
	brs_buf_t a = BRS_BUF_INIT, b = BRS_BUF_INIT;
	if (rc_kept >= 0)
		snapshot(kept, &a);
	if (rc_fresh >= 0)
		snapshot(fresh, &b);
	const bool same = rc_kept == rc_fresh && a.len == b.len && (!a.len || !memcmp(a.data, b.data, a.len));
	brs_buf_free(&a);
	brs_buf_free(&b);
	brs_md_free(fresh);
	return same;
}

static void dump_text(const char *what, const char *text, size_t len) {
	fprintf(stderr, "  %s (%zu bytes): \"", what, len);
	for (size_t i = 0; i < len; i++) {
		const unsigned char ch = (unsigned char)text[i];
		if (ch == '\n')
			fputs("\\n", stderr);
		else if (ch == '\r')
			fputs("\\r", stderr);
		else if (ch == '"' || ch == '\\')
			fprintf(stderr, "\\%c", ch);
		else if (ch < 0x20 || ch == 0x7f)
			fprintf(stderr, "\\x%02x", ch);
		else
			fputc(ch, stderr);
	}
	fputs("\"\n", stderr);
}

// as a note is typed and edited: small changes anywhere in a text, each parsed by the same parser
TEST(test_incremental_edits) {
	const uint64_t seed = test_seed(0x696e6372656d21ULL);
	uint64_t rng		= seed;
	const size_t base	= strlen(SAMPLE);
	const size_t cap	= 4 * base + 4096;
	char *buf = malloc(cap), *before = malloc(cap);
	brs_md_t *kept = brs_md_new();
	CHECK(buf && before && kept);
	size_t len = 0;
	// BRS_TEST_EDITS: more of them for a long run
	const char *more = getenv("BRS_TEST_EDITS");
	const int edits	 = more ? atoi(more) : 2000;
	for (int iter = 0; iter < edits; iter++) {
		if (iter % 300 == 0) {
			// another note in the same parser: the sample, a random text, or nothing
			const uint64_t kind = test_rand(&rng) % 3;
			len					= 0;
			if (kind == 0) {
				len = base;
				memcpy(buf, SAMPLE, base);
			} else if (kind == 1) {
				const size_t target = test_rand(&rng) % 900;
				while (len < target)
					len += test_rand(&rng) % 8 ? piece(&rng, buf + len) : random_cp(&rng, buf + len);
			}
			CHECK(same_as_fresh(kept, buf, len));
		}
		const size_t before_len = len;
		memcpy(before, buf, len);
		size_t at = len ? test_rand(&rng) % (len + 1) : 0;
		// near the last edit most of the time, as typing is
		while (at < len && ((uint8_t)buf[at] & 0xc0) == 0x80)
			at++;
		const uint64_t op = test_rand(&rng) % 8;
		if (op < 2 && at < len) {
			// delete a character or a short run
			const size_t r = op ? 1 + test_rand(&rng) % 12 : 1;
			size_t end	   = MIN(len, at + r);
			while (end < len && ((uint8_t)buf[end] & 0xc0) == 0x80)
				end++;
			memmove(buf + at, buf + end, len - end);
			len -= end - at;
		} else if (len + 64 < cap) {
			// type a piece of markup, a line break or a character
			char p[64];
			const size_t n = op < 6 ? piece(&rng, p) : op == 6 ? (p[0] = '\n', (size_t)1) : random_cp(&rng, p);
			memmove(buf + at + n, buf + at, len - at);
			memcpy(buf + at, p, n);
			len += n;
		}
		if (len > 3 * base)
			len = base;
		if (!same_as_fresh(kept, buf, len)) {
			fprintf(stderr, "  seed 0x%llx iteration %d: the parser that had parsed the text before gives another result\n",
					(unsigned long long)seed, iter);
			dump_text("before", before, before_len);
			dump_text("after", buf, len);
			CHECK(false);
			break;
		}
	}
	// a parser told to keep nothing (one that parses unrelated notes in turn) gives the same
	brs_md_t *plain = brs_md_new();
	CHECK(plain != NULL);
	brs_md_set_reuse(plain, false);
	for (int k = 0; k < 3; k++) {
		CHECK(same_as_fresh(plain, SAMPLE, base - (size_t)k * 7));
		CHECK(same_as_fresh(plain, "# a\n\n*b* `c`\n", 14));
	}
	// and one told so after it has parsed
	brs_md_set_reuse(kept, false);
	CHECK(same_as_fresh(kept, SAMPLE, base));
	brs_md_set_reuse(kept, true);
	CHECK(same_as_fresh(kept, SAMPLE, base - 3));
	CHECK(same_as_fresh(kept, SAMPLE, base));
	brs_md_free(plain);
	brs_md_free(kept);
	free(buf);
	free(before);
}


/* =========================================================
 * performance: a realistic 100 KB note (printed, not asserted)
 * ========================================================= */

TEST(test_perf) {
	brs_buf_t note = BRS_BUF_INIT;
	while (note.len < 100 * 1024)
		CHECK_OK(brs_buf_append(&note, SAMPLE, strlen(SAMPLE)));
	double best = 1e9;
	for (int i = 0; i < 5; i++) {
		const double t0 = now_ms();
		CHECK_OK(brs_md_parse(M, (const char *)note.data, note.len));
		best = MIN(best, now_ms() - t0);
	}
	T	 = (const char *)note.data;
	TLEN = note.len;
	CHECK(invariants() == NULL);
	size_t n;
	brs_md_spans(M, &n);
	brs_buf_t out	= BRS_BUF_INIT;
	const double t1 = now_ms();
	CHECK_OK(brs_md_plain(M, &out));
	CHECK_OK(brs_md_title(M, &out));
	size_t k;
	CHECK_OK(brs_md_tags(M, &out, &k));
	CHECK_OK(brs_md_blobs(M, &out, &k));
	const double t2 = now_ms();
	fprintf(stderr, "  parse of %zu bytes: %.1f ms (%zu spans); plain+title+tags+blobs %.1f ms\n", note.len, best, n, t2 - t1);
	brs_buf_free(&out);
	brs_buf_free(&note);
}

int main(void) {
	M = brs_md_new();
	if (!M)
		return EXIT_FAILURE;
	RUN(test_empty);
	RUN(test_invalid);
	RUN(test_reparse);
	RUN(test_atx_headings);
	RUN(test_setext_headings);
	RUN(test_code_blocks);
	RUN(test_quotes);
	RUN(test_lists);
	RUN(test_tasks);
	RUN(test_tables);
	RUN(test_thematic_breaks);
	RUN(test_front_matter);
	RUN(test_html);
	RUN(test_emphasis);
	RUN(test_inline_code);
	RUN(test_links);
	RUN(test_autolinks);
	RUN(test_images_and_blobs);
	RUN(test_blob_refs);
	RUN(test_escapes);
	RUN(test_tags);
	RUN(test_title);
	RUN(test_plain);
	RUN(test_crlf);
	RUN(test_unicode_offsets);
	RUN(test_tabs);
	RUN(test_long_line);
	RUN(test_fuzz_random);
	RUN(test_fuzz_mutate);
	RUN(test_incremental_edits);
	RUN(test_perf);
	brs_md_free(M);
	return test_summary();
}
