#include <utf8proc.h>

#include "md/html.h"
#include "md/md.h"
#include "test.h"


/* ==== helpers ==== */

struct images {
	int n;
	char mime[4][32];
	char ph[4][32];
	size_t len[4];
	uint8_t first[4];
	int stop; // returned by the callback
};

static int on_image(void *arg, const struct brs_md_html_image_t *im) {
	struct images *s = arg;
	if (s->n < 4) {
		snprintf(s->mime[s->n], sizeof s->mime[0], "%s", im->mime);
		snprintf(s->ph[s->n], sizeof s->ph[0], "%s", im->placeholder);
		s->len[s->n]   = im->len;
		s->first[s->n] = im->data[0];
	}
	s->n++;
	return s->stop;
}

// the Markdown of html as a C string (static, overwritten by the next call), or "DONE"
static const char *md_flags(const char *html, unsigned flags, struct images *im) {
	static brs_buf_t out;
	brs_buf_free(&out);
	const int rc = brs_md_html(html, strlen(html), flags, im ? on_image : NULL, im, &out);
	if (rc < 0)
		return "ERROR";
	if (rc == BRS_DONE && !(flags & BRS_MD_HTML_PLAIN))
		return out.len ? "DONE WITH OUTPUT" : "DONE";
	brs_buf_cstr(&out);
	return out.len ? (const char *)out.data : "";
}

static const char *md(const char *html) { return md_flags(html, 0, NULL); }

static const char *plain(const char *html) { return md_flags(html, BRS_MD_HTML_PLAIN, NULL); }


/* ==== the app's cases (BRSPasteMarkdownTests, BRSEditorTests, BRSAppleNotesImportTests) ==== */

TEST(test_inline_styles) {
	CHECK_EQ_STR(md("<p>a <b>bold</b>, <i>italic</i>, <s>gone</s>, <code>x()</code> and <a href=\"https://e.org/a\">a link</a></p>"),
			"a **bold**, *italic*, ~~gone~~, `x()` and [a link](https://e.org/a)\n");
}

TEST(test_marks_stay_outside_spaces) { CHECK_EQ_STR(md("<p>one<b> two </b>three</p>"), "one **two** three\n"); }

TEST(test_headings_and_lists) {
	CHECK_EQ_STR(md("<h1>Title</h1><p>text</p><h2>Part</h2><ol><li>one<ul><li>inner</li></ul></li><li>two</li></ol><ul><li>dot</li></ul>"),
			"# Title\ntext\n## Part\n1. one\n   - inner\n2. two\n- dot\n");
	CHECK_EQ_STR(md("<h3>a</h3><h4>b</h4><h6>c</h6>"), "### a\n### b\n### c\n");
	// a heading is bold anyway; italic stays
	CHECK_EQ_STR(md("<h2><b>Big</b> <i>news</i></h2>"), "## Big *news*\n");
}

TEST(test_code_block) {
	CHECK_EQ_STR(md("<p>run <b>this</b>:</p><pre>make\nmake test</pre><p>done</p>"), "run **this**:\n```\nmake\nmake test\n```\ndone\n");
}

TEST(test_table) {
	CHECK_EQ_STR(md("<p>before</p><table><tr><th>Що</th><th>Скільки</th></tr>"
					"<tr><td>Молоко 🥛</td><td><i>2</i></td></tr>"
					"<tr><td>a|b</td><td></td></tr>"
					"<tr><td><p>one</p><p>two</p></td><td>中文</td></tr></table><p>after</p>"),
			"before\n\n"
			"| Що         | Скільки |\n"
			"| ---------- | ------- |\n"
			"| Молоко 🥛  | *2*     |\n"
			"| a\\|b       |         |\n"
			"| one<br>two | 中文    |\n"
			"\nafter\n");
}

TEST(test_plain_table_is_a_table) {
	CHECK_EQ_STR(md("<table><tr><td>a</td><td>b</td></tr><tr><td>c</td><td>d</td></tr></table>"),
			"| a   | b   |\n| --- | --- |\n| c   | d   |\n");
	// the editor's paste between lines
	CHECK_EQ_STR(md("<table><tr><td>x</td><td>y</td></tr><tr><td>1</td><td>2</td></tr></table>"),
			"| x   | y   |\n| --- | --- |\n| 1   | 2   |\n");
}

