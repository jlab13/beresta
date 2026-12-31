#include "notelist/note_row.h"

#include <adwaita.h>
#include <math.h>

#include "core/i18n.h"
#include "notelist/note_format.h"

#define THUMB_SIDE 42
#define THUMB_RADIUS 5
#define ICON_SIDE 12
// between the lines; between the parts of a line; between the text and the thumbnail
#define LINE_GAP 2
#define PART_GAP 4
#define THUMB_GAP 8
// the sizes of the second and the third line against the title's
#define DETAIL_SCALE 0.92
#define INFO_SCALE 0.85
// a row is as wide as its list: what it asks for itself only has to be little
#define NATURAL_TEXT 160

// one widget that draws the row itself, not a tree of boxes, labels and images: GtkListView keeps
// some two hundred rows, and measuring eleven widgets each (with their texts shaped for it) was
// most of the first frame and of every change of folder. Here the height comes from the fonts
// alone, and a text is shaped when its row is drawn: the rows on screen
struct _BerestaNoteRow {
	GtkWidget parent_instance;
	GtkListItem *item; // weak: it holds the row
	BerestaNote *note;
	// what it shows
	char *title, *tasks, *detail, *info, *info_icon;
	gboolean pinned;
	GdkPaintable *thumb;
	// made when drawn, dropped when what they show or the style changes
	PangoLayout *title_layout, *tasks_layout, *detail_layout, *info_layout;
	GtkIconPaintable *pin_paintable, *info_paintable;
};

G_DEFINE_FINAL_TYPE(BerestaNoteRow, beresta_note_row, GTK_TYPE_WIDGET)


/* ==== the fonts of the three lines ==== */

typedef struct {
	PangoFontDescription *base; // the font these are for
	double resolution;
	int title, detail, info; // line heights, px
} LineHeights;

static PangoFontDescription *scaled(const PangoFontDescription *base, double scale, gboolean bold) {
	PangoFontDescription *d = pango_font_description_copy(base);
	if (bold)
		pango_font_description_set_weight(d, PANGO_WEIGHT_BOLD);
	if (scale != 1.0) {
		const int size = (int)round(pango_font_description_get_size(base) * scale);
		if (pango_font_description_get_size_is_absolute(base))
			pango_font_description_set_absolute_size(d, size);
		else
			pango_font_description_set_size(d, size);
	}
	return d;
}

static int line_height(PangoContext *context, const PangoFontDescription *base, double scale, gboolean bold) {
	g_autoptr(PangoFontDescription) d	= scaled(base, scale, bold);
	g_autoptr(PangoFontMetrics) metrics = pango_context_get_metrics(context, d, pango_context_get_language(context));
	return PANGO_PIXELS_CEIL(pango_font_metrics_get_height(metrics));
}

// every row has the same font: the heights are worked out once for it
static const LineHeights *line_heights(GtkWidget *widget) {
	static LineHeights h;
	PangoContext *context			 = gtk_widget_get_pango_context(widget);
	const PangoFontDescription *base = pango_context_get_font_description(context);
	const double resolution			 = pango_cairo_context_get_resolution(context);
	if (!h.base || h.resolution != resolution || !pango_font_description_equal(h.base, base)) {
		g_clear_pointer(&h.base, pango_font_description_free);
		h.base		 = pango_font_description_copy(base);
		h.resolution = resolution;
		h.title		 = line_height(context, base, 1.0, TRUE);
		h.detail	 = line_height(context, base, DETAIL_SCALE, FALSE);
		h.info		 = line_height(context, base, INFO_SCALE, FALSE);
	}
	return &h;
}

static int lines_height(BerestaNoteRow *self) {
	const LineHeights *h = line_heights(GTK_WIDGET(self));
	return h->title + LINE_GAP + h->detail + (self->info ? LINE_GAP + h->info : 0);
}


/* ==== what is drawn ==== */

