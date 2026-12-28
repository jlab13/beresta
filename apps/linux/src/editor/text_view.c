#include "editor/text_view.h"

#include <math.h>
#include <string.h>

struct _BerestaTextView {
	GtkTextView parent_instance;
	BerestaEditorStyle *style; // the editor's
	char *date;
	// the pointing hand over a link while Ctrl is held
	gboolean inside, ctrl, hand;
	double px, py;
	GtkWidget *root; // where root_keys is, while rooted
	GtkEventController *root_keys;
};

G_DEFINE_FINAL_TYPE(BerestaTextView, beresta_text_view, GTK_TYPE_TEXT_VIEW)


/* ==== where things are ==== */

// the lines a run of characters takes, in buffer coordinates
static void run_lines(GtkTextView *view, const GtkTextIter *start, const GtkTextIter *end, int *y, int *height) {
	int y0, h0, y1, h1;
	gtk_text_view_get_line_yrange(view, start, &y0, &h0);
	GtkTextIter last = *end;
	if (gtk_text_iter_compare(&last, start) > 0 && gtk_text_iter_starts_line(&last))
		gtk_text_iter_backward_char(&last);
	gtk_text_view_get_line_yrange(view, &last, &y1, &h1);
	*y		= y0;
	*height = y1 + h1 - y0;
}

// where a character is. gtk_text_view_get_iter_location() looks it up by its byte in the line,
// hidden ones counted (GTK 4.18), so after hidden text the caret's places say it
static GdkRectangle char_rect(GtkTextView *view, const GtkTextIter *iter) {
	GdkRectangle r, next;
	if (gtk_text_iter_get_line_index(iter) == gtk_text_iter_get_visible_line_index(iter)) {
		gtk_text_view_get_iter_location(view, iter, &r);
		return r;
	}
	gtk_text_view_get_cursor_locations(view, iter, &r, NULL);
	r.width		   = 0;
	GtkTextIter it = *iter;
	if (gtk_text_iter_ends_line(&it) || !gtk_text_iter_forward_char(&it))
		return r;
	gtk_text_view_get_cursor_locations(view, &it, &next, NULL);
	// (the next one may have wrapped)
	r.width = next.y == r.y && next.x > r.x ? next.x - r.x : 0;
	return r;
}

// a circle a bit taller than the letters (round(1.1 x size)), centred on the brackets and on the
// middle of the letters (docs/ui.md §5.5)
static graphene_rect_t checkbox_rect(BerestaTextView *self, const GtkTextIter *start, const GtkTextIter *end) {
	GtkTextView *view = GTK_TEXT_VIEW(self);
	GtkTextIter last  = *end;
	gtk_text_iter_backward_char(&last);
	const GdkRectangle a = char_rect(view, start), b = char_rect(view, &last);
	const double d	= round(1.1 * beresta_editor_style_font_size(self->style));
	const double cx = (a.x + b.x + b.width) / 2.0, cy = a.y + a.height / 2.0;
	return GRAPHENE_RECT_INIT((float)round(cx - d / 2), (float)round(cy - d / 2), (float)d, (float)d);
}

typedef void (*RunFunc)(BerestaTextView *self, const GtkTextIter *start, const GtkTextIter *end, gpointer data);

// each run of tag that shows between from and to, whole
static void each_run(BerestaTextView *self, GtkTextTag *tag, const GtkTextIter *from, const GtkTextIter *to, RunFunc f, gpointer data) {
	GtkTextIter it = *from;
	if (!gtk_text_iter_has_tag(&it, tag) && !gtk_text_iter_forward_to_tag_toggle(&it, tag))
		return;
	while (gtk_text_iter_compare(&it, to) <= 0) {
		if (!gtk_text_iter_has_tag(&it, tag)) {
			if (!gtk_text_iter_forward_to_tag_toggle(&it, tag))
				break;
			continue;
		}
		GtkTextIter start = it, end = it;
		if (!gtk_text_iter_starts_tag(&start, tag))
			gtk_text_iter_backward_to_tag_toggle(&start, tag);
		gtk_text_iter_forward_to_tag_toggle(&end, tag);
		f(self, &start, &end, data);
		if (gtk_text_iter_compare(&end, &it) <= 0 || gtk_text_iter_is_end(&end))
			break;
		it = end;
	}
}


/* ==== drawing ==== */