TEST(test_plain_looks_give_plain_text) {
	CHECK_EQ_STR(md("<p>just words</p><p>more</p>"), "DONE");
	CHECK_EQ_STR(md("<pre>int main(void) { return 0; }</pre>"), "DONE");
	CHECK_EQ_STR(md(""), "DONE");
	CHECK_EQ_STR(md("<p> </p>"), "DONE");
}

TEST(test_marks_escaped_only_when_they_pair) {
	CHECK_EQ_STR(md("<p><b>x</b> snake_case 2*3, a *b* c</p>"), "**x** snake_case 2\\*3, a \\*b\\* c\n");
	CHECK_EQ_STR(md("<p><b>x</b> 2*3</p>"), "**x** 2*3\n");
	CHECK_EQ_STR(md("<p><b>x</b> _a_ and __init__ and a_b_c</p>"), "**x** \\_a\\_ and \\_\\_init\\_\\_ and a_b_c\n");
	CHECK_EQ_STR(md("<p><b>x</b> ~~no~~ `a` `b`</p>"), "**x** \\~\\~no\\~\\~ \\`a\\` \\`b\\`\n");
}

TEST(test_pasteboard_html) {
	// the picture is not fetched (no data: URL); Cyrillic as it is
	CHECK_EQ_STR(md("<meta charset='utf-8'><p>Привіт, <b>світе</b><img src=\"https://example.invalid/x.png\"></p>"), "Привіт, **світе**\n");
	CHECK_EQ_STR(md("<b>жир</b>"), "**жир**\n");
	// a whole document as browsers put it on the pasteboard
	CHECK_EQ_STR(md("<html><head><meta charset=\"utf-8\"><title>T</title><style>p{color:red}</style></head>"
					"<body><!--StartFragment--><p>a <em>b</em></p><!--EndFragment--></body></html>"),
			"a *b*\n");
}

static char *notes_body(void) {
	// a 1x1 PNG
	static const char png[] = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==";
	static char body[1024];
	snprintf(body, sizeof body,
			"<div><h1>Покупки</h1></div><div>молоко <b>2</b> л</div><div><br></div>"
			"<ul><li>хліб</li><li>сир</li></ul><div><br></div>"
			"<div><img style=\"max-width: 100%%;\" src=\"data:image/png;base64,%s\"><br></div>"
			"<div><br></div><div><tt>make test</tt></div>",
			png);
	return body;
}

TEST(test_notes_body) {
	struct images im = {0};
	CHECK_EQ_STR(md_flags(notes_body(), 0, &im), "# Покупки\nмолоко **2** л\n\n- хліб\n- сир\n\nBRSIMAGE0END\n\n```\nmake test\n```\n");
	CHECK_EQ_INT(im.n, 1);
	CHECK_EQ_STR(im.mime[0], "image/png");
	CHECK_EQ_STR(im.ph[0], "BRSIMAGE0END");
	CHECK(im.len[0] > 8);
	CHECK_EQ_INT(im.first[0], 0x89);
	// without a callback the picture is dropped
	CHECK_EQ_STR(md(notes_body()), "# Покупки\nмолоко **2** л\n\n- хліб\n- сир\n\n\n\n```\nmake test\n```\n");
	// no formatting: the plain text when asked for
	CHECK_EQ_STR(md("<div>just</div><div>words&nbsp;here</div>"), "DONE");
	CHECK_EQ_STR(plain("<div>just</div><div>words&nbsp;here</div>"), "just\nwords here\n");
	CHECK_EQ_STR(plain("<pre>a *b*\n  c</pre>"), "a *b*\n  c\n");
}


/* ==== more HTML ==== */

