#include "notelist/note_format.h"

#include <pango/pango.h>
#include <string.h>

#include <beresta/beresta.h>

#include "core/i18n.h"

#define DAY_MS (24ll * 3600 * 1000)
// a title is cut to this many characters for a file name, and to this many bytes (with ".md"
// a name stays under the 255 bytes of a file system)
#define NAME_CHARS 100
#define NAME_BYTES 240


/* ==== dates ==== */

static gboolean same_day(GDateTime *a, GDateTime *b) {
	return g_date_time_get_year(a) == g_date_time_get_year(b) && g_date_time_get_day_of_year(a) == g_date_time_get_day_of_year(b);
}

char *beresta_note_list_format_date(GDateTime *date, GDateTime *now, gboolean h24) {
	// the local time zone asked for once: each asking looks at /etc/localtime, and a list shows
	// two hundred dates at a time
	g_autoptr(GTimeZone) local = g_time_zone_new_local();
	g_autoptr(GDateTime) d	   = g_date_time_to_timezone(date, local);
	g_autoptr(GDateTime) n	   = g_date_time_to_timezone(now, local);
	if (same_day(d, n)) {
		char *time = g_date_time_format(d, h24 ? "%H:%M" : "%-l:%M %p");
		return g_strstrip(time);
	}
	g_autoptr(GDateTime) today =
			g_date_time_new(local, g_date_time_get_year(n), g_date_time_get_month(n), g_date_time_get_day_of_month(n), 0, 0, 0);
	g_autoptr(GDateTime) yesterday = g_date_time_add_days(today, -1);
	g_autoptr(GDateTime) week	   = g_date_time_add_days(today, -6);
	if (g_date_time_compare(d, today) < 0 && g_date_time_compare(d, yesterday) >= 0)
		return g_strdup(C_("NoteList", "Yesterday"));
	if (g_date_time_compare(d, today) < 0 && g_date_time_compare(d, week) >= 0)
		return g_date_time_format(d, "%A");
	// earlier, or in the future (a clock that was ahead)
	return g_date_time_format(d, "%x");
}

gboolean beresta_note_list_clock_24h(void) {
	static GSettings *desktop;
	static gboolean looked;
	if (!looked) {
		looked							  = TRUE;
		GSettingsSchemaSource *source	  = g_settings_schema_source_get_default();
		g_autoptr(GSettingsSchema) schema = source ? g_settings_schema_source_lookup(source, "org.gnome.desktop.interface", TRUE) : NULL;
		if (schema && g_settings_schema_has_key(schema, "clock-format"))
			desktop = g_settings_new_full(schema, NULL, NULL);
	}
	if (desktop) {
		g_autofree char *format = g_settings_get_string(desktop, "clock-format");
		return g_strcmp0(format, "12h") != 0;
	}
	// no desktop setting: the locale's (it has no AM/PM if it counts to 24)
	g_autoptr(GDateTime) noon = g_date_time_new_local(2000, 1, 1, 12, 0, 0);
	g_autofree char *pm		  = g_date_time_format(noon, "%p");
	return !pm || !*pm;
}

char *beresta_note_list_format_days_left(gint64 trashed_at, gint64 now) {
	gint64 left = trashed_at + BRS_TRASH_DAYS * DAY_MS - now;
	long days	= left <= 0 ? 0 : (long)((left + DAY_MS - 1) / DAY_MS);
	return g_strdup_printf(NPC_("NoteList", "%ld day left", "%ld days left", days), days);
}


/* ==== the snippet ==== */

static gboolean blank(gunichar c) { return c == 0x02 || c == 0x03 || g_unichar_isspace(c); }

