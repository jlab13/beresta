#include "attachments/attachment_view.h"

#define IMAGE_RADIUS 6
#define CHIP_RADIUS 8
#define ICON_SIZE 32
#define CLOUD_ICON "beresta-cloud-download-symbolic"
#define PHOTO_ICON "image-x-generic-symbolic"

struct _BerestaAttachmentView {
	GtkWidget parent_instance;
	gboolean image;
	BerestaAttachmentState state;
	char *name;
	char *detail;
	GdkTexture *picture;
	GIcon *icon;
	gboolean selected;
	gboolean busy;
	BerestaAttachmentCaret caret;
	gboolean caret_on;
	int caret_gap;
	GtkWidget *spinner; // while busy
	GtkWidget *menu;	// the context menu, made on first use
};

G_DEFINE_FINAL_TYPE(BerestaAttachmentView, beresta_attachment_view, GTK_TYPE_WIDGET)


/* ==== colours: the system's, derived from the text colour as libadwaita does ==== */

static GdkRGBA with_alpha(const GdkRGBA *c, float alpha) { return (GdkRGBA){c->red, c->green, c->blue, c->alpha * alpha}; }

static GdkRGBA accent(void) {
	GdkRGBA *a	= adw_style_manager_get_accent_color_rgba(adw_style_manager_get_default());
	GdkRGBA out = a ? *a : (GdkRGBA){0.21f, 0.52f, 0.89f, 1};
	gdk_rgba_free(a);
	return out;
}

static gboolean dark(void) { return adw_style_manager_get_dark(adw_style_manager_get_default()); }


/* ==== drawing ==== */

static void rounded(GskRoundedRect *r, float x, float y, float w, float h, float radius) {
	gsk_rounded_rect_init_from_rect(r, &GRAPHENE_RECT_INIT(x, y, w, h), MIN(radius, MIN(w, h) / 2));
}

static void fill(GtkSnapshot *s, const GskRoundedRect *r, GdkRGBA color) {
	gtk_snapshot_push_rounded_clip(s, r);
	gtk_snapshot_append_color(s, &color, &r->bounds);
	gtk_snapshot_pop(s);
}

static void stroke(GtkSnapshot *s, const GskRoundedRect *r, float width, GdkRGBA color) {
	const float widths[4]	= {width, width, width, width};
	const GdkRGBA colors[4] = {color, color, color, color};
	gtk_snapshot_append_border(s, r, widths, colors);
}

// an icon of the theme; a symbolic one in color
static void icon(GtkWidget *w, GtkSnapshot *s, GIcon *gicon, int size, float x, float y, const GdkRGBA *color) {
	GtkIconTheme *theme			  = gtk_icon_theme_get_for_display(gtk_widget_get_display(w));
	g_autoptr(GtkIconPaintable) p = gtk_icon_theme_lookup_by_gicon(theme, gicon, size, gtk_widget_get_scale_factor(w),
			gtk_widget_get_direction(w), color ? GTK_ICON_LOOKUP_FORCE_SYMBOLIC : 0);
	if (!p)
		return;
	gtk_snapshot_save(s);
	gtk_snapshot_translate(s, &GRAPHENE_POINT_INIT(x, y));
	if (color)
		gtk_symbolic_paintable_snapshot_symbolic(GTK_SYMBOLIC_PAINTABLE(p), s, size, size, color, 1);
	else
		gdk_paintable_snapshot(GDK_PAINTABLE(p), s, size, size);
	gtk_snapshot_restore(s);
}

static void named_icon(GtkWidget *w, GtkSnapshot *s, const char *name, int size, float x, float y, const GdkRGBA *color) {
	g_autoptr(GIcon) gicon = g_themed_icon_new(name);
	icon(w, s, gicon, size, x, y, color);
}