TEST(test_links) {
	// a bare address stays; a fragment, javascript: and relative links are their text
	CHECK_EQ_STR(
			md("<p><b>x</b> <a href=\"https://e.org\">https://e.org</a> <a href=\"#top\">top</a> <a href=\"javascript:alert(1)\">js</a> "
			   "<a href=\"/rel\">rel</a></p>"),
			"**x** https://e.org top js rel\n");
	// parentheses and spaces encoded, brackets in the text escaped, white space in the href dropped
	CHECK_EQ_STR(md("<a href=\" https://e.org/a(b) c\n\">see [1]</a>"), "[see \\[1\\]](https://e.org/a%28b%29%20c)\n");
	CHECK_EQ_STR(md("<a href=\"mailto:a@e.org\">mail me</a>"), "[mail me](mailto:a@e.org)\n");
	CHECK_EQ_STR(md("<p>see <a href=\"https://e.org/\">this </a> and <a href=\"https://e.org/\"><b>that</b></a>.</p>"),
			"see [this](https://e.org/) and [**that**](https://e.org/).\n");
	CHECK_EQ_STR(md("<a href=\"HTTPS://E.ORG/\">styled <b>link</b></a>"), "[styled **link**](HTTPS://E.ORG/)\n");
	CHECK_EQ_STR(md("<a href=\"https://e.org/?a=1&amp;b=2\">q</a>"), "[q](https://e.org/?a=1&b=2)\n");
	CHECK_EQ_STR(md("<a href=\"https://e.org/\"> </a>"), "DONE");
}

TEST(test_nested_lists) {
	CHECK_EQ_STR(md("<ul><li>a<ul><li>b<ol start=\"3\"><li>c</li><li>d</li></ol></li></ul></li><li>e</li></ul>"),
			"- a\n  - b\n    3. c\n    4. d\n- e\n");
	CHECK_EQ_STR(md("<ol start=\"9\"><li>nine</li><li>ten<ul><li>x</li></ul></li></ol>"), "9. nine\n10. ten\n    - x\n");
	// a line after a <br> and a second paragraph of an item at its content column
	CHECK_EQ_STR(md("<ul><li>a<br>b</li><li><p>c</p><p>d</p></li></ul>"), "- a\n  b\n- c\n  d\n");
	// li without </li>, implied ends; value
	CHECK_EQ_STR(md("<ol><li>one<li value=\"7\">seven<li>eight</ol>"), "1. one\n7. seven\n8. eight\n");
	// a paragraph after a list gets a blank line (it would continue the item)
	CHECK_EQ_STR(md("<ul><li>a</li></ul><p>b</p>"), "- a\n\nb\n");
	CHECK_EQ_STR(md("<ul><li></li><li>x</li></ul>"), "- x\n");
}

TEST(test_tasks) {
	CHECK_EQ_STR(md("<ul><li><input type=\"checkbox\" checked> done</li><li><input type=checkbox> todo</li><li>plain</li></ul>"),
			"- [x] done\n- [ ] todo\n- plain\n");
	CHECK_EQ_STR(md("<ul class=\"Apple-dash-list\"><li>dash</li></ul>"), "- dash\n");
	CHECK_EQ_STR(md("<ul><li role=\"checkbox\" aria-checked=\"true\">a<ul><li aria-checked=\"false\">b</li></ul></li></ul>"),
			"- [x] a\n  - [ ] b\n");
}

TEST(test_quotes_and_rules) {
	CHECK_EQ_STR(md("<blockquote><p>a</p><p>b <b>c</b></p></blockquote><p>after</p>"), "> a\n> b **c**\n\nafter\n");
	CHECK_EQ_STR(md("<blockquote>a<blockquote>b</blockquote></blockquote>"), "> a\n> > b\n");
	CHECK_EQ_STR(md("<blockquote><div>a</div><div><br></div><div>b</div></blockquote>"), "> a\n>\n> b\n");
	CHECK_EQ_STR(md("<p>a</p><hr><p>b</p>"), "a\n\n---\nb\n");
	CHECK_EQ_STR(md("<hr><h1>x</h1><hr/>"), "---\n# x\n\n---\n");
}

TEST(test_breaks_and_white_space) {
	CHECK_EQ_STR(plain("<p>a<br>b<br><br>c<br></p><p>d</p>"), "a\nb\n\nc\nd\n");
	CHECK_EQ_STR(plain("<div><br></div><div>x</div><div><br></div><div><br></div>"), "x\n");
	CHECK_EQ_STR(plain("  <p>  a \n\t b  </p>\n\n <p>c</p>  "), "a b\nc\n");
	CHECK_EQ_STR(plain("a<span> </span><span>b</span>"), "a b\n");
	CHECK_EQ_STR(plain("<p>&nbsp;&nbsp;x&nbsp;</p>"), "x\n");
	CHECK_EQ_STR(plain("<p>a&nbsp;&nbsp;b</p>"), "a  b\n");
	CHECK_EQ_STR(md("<h1>a<br>b</h1>"), "# a b\n");
	// pre: its first line feed is not content, white space stays, CRLF is a line break
	CHECK_EQ_STR(md("<p><i>x</i></p><pre>\n  a\r\n\n\tb</pre>"), "*x*\n```\n  a\n\n\tb\n```\n");
	CHECK_EQ_STR(md("<p><i>x</i></p><div style=\"white-space: pre\">a  b</div>"), "*x*\na  b\n");
}