char *beresta_note_list_snippet_markup(const char *snippet) {
	g_autofree char *s = g_utf8_make_valid(snippet ? snippet : "", -1);
	// the visible part: from the first character that is not a space (nor a mark) to the last
	const char *first = NULL, *end = NULL;
	for (const char *p = s; *p; p = g_utf8_next_char(p))
		if (!blank(g_utf8_get_char(p))) {
			if (!first)
				first = p;
			end = g_utf8_next_char(p);
		}
	if (!first)
		return g_markup_escape_text(C_("NoteList", "No additional text"), -1);

	GString *out	= g_string_new(NULL);
	GString *run	= g_string_new(NULL);
	gboolean strong = FALSE;
	const char *p	= s;
	for (; *p; p = g_utf8_next_char(p)) {
		gunichar c = g_utf8_get_char(p);
		if (c == 0x02 || c == 0x03) {
			// the marks count wherever they are, so the bold opens even before a trimmed space
			if ((c == 0x02) != strong) {
				g_autofree char *text = g_markup_escape_text(run->str, (gssize)run->len);
				g_string_append(out, text);
				g_string_truncate(run, 0);
				g_string_append(out, c == 0x02 ? "<b>" : "</b>");
				strong = c == 0x02;
			}
			continue;
		}
		if (p < first || p >= end)
			continue;
		g_string_append_unichar(run, c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
	}
	g_autofree char *text = g_markup_escape_text(run->str, (gssize)run->len);
	g_string_append(out, text);
	if (strong)
		g_string_append(out, "</b>");
	g_string_free(run, TRUE);
	return g_string_free(out, FALSE);
}

char *beresta_note_list_detail_markup(const char *date, const char *snippet) {
	g_autofree char *text = beresta_note_list_snippet_markup(snippet);
	g_autofree char *when = g_markup_escape_text(date ? date : "", -1);
	// the dim opacity of libadwaita (--dim-opacity), here inside one label
	return g_strconcat(when, *when ? "  " : "", "<span alpha=\"55%\">", text, "</span>", NULL);
}


/* ==== files ==== */

char *beresta_note_list_file_name(const char *title) {
	const char *base	   = title && *title ? title : C_("NoteList", "New Note");
	g_autofree char *valid = g_utf8_make_valid(base, -1);
	GString *s			   = g_string_new(NULL);
	for (const char *p = valid; *p; p = g_utf8_next_char(p)) {
		gunichar c = g_utf8_get_char(p);
		if (c == '/' || c == ':')
			g_string_append_c(s, '-');
		else
			g_string_append_unichar(s, c);
	}
	glong n = g_utf8_strlen(s->str, -1);
	if (n > NAME_CHARS || s->len > NAME_BYTES) {
		// the cut falls at a grapheme boundary: a flag or an accent stays whole
		PangoLogAttr *attrs = g_new0(PangoLogAttr, n + 1);
		pango_get_log_attrs(s->str, (int)s->len, -1, pango_language_get_default(), attrs, (int)n + 1);
		glong cut = MIN(n, NAME_CHARS);
		while (cut > 0 && (!attrs[cut].is_cursor_position || g_utf8_offset_to_pointer(s->str, cut) - s->str > NAME_BYTES))
			cut--;
		g_string_truncate(s, (gsize)(g_utf8_offset_to_pointer(s->str, cut) - s->str));
		g_free(attrs);
	}
	g_string_append(s, ".md");
	return g_string_free(s, FALSE);
}

char *beresta_note_list_unique_name(GFile *dir, const char *file_name, GHashTable *used) {
	const char *dot		  = strrchr(file_name, '.');
	g_autofree char *base = dot ? g_strndup(file_name, (gsize)(dot - file_name)) : g_strdup(file_name);
	const char *ext		  = dot ? dot : "";
	char *name			  = g_strdup(file_name);
	for (guint n = 2;; n++) {
		char *key			  = g_utf8_casefold(name, -1);
		g_autoptr(GFile) file = g_file_get_child(dir, name);
		if (!g_hash_table_contains(used, key) && !g_file_query_exists(file, NULL)) {
			g_hash_table_add(used, key);
			return name;
		}
		g_free(key);
		g_free(name);
		name = g_strdup_printf("%s %u%s", base, n, ext);
	}
}

char *beresta_note_list_decode_text(const char *data, gsize len) {
	const guchar *u = (const guchar *)data;
	char *text		= NULL;
	if (len >= 3 && u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF)
		text = g_utf8_make_valid(data + 3, (gssize)(len - 3));
	else if (len >= 4 && u[0] == 0xFF && u[1] == 0xFE && u[2] == 0 && u[3] == 0)
		text = g_convert(data + 4, (gssize)(len - 4), "UTF-8", "UTF-32LE", NULL, NULL, NULL);
	else if (len >= 4 && u[0] == 0 && u[1] == 0 && u[2] == 0xFE && u[3] == 0xFF)
		text = g_convert(data + 4, (gssize)(len - 4), "UTF-8", "UTF-32BE", NULL, NULL, NULL);
	else if (len >= 2 && u[0] == 0xFF && u[1] == 0xFE)
		text = g_convert(data + 2, (gssize)(len - 2), "UTF-8", "UTF-16LE", NULL, NULL, NULL);
	else if (len >= 2 && u[0] == 0xFE && u[1] == 0xFF)
		text = g_convert(data + 2, (gssize)(len - 2), "UTF-8", "UTF-16BE", NULL, NULL, NULL);
	if (!text && g_utf8_validate_len(data, len, NULL))
		text = g_strndup(data, len);
	// no BOM and not UTF-8: an old Windows text, most likely Cyrillic
	if (!text)
		text = g_convert_with_fallback(data, (gssize)len, "UTF-8", "WINDOWS-1251", "?", NULL, NULL, NULL);
	if (!text)
		text = g_utf8_make_valid(data, (gssize)len);
	// Windows line ends
	char *w = text;
	for (const char *r = text; *r; r++)
		if (!(r[0] == '\r' && r[1] == '\n'))
			*w++ = *r;
	*w = 0;
	return text;
}