// one line, cut in the middle when too long
static void text(GtkWidget *w, GtkSnapshot *s, const char *str, float x, float y, float width, gboolean medium, gboolean small,
		gboolean center, GdkRGBA color) {
	if (!str || !*str || width <= 0)
		return;
	PangoLayout *layout	 = gtk_widget_create_pango_layout(w, str);
	PangoAttrList *attrs = pango_attr_list_new();
	if (medium)
		pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_MEDIUM));
	if (small)
		pango_attr_list_insert(attrs, pango_attr_scale_new(PANGO_SCALE_SMALL));
	pango_layout_set_attributes(layout, attrs);
	pango_attr_list_unref(attrs);
	pango_layout_set_single_paragraph_mode(layout, TRUE);
	pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_MIDDLE);
	pango_layout_set_width(layout, (int)(width * PANGO_SCALE));
	pango_layout_set_alignment(layout, center ? PANGO_ALIGN_CENTER : PANGO_ALIGN_LEFT);
	gtk_snapshot_save(s);
	gtk_snapshot_translate(s, &GRAPHENE_POINT_INIT(x, y));
	gtk_snapshot_append_layout(s, layout, &color);
	gtk_snapshot_restore(s);
	g_object_unref(layout);
}

static int text_height(GtkWidget *w, gboolean small) {
	PangoLayout *layout = gtk_widget_create_pango_layout(w, "Xg");
	if (small) {
		PangoAttrList *attrs = pango_attr_list_new();
		pango_attr_list_insert(attrs, pango_attr_scale_new(PANGO_SCALE_SMALL));
		pango_layout_set_attributes(layout, attrs);
		pango_attr_list_unref(attrs);
	}
	int h = 0;
	pango_layout_get_pixel_size(layout, NULL, &h);
	g_object_unref(layout);
	return h;
}

static void draw_placeholder(BerestaAttachmentView *self, GtkSnapshot *s, float w, float h, const GdkRGBA *fg) {
	GtkWidget *widget = GTK_WIDGET(self);
	GskRoundedRect shape;
	rounded(&shape, 0, 0, w, h, IMAGE_RADIUS);
	fill(s, &shape, with_alpha(fg, 0.06f));
	int size		 = (int)MIN(28, h / 3);
	gboolean caption = h >= 80 && w >= 80;
	int name_h = text_height(widget, TRUE), lines = caption ? 2 * name_h + 6 : 0;
	float y			 = roundf((h - size - lines) / 2);
	GdkRGBA tertiary = with_alpha(fg, 0.35f);
	if (!self->busy && size > 0)
		named_icon(widget, s, self->state == BERESTA_ATTACHMENT_READY ? PHOTO_ICON : CLOUD_ICON, size, roundf((w - size) / 2), y,
				&tertiary);
	if (caption) {
		float ty = y + size + 6;
		text(widget, s, self->name, 12, ty, w - 24, FALSE, TRUE, TRUE, with_alpha(fg, 0.55f));
		text(widget, s, self->detail, 12, ty + name_h, w - 24, FALSE, TRUE, TRUE, tertiary);
	}
}

static void draw_picture(BerestaAttachmentView *self, GtkSnapshot *s, float w, float h, const GdkRGBA *fg) {
	GskRoundedRect shape;
	rounded(&shape, 0, 0, w, h, IMAGE_RADIUS);
	gtk_snapshot_push_rounded_clip(s, &shape);
	gtk_snapshot_append_scaled_texture(s, self->picture, GSK_SCALING_FILTER_TRILINEAR, &GRAPHENE_RECT_INIT(0, 0, w, h));
	gtk_snapshot_pop(s);
	// a hairline, so a white picture on a white page still has an edge
	stroke(s, &shape, 0.5f, with_alpha(fg, 0.15f));
	if (self->state != BERESTA_ATTACHMENT_READY && w >= 40 && h >= 40) {
		// the thumbnail came with sync, the file not yet: a badge says so
		GskRoundedRect badge;
		rounded(&badge, w - 30, h - 30, 24, 24, 12);
		GdkRGBA bg = dark() ? (GdkRGBA){0.14f, 0.14f, 0.14f, 0.8f} : (GdkRGBA){1, 1, 1, 0.8f};
		fill(s, &badge, bg);
		GdkRGBA secondary = with_alpha(fg, 0.55f);
		named_icon(GTK_WIDGET(self), s, CLOUD_ICON, 12, w - 24, h - 24, &secondary);
	}
}

