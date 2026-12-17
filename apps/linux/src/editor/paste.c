#include "editor/paste.h"

#include <string.h>

#include <beresta/beresta.h>


/* ==== the bytes of the HTML ==== */

static char *convert(const guint8 *data, gsize len, const char *from) {
	gsize written = 0;
	return g_convert((const char *)data, (gssize)len, "UTF-8", from, NULL, &written, NULL);
}

char *beresta_paste_html_utf8(const guint8 *data, gsize len) {
	if (!data || !len)
		return NULL;
	char *text = NULL;
	if (len >= 2 && data[0] == 0xFF && data[1] == 0xFE)
		text = convert(data + 2, len - 2, "UTF-16LE");
	else if (len >= 2 && data[0] == 0xFE && data[1] == 0xFF)
		text = convert(data + 2, len - 2, "UTF-16BE");
	else if (len >= 2 && !(len & 1) && data[0] && !data[1])
		text = convert(data, len, "UTF-16LE"); // Firefox and Chromium write UTF-16 without a BOM
	else if (len >= 2 && !(len & 1) && !data[0] && data[1])
		text = convert(data, len, "UTF-16BE");
	if (!text && g_utf8_validate((const char *)data, (gssize)len, NULL))
		text = g_strndup((const char *)data, len);
	if (!text)
		text = convert(data, len, "WINDOWS-1252");
	if (!text)
		return NULL;
	if (g_str_has_prefix(text, "\xEF\xBB\xBF"))
		memmove(text, text + 3, strlen(text + 3) + 1);
	if (!*text)
		g_clear_pointer(&text, g_free);
	return text;
}


/* ==== the text ==== */

static void collect(void *arg, const char *md, size_t len) { g_string_append_len(arg, md, (gssize)len); }

// the Markdown (flags 0) or the lines (BRS_HTML_PLAIN) an HTML shows; NULL if it shows nothing for it
static char *html_markdown(const char *html, unsigned flags) {
	GString *out = g_string_new(NULL);
	const int rc = brs_md_from_html(html, strlen(html), flags, NULL, NULL, collect, out);
	if (rc < 0 || (rc == BRS_DONE && !(flags & BRS_HTML_PLAIN)) || !out->len) {
		g_string_free(out, TRUE);
		return NULL;
	}
	return g_string_free(out, FALSE);
}

static char *unix_lines(const char *text) {
	GString *out = g_string_sized_new(strlen(text));
	for (const char *p = text; *p; p++) {
		if (*p == '\r') {
			g_string_append_c(out, '\n');
			if (p[1] == '\n')
				p++;
		} else
			g_string_append_c(out, *p);
	}
	return g_string_free(out, FALSE);
}

char *beresta_paste_text(const char *plain, const char *html, gboolean plain_only) {
	g_autofree char *md = NULL;
	if (!plain_only && html) {
		md = html_markdown(html, 0);
		// the converter ends the last paragraph: the copied text may not have
		if (md && !(plain && (g_str_has_suffix(plain, "\n") || g_str_has_suffix(plain, "\r")))) {
			gsize n = strlen(md);
			while (n && md[n - 1] == '\n' && !(n >= 4 && !strncmp(md + n - 4, "```\n", 4)))
				md[--n] = '\0';
		}
	}
	g_autofree char *from_html = NULL;
	if (!md && !plain && html)
		from_html = html_markdown(html, BRS_HTML_PLAIN);
	const char *text = md ? md : plain ? plain : from_html;
	return text && *text ? unix_lines(text) : NULL;
}


/* ==== a table on its own lines ==== */

// a line with nothing but spaces and tabs (the whitespace of NSCharacterSet, without line breaks)
static gboolean blank(const char *s, const char *end) {
	for (const char *p = s; p < end; p = g_utf8_next_char(p)) {
		const gunichar c = g_utf8_get_char(p);
		if (c != '\t' && g_unichar_type(c) != G_UNICODE_SPACE_SEPARATOR)
			return FALSE;
	}
	return TRUE;
}

static const char *line_start(const char *text, const char *at) {
	while (at > text && at[-1] != '\n')
		at--;
	return at;
}

static const char *line_end(const char *at) {
	const char *nl = strchr(at, '\n');
	return nl ? nl : at + strlen(at);
}

char *beresta_paste_separated_table(const char *md, const char *note, int start, int end) {
	if (!md || !*md)
		return g_strdup(md ? md : "");
	const glong len = g_utf8_strlen(note, -1);
	start			= (int)CLAMP(start, 0, len);
	end				= (int)CLAMP(end, start, len);
	const char *s	= g_utf8_offset_to_pointer(note, start);
	const char *e	= g_utf8_offset_to_pointer(note, end);

	// the first and last line of what is pasted, without the line breaks at its ends
	const char *a = md, *b = md + strlen(md);
	while (a < b && (*a == '\n' || *a == '\r'))
		a++;
	while (b > a && (b[-1] == '\n' || b[-1] == '\r'))
		b--;
	const char *first_end = memchr(a, '\n', (size_t)(b - a));
	const char *last	  = b;
	while (last > a && last[-1] != '\n')
		last--;
	const gboolean table_first = a < b && *a == '|' && (!first_end || first_end > a);
	const gboolean table_last  = last < b && *last == '|';

	GString *out = g_string_new(NULL);
	if (table_first) {
		const char *ls	   = line_start(note, s);
		gboolean prev_text = FALSE;
		if (ls > note) {
			const char *ps = line_start(note, ls - 1);
			prev_text	   = !blank(ps, ls - 1);
		}
		if (!blank(ls, s))
			g_string_append(out, "\n\n");
		else if (ls == s && prev_text)
			g_string_append(out, "\n");
	}
	g_string_append(out, md);
	if (table_last) {
		const char *le	   = line_end(e);
		gboolean next_text = FALSE;
		if (*le == '\n')
			next_text = !blank(le + 1, line_end(le + 1));
		const gboolean nl = g_str_has_suffix(md, "\n");
		if (!blank(e, le))
			g_string_append(out, nl ? "\n" : "\n\n");
		else if (e == le && next_text && !nl)
			g_string_append(out, "\n");
	}
	return g_string_free(out, FALSE);
}