typedef struct {
	GtkSnapshot *snapshot;
	GdkRectangle visible;
	const BerestaEditorColors *colors;
	gboolean checked;
	// hit testing
	double x, y;
	int found;
} Draw;

static void fill_rounded(GtkSnapshot *snapshot, const graphene_rect_t *r, float radius, const GdkRGBA *color) {
	GskRoundedRect rr;
	gsk_rounded_rect_init_from_rect(&rr, r, radius);
	gtk_snapshot_push_rounded_clip(snapshot, &rr);
	gtk_snapshot_append_color(snapshot, color, r);
	gtk_snapshot_pop(snapshot);
}

// the whole block of code under its lines, as wide as the text, radius 6
static void draw_code_block(BerestaTextView *self, const GtkTextIter *start, const GtkTextIter *end, gpointer data) {
	Draw *d = data;
	int y, h;
	run_lines(GTK_TEXT_VIEW(self), start, end, &y, &h);
	const graphene_rect_t r =
			GRAPHENE_RECT_INIT(BERESTA_EDITOR_MARGIN, (float)y, (float)(d->visible.width - 2 * BERESTA_EDITOR_MARGIN), (float)h);
	fill_rounded(d->snapshot, &r, 6, &d->colors->block_fill);
}

// a bar of 3 at x + 4 along the whole quote, radius 1.5
static void draw_quote_bar(BerestaTextView *self, const GtkTextIter *start, const GtkTextIter *end, gpointer data) {
	Draw *d = data;
	int y, h;
	run_lines(GTK_TEXT_VIEW(self), start, end, &y, &h);
	const graphene_rect_t r = GRAPHENE_RECT_INIT(BERESTA_EDITOR_MARGIN + 4, (float)y + 2, 3, (float)MAX(h - 4, 1));
	fill_rounded(d->snapshot, &r, 1.5f, &d->colors->tertiary);
}

// a line of 1 across the text, in the middle of the "---"
static void draw_rule(BerestaTextView *self, const GtkTextIter *start, const GtkTextIter *end, gpointer data) {
	Draw *d					= data;
	const GdkRectangle loc	= char_rect(GTK_TEXT_VIEW(self), start);
	const graphene_rect_t r = GRAPHENE_RECT_INIT(BERESTA_EDITOR_MARGIN, (float)round(loc.y + loc.height / 2.0),
			(float)(d->visible.width - 2 * BERESTA_EDITOR_MARGIN), 1);
	gtk_snapshot_append_color(d->snapshot, &d->colors->separator, &r);
}

// "•" or "–" where the list marker is hidden
static void draw_mark(BerestaTextView *self, const GtkTextIter *start, const GtkTextIter *end, PangoLayout *layout, Draw *d) {
	int h;
	pango_layout_get_pixel_size(layout, NULL, &h);
	// a run may be several markers ("- - item"): one for each
	for (GtkTextIter it = *start; gtk_text_iter_compare(&it, end) < 0 && gtk_text_iter_forward_char(&it);) {
		GtkTextIter at = it;
		gtk_text_iter_backward_char(&at);
		const gunichar c = gtk_text_iter_get_char(&at);
		if (c != '*' && c != '+' && c != '-')
			continue;
		GdkRectangle r;
		gtk_text_view_get_cursor_locations(GTK_TEXT_VIEW(self), &at, &r, NULL);
		gtk_snapshot_save(d->snapshot);
		gtk_snapshot_translate(d->snapshot, &GRAPHENE_POINT_INIT((float)r.x, (float)round(r.y + (r.height - h) / 2.0)));
		gtk_snapshot_append_layout(d->snapshot, layout, &d->colors->secondary);
		gtk_snapshot_restore(d->snapshot);
	}
}

static void draw_bullet(BerestaTextView *self, const GtkTextIter *start, const GtkTextIter *end, gpointer data) {
	g_autoptr(PangoLayout) layout = gtk_widget_create_pango_layout(GTK_WIDGET(self), "•");
	draw_mark(self, start, end, layout, data);
}

static void draw_dash(BerestaTextView *self, const GtkTextIter *start, const GtkTextIter *end, gpointer data) {
	g_autoptr(PangoLayout) layout = gtk_widget_create_pango_layout(GTK_WIDGET(self), "–");
	draw_mark(self, start, end, layout, data);
}