TEST(test_code) {
	// a fence longer than the backticks inside
	CHECK_EQ_STR(md("<p><b>x</b></p><pre>a ``` b\n```</pre>"), "**x**\n````\na ``` b\n```\n````\n");
	CHECK_EQ_STR(md("<p>call <code>a`b</code> or <kbd>`x</kbd></p>"), "call ``a`b`` or `` `x ``\n");
	// code inside a list is inline code
	CHECK_EQ_STR(md("<ul><li><code>x</code> y</li></ul>"), "- `x` y\n");
	CHECK_EQ_STR(md("<ul><li><code>x</code></li></ul>"), "DONE");
	CHECK_EQ_STR(md("<p><b>b</b></p><p><code>one</code></p><p><samp>two</samp></p><p>three</p>"), "**b**\n```\none\ntwo\n```\nthree\n");
}

TEST(test_google_docs_and_word) {
	// Google Docs wraps everything in a b of normal weight and styles spans
	CHECK_EQ_STR(md("<meta charset=\"utf-8\"><b style=\"font-weight:normal;\" id=\"docs-internal-guid-1\">"
					"<p dir=\"ltr\"><span style=\"font-weight:700;\">Bold</span><span style=\"font-weight:400\"> and </span>"
					"<span style=\"font-style:italic;font-weight:400\">it</span><span> </span>"
					"<span style=\"text-decoration:line-through;\">gone</span> "
					"<span style=\"font-family:'Courier New',monospace\">mono</span></p></b>"),
			"**Bold** and *it* ~~gone~~ `mono`\n");
	CHECK_EQ_STR(md("<p><span style=\"font-weight: bold\">x</span> <strong style=\"font-weight: normal\">y</strong></p>"), "**x** y\n");
	// Word: its conditional comments, o:p, style sheets
	CHECK_EQ_STR(md("<html xmlns:o=\"urn:schemas-microsoft-com:office:office\"><head><style><!-- p.MsoNormal {margin:0} --></style>"
					"<!--[if gte mso 9]><xml><o:OfficeDocumentSettings/></xml><![endif]--></head>"
					"<body lang=UK><p class=MsoNormal><b><span lang=UK>Жирний</span></b><span lang=UK> текст<o:p></o:p></span></p>"
					"<p class=MsoNormal><o:p>&nbsp;</o:p></p><p class=MsoNormal><i>Курсив</i></p></body></html>"),
			"**Жирний** текст\n\n*Курсив*\n");
	CHECK_EQ_STR(md("<p><b>a</b></p><p style=\"display:none\">hidden <b>x</b></p><p>c</p>"), "**a**\nc\n");
}

TEST(test_tables) {
	// wide characters count two columns, as the table commands count them
	CHECK_EQ_STR(md("<table><thead><tr><th>名前</th><th>😀</th></tr></thead><tbody><tr><td>Київ</td><td>🇺🇦 flag</td></tr></tbody></table>"),
			"| 名前 | 😀      |\n| ---- | ------- |\n| Київ | 🇺🇦 flag |\n");
	// a missing cell, a colspan, a bold body cell, code, a link, a nested table into its cell
	CHECK_EQ_STR(md("<table><tr><td>a</td><td>b</td><td>c</td></tr><tr><td colspan=2><b>wide</b></td><td><code>x|y</code></td></tr>"
					"<tr><td><a href=\"https://e.org\">e</a></td></tr>"
					"<tr><td><table><tr><td>i</td><td>j</td></tr></table></td><td>k</td></tr></table>"),
			"| a                  | b   | c      |\n"
			"| ------------------ | --- | ------ |\n"
			"| **wide**           |     | `x\\|y` |\n"
			"| [e](https://e.org) |     |        |\n"
			"| i<br>j             | k   |        |\n");
	// implied ends of td and tr; a table in a quote
	CHECK_EQ_STR(md("<blockquote><table><tr><td>a<td>b<tr><td>c<td>d</table></blockquote>"),
			"> | a   | b   |\n> | --- | --- |\n> | c   | d   |\n");
	// text right after a table is not a row
	CHECK_EQ_STR(md("<table><tr><td>a</td></tr></table>b"), "| a   |\n| --- |\n\nb\n");
	CHECK_EQ_STR(md("<p><i>x</i></p><table></table><table><tr></tr></table>"), "*x*\n");
}

