#include "editor/style.h"

#include <adwaita.h>
#include <math.h>
#include <string.h>

#include "core/settings.h"

// what a character has applied: a bit per BerestaStyle, the index + 1 of its letter spacing tag
// from SIG_SPACING up; SIG_UNKNOWN for tags that came from elsewhere (text inserted with its
// tags): all of ours go before the new ones are applied
#define SIG_STYLES ((1ull << BERESTA_STYLE_N) - 1)
#define SIG_SPACING 40
#define SIG_UNKNOWN (1ull << 63)
#define BIT(style) (1ull << (style))
#define SIG_UNSEEN (BIT(BERESTA_STYLE_CLEAR) | BIT(BERESTA_STYLE_COLLAPSED) | BIT(BERESTA_STYLE_HIDDEN))
#define SPACING_OF(sig) ((guint)(((sig) >> SIG_SPACING) & 0xffff))

static const double heading_scale[] = {1.6, 1.35, 1.18, 1.05, 1.0, 1.0};

static const char *const tag_names[BERESTA_STYLE_N] = {
		"h1",
		"h2",
		"h3",
		"h4",
		"h5",
		"h6",
		"quote",
		"task-done",
		"list-marker",
		"html",
		"link",
		"hashtag",
		"emphasis",
		"strong",
		"strike",
		"code",
		"code-block",
		"table",
		"table-header",
		"marker",
		"table-delim",
		"rule",
		"task",
		"task-checked",
		"clear",
		"bullet",
		"dash",
		"code-top",
		"code-bottom",
		"collapsed",
		"hidden",
};

struct _BerestaEditorStyle {
	GtkTextView *view; // weak: the view owns us through the editor
	GtkTextBuffer *buffer;
	GtkTextTag *tags[BERESTA_STYLE_N];
	GtkTextTag *no_spelling; // libspelling's (GtkSourceView's) name: code, addresses, tags, HTML
	GArray *have;			 // guint64 per character
	// letter spacing of wide glyphs in tables: tag i is index i + 1 in a signature
	GPtrArray *spacing_tags;
	GArray *spacing_values;		// int, Pango units
	GHashTable *spacing_of;		// "r<cluster>" / "b<cluster>" (bold) -> int spacing
	gboolean applying;			// our own tag changes (apply-tag from elsewhere marks text unknown)
	gboolean formatted;			// the "formatted-view" setting
	int size;					// px
	char *family, *mono;		// the system's document and monospace fonts
	BerestaEditorColors colors; // as the tags have them
	GCallback changed;
	gpointer data;
	gulong settings_handlers[2];
	gulong manager_handlers[5];
	gulong apply_handler;
	guint idle;
};


/* ==== the base font: CSS of every note's text view ==== */

static GtkCssProvider *css_provider;
static char *css_text;

static int setting_font_size(void) { return CLAMP(g_settings_get_int(beresta_settings(), "font-size"), 10, 36); }

static char *font_family(const char *font_name, const char *fallback) {
	PangoFontDescription *d = font_name ? pango_font_description_from_string(font_name) : NULL;
	const char *family		= d ? pango_font_description_get_family(d) : NULL;
	char *out				= g_strdup(family && *family ? family : fallback);
	if (d)
		pango_font_description_free(d);
	return out;
}