// the formatted view's table: a line through every pipe (clear text there), lines between the
// rows and a frame around. Only the rows that show
static void draw_grid(BerestaTextView *self, const GtkTextIter *start, const GtkTextIter *end, gpointer data) {
	Draw *d			  = data;
	GtkTextView *view = GTK_TEXT_VIEW(self);
	GtkTextTag *clear = beresta_editor_style_tag(self->style, BERESTA_STYLE_CLEAR);
	GtkTextIter row;
	gtk_text_view_get_line_at_y(view, &row, d->visible.y, NULL);
	if (gtk_text_iter_compare(&row, start) < 0) {
		row = *start;
		gtk_text_iter_set_line_offset(&row, 0);
	}
	g_autoptr(GArray) tops = g_array_new(FALSE, FALSE, sizeof(int));
	int left = G_MAXINT, right = G_MININT, bottom = 0;
	do {
		int y, h;
		gtk_text_view_get_line_yrange(view, &row, &y, &h);
		if (gtk_text_iter_compare(&row, end) >= 0 || y > d->visible.y + d->visible.height)
			break;
		if (h <= 2)
			continue; // the hidden delimiter row
		gboolean any = FALSE;
		for (GtkTextIter it = row; !gtk_text_iter_ends_line(&it); gtk_text_iter_forward_char(&it)) {
			if (gtk_text_iter_get_char(&it) != '|' || !gtk_text_iter_has_tag(&it, clear))
				continue;
			const GdkRectangle r = char_rect(view, &it);
			const int x			 = r.x + r.width / 2;
			// a row that wraps: the pipe's own line of it, out to the row's edges
			const int from = r.y - y < r.height ? y : r.y, to = y + h - (r.y + r.height) < r.height ? y + h : r.y + r.height;
			gtk_snapshot_append_color(d->snapshot, &d->colors->separator,
					&GRAPHENE_RECT_INIT((float)x, (float)from, 1, (float)(to - from)));
			left  = MIN(left, x);
			right = MAX(right, x);
			any	  = TRUE;
		}
		if (any) {
			g_array_append_val(tops, y);
			bottom = y + h;
		}
	} while (gtk_text_iter_forward_line(&row));
	if (left >= right)
		return;
	g_array_append_val(tops, bottom);
	for (guint i = 0; i < tops->len; i++)
		gtk_snapshot_append_color(d->snapshot, &d->colors->separator,
				&GRAPHENE_RECT_INIT((float)left, (float)g_array_index(tops, int, i), (float)(right - left + 1), 1));
}

static void append_circle(GtkSnapshot *snapshot, float cx, float cy, float radius, const GdkRGBA *fill, const GdkRGBA *ring) {
	GskPathBuilder *pb = gsk_path_builder_new();
	gsk_path_builder_add_circle(pb, &GRAPHENE_POINT_INIT(cx, cy), radius);
	GskPath *path = gsk_path_builder_free_to_path(pb);
	if (fill)
		gtk_snapshot_append_fill(snapshot, path, GSK_FILL_RULE_WINDING, fill);
	if (ring) {
		GskStroke *stroke = gsk_stroke_new(1.5f);
		gtk_snapshot_append_stroke(snapshot, path, stroke, ring);
		gsk_stroke_free(stroke);
	}
	gsk_path_unref(path);
}

// unchecked: a ring of 1.5 in the tertiary colour; checked: an accent circle with a white tick
static void draw_task(BerestaTextView *self, const GtkTextIter *start, const GtkTextIter *end, gpointer data) {
	Draw *d					= data;
	const graphene_rect_t r = checkbox_rect(self, start, end);
	const float x = r.origin.x + 1, y = r.origin.y + 1, w = r.size.width - 2;
	if (!d->checked) {
		append_circle(d->snapshot, x + w / 2, y + w / 2, w / 2 - 0.75f, NULL, &d->colors->tertiary);
		return;
	}
	append_circle(d->snapshot, x + w / 2, y + w / 2, w / 2, &d->colors->accent_bg, NULL);
	GskPathBuilder *pb = gsk_path_builder_new();
	gsk_path_builder_move_to(pb, x + w * 0.27f, y + w * 0.52f);
	gsk_path_builder_line_to(pb, x + w * 0.44f, y + w * 0.69f);
	gsk_path_builder_line_to(pb, x + w * 0.74f, y + w * 0.33f);
	GskPath *tick	  = gsk_path_builder_free_to_path(pb);
	GskStroke *stroke = gsk_stroke_new(MAX(1.5f, w * 0.11f));
	gsk_stroke_set_line_cap(stroke, GSK_LINE_CAP_ROUND);
	gsk_stroke_set_line_join(stroke, GSK_LINE_JOIN_ROUND);
	gtk_snapshot_append_stroke(d->snapshot, tick, stroke, &d->colors->accent_fg);
	gsk_stroke_free(stroke);
	gsk_path_unref(tick);
}