TEST(test_entities) {
	CHECK_EQ_STR(plain("&amp; &lt;b&gt; &quot;q&quot; &apos;a&#39; &#x41;&#66; &copy;&eacute;&mdash;&euro; &unknown; & x &amp"),
			"& <b> \"q\" 'a' AB ©é—€ &unknown; & x &\n");
	CHECK_EQ_STR(plain("&#0; &#xD800; &#x110000; &#128; &#151;"), "\xEF\xBF\xBD \xEF\xBF\xBD \xEF\xBF\xBD € —\n");
	CHECK_EQ_STR(plain("&#x1F600;&#128512"), "😀😀\n");
	CHECK_EQ_STR(md("<b>&lt;i&gt;</b>"), "**<i>**\n");
	// the old ones without their semicolon, a letter right after them too
	CHECK_EQ_STR(plain("subscript&ltT&gt(index: Int) -&gt T, MemoryLayout&ltT&gt.size"),
			"subscript<T>(index: Int) -> T, MemoryLayout<T>.size\n");
	CHECK_EQ_STR(plain("location=&quotrtsp://a/b&quot latency=0"), "location=\"rtsp://a/b\" latency=0\n");
	CHECK_EQ_STR(plain("R&ampD &copy2020 &nbspx &regs &ltT; &ampere; &amp;lt"), "R&D ©2020  x ®s <T; &ere; &lt\n");
	// only the old ones: the others need the semicolon
	CHECK_EQ_STR(plain("&eacute &mdashx &euro"), "&eacute &mdashx &euro\n");
	// in an attribute a name with letters after it, or before \"=\", is the address's own
	CHECK_EQ_STR(md("<a href=\"https://e.org/?a=1&copy=2&ltx=3&amp;b=4&amp\">q</a>"), "[q](https://e.org/?a=1&copy=2&ltx=3&b=4&)\n");
}

TEST(test_dropped_content) {
	CHECK_EQ_STR(md("<p><b>a</b></p><script>document.write('<b>x</b>')</script><style>b{}</style><template><b>t</b></template>"
					"<svg><text>s</text><svg/></svg><iframe src=x>f</iframe><object>o</object><select><option>o</select>"
					"<noscript>n</noscript><textarea><b>ta</b></textarea><p>z</p>"),
			"**a**\nz\n");
	// a head without its end
	CHECK_EQ_STR(md("<head><title>t</title><meta x><p><b>body</b></p>"), "**body**\n");
	// pictures that are not data: URLs, or not pictures, or in a heading or a cell: dropped
	struct images im = {0};
	CHECK_EQ_STR(md_flags("<p><b>a</b><img src=\"x.png\"><img src=\"data:text/plain;base64,QQ==\"><img src=\"data:image/png,abc\">"
						  "<img src=\"data:image/gif;base64,\"></p><h1><img src=\"data:image/png;base64,QQ==\"></h1>"
						  "<table><tr><td><img src=\"data:image/png;base64,QQ==\">c</td></tr></table>",
						 0, &im),
			"**a**\n\n| c   |\n| --- |\n");
	CHECK_EQ_INT(im.n, 0);
}