static void drop_layouts(BerestaNoteRow *self) {
	g_clear_object(&self->title_layout);
	g_clear_object(&self->tasks_layout);
	g_clear_object(&self->detail_layout);
	g_clear_object(&self->info_layout);
	g_clear_object(&self->pin_paintable);
	g_clear_object(&self->info_paintable);
}

// a line of text that ends in "…" when it does not fit (ellipsize) or keeps its width
static PangoLayout *text_layout(BerestaNoteRow *self, const char *text, gboolean markup, double scale, gboolean bold, gboolean ellipsize) {
	GtkWidget *widget					 = GTK_WIDGET(self);
	PangoLayout *layout					 = gtk_widget_create_pango_layout(widget, NULL);
	g_autoptr(PangoFontDescription) font = scaled(pango_context_get_font_description(gtk_widget_get_pango_context(widget)), scale, bold);
	pango_layout_set_font_description(layout, font);
	if (markup)
		pango_layout_set_markup(layout, text, -1);
	else
		pango_layout_set_text(layout, text, -1);
	pango_layout_set_single_paragraph_mode(layout, TRUE);
	if (ellipsize)
		pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
	return layout;
}

static GtkIconPaintable *icon(BerestaNoteRow *self, const char *name) {
	GtkWidget *widget = GTK_WIDGET(self);
	return gtk_icon_theme_lookup_icon(gtk_icon_theme_get_for_display(gtk_widget_get_display(widget)), name, NULL, ICON_SIDE,
			gtk_widget_get_scale_factor(widget), gtk_widget_get_direction(widget), 0);
}

static double dim_opacity(void) { return adw_style_manager_get_high_contrast(adw_style_manager_get_default()) ? 0.9 : 0.55; }

// x of something w wide that starts at x from the row's start: from the right in a right-to-left row
static float place(BerestaNoteRow *self, int width, int x, int w) {
	return gtk_widget_get_direction(GTK_WIDGET(self)) == GTK_TEXT_DIR_RTL ? (float)(width - x - w) : (float)x;
}

// a line of text in its box (x, y, w, line): ellipsized to w, centred in the line's height
static void draw_text(BerestaNoteRow *self, GtkSnapshot *snapshot, PangoLayout *layout, int width, int x, int y, int w, int line,
		const GdkRGBA *color) {
	if (w <= 0)
		return;
	if (pango_layout_get_ellipsize(layout) != PANGO_ELLIPSIZE_NONE) {
		pango_layout_set_width(layout, w * PANGO_SCALE);
		pango_layout_set_alignment(layout,
				gtk_widget_get_direction(GTK_WIDGET(self)) == GTK_TEXT_DIR_RTL ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
	}
	int height = 0;
	pango_layout_get_pixel_size(layout, NULL, &height);
	gtk_snapshot_save(snapshot);
	gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT(place(self, width, x, w), (float)(y + (line - height) / 2)));
	gtk_snapshot_append_layout(snapshot, layout, color);
	gtk_snapshot_restore(snapshot);
}

static void draw_icon(BerestaNoteRow *self, GtkSnapshot *snapshot, GtkIconPaintable *paintable, int width, int x, int y, int line,
		const GdkRGBA *color) {
	gtk_snapshot_save(snapshot);
	gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT(place(self, width, x, ICON_SIDE), (float)(y + (line - ICON_SIDE) / 2)));
	gtk_symbolic_paintable_snapshot_symbolic(GTK_SYMBOLIC_PAINTABLE(paintable), snapshot, ICON_SIDE, ICON_SIDE, color, 1);
	gtk_snapshot_restore(snapshot);
}