// the date of the last edit: small, secondary, centred 14 below the top of the field
static void draw_date(BerestaTextView *self, Draw *d) {
	if (!self->date || !*self->date)
		return;
	PangoLayout *layout		 = gtk_widget_create_pango_layout(GTK_WIDGET(self), self->date);
	g_autofree char *ui_font = NULL;
	g_object_get(gtk_widget_get_settings(GTK_WIDGET(self)), "gtk-font-name", &ui_font, NULL);
	PangoFontDescription *fd = pango_font_description_from_string(ui_font ? ui_font : "Sans 11");
	// libadwaita's "caption": 82 % of the interface font
	pango_font_description_set_size(fd, (int)(pango_font_description_get_size(fd) * 0.82));
	pango_layout_set_font_description(layout, fd);
	pango_font_description_free(fd);
	int w, h;
	pango_layout_get_pixel_size(layout, &w, &h);
	gtk_snapshot_save(d->snapshot);
	gtk_snapshot_translate(d->snapshot, &GRAPHENE_POINT_INIT((float)((d->visible.width - w) / 2), 14 - BERESTA_EDITOR_MARGIN_TOP));
	gtk_snapshot_append_layout(d->snapshot, layout, &d->colors->secondary);
	gtk_snapshot_restore(d->snapshot);
	g_object_unref(layout);
}

static void beresta_text_view_snapshot_layer(GtkTextView *view, GtkTextViewLayer layer, GtkSnapshot *snapshot) {
	BerestaTextView *self = BERESTA_TEXT_VIEW(view);
	if (!self->style)
		return;
	Draw d = {.snapshot = snapshot, .colors = beresta_editor_style_colors(self->style)};
	gtk_text_view_get_visible_rect(view, &d.visible);
	GtkTextIter top, bottom;
	gtk_text_view_get_line_at_y(view, &top, d.visible.y, NULL);
	gtk_text_view_get_line_at_y(view, &bottom, d.visible.y + d.visible.height, NULL);
	gtk_text_iter_forward_to_line_end(&bottom);
	BerestaEditorStyle *st = self->style;
	if (layer == GTK_TEXT_VIEW_LAYER_BELOW_TEXT) {
		each_run(self, beresta_editor_style_tag(st, BERESTA_STYLE_CODE_BLOCK), &top, &bottom, draw_code_block, &d);
		each_run(self, beresta_editor_style_tag(st, BERESTA_STYLE_QUOTE), &top, &bottom, draw_quote_bar, &d);
		each_run(self, beresta_editor_style_tag(st, BERESTA_STYLE_RULE), &top, &bottom, draw_rule, &d);
		if (beresta_editor_style_formatted(st))
			each_run(self, beresta_editor_style_tag(st, BERESTA_STYLE_TABLE), &top, &bottom, draw_grid, &d);
		return;
	}
	// over the text: over the selection too
	draw_date(self, &d);
	each_run(self, beresta_editor_style_tag(st, BERESTA_STYLE_TASK), &top, &bottom, draw_task, &d);
	each_run(self, beresta_editor_style_tag(st, BERESTA_STYLE_BULLET), &top, &bottom, draw_bullet, &d);
	each_run(self, beresta_editor_style_tag(st, BERESTA_STYLE_DASH), &top, &bottom, draw_dash, &d);
	d.checked = TRUE;
	each_run(self, beresta_editor_style_tag(st, BERESTA_STYLE_TASK_CHECKED), &top, &bottom, draw_task, &d);
}


/* ==== hit testing ==== */

static void hit_task(BerestaTextView *self, const GtkTextIter *start, const GtkTextIter *end, gpointer data) {
	Draw *d = data;
	if (d->found >= 0)
		return;
	const graphene_rect_t r = checkbox_rect(self, start, end);
	if (d->x >= r.origin.x - 3 && d->x <= r.origin.x + r.size.width + 3 && d->y >= r.origin.y - 3 && d->y <= r.origin.y + r.size.height + 3)
		d->found = gtk_text_iter_get_offset(start);
}