static void update_css(int size, const char *family) {
	GdkDisplay *display = gdk_display_get_default();
	if (!display)
		return;
	// a CSS string: quotes and backslashes escaped
	GString *quoted = g_string_new("\"");
	for (const char *p = family; *p; p++) {
		if (*p == '"' || *p == '\\')
			g_string_append_c(quoted, '\\');
		g_string_append_c(quoted, *p);
	}
	g_string_append_c(quoted, '"');
	// points, so the size follows the system's text scaling like the rest of the desktop
	char pt[G_ASCII_DTOSTR_BUF_SIZE];
	g_ascii_formatd(pt, sizeof pt, "%.2f", size * 0.75);
	char *text = g_strdup_printf("textview.beresta-note { font-family: %s; font-size: %spt; line-height: 1.2; }", quoted->str, pt);
	g_string_free(quoted, TRUE);
	if (css_text && !strcmp(css_text, text)) {
		g_free(text);
		return;
	}
	if (!css_provider) {
		css_provider = gtk_css_provider_new();
		gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(css_provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	}
	gtk_css_provider_load_from_string(css_provider, text);
	g_free(css_text);
	css_text = text;
}


/* ==== colours ==== */

static GdkRGBA faded(const GdkRGBA *c, double alpha) { return (GdkRGBA){c->red, c->green, c->blue, (float)(c->alpha * alpha)}; }

static BerestaEditorColors compute_colors(BerestaEditorStyle *self) {
	BerestaEditorColors c;
	gtk_widget_get_color(GTK_WIDGET(self->view), &c.text);
	AdwStyleManager *sm = adw_style_manager_get_default();
	const gboolean hc	= adw_style_manager_get_high_contrast(sm);
	// macOS's secondary, tertiary and fill colours as libadwaita fades its own (dim-label 55 %)
	c.secondary	 = faded(&c.text, hc ? 0.8 : 0.55);
	c.tertiary	 = faded(&c.text, hc ? 0.6 : 0.3);
	c.separator	 = faded(&c.text, hc ? 0.5 : 0.15);
	c.code_fill	 = faded(&c.text, 0.08);
	c.block_fill = faded(&c.text, 0.05);
	adw_accent_color_to_standalone_rgba(adw_style_manager_get_accent_color(sm), adw_style_manager_get_dark(sm), &c.accent);
	GdkRGBA *bg = adw_style_manager_get_accent_color_rgba(sm);
	c.accent_bg = *bg;
	gdk_rgba_free(bg);
	c.accent_fg = (GdkRGBA){1, 1, 1, 1};
	return c;
}

static gboolean same_colors(const BerestaEditorColors *a, const BerestaEditorColors *b) {
	return gdk_rgba_equal(&a->text, &b->text) && gdk_rgba_equal(&a->secondary, &b->secondary) &&
		   gdk_rgba_equal(&a->tertiary, &b->tertiary) && gdk_rgba_equal(&a->accent, &b->accent) &&
		   gdk_rgba_equal(&a->accent_bg, &b->accent_bg);
}


/* ==== the tags ==== */

// the properties that depend on the font size and the colours
static void retune(BerestaEditorStyle *self) {
	const int s		   = self->size;
	const double small = round(s * 0.9) / s;
	// Pango takes an alpha of 0 for "unset", that is opaque: the least it shows
	const GdkRGBA clear			 = {0, 0, 0, 0.0005f};
	const BerestaEditorColors *c = &self->colors;
	GtkTextTag **t				 = self->tags;
	for (int h = 0; h < 6; h++)
		g_object_set(t[BERESTA_STYLE_H1 + h], "weight", PANGO_WEIGHT_BOLD, "scale", round(s * heading_scale[h]) / s, "pixels-above-lines",
				(int)round(0.6 * s), "pixels-below-lines", (int)round(0.25 * s), NULL);
	g_object_set(t[BERESTA_STYLE_QUOTE], "foreground-rgba", &c->secondary, "left-margin", BERESTA_EDITOR_MARGIN + 18, NULL);
	g_object_set(t[BERESTA_STYLE_TASK_DONE], "strikethrough", TRUE, "foreground-rgba", &c->secondary, NULL);
	g_object_set(t[BERESTA_STYLE_LIST_MARKER], "foreground-rgba", &c->secondary, NULL);
	g_object_set(t[BERESTA_STYLE_HTML], "foreground-rgba", &c->secondary, NULL);
	g_object_set(t[BERESTA_STYLE_LINK], "foreground-rgba", &c->accent, NULL);
	g_object_set(t[BERESTA_STYLE_HASHTAG], "foreground-rgba", &c->accent, NULL);
	g_object_set(t[BERESTA_STYLE_EMPHASIS], "style", PANGO_STYLE_ITALIC, NULL);
	g_object_set(t[BERESTA_STYLE_STRONG], "weight", PANGO_WEIGHT_BOLD, NULL);
	g_object_set(t[BERESTA_STYLE_STRIKE], "strikethrough", TRUE, NULL);
	// inline code: 0.9 of the size around it (a tag's scale multiplies the others')
	g_object_set(t[BERESTA_STYLE_CODE], "family", self->mono, "scale", 0.9, "background-rgba", &c->code_fill, NULL);
	g_object_set(t[BERESTA_STYLE_CODE_BLOCK], "family", self->mono, "scale", small, "left-margin", BERESTA_EDITOR_MARGIN + 12,
			"right-margin", BERESTA_EDITOR_MARGIN + 12, "line-height", 1.1, NULL);
	g_object_set(t[BERESTA_STYLE_TABLE], "family", self->mono, "scale", small, NULL);
	g_object_set(t[BERESTA_STYLE_TABLE_HEADER], "weight", PANGO_WEIGHT_BOLD, NULL);
	g_object_set(t[BERESTA_STYLE_MARKER], "foreground-rgba", &c->tertiary, NULL);
	g_object_set(t[BERESTA_STYLE_TABLE_DELIM], "foreground-rgba", &c->tertiary, NULL);
	g_object_set(t[BERESTA_STYLE_RULE], "foreground-rgba", &c->tertiary, NULL);
	g_object_set(t[BERESTA_STYLE_TASK], "foreground-rgba", &clear, NULL);
	g_object_set(t[BERESTA_STYLE_TASK_CHECKED], "foreground-rgba", &clear, NULL);
	g_object_set(t[BERESTA_STYLE_CLEAR], "foreground-rgba", &clear, NULL);
	// with what a line of code has above and below its letters, about the 12 of the sides
	const int pad = (int)round(0.55 * s);
	g_object_set(t[BERESTA_STYLE_CODE_TOP], "pixels-above-lines", pad, NULL);
	g_object_set(t[BERESTA_STYLE_CODE_BOTTOM], "pixels-below-lines", pad + (int)round(0.15 * s), NULL);
	g_object_set(t[BERESTA_STYLE_COLLAPSED], "foreground-rgba", &clear, "size-points", 1.0, "line-height", 1.0, "pixels-above-lines", 0,
			"pixels-below-lines", 0, NULL);
	g_object_set(t[BERESTA_STYLE_HIDDEN], "invisible", TRUE, NULL);
}

// the fonts as the system and the settings have them now; TRUE if they changed
static gboolean read_fonts(BerestaEditorStyle *self) {
	AdwStyleManager *sm	  = adw_style_manager_get_default();
	const int size		  = setting_font_size();
	g_autofree char *doc  = font_family(adw_style_manager_get_document_font_name(sm), "Sans");
	g_autofree char *mono = font_family(adw_style_manager_get_monospace_font_name(sm), "Monospace");
	update_css(size, doc);
	if (size == self->size && !g_strcmp0(doc, self->family) && !g_strcmp0(mono, self->mono))
		return FALSE;
	self->size = size;
	g_free(self->family);
	g_free(self->mono);
	self->family = g_steal_pointer(&doc);
	self->mono	 = g_steal_pointer(&mono);
	return TRUE;
}

static void notify_changed(BerestaEditorStyle *self) {
	if (self->changed)
		((void (*)(gpointer))self->changed)(self->data);
}

static void fonts_changed(BerestaEditorStyle *self) {
	if (!read_fonts(self))
		return;
	retune(self);
	// the glyphs of tables are measured again: everything is applied afresh
	g_hash_table_remove_all(self->spacing_of);
	guint64 *have = (guint64 *)self->have->data;
	for (guint i = 0; i < self->have->len; i++)
		have[i] |= SIG_UNKNOWN;
	notify_changed(self);
}

static void on_font_setting(GSettings *settings, const char *key, BerestaEditorStyle *self) { fonts_changed(self); }

static void on_formatted_setting(GSettings *settings, const char *key, BerestaEditorStyle *self) {
	const gboolean formatted = g_settings_get_boolean(settings, "formatted-view");
	if (formatted == self->formatted)
		return;
	self->formatted = formatted;
	notify_changed(self);
}

static void on_manager_fonts(AdwStyleManager *sm, GParamSpec *pspec, BerestaEditorStyle *self) { fonts_changed(self); }

static gboolean colors_idle(gpointer data) {
	BerestaEditorStyle *self = data;
	self->idle				 = 0;
	BerestaEditorColors c	 = compute_colors(self);
	if (same_colors(&c, &self->colors))
		return G_SOURCE_REMOVE;
	self->colors = c;
	retune(self);
	notify_changed(self);
	return G_SOURCE_REMOVE;
}

void beresta_editor_style_check_colors(BerestaEditorStyle *self) {
	// after the CSS has settled: never inside the view's own style update
	if (!self->idle)
		self->idle = g_idle_add_full(G_PRIORITY_HIGH_IDLE, colors_idle, self, NULL);
}

static void on_manager_colors(AdwStyleManager *sm, GParamSpec *pspec, BerestaEditorStyle *self) { beresta_editor_style_check_colors(self); }

// tags of ours that came with inserted text (a paste or drag of the buffer's own text): what the
// character has is not known any more
static void on_apply_tag(GtkTextBuffer *buffer, GtkTextTag *tag, GtkTextIter *start, GtkTextIter *end, BerestaEditorStyle *self) {
	if (self->applying)
		return;
	gboolean ours = tag == self->no_spelling;
	for (int i = 0; i < BERESTA_STYLE_N && !ours; i++)
		ours = tag == self->tags[i];
	for (guint i = 0; i < self->spacing_tags->len && !ours; i++)
		ours = tag == self->spacing_tags->pdata[i];
	if (!ours)
		return;
	guint64 *have = (guint64 *)self->have->data;
	const int a = gtk_text_iter_get_offset(start), b = MIN(gtk_text_iter_get_offset(end), (int)self->have->len);
	for (int i = a; i < b; i++)
		have[i] |= SIG_UNKNOWN;
}

BerestaEditorStyle *beresta_editor_style_new(GtkTextView *view, GCallback changed, gpointer data) {
	BerestaEditorStyle *self = g_new0(BerestaEditorStyle, 1);
	self->view				 = view;
	self->buffer			 = gtk_text_view_get_buffer(view);
	self->changed			 = changed;
	self->data				 = data;
	self->have				 = g_array_new(FALSE, TRUE, sizeof(guint64));
	g_array_set_size(self->have, gtk_text_buffer_get_char_count(self->buffer));
	guint64 *have = (guint64 *)self->have->data;
	for (guint i = 0; i < self->have->len; i++)
		have[i] = SIG_UNKNOWN;
	self->spacing_tags	 = g_ptr_array_new();
	self->spacing_values = g_array_new(FALSE, FALSE, sizeof(int));
	self->spacing_of	 = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	gtk_widget_add_css_class(GTK_WIDGET(view), "beresta-note");
	for (int i = 0; i < BERESTA_STYLE_N; i++) {
		g_autofree char *name = g_strconcat("beresta-style-", tag_names[i], NULL);
		self->tags[i]		  = gtk_text_buffer_create_tag(self->buffer, name, NULL);
	}
	self->no_spelling = gtk_text_buffer_create_tag(self->buffer, "gtksourceview:context-classes:no-spell-check", NULL);
	self->formatted	  = g_settings_get_boolean(beresta_settings(), "formatted-view");
	read_fonts(self);
	self->colors = compute_colors(self);
	retune(self);

	self->apply_handler		   = g_signal_connect(self->buffer, "apply-tag", G_CALLBACK(on_apply_tag), self);
	self->settings_handlers[0] = g_signal_connect(beresta_settings(), "changed::font-size", G_CALLBACK(on_font_setting), self);
	self->settings_handlers[1] = g_signal_connect(beresta_settings(), "changed::formatted-view", G_CALLBACK(on_formatted_setting), self);
	AdwStyleManager *sm		   = adw_style_manager_get_default();
	self->manager_handlers[0]  = g_signal_connect(sm, "notify::document-font-name", G_CALLBACK(on_manager_fonts), self);
	self->manager_handlers[1]  = g_signal_connect(sm, "notify::monospace-font-name", G_CALLBACK(on_manager_fonts), self);
	self->manager_handlers[2]  = g_signal_connect(sm, "notify::accent-color-rgba", G_CALLBACK(on_manager_colors), self);
	self->manager_handlers[3]  = g_signal_connect(sm, "notify::dark", G_CALLBACK(on_manager_colors), self);
	self->manager_handlers[4]  = g_signal_connect(sm, "notify::high-contrast", G_CALLBACK(on_manager_colors), self);
	return self;
}

void beresta_editor_style_free(BerestaEditorStyle *self) {
	if (!self)
		return;
	g_clear_handle_id(&self->idle, g_source_remove);
	for (guint i = 0; i < G_N_ELEMENTS(self->settings_handlers); i++)
		g_clear_signal_handler(&self->settings_handlers[i], beresta_settings());
	AdwStyleManager *sm = adw_style_manager_get_default();
	for (guint i = 0; i < G_N_ELEMENTS(self->manager_handlers); i++)
		g_clear_signal_handler(&self->manager_handlers[i], sm);
	g_clear_signal_handler(&self->apply_handler, self->buffer);
	g_array_unref(self->have);
	g_ptr_array_unref(self->spacing_tags);
	g_array_unref(self->spacing_values);
	g_hash_table_unref(self->spacing_of);
	g_free(self->family);
	g_free(self->mono);
	g_free(self);
}


/* ==== following the text ==== */

void beresta_editor_style_inserted(BerestaEditorStyle *self, int pos, int n) {
	const guint old = self->have->len;
	if (n <= 0)
		return;
	pos = CLAMP(pos, 0, (int)old);
	// GTK gives inserted text the tags both its neighbours have (apply-tag says nothing): typed
	// between two attachment links it would keep their markup's colour, which no span asks
	// to remove. Between two tagged characters it is applied afresh
	const guint64 *was	 = (const guint64 *)self->have->data;
	const gboolean both	 = pos > 0 && pos < (int)old && was[pos - 1] && was[pos];
	const guint64 unseen = both ? was[pos - 1] & was[pos] & SIG_UNSEEN : 0;
	g_array_set_size(self->have, old + (guint)n);
	guint64 *have = (guint64 *)self->have->data;
	memmove(have + pos + n, have + pos, (old - (guint)pos) * sizeof *have);
	// otherwise the text the buffer inserts has no tags (apply-tag says when it came with some)
	for (int i = pos; i < pos + n; i++)
		have[i] = both ? SIG_UNKNOWN : 0;
	if (!unseen)
		return;
	// what is typed between hidden markup shows at once, not when its spans come
	GtkTextIter s, e;
	gtk_text_buffer_get_iter_at_offset(self->buffer, &s, pos);
	gtk_text_buffer_get_iter_at_offset(self->buffer, &e, pos + n);
	for (int k = 0; k < BERESTA_STYLE_N; k++)
		if (unseen & (1ull << k))
			gtk_text_buffer_remove_tag(self->buffer, self->tags[k], &s, &e);
}

void beresta_editor_style_deleted(BerestaEditorStyle *self, int pos, int n) {
	const int len = (int)self->have->len;
	if (n <= 0 || pos < 0 || pos >= len)
		return;
	g_array_remove_range(self->have, (guint)pos, (guint)MIN(n, len - pos));
}

gboolean beresta_editor_style_has(BerestaEditorStyle *self, int offset, BerestaStyle style) {
	if (offset < 0 || offset >= (int)self->have->len)
		return FALSE;
	const guint64 sig = g_array_index(self->have, guint64, offset);
	return !(sig & SIG_UNKNOWN) && (sig & (1ull << style));
}

GtkTextTag *beresta_editor_style_tag(BerestaEditorStyle *self, BerestaStyle style) { return self->tags[style]; }

const BerestaEditorColors *beresta_editor_style_colors(BerestaEditorStyle *self) { return &self->colors; }

int beresta_editor_style_font_size(BerestaEditorStyle *self) { return self->size; }

gboolean beresta_editor_style_formatted(BerestaEditorStyle *self) { return self->formatted; }


/* ==== tables: wide glyphs in whole cells ==== */

// a grapheme cluster, roughly: a character and the marks, variation selectors, skin tones, tag
// characters and joined characters after it
static gboolean extends_cluster(gunichar c) {
	return g_unichar_ismark(c) || (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xE0100 && c <= 0xE01EF) || (c >= 0x1F3FB && c <= 0x1F3FF) ||
		   (c >= 0xE0020 && c <= 0xE007F) || c == 0x200D;
}

static gboolean regional_indicator(gunichar c) { return c >= 0x1F1E6 && c <= 0x1F1FF; }

static PangoFontDescription *table_font(BerestaEditorStyle *self) {
	PangoFontDescription *fd = pango_font_description_new();
	pango_font_description_set_family(fd, self->mono);
	pango_font_description_set_size(fd, (int)lround(round(self->size * 0.9) * 0.75 * PANGO_SCALE));
	return fd;
}

// the letter spacing that makes a cluster a whole number of cells of the table's font: the "0"
// is a cell (macOS: a difference of more than 0.25 pt)
static int cluster_spacing(BerestaEditorStyle *self, const char *cluster, gsize len, gboolean bold) {
	g_autofree char *key = g_strdup_printf("%c%.*s", bold ? 'b' : 'r', (int)len, cluster);
	gpointer value;
	if (g_hash_table_lookup_extended(self->spacing_of, key, NULL, &value))
		return GPOINTER_TO_INT(value);
	PangoLayout *layout		 = pango_layout_new(gtk_widget_get_pango_context(GTK_WIDGET(self->view)));
	PangoFontDescription *fd = table_font(self);
	if (bold)
		pango_font_description_set_weight(fd, PANGO_WEIGHT_BOLD);
	pango_layout_set_font_description(layout, fd);
	pango_font_description_free(fd);
	PangoRectangle cell, glyph;
	pango_layout_set_text(layout, "0", 1);
	pango_layout_get_extents(layout, NULL, &cell);
	pango_layout_set_text(layout, cluster, (int)len);
	pango_layout_get_extents(layout, NULL, &glyph);
	g_object_unref(layout);
	int spacing = 0;
	if (cell.width > 0 && glyph.width > 0) {
		const double cells = MAX(1.0, round((double)glyph.width / cell.width));
		spacing			   = (int)lround(cells * cell.width) - glyph.width;
		// a tag's letter spacing cannot be negative: a glyph a little wider than its cells stays so
		if (spacing <= PANGO_SCALE / 4)
			spacing = 0;
	}
	g_hash_table_insert(self->spacing_of, g_steal_pointer(&key), GINT_TO_POINTER(spacing));
	return spacing;
}

// the width of n cells of the table's font
static int cells_width(BerestaEditorStyle *self, int n) {
	gpointer value;
	if (!g_hash_table_lookup_extended(self->spacing_of, "cell", NULL, &value)) {
		g_autoptr(PangoLayout) layout = pango_layout_new(gtk_widget_get_pango_context(GTK_WIDGET(self->view)));
		PangoFontDescription *fd	  = table_font(self);
		pango_layout_set_font_description(layout, fd);
		pango_font_description_free(fd);
		// a run of them: one is rounded
		pango_layout_set_text(layout, "0000000000", -1);
		int width = 0;
		pango_layout_get_size(layout, &width, NULL);
		value = GINT_TO_POINTER(width / 10);
		g_hash_table_insert(self->spacing_of, g_strdup("cell"), value);
	}
	return GPOINTER_TO_INT(value) * n;
}

static guint spacing_index(BerestaEditorStyle *self, int spacing) {
	for (guint i = 0; i < self->spacing_values->len; i++)
		if (g_array_index(self->spacing_values, int, i) == spacing)
			return i + 1;
	g_autofree char *name = g_strdup_printf("beresta-style-spacing-%u", self->spacing_values->len);
	self->applying		  = TRUE;
	GtkTextTag *tag		  = gtk_text_buffer_create_tag(self->buffer, name, "letter-spacing", spacing, NULL);
	self->applying		  = FALSE;
	g_ptr_array_add(self->spacing_tags, tag);
	g_array_append_val(self->spacing_values, spacing);
	return self->spacing_values->len;
}

// the spacing of the non-ASCII clusters of the tables in want
static void table_spacing(BerestaEditorStyle *self, guint64 *want, int len) {
	const guint64 table = 1ull << BERESTA_STYLE_TABLE, header = 1ull << BERESTA_STYLE_TABLE_HEADER;
	for (int i = 0; i < len;) {
		if (!(want[i] & table)) {
			i++;
			continue;
		}
		int j = i;
		while (j < len && (want[j] & table))
			j++;
		GtkTextIter s, e;
		gtk_text_buffer_get_iter_at_offset(self->buffer, &s, i);
		gtk_text_buffer_get_iter_at_offset(self->buffer, &e, j);
		g_autofree char *text = gtk_text_buffer_get_slice(self->buffer, &s, &e, TRUE);
		const char *p		  = text;
		int at				  = i;
		while (*p) {
			const gunichar c = g_utf8_get_char(p);
			if (c < 0x80) {
				p++;
				at++;
				continue;
			}
			const char *start = p;
			const int first	  = at;
			gunichar prev	  = c;
			p				  = g_utf8_next_char(p);
			at++;
			while (*p) {
				const gunichar n = g_utf8_get_char(p);
				if (!(extends_cluster(n) || prev == 0x200D || (regional_indicator(prev) && regional_indicator(n) && at - first == 1)))
					break;
				prev = n;
				p	 = g_utf8_next_char(p);
				at++;
			}
			const int spacing = cluster_spacing(self, start, (gsize)(p - start), (want[first] & header) != 0);
			if (spacing) {
				const guint64 index = spacing_index(self, spacing);
				for (int k = first; k < at && k < len; k++)
					want[k] |= index << SIG_SPACING;
			}
		}
		i = j;
	}
}


/* ==== the formatted view: what is hidden ==== */

// the width of what is drawn in place of a list marker, in Pango units
static int mark_width(BerestaEditorStyle *self, const char *mark) {
	gpointer value;
	if (g_hash_table_lookup_extended(self->spacing_of, mark, NULL, &value))
		return GPOINTER_TO_INT(value);
	// (the font named: the view's own context has the old one until the next frame after a change)
	PangoLayout *layout		 = pango_layout_new(gtk_widget_get_pango_context(GTK_WIDGET(self->view)));
	PangoFontDescription *fd = pango_font_description_new();
	pango_font_description_set_family(fd, self->family);
	pango_font_description_set_size(fd, (int)lround(self->size * 0.75 * PANGO_SCALE));
	pango_layout_set_font_description(layout, fd);
	pango_font_description_free(fd);
	pango_layout_set_text(layout, mark, -1);
	int width = 0;
	pango_layout_get_size(layout, &width, NULL);
	g_object_unref(layout);
	g_hash_table_insert(self->spacing_of, g_strdup(mark), GINT_TO_POINTER(width));
	return width;
}

// a list marker: hidden, and the space after it is wider by the "•" or "–" the view draws there.
// (Clear text would show through under a selection: GTK draws that in its own colour)
static void hide_marker(BerestaEditorStyle *self, guint64 *want, const gunichar *text, int len, int a, int b, BerestaStyle style) {
	for (int k = a; k < b; k++)
		want[k] |= BIT(style);
	if (a + 1 >= b || text[a + 1] != ' ' || b >= len || text[b] == '\n') {
		// no space to widen, or one that ends its line (Pango takes letter spacing off there)
		want[a] |= BIT(BERESTA_STYLE_CLEAR);
		return;
	}
	want[a] |= BIT(BERESTA_STYLE_HIDDEN);
	int width = mark_width(self, style == BERESTA_STYLE_BULLET ? "•" : "–");
	// at the start of a line Pango takes off the half of the spacing that would go before the text
	int first = a;
	while (first > 0 && text[first - 1] != '\n' && (want[first - 1] & BIT(BERESTA_STYLE_HIDDEN)))
		first--;
	if (first == 0 || text[first - 1] == '\n')
		width *= 2;
	want[a + 1] |= (guint64)spacing_index(self, width) << SIG_SPACING;
}

// the hidden lines: whole lines of the buffer, each with its own line break (style.h)
static void hide_lines(guint64 *want, const guint8 *line, const gunichar *text, int len) {
	const guint64 hidden = BIT(BERESTA_STYLE_HIDDEN);
	for (int a = 0; a < len;) {
		int b		 = a;
		gboolean all = TRUE, any = FALSE;
		for (; b < len && text[b] != '\n'; b++) {
			all = all && (want[b] & hidden);
			any = any || line[b];
		}
		const gboolean whole = all && any;
		if (b < len) {
			if (whole)
				want[b] |= hidden;
			else
				want[b] &= ~hidden;
		} else if (whole) {
			// the last line has no break to hide, and GTK gives it a line's height all the same
			for (int k = a; k < b; k++)
				want[k] = (want[k] & ~hidden) | BIT(BERESTA_STYLE_COLLAPSED);
		}
		a = b + 1;
	}
}

// the columns stay in line: what a cell hides is made up for by the space before its pipe
static void pad_cells(BerestaEditorStyle *self, guint64 *want, const gunichar *text, int len) {
	int cells = 0;
	for (int i = 0; i < len; i++) {
		if (!(want[i] & BIT(BERESTA_STYLE_TABLE)) || text[i] == '\n')
			cells = 0;
		else if (want[i] & BIT(BERESTA_STYLE_HIDDEN))
			cells += g_unichar_iszerowidth(text[i]) ? 0 : g_unichar_iswide(text[i]) ? 2 : 1;
		else if (want[i] & BIT(BERESTA_STYLE_CLEAR)) { // a pipe
			if (cells && i > 0 && text[i - 1] == ' ' && !(want[i - 1] & BIT(BERESTA_STYLE_HIDDEN)) && !SPACING_OF(want[i - 1]))
				want[i - 1] |= (guint64)spacing_index(self, cells_width(self, cells)) << SIG_SPACING;
			cells = 0;
		}
	}
}

static gboolean is_fence(const gunichar *text, int a, int b) {
	while (a < b && (text[a] == ' ' || text[a] == '\t'))
		a++;
	return a + 2 < b && (text[a] == '`' || text[a] == '~') && text[a + 1] == text[a] && text[a + 2] == text[a];
}

// a block of code without its fence lines: its first and last line shown get the room the
// fences gave it (the fill would end at the letters). One that shows its fences (an empty block,
// docs/ui.md §5.1) has them still
static void pad_code_blocks(guint64 *want, const gunichar *text, int len) {
	const guint64 code = BIT(BERESTA_STYLE_CODE_BLOCK), hidden = BIT(BERESTA_STYLE_HIDDEN);
	for (int a = 0; a < len;) {
		if (!(want[a] & code)) {
			a++;
			continue;
		}
		int b = a;
		while (b < len && (want[b] & code))
			b++;
		// the lines of the block that are laid out: [first, first_end) and [last, last_end)
		int first = -1, first_end = -1, last = -1, last_end = -1;
		for (int ls = a; ls < b;) {
			int le = ls;
			while (le < b && text[le] != '\n')
				le++;
			gboolean shown = le < b && !(want[le] & hidden);
			for (int k = ls; k < le && !shown; k++)
				shown = !(want[k] & hidden);
			if (shown) {
				if (first < 0) {
					first	  = ls;
					first_end = le;
				}
				last	 = ls;
				last_end = le;
			}
			ls = le + 1;
		}
		if (first >= 0 && !is_fence(text, first, first_end))
			for (int k = first; k <= first_end && k < b; k++)
				want[k] |= BIT(BERESTA_STYLE_CODE_TOP);
		if (last >= 0 && !is_fence(text, last, last_end))
			for (int k = last; k <= last_end && k < b; k++)
				want[k] |= BIT(BERESTA_STYLE_CODE_BOTTOM);
		a = b;
	}
}

static void hide(BerestaEditorStyle *self, guint64 *want, const gunichar *text, int len, const struct brs_concealed_t *hidden, size_t n) {
	guint8 *line = g_new0(guint8, (gsize)len);
	for (size_t i = 0; i < n; i++) {
		const int a = (int)MIN(hidden[i].start, (size_t)len), b = (int)MIN(hidden[i].end, (size_t)len);
		if (hidden[i].kind != BRS_CONCEAL_HIDE && hidden[i].kind != BRS_CONCEAL_LINE)
			continue;
		for (int k = a; k < b; k++)
			want[k] |= BIT(BERESTA_STYLE_HIDDEN);
		if (hidden[i].kind == BRS_CONCEAL_LINE)
			memset(line + a, 1, (gsize)(b - a));
	}
	pad_cells(self, want, text, len);
	hide_lines(want, line, text, len);
	pad_code_blocks(want, text, len);
	g_free(line);
	for (size_t i = 0; i < n; i++) {
		const int a = (int)MIN(hidden[i].start, (size_t)len), b = (int)MIN(hidden[i].end, (size_t)len);
		if (a < b && (hidden[i].kind == BRS_CONCEAL_BULLET || hidden[i].kind == BRS_CONCEAL_DASH))
			hide_marker(self, want, text, len, a, b, hidden[i].kind == BRS_CONCEAL_BULLET ? BERESTA_STYLE_BULLET : BERESTA_STYLE_DASH);
		else if (hidden[i].kind == BRS_CONCEAL_BOX)
			for (int k = a; k < b; k++)
				want[k] |= BIT(BERESTA_STYLE_CLEAR); // the box is drawn
	}
}


/* ==== applying ==== */

static int style_of(const struct brs_span_t *span) {
	switch (span->style) {
	case BRS_STYLE_HEADING:
		return BERESTA_STYLE_H1 + (int)CLAMP(span->level, 1u, 6u) - 1;
	case BRS_STYLE_MARKER:
		return BERESTA_STYLE_MARKER;
	case BRS_STYLE_EMPHASIS:
		return BERESTA_STYLE_EMPHASIS;
	case BRS_STYLE_STRONG:
		return BERESTA_STYLE_STRONG;
	case BRS_STYLE_STRIKE:
		return BERESTA_STYLE_STRIKE;
	case BRS_STYLE_CODE:
		return BERESTA_STYLE_CODE;
	case BRS_STYLE_CODE_BLOCK:
		return BERESTA_STYLE_CODE_BLOCK;
	case BRS_STYLE_LINK:
	case BRS_STYLE_URL:
		return BERESTA_STYLE_LINK;
	case BRS_STYLE_QUOTE:
		return BERESTA_STYLE_QUOTE;
	case BRS_STYLE_LIST_MARKER:
		return BERESTA_STYLE_LIST_MARKER;
	case BRS_STYLE_TASK:
		return span->level ? BERESTA_STYLE_TASK_CHECKED : BERESTA_STYLE_TASK;
	case BRS_STYLE_TASK_DONE:
		return BERESTA_STYLE_TASK_DONE;
	case BRS_STYLE_TABLE:
		return BERESTA_STYLE_TABLE;
	case BRS_STYLE_TABLE_HEADER:
		return BERESTA_STYLE_TABLE_HEADER;
	case BRS_STYLE_TABLE_DELIM:
		return BERESTA_STYLE_TABLE_DELIM;
	case BRS_STYLE_RULE:
		return BERESTA_STYLE_RULE;
	case BRS_STYLE_TAG:
		return BERESTA_STYLE_HASHTAG;
	case BRS_STYLE_HTML:
		return BERESTA_STYLE_HTML;
	case BRS_STYLE_IMAGE:	   // the attachment presenter draws attachments; pictures by URL show as text
	case BRS_STYLE_TABLE_CELL: // only bounds for the commands
		return -1;
	}
	return -1;
}

// text the spell checker leaves alone: not words of a language
#define SIG_NO_SPELLING                                                                                                                    \
	((1ull << BERESTA_STYLE_CODE) | (1ull << BERESTA_STYLE_CODE_BLOCK) | (1ull << BERESTA_STYLE_LINK) | (1ull << BERESTA_STYLE_HASHTAG) |  \
			(1ull << BERESTA_STYLE_HTML) | (1ull << BERESTA_STYLE_BULLET) | (1ull << BERESTA_STYLE_DASH) | SIG_UNSEEN)

static void change_run(BerestaEditorStyle *self, GtkTextIter *s, GtkTextIter *e, guint64 from, guint64 to) {
	const gboolean unknown = (from & SIG_UNKNOWN) != 0;
	const gboolean was_off = !unknown && (from & SIG_NO_SPELLING), is_off = (to & SIG_NO_SPELLING) != 0;
	if ((unknown || was_off) && !is_off)
		gtk_text_buffer_remove_tag(self->buffer, self->no_spelling, s, e);
	else if (is_off && !was_off)
		gtk_text_buffer_apply_tag(self->buffer, self->no_spelling, s, e);
	const guint64 drop = unknown ? SIG_STYLES : (from & ~to & SIG_STYLES), add = unknown ? (to & SIG_STYLES) : (to & ~from & SIG_STYLES);
	for (int k = 0; k < BERESTA_STYLE_N; k++)
		if (drop & (1ull << k))
			gtk_text_buffer_remove_tag(self->buffer, self->tags[k], s, e);
	const guint was = SPACING_OF(from), is = SPACING_OF(to);
	if (unknown) {
		for (guint i = 0; i < self->spacing_tags->len; i++)
			gtk_text_buffer_remove_tag(self->buffer, self->spacing_tags->pdata[i], s, e);
	} else if (was && was != is)
		gtk_text_buffer_remove_tag(self->buffer, self->spacing_tags->pdata[was - 1], s, e);
	for (int k = 0; k < BERESTA_STYLE_N; k++)
		if (add & (1ull << k))
			gtk_text_buffer_apply_tag(self->buffer, self->tags[k], s, e);
	if (is && (unknown || was != is))
		gtk_text_buffer_apply_tag(self->buffer, self->spacing_tags->pdata[is - 1], s, e);
}

void beresta_editor_style_apply(BerestaEditorStyle *self, const struct brs_span_t *spans, size_t n, const struct brs_concealed_t *hidden,
		size_t hidden_n) {
	const int len = gtk_text_buffer_get_char_count(self->buffer);
	if ((int)self->have->len != len) {
		// never expected (every edit is told): start afresh
		g_array_set_size(self->have, (guint)len);
		for (int i = 0; i < len; i++)
			g_array_index(self->have, guint64, i) = SIG_UNKNOWN;
	}
	if (!len)
		return;
	guint64 *want  = g_new0(guint64, (gsize)len);
	gunichar *text = NULL;
	if (self->formatted) {
		GtkTextIter s, e;
		gtk_text_buffer_get_bounds(self->buffer, &s, &e);
		g_autofree char *utf8 = gtk_text_buffer_get_slice(self->buffer, &s, &e, TRUE);
		text				  = g_utf8_to_ucs4_fast(utf8, -1, NULL);
	}
	for (size_t i = 0; i < n; i++) {
		const int style = style_of(&spans[i]);
		if (style < 0)
			continue;
		const size_t a = MIN(spans[i].start, (size_t)len), b = MIN(spans[i].end, (size_t)len);
		if (text && (style == BERESTA_STYLE_MARKER || style == BERESTA_STYLE_TABLE_DELIM)) {
			// the markers that are not hidden (the fences of an empty block) look like text, the
			// pipes of a table give way to its grid
			for (size_t k = a; k < b; k++)
				if (text[k] == '|' && (want[k] & BIT(BERESTA_STYLE_TABLE)))
					want[k] |= BIT(BERESTA_STYLE_CLEAR);
			continue;
		}
		for (size_t k = a; k < b; k++)
			want[k] |= 1ull << style;
		if (text && style == BERESTA_STYLE_RULE)
			for (size_t k = a; k < b; k++)
				want[k] |= BIT(BERESTA_STYLE_CLEAR);
	}
	table_spacing(self, want, len);
	if (text)
		hide(self, want, text, len, hidden, hidden_n);
	g_free(text);

	guint64 *have  = (guint64 *)self->have->data;
	self->applying = TRUE;
	for (int i = 0; i < len;) {
		if (have[i] == want[i]) {
			i++;
			continue;
		}
		int j = i + 1;
		while (j < len && have[j] == have[i] && want[j] == want[i])
			j++;
		GtkTextIter s, e;
		gtk_text_buffer_get_iter_at_offset(self->buffer, &s, i);
		gtk_text_buffer_get_iter_at_offset(self->buffer, &e, j);
		change_run(self, &s, &e, have[i], want[i]);
		memcpy(have + i, want + i, (gsize)(j - i) * sizeof *have);
		i = j;
	}
	self->applying = FALSE;
	g_free(want);
}