static void beresta_note_row_snapshot(GtkWidget *widget, GtkSnapshot *snapshot) {
	BerestaNoteRow *self = BERESTA_NOTE_ROW(widget);
	if (!self->title)
		return; // nothing shown yet
	const int width = gtk_widget_get_width(widget), height = gtk_widget_get_height(widget);
	const LineHeights *h = line_heights(widget);
	GdkRGBA color;
	gtk_widget_get_color(widget, &color);
	GdkRGBA dim = color;
	dim.alpha	= (float)(color.alpha * dim_opacity());

	// the thumbnail at the end, the lines in what is left, both centred in the row's height
	int text = width;
	if (self->thumb) {
		const graphene_rect_t box = GRAPHENE_RECT_INIT(place(self, width, width - THUMB_SIDE, THUMB_SIDE),
				(float)((height - THUMB_SIDE) / 2), THUMB_SIDE, THUMB_SIDE);
		GskRoundedRect clip;
		gsk_rounded_rect_init_from_rect(&clip, &box, THUMB_RADIUS);
		gtk_snapshot_push_rounded_clip(snapshot, &clip);
		gtk_snapshot_save(snapshot);
		gtk_snapshot_translate(snapshot, &box.origin);
		gdk_paintable_snapshot(self->thumb, snapshot, THUMB_SIDE, THUMB_SIDE);
		gtk_snapshot_restore(snapshot);
		gtk_snapshot_pop(snapshot);
		text = width - THUMB_SIDE - THUMB_GAP;
	}
	int y = (height - lines_height(self)) / 2;

	// the pin, the title, the count of tasks at the end
	int x = 0, title_end = text;
	if (self->pinned) {
		if (!self->pin_paintable)
			self->pin_paintable = icon(self, "view-pin-symbolic");
		// orange, the text's own colour in a selected row
		GdkRGBA orange = color;
		if (!self->item || !gtk_list_item_get_selected(self->item))
			adw_accent_color_to_rgba(ADW_ACCENT_COLOR_ORANGE, &orange);
		draw_icon(self, snapshot, self->pin_paintable, width, x, y, h->title, &orange);
		x += ICON_SIDE + PART_GAP;
	}
	if (self->tasks) {
		if (!self->tasks_layout) {
			self->tasks_layout			   = text_layout(self, self->tasks, FALSE, INFO_SCALE, FALSE, FALSE);
			g_autoptr(PangoAttrList) attrs = pango_attr_list_new();
			pango_attr_list_insert(attrs, pango_attr_font_features_new("tnum=1"));
			pango_layout_set_attributes(self->tasks_layout, attrs);
		}
		int w = 0;
		pango_layout_get_pixel_size(self->tasks_layout, &w, NULL);
		draw_text(self, snapshot, self->tasks_layout, width, text - w, y, w, h->title, &dim);
		title_end = text - w - PART_GAP;
	}
	if (!self->title_layout)
		self->title_layout = text_layout(self, self->title, FALSE, 1.0, TRUE, TRUE);
	draw_text(self, snapshot, self->title_layout, width, x, y, title_end - x, h->title, &color);
	y += h->title + LINE_GAP;

	// the date and the snippet (dimmed inside the markup)
	if (!self->detail_layout)
		self->detail_layout = text_layout(self, self->detail, TRUE, DETAIL_SCALE, FALSE, TRUE);
	draw_text(self, snapshot, self->detail_layout, width, 0, y, text, h->detail, &color);
	y += h->detail + LINE_GAP;

	// the folder, or the days left in the trash
	if (self->info) {
		x = 0;
		if (self->info_icon) {
			if (!self->info_paintable)
				self->info_paintable = icon(self, self->info_icon);
			draw_icon(self, snapshot, self->info_paintable, width, x, y, h->info, &dim);
			x += ICON_SIDE + PART_GAP;
		}
		if (!self->info_layout)
			self->info_layout = text_layout(self, self->info, FALSE, INFO_SCALE, FALSE, TRUE);
		draw_text(self, snapshot, self->info_layout, width, x, y, text - x, h->info, &dim);
	}
}


/* ==== the widget ==== */