int beresta_text_view_checkbox_at(BerestaTextView *self, double x, double y) {
	if (!self->style)
		return -1;
	GtkTextView *view = GTK_TEXT_VIEW(self);
	int bx, by;
	gtk_text_view_window_to_buffer_coords(view, GTK_TEXT_WINDOW_WIDGET, (int)x, (int)y, &bx, &by);
	GtkTextIter line, end;
	gtk_text_view_get_line_at_y(view, &line, by, NULL);
	end = line;
	gtk_text_iter_forward_to_line_end(&end);
	Draw d = {.x = bx, .y = by, .found = -1};
	each_run(self, beresta_editor_style_tag(self->style, BERESTA_STYLE_TASK), &line, &end, hit_task, &d);
	each_run(self, beresta_editor_style_tag(self->style, BERESTA_STYLE_TASK_CHECKED), &line, &end, hit_task, &d);
	return d.found;
}

// the text of a run if it is an address a click may open
static char *openable(const GtkTextIter *start, const GtkTextIter *end) {
	g_autofree char *text	= gtk_text_iter_get_text(start, end);
	char *url				= g_strstrip(g_steal_pointer(&text));
	g_autofree char *scheme = g_uri_parse_scheme(url);
	if (scheme && (!g_ascii_strcasecmp(scheme, "http") || !g_ascii_strcasecmp(scheme, "https") || !g_ascii_strcasecmp(scheme, "mailto")))
		return url;
	g_free(url);
	return NULL;
}

char *beresta_text_view_link_at_iter(BerestaTextView *self, const GtkTextIter *iter) {
	if (!self->style)
		return NULL;
	GtkTextTag *tag = beresta_editor_style_tag(self->style, BERESTA_STYLE_LINK);
	if (!gtk_text_iter_has_tag(iter, tag))
		return NULL;
	GtkTextIter start = *iter, end = *iter;
	if (!gtk_text_iter_starts_tag(&start, tag))
		gtk_text_iter_backward_to_tag_toggle(&start, tag);
	gtk_text_iter_forward_to_tag_toggle(&end, tag);
	char *url = openable(&start, &end);
	if (url)
		return url;
	// the text of [text](url) opens its url, which follows it after "]("
	GtkTextIter next = end;
	if (gtk_text_iter_forward_to_tag_toggle(&next, tag) && gtk_text_iter_starts_tag(&next, tag) &&
			gtk_text_iter_get_offset(&next) - gtk_text_iter_get_offset(&end) <= 3) {
		GtkTextIter next_end = next;
		gtk_text_iter_forward_to_tag_toggle(&next_end, tag);
		url = openable(&next, &next_end);
	}
	return url;
}

char *beresta_text_view_link_at(BerestaTextView *self, double x, double y) {
	GtkTextView *view = GTK_TEXT_VIEW(self);
	int bx, by;
	gtk_text_view_window_to_buffer_coords(view, GTK_TEXT_WINDOW_WIDGET, (int)x, (int)y, &bx, &by);
	GtkTextIter iter;
	if (!gtk_text_view_get_iter_at_location(view, &iter, bx, by))
		return NULL;
	return beresta_text_view_link_at_iter(self, &iter);
}


/* ==== the pointing hand ==== */

static void update_cursor(BerestaTextView *self) {
	gboolean hand = FALSE;
	if (self->inside && self->ctrl) {
		GtkRoot *root		 = gtk_widget_get_root(GTK_WIDGET(self));
		g_autofree char *url = (!GTK_IS_WINDOW(root) || gtk_window_is_active(GTK_WINDOW(root)))
									   ? beresta_text_view_link_at(self, self->px, self->py)
									   : NULL;
		hand				 = url != NULL;
	}
	if (hand == self->hand)
		return;
	self->hand = hand;
	gtk_widget_set_cursor_from_name(GTK_WIDGET(self), hand ? "pointer" : "text");
}

static void on_motion(GtkEventControllerMotion *motion, double x, double y, BerestaTextView *self) {
	self->inside = TRUE;
	self->px	 = x;
	self->py	 = y;
	self->ctrl	 = (gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(motion)) & GDK_CONTROL_MASK) != 0;
	update_cursor(self);
}