static void draw_chip(BerestaAttachmentView *self, GtkSnapshot *s, float w, float h, const GdkRGBA *fg) {
	GtkWidget *widget = GTK_WIDGET(self);
	GskRoundedRect shape;
	rounded(&shape, 0, 0, w, h, CHIP_RADIUS);
	fill(s, &shape, with_alpha(fg, 0.06f));
	stroke(s, &shape, 1, with_alpha(fg, 0.15f));
	float x = 8;
	if (w >= ICON_SIZE + 16) {
		if (self->state == BERESTA_ATTACHMENT_READY && self->icon)
			icon(widget, s, self->icon, ICON_SIZE, x, roundf((h - ICON_SIZE) / 2), NULL);
		else {
			GdkRGBA tertiary = with_alpha(fg, 0.35f);
			named_icon(widget, s, CLOUD_ICON, 20, x + (ICON_SIZE - 20) / 2, roundf((h - 20) / 2), &tertiary);
		}
		x += ICON_SIZE + 8;
	}
	float right = self->busy ? 34 : 10;
	float tw	= w - x - right;
	if (tw <= 8)
		return;
	int name_h = text_height(widget, FALSE), detail_h = text_height(widget, TRUE);
	float top = roundf((h - name_h - detail_h) / 2);
	text(widget, s, self->name, x, top, tw, TRUE, FALSE, FALSE, *fg);
	text(widget, s, self->detail, x, top + name_h, tw, FALSE, TRUE, FALSE, with_alpha(fg, 0.55f));
}

static void beresta_attachment_view_snapshot(GtkWidget *widget, GtkSnapshot *s) {
	BerestaAttachmentView *self = BERESTA_ATTACHMENT_VIEW(widget);
	float w = (float)gtk_widget_get_width(widget), h = (float)gtk_widget_get_height(widget);
	if (w <= 0 || h <= 0)
		return;
	GdkRGBA fg;
	gtk_widget_get_color(widget, &fg);
	float radius = self->image ? IMAGE_RADIUS : CHIP_RADIUS;
	if (!self->image)
		draw_chip(self, s, w, h, &fg);
	else if (self->picture)
		draw_picture(self, s, w, h, &fg);
	else
		draw_placeholder(self, s, w, h, &fg);
	GdkRGBA a = accent();
	GskRoundedRect shape;
	rounded(&shape, 0, 0, w, h, radius);
	if (self->selected) {
		// the text's selection colour over it, as a selected character gets
		fill(s, &shape, with_alpha(&a, 0.25f));
		stroke(s, &shape, 2, a);
	}
	if (gtk_widget_has_visible_focus(widget)) {
		GskRoundedRect ring;
		rounded(&ring, -3, -3, w + 6, h + 6, radius + 3);
		stroke(s, &ring, 2, with_alpha(&a, 0.5f));
	}
	if (self->caret != BERESTA_ATTACHMENT_CARET_NONE && self->caret_on) {
		// where the text's caret would stand: gap away from the box's edge
		float x = self->caret == BERESTA_ATTACHMENT_CARET_BEFORE ? -(float)self->caret_gap : w + (float)self->caret_gap;
		gtk_snapshot_append_color(s, &fg, &GRAPHENE_RECT_INIT(x, 0, 1, h));
	}
	if (self->spinner)
		gtk_widget_snapshot_child(widget, self->spinner, s);
}


/* ==== layout ==== */

static void beresta_attachment_view_measure(GtkWidget *widget, GtkOrientation o, int for_size, int *min, int *nat, int *min_base,
		int *nat_base) {
	// the presenter gives the size: the box it made room for
	*min = *nat = 0;
}

static void beresta_attachment_view_size_allocate(GtkWidget *widget, int w, int h, int baseline) {
	BerestaAttachmentView *self = BERESTA_ATTACHMENT_VIEW(widget);
	if (self->spinner) {
		int size = self->image ? MIN(32, MIN(w, h)) : 16;
		int x	 = self->image ? (w - size) / 2 : w - size - 10;
		gtk_widget_size_allocate(self->spinner, &(GtkAllocation){x, (h - size) / 2, size, size}, -1);
	}
	if (self->menu)
		gtk_popover_present(GTK_POPOVER(self->menu));
	beresta_attachment_view_redraw_up(widget);
}