static GtkSizeRequestMode beresta_note_row_get_request_mode(GtkWidget *widget) { return GTK_SIZE_REQUEST_CONSTANT_SIZE; }

// the padding, the least height and the separator are the style's (noterow in note_list.c)
static void beresta_note_row_measure(GtkWidget *widget, GtkOrientation orientation, int for_size, int *minimum, int *natural,
		int *minimum_baseline, int *natural_baseline) {
	BerestaNoteRow *self = BERESTA_NOTE_ROW(widget);
	if (orientation == GTK_ORIENTATION_HORIZONTAL) {
		*minimum = self->thumb ? THUMB_SIDE + THUMB_GAP : 0;
		*natural = *minimum + NATURAL_TEXT;
	} else
		*minimum = *natural = MAX(lines_height(self), self->thumb ? THUMB_SIDE : 0);
}

// the font or the colours changed: the texts are laid out again when drawn
static void beresta_note_row_css_changed(GtkWidget *widget, GtkCssStyleChange *change) {
	drop_layouts(BERESTA_NOTE_ROW(widget));
	GTK_WIDGET_CLASS(beresta_note_row_parent_class)->css_changed(widget, change);
}

static void beresta_note_row_system_setting_changed(GtkWidget *widget, GtkSystemSetting setting) {
	drop_layouts(BERESTA_NOTE_ROW(widget));
	GTK_WIDGET_CLASS(beresta_note_row_parent_class)->system_setting_changed(widget, setting);
	gtk_widget_queue_resize(widget);
}

static void beresta_note_row_direction_changed(GtkWidget *widget, GtkTextDirection previous) {
	drop_layouts(BERESTA_NOTE_ROW(widget));
	gtk_widget_queue_draw(widget);
}

static void beresta_note_row_dispose(GObject *obj) {
	BerestaNoteRow *self = BERESTA_NOTE_ROW(obj);
	self->item			 = NULL; // may be gone already: its handler goes with either of the two
	g_clear_object(&self->note);
	g_clear_object(&self->thumb);
	drop_layouts(self);
	G_OBJECT_CLASS(beresta_note_row_parent_class)->dispose(obj);
}

static void beresta_note_row_finalize(GObject *obj) {
	BerestaNoteRow *self = BERESTA_NOTE_ROW(obj);
	g_free(self->title);
	g_free(self->tasks);
	g_free(self->detail);
	g_free(self->info);
	g_free(self->info_icon);
	G_OBJECT_CLASS(beresta_note_row_parent_class)->finalize(obj);
}

static void beresta_note_row_class_init(BerestaNoteRowClass *klass) {
	GtkWidgetClass *wc				= GTK_WIDGET_CLASS(klass);
	G_OBJECT_CLASS(klass)->dispose	= beresta_note_row_dispose;
	G_OBJECT_CLASS(klass)->finalize = beresta_note_row_finalize;
	wc->get_request_mode			= beresta_note_row_get_request_mode;
	wc->measure						= beresta_note_row_measure;
	wc->snapshot					= beresta_note_row_snapshot;
	wc->css_changed					= beresta_note_row_css_changed;
	wc->system_setting_changed		= beresta_note_row_system_setting_changed;
	wc->direction_changed			= beresta_note_row_direction_changed;
	gtk_widget_class_set_css_name(wc, "noterow");
}

static void beresta_note_row_init(BerestaNoteRow *self) { gtk_widget_set_hexpand(GTK_WIDGET(self), TRUE); }

// the pin of a selected row takes the text's colour
static void on_selected(GtkListItem *item, GParamSpec *pspec, BerestaNoteRow *self) {
	if (self->pinned)
		gtk_widget_queue_draw(GTK_WIDGET(self));
}