TEST(test_images) {
	struct images im = {0};
	CHECK_EQ_STR(md_flags("<p>before <IMG SRC='DATA:Image/JPEG;BASE64, /9j/ 4A=='> after</p><ul><li>x<img "
						  "src=\"data:image/gif;base64,R0lG\"></li></ul>",
						 0, &im),
			"before\nBRSIMAGE0END\nafter\n- x\n  BRSIMAGE1END\n");
	CHECK_EQ_INT(im.n, 2);
	CHECK_EQ_STR(im.mime[0], "image/jpeg");
	CHECK_EQ_INT(im.len[0], 4);
	CHECK_EQ_INT(im.first[0], 0xFF);
	CHECK_EQ_STR(im.mime[1], "image/gif");
	// a picture only: still Markdown to paste (the caller wants it)
	struct images one = {0};
	CHECK_EQ_STR(md_flags("<img src=\"data:image/png;base64,iVBORw0KGgo=\">", 0, &one), "BRSIMAGE0END\n");
	// a text with the placeholder's prefix in it gets another
	struct images other = {0};
	CHECK_EQ_STR(md_flags("<p>BRSIMAGE <i>x</i></p><img src=\"data:image/png;base64,iVBORw0KGgo=\">", 0, &other),
			"BRSIMAGE *x*\nBRSIMAGEX0END\n");
	// the callback stops it
	struct images stop = {.stop = BRS_ERR_IO};
	brs_buf_t out	   = BRS_BUF_INIT;
	const char *h	   = "<b>a</b><img src=\"data:image/png;base64,iVBORw0KGgo=\">";
	CHECK_EQ_INT(brs_md_html(h, strlen(h), 0, on_image, &stop, &out), BRS_ERR_IO);
	CHECK_EQ_INT(out.len, 0);
	brs_buf_free(&out);
}

TEST(test_malformed) {
	CHECK_EQ_STR(md("<b>bold <i>both</b> italic</i>"), "**bold** ***both*** italic\n");
	CHECK_EQ_STR(md("<p><b>open"), "**open**\n");
	CHECK_EQ_STR(md("<b>a</b><p"), "**a**\n");
	CHECK_EQ_STR(md("<b>a</b><a href=\"x"), "**a**\n");
	CHECK_EQ_STR(md("<b>a</b> 1 < 2 <3 </ x> <!doctype> <? pi ?> <!-- c --> <!--> <!---> </p></div>"), "**a** 1 < 2 <3\n");
	CHECK_EQ_STR(md("<b>a</b><!-- never closed <b>x</b>"), "**a**\n");
	CHECK_EQ_STR(md("<b>x</b>\xff\xfe ok \xe2\x82"), "**x**\xEF\xBF\xBD\xEF\xBF\xBD ok \xEF\xBF\xBD\xEF\xBF\xBD\n");
	CHECK_EQ_STR(md("<b>a\x01\x7fz</b>"), "**az**\n");
	// deep nesting is capped, not recursed into
	brs_buf_t h = BRS_BUF_INIT;
	for (int i = 0; i < 100000; i++)
		brs_buf_append(&h, "<div><b><ul><li><blockquote>", 28);
	brs_buf_append(&h, "x", 1);
	brs_buf_t out = BRS_BUF_INIT;
	CHECK_OK(brs_md_html((const char *)h.data, h.len, 0, NULL, NULL, &out));
	CHECK(out.len > 0);
	brs_buf_free(&h);
	brs_buf_free(&out);
	// too large
	CHECK_EQ_INT(brs_md_html("", (size_t)BRS_MD_HTML_MAX + 1, 0, NULL, NULL, &out), BRS_ERR_RANGE);
}

// what comes out is valid UTF-8 the Markdown parser takes
static void check_output(const brs_buf_t *out, size_t at) {
	const uint8_t *s = out->data + at;
	const size_t n	 = out->len - at;
	for (size_t i = 0; i < n;) {
		utf8proc_int32_t cp;
		const utf8proc_ssize_t k = utf8proc_iterate(s + i, (utf8proc_ssize_t)(n - i), &cp);
		if (k <= 0) {
			fprintf(stderr, "invalid UTF-8 at %zu\n", i);
			abort();
		}
		i += (size_t)k;
	}
	if (n && s[n - 1] != '\n')
		abort();
}

static const char *const samples[] = {
		"<h1>Title</h1><p>text <b>bold</b> <i>it</i> <s>x</s> <code>c</code> <a href=\"https://e.org\">l</a></p>",
		"<ul><li>a<ul><li>b</li></ul></li><li><input type=checkbox checked>c</li></ul><ol start=5><li>d</li></ol>",
		"<table><tr><th>Що</th><th>中文</th></tr><tr><td>🥛|</td><td><table><tr><td>x</td></tr></table></td></tr></table>",
		"<blockquote><pre>code\n``` x</pre><hr><div><br></div></blockquote>&amp;&#x41;&nbsp;&euro;",
		"<div><img src=\"data:image/png;base64,iVBORw0KGgo=\"><br></div><span style=\"font-weight:700;font-family:monospace\">s</span>",
};