static void beresta_attachment_view_state_flags_changed(GtkWidget *widget, GtkStateFlags previous) {
	// the focus ring
	if ((previous ^ gtk_widget_get_state_flags(widget)) & (GTK_STATE_FLAG_FOCUSED | GTK_STATE_FLAG_FOCUS_VISIBLE))
		gtk_widget_queue_draw(widget);
	GTK_WIDGET_CLASS(beresta_attachment_view_parent_class)->state_flags_changed(widget, previous);
}

static void beresta_attachment_view_css_changed(GtkWidget *widget, GtkCssStyleChange *change) {
	// light and dark, the accent colour
	GTK_WIDGET_CLASS(beresta_attachment_view_parent_class)->css_changed(widget, change);
	gtk_widget_queue_draw(widget);
}


/* ==== the object ==== */

static void beresta_attachment_view_dispose(GObject *obj) {
	BerestaAttachmentView *self = BERESTA_ATTACHMENT_VIEW(obj);
	g_clear_pointer(&self->spinner, gtk_widget_unparent);
	g_clear_pointer(&self->menu, gtk_widget_unparent);
	g_clear_object(&self->picture);
	g_clear_object(&self->icon);
	G_OBJECT_CLASS(beresta_attachment_view_parent_class)->dispose(obj);
}

static void beresta_attachment_view_finalize(GObject *obj) {
	BerestaAttachmentView *self = BERESTA_ATTACHMENT_VIEW(obj);
	g_free(self->name);
	g_free(self->detail);
	G_OBJECT_CLASS(beresta_attachment_view_parent_class)->finalize(obj);
}

static void beresta_attachment_view_class_init(BerestaAttachmentViewClass *klass) {
	GObjectClass *object_class		  = G_OBJECT_CLASS(klass);
	GtkWidgetClass *widget_class	  = GTK_WIDGET_CLASS(klass);
	object_class->dispose			  = beresta_attachment_view_dispose;
	object_class->finalize			  = beresta_attachment_view_finalize;
	widget_class->snapshot			  = beresta_attachment_view_snapshot;
	widget_class->measure			  = beresta_attachment_view_measure;
	widget_class->size_allocate		  = beresta_attachment_view_size_allocate;
	widget_class->state_flags_changed = beresta_attachment_view_state_flags_changed;
	widget_class->css_changed		  = beresta_attachment_view_css_changed;
	gtk_widget_class_set_css_name(widget_class, "beresta-attachment");
}

static void beresta_attachment_view_init(BerestaAttachmentView *self) {
	self->name	 = g_strdup("");
	self->detail = g_strdup("");
	gtk_widget_set_focusable(GTK_WIDGET(self), TRUE);
	gtk_widget_set_cursor_from_name(GTK_WIDGET(self), "default");
}

GtkWidget *beresta_attachment_view_new(gboolean image) {
	// an image is a picture, a file a button that opens it
	BerestaAttachmentView *self = g_object_new(BERESTA_TYPE_ATTACHMENT_VIEW, "accessible-role",
			image ? GTK_ACCESSIBLE_ROLE_IMG : GTK_ACCESSIBLE_ROLE_BUTTON, NULL);
	self->image					= image;
	return GTK_WIDGET(self);
}

gboolean beresta_attachment_view_get_image(BerestaAttachmentView *self) { return self->image; }

void beresta_attachment_view_set_state(BerestaAttachmentView *self, BerestaAttachmentState state) {
	if (self->state == state)
		return;
	self->state = state;
	gtk_widget_queue_draw(GTK_WIDGET(self));
}

BerestaAttachmentState beresta_attachment_view_get_state(BerestaAttachmentView *self) { return self->state; }