static void on_leave(GtkEventControllerMotion *motion, BerestaTextView *self) {
	self->inside = FALSE;
	update_cursor(self);
}

static gboolean on_root_key_pressed(GtkEventControllerKey *keys, guint keyval, guint keycode, GdkModifierType state,
		BerestaTextView *self) {
	if (keyval == GDK_KEY_Control_L || keyval == GDK_KEY_Control_R) {
		self->ctrl = TRUE;
		update_cursor(self);
	}
	return GDK_EVENT_PROPAGATE;
}

static void on_root_key_released(GtkEventControllerKey *keys, guint keyval, guint keycode, GdkModifierType state, BerestaTextView *self) {
	if (keyval == GDK_KEY_Control_L || keyval == GDK_KEY_Control_R) {
		self->ctrl = FALSE;
		update_cursor(self);
	}
}

static void beresta_text_view_root(GtkWidget *widget) {
	BerestaTextView *self = BERESTA_TEXT_VIEW(widget);
	GTK_WIDGET_CLASS(beresta_text_view_parent_class)->root(widget);
	// Ctrl pressed or let go with the mouse still over a link, wherever the focus is in the window
	self->root		= GTK_WIDGET(gtk_widget_get_root(widget));
	self->root_keys = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(self->root_keys, GTK_PHASE_CAPTURE);
	g_signal_connect(self->root_keys, "key-pressed", G_CALLBACK(on_root_key_pressed), self);
	g_signal_connect(self->root_keys, "key-released", G_CALLBACK(on_root_key_released), self);
	gtk_widget_add_controller(self->root, self->root_keys);
}

static void beresta_text_view_unroot(GtkWidget *widget) {
	BerestaTextView *self = BERESTA_TEXT_VIEW(widget);
	if (self->root_keys) {
		gtk_widget_remove_controller(self->root, self->root_keys);
		self->root_keys = NULL;
		self->root		= NULL;
	}
	GTK_WIDGET_CLASS(beresta_text_view_parent_class)->unroot(widget);
}

static void beresta_text_view_css_changed(GtkWidget *widget, GtkCssStyleChange *change) {
	BerestaTextView *self = BERESTA_TEXT_VIEW(widget);
	GTK_WIDGET_CLASS(beresta_text_view_parent_class)->css_changed(widget, change);
	// the dark style or a theme: the tags' colours follow the view's
	if (self->style)
		beresta_editor_style_check_colors(self->style);
}


/* ==== the object ==== */

static void beresta_text_view_finalize(GObject *obj) {
	g_free(BERESTA_TEXT_VIEW(obj)->date);
	G_OBJECT_CLASS(beresta_text_view_parent_class)->finalize(obj);
}

static void beresta_text_view_class_init(BerestaTextViewClass *klass) {
	G_OBJECT_CLASS(klass)->finalize			   = beresta_text_view_finalize;
	GTK_WIDGET_CLASS(klass)->root			   = beresta_text_view_root;
	GTK_WIDGET_CLASS(klass)->unroot			   = beresta_text_view_unroot;
	GTK_WIDGET_CLASS(klass)->css_changed	   = beresta_text_view_css_changed;
	GTK_TEXT_VIEW_CLASS(klass)->snapshot_layer = beresta_text_view_snapshot_layer;
}

static void beresta_text_view_init(BerestaTextView *self) {
	GtkEventController *motion = gtk_event_controller_motion_new();
	g_signal_connect(motion, "motion", G_CALLBACK(on_motion), self);
	g_signal_connect(motion, "leave", G_CALLBACK(on_leave), self);
	gtk_widget_add_controller(GTK_WIDGET(self), motion);
}

GtkWidget *beresta_text_view_new(GtkTextBuffer *buffer) { return g_object_new(BERESTA_TYPE_TEXT_VIEW, "buffer", buffer, NULL); }

void beresta_text_view_set_style(BerestaTextView *self, BerestaEditorStyle *style) {
	self->style = style;
	gtk_widget_queue_draw(GTK_WIDGET(self));
}

void beresta_text_view_set_date(BerestaTextView *self, const char *date) {
	if (!g_strcmp0(self->date, date))
		return;
	g_free(self->date);
	self->date = g_strdup(date);
	gtk_widget_queue_draw(GTK_WIDGET(self));
}