void beresta_note_row_set_item(BerestaNoteRow *self, GtkListItem *item) {
	if (self->item)
		g_signal_handlers_disconnect_by_data(self->item, self);
	self->item = item;
	if (item)
		g_signal_connect_object(item, "notify::selected", G_CALLBACK(on_selected), self, G_CONNECT_DEFAULT);
	else
		g_clear_object(&self->note);
}

GtkWidget *beresta_note_row_new(GtkListItem *item) {
	BerestaNoteRow *self = g_object_new(BERESTA_TYPE_NOTE_ROW, NULL);
	beresta_note_row_set_item(self, item);
	return GTK_WIDGET(self);
}

// the snippet as a screen reader says it: without the marks of the matches
static char *plain_snippet(const char *snippet) {
	GString *s = g_string_new(NULL);
	for (const char *p = snippet; *p; p = g_utf8_next_char(p)) {
		const gunichar c = g_utf8_get_char(p);
		if (c != 0x02 && c != 0x03)
			g_string_append_unichar(s, c);
	}
	return g_strstrip(g_string_free(s, FALSE));
}

void beresta_note_row_show(BerestaNoteRow *self, BerestaNote *note, const char *date, const char *info, const char *info_icon,
		GdkPaintable *thumbnail) {
	g_set_object(&self->note, note);
	const char *title		= *note->title ? note->title : C_("NoteList", "New Note");
	g_autofree char *tasks	= note->tasks_total ? g_strdup_printf("%u/%u", note->tasks_done, note->tasks_total) : NULL;
	g_autofree char *detail = beresta_note_list_detail_markup(date, note->snippet);
	const gboolean pinned	= note->pinned && !note->trashed;
	// as tall as before unless the third line or the thumbnail came or went
	const gboolean resize = !self->title || !info != !self->info || !thumbnail != !self->thumb;
	gboolean redraw		  = resize || pinned != self->pinned || thumbnail != self->thumb;
	self->pinned		  = pinned;
	g_set_object(&self->thumb, thumbnail);
	if (g_set_str(&self->title, title)) {
		g_clear_object(&self->title_layout);
		redraw = TRUE;
	}
	if (g_set_str(&self->tasks, tasks)) {
		g_clear_object(&self->tasks_layout);
		redraw = TRUE;
	}
	if (g_set_str(&self->detail, detail)) {
		g_clear_object(&self->detail_layout);
		redraw = TRUE;
	}
	if (g_set_str(&self->info, info)) {
		g_clear_object(&self->info_layout);
		redraw = TRUE;
	}
	if (g_set_str(&self->info_icon, info ? info_icon : NULL)) {
		g_clear_object(&self->info_paintable);
		redraw = TRUE;
	}
	if (!redraw)
		return; // shown again as it was: typing in the note of a row far from the one it changes
	if (self->item) {
		// the list item's label is the title (note_list.c): the rest of the row follows it
		g_autofree char *snippet = plain_snippet(note->snippet);
		g_autoptr(GString) said	 = g_string_new(NULL);
		for (const char *const *part = (const char *const[]){date, tasks, snippet, info, NULL, NULL}, *const *end = part + 4; part < end;
				part++)
			if (*part && **part)
				g_string_append_printf(said, "%s%s", said->len ? ", " : "", *part);
		gtk_list_item_set_accessible_description(self->item, said->str);
	}
	if (resize)
		gtk_widget_queue_resize(GTK_WIDGET(self));
	else
		gtk_widget_queue_draw(GTK_WIDGET(self));
}

BerestaNote *beresta_note_row_get_note(BerestaNoteRow *self) { return self->note; }

GtkListItem *beresta_note_row_get_item(BerestaNoteRow *self) { return self->item; }

char *beresta_note_row_describe(BerestaNoteRow *self) {
	return g_strdup_printf("%s%s|%s|%s|%s%s", self->pinned ? "📌" : "", self->title ? self->title : "", self->tasks ? self->tasks : "",
			self->detail ? self->detail : "", self->info ? self->info : "", self->thumb ? "|thumb" : "");
}