void beresta_attachment_view_set_name(BerestaAttachmentView *self, const char *name) {
	if (!g_strcmp0(self->name, name))
		return;
	g_free(self->name);
	self->name = g_strdup(name ? name : "");
	gtk_widget_set_tooltip_text(GTK_WIDGET(self), *self->name ? self->name : NULL);
	gtk_accessible_update_property(GTK_ACCESSIBLE(self), GTK_ACCESSIBLE_PROPERTY_LABEL, self->name, -1);
	gtk_widget_queue_draw(GTK_WIDGET(self));
}

const char *beresta_attachment_view_get_name(BerestaAttachmentView *self) { return self->name; }

void beresta_attachment_view_set_detail(BerestaAttachmentView *self, const char *detail) {
	if (!g_strcmp0(self->detail, detail))
		return;
	g_free(self->detail);
	self->detail = g_strdup(detail ? detail : "");
	gtk_accessible_update_property(GTK_ACCESSIBLE(self), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, self->detail, -1);
	gtk_widget_queue_draw(GTK_WIDGET(self));
}

const char *beresta_attachment_view_get_detail(BerestaAttachmentView *self) { return self->detail; }

void beresta_attachment_view_set_picture(BerestaAttachmentView *self, GdkTexture *picture) {
	if (g_set_object(&self->picture, picture))
		gtk_widget_queue_draw(GTK_WIDGET(self));
}

GdkTexture *beresta_attachment_view_get_picture(BerestaAttachmentView *self) { return self->picture; }

void beresta_attachment_view_set_icon(BerestaAttachmentView *self, GIcon *icon) {
	if (g_set_object(&self->icon, icon))
		gtk_widget_queue_draw(GTK_WIDGET(self));
}

void beresta_attachment_view_set_selected(BerestaAttachmentView *self, gboolean selected) {
	selected = !!selected;
	if (self->selected == selected)
		return;
	self->selected = selected;
	gtk_widget_queue_draw(GTK_WIDGET(self));
}

gboolean beresta_attachment_view_get_selected(BerestaAttachmentView *self) { return self->selected; }

void beresta_attachment_view_set_busy(BerestaAttachmentView *self, gboolean busy) {
	busy = !!busy;
	if (self->busy == busy)
		return;
	self->busy = busy;
	if (busy) {
		self->spinner = adw_spinner_new();
		gtk_widget_set_parent(self->spinner, GTK_WIDGET(self));
	} else
		g_clear_pointer(&self->spinner, gtk_widget_unparent);
	gtk_widget_queue_allocate(GTK_WIDGET(self));
	gtk_widget_queue_draw(GTK_WIDGET(self));
}

gboolean beresta_attachment_view_get_busy(BerestaAttachmentView *self) { return self->busy; }

void beresta_attachment_view_redraw_up(GtkWidget *widget) {
	for (; widget; widget = gtk_widget_get_parent(widget)) {
		gtk_widget_queue_draw(widget);
		if (GTK_IS_TEXT_VIEW(widget))
			break;
	}
}

void beresta_attachment_view_set_caret(BerestaAttachmentView *self, BerestaAttachmentCaret caret, gboolean on, int gap) {
	on = !!on;
	if (self->caret == caret && self->caret_on == on && self->caret_gap == gap)
		return;
	self->caret		= caret;
	self->caret_on	= on;
	self->caret_gap = gap;
	gtk_widget_queue_draw(GTK_WIDGET(self));
}

BerestaAttachmentCaret beresta_attachment_view_get_caret(BerestaAttachmentView *self) { return self->caret; }

void beresta_attachment_view_popup(BerestaAttachmentView *self, GMenuModel *menu, double x, double y) {
	if (!self->menu) {
		self->menu = gtk_popover_menu_new_from_model(menu);
		gtk_widget_set_parent(self->menu, GTK_WIDGET(self));
		gtk_popover_set_has_arrow(GTK_POPOVER(self->menu), FALSE);
		gtk_widget_set_halign(self->menu, GTK_ALIGN_START);
	} else
		gtk_popover_menu_set_menu_model(GTK_POPOVER_MENU(self->menu), menu);
	gtk_popover_set_pointing_to(GTK_POPOVER(self->menu), &(GdkRectangle){(int)x, (int)y, 1, 1});
	gtk_popover_popup(GTK_POPOVER(self->menu));
}