TEST(test_fuzz) {
	uint64_t seed = test_seed(0x48544d4c), s = seed;
	brs_buf_t out = BRS_BUF_INIT;
	uint8_t buf[600];
	static const char alphabet[] = "<>/=\"' &#;abdilprtuxz-!\n";
	for (int round = 0; round < 20000; round++) {
		size_t n = 0;
		switch (test_rand(&s) % 3) {
		case 0: // random bytes
			n = test_rand(&s) % sizeof buf;
			for (size_t i = 0; i < n; i++)
				buf[i] = (uint8_t)test_rand(&s);
			break;
		case 1: // HTML-ish characters
			n = test_rand(&s) % sizeof buf;
			for (size_t i = 0; i < n; i++)
				buf[i] = (uint8_t)alphabet[test_rand(&s) % (sizeof alphabet - 1)];
			break;
		default: { // a real sample, mutated
			const char *t = samples[test_rand(&s) % BRS_ARRAY_SIZE(samples)];
			n			  = strlen(t);
			memcpy(buf, t, n);
			for (int k = (int)(test_rand(&s) % 8); k >= 0; k--) {
				const size_t at = test_rand(&s) % n;
				switch (test_rand(&s) % 3) {
				case 0:
					buf[at] = (uint8_t)test_rand(&s);
					break;
				case 1: // cut
					n = at;
					break;
				default:
					buf[at] = (uint8_t)alphabet[test_rand(&s) % (sizeof alphabet - 1)];
				}
				if (!n)
					break;
			}
		}
		}
		struct images im = {0};
		const size_t at	 = out.len;
		const int rc	 = brs_md_html((const char *)buf, n, round & 1 ? BRS_MD_HTML_PLAIN : 0, round & 2 ? on_image : NULL, &im, &out);
		if (rc < 0) {
			fprintf(stderr, "seed %#" PRIx64 " round %d: error %d\n", seed, round, rc);
			CHECK(rc >= 0);
		}
		if (rc == BRS_DONE && !(round & 1) && out.len != at) {
			fprintf(stderr, "seed %#" PRIx64 " round %d: output with BRS_DONE\n", seed, round);
			CHECK(false);
		}
		check_output(&out, at);
		if (out.len > (1u << 20))
			brs_buf_reset(&out);
	}
	brs_buf_free(&out);
}

// linear time on inputs made to be slow: many end tags with nothing to end, many tables, a
// line of many runs of spaces to trim
TEST(test_large) {
	brs_buf_t h = BRS_BUF_INIT, out = BRS_BUF_INIT;
	for (int i = 0; i < 250; i++)
		brs_buf_append(&h, "<div>", 5);
	for (int i = 0; i < 200000; i++)
		brs_buf_append(&h, "</span><i>x</i>", 15);
	for (int i = 0; i < 20000; i++)
		brs_buf_append(&h, "<table><tr><td>a</td></tr></table>`*_", 37);
	for (int i = 0; i < 100000; i++)
		brs_buf_append(&h, "&nbsp;<b>&nbsp;</b>", 19);
	brs_buf_append(&h, "<i>y</i>", 8);
	const int rc = brs_md_html((const char *)h.data, h.len, 0, NULL, NULL, &out);
	CHECK_EQ_INT(rc, BRS_OK);
	CHECK(out.len > 200000);
	brs_buf_free(&h);
	brs_buf_free(&out);
}

int main(void) {
	RUN(test_inline_styles);
	RUN(test_marks_stay_outside_spaces);
	RUN(test_headings_and_lists);
	RUN(test_code_block);
	RUN(test_table);
	RUN(test_plain_table_is_a_table);
	RUN(test_plain_looks_give_plain_text);
	RUN(test_marks_escaped_only_when_they_pair);
	RUN(test_pasteboard_html);
	RUN(test_notes_body);
	RUN(test_links);
	RUN(test_nested_lists);
	RUN(test_tasks);
	RUN(test_quotes_and_rules);
	RUN(test_breaks_and_white_space);
	RUN(test_code);
	RUN(test_google_docs_and_word);
	RUN(test_tables);
	RUN(test_entities);
	RUN(test_dropped_content);
	RUN(test_images);
	RUN(test_malformed);
	RUN(test_fuzz);
	RUN(test_large);
	return test_summary();
}
