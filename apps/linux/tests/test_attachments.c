/* attachments in a text view (docs/ui.md §5.8–5.10): the room a link takes, the boxes over it,
 * following edits, adding files (paste), open and copy through the temporary copies.
 *
 * The harness is a minimal editor: a text view whose buffer mirrors the core's text (the
 * remote-edit callback applies the core's changes, the user's edits go to brs_editor_replace),
 * with a presenter on it. Nothing is launched: a hook takes the files Sushi or the system's app
 * would get. With BERESTA_SNAPSHOT_DIR set (and GSK_RENDERER=cairo), /attachments/snapshot
 * writes pictures of images, chips and placeholders, light and dark. */

#include "app_test.h"

#include <math.h>
#include <string.h>
#include <utime.h>

#include "attachments/attachment_import.h"
#include "attachments/attachment_open.h"
#include "attachments/attachment_presenter.h"
#include "attachments/attachment_view.h"

GResource *beresta_get_resource(void);

static char *cache_dir;


/* ==== files ==== */

// a gradient, so a picture shows which way up it is
static GdkPixbuf *gradient(int w, int h, gboolean alpha) {
	GdkPixbuf *p = gdk_pixbuf_new(GDK_COLORSPACE_RGB, alpha, 8, w, h);
	int n = gdk_pixbuf_get_n_channels(p), stride = gdk_pixbuf_get_rowstride(p);
	guint8 *pixels = gdk_pixbuf_get_pixels(p);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			guint8 *px = pixels + y * stride + x * n;
			px[0]	   = (guint8)(255 * x / MAX(w - 1, 1));
			px[1]	   = (guint8)(80 + 120 * y / MAX(h - 1, 1));
			px[2]	   = (guint8)(220 - 180 * y / MAX(h - 1, 1));
			if (alpha)
				px[3] = x < w / 4 ? 128 : 255;
		}
	return p;
}

static char *write_image(const char *dir, const char *name, int w, int h, gboolean alpha, const char *type) {
	g_autoptr(GdkPixbuf) p	= gradient(w, h, alpha);
	char *path				= g_build_filename(dir, name, NULL);
	g_autoptr(GError) error = NULL;
	g_assert_true(gdk_pixbuf_save(p, path, type, &error, NULL));
	return path;
}

static char *write_text(const char *dir, const char *name, const char *text) {
	char *path = g_build_filename(dir, name, NULL);
	g_assert_true(g_file_set_contents(path, text, -1, NULL));
	return path;
}

// a JPEG whose EXIF says "turn a quarter clockwise" (orientation 6), as cameras write
static char *write_rotated_jpeg(const char *dir, int w, int h) {
	g_autoptr(GdkPixbuf) p = gradient(w, h, FALSE);
	char *data			   = NULL;
	gsize len			   = 0;
	g_assert_true(gdk_pixbuf_save_to_buffer(p, &data, &len, "jpeg", NULL, NULL));
	static const guint8 exif[] = {0xFF, 0xE1, 0x00, 0x22, 'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 0x2A, 0, 0, 0, 8, 0, 1, 0x01, 0x12, 0, 3,
			0, 0, 0, 1, 0, 6, 0, 0, 0, 0, 0, 0};
	GByteArray *out			   = g_byte_array_new();
	g_byte_array_append(out, (const guint8 *)data, 2); // SOI
	g_byte_array_append(out, exif, sizeof exif);
	g_byte_array_append(out, (const guint8 *)data + 2, (guint)(len - 2));
	char *path = g_build_filename(dir, "rotated.jpg", NULL);
	g_assert_true(g_file_set_contents(path, (const char *)out->data, out->len, NULL));
	g_byte_array_unref(out);
	g_free(data);
	return path;
}


/* ==== the harness: a minimal editor ==== */

/* the text view, with a hook run once while it draws its text: GTK itself validates its lines
 * there (gtk_text_view_paint() flushes the first validation) and so sets its adjustments in the
 * middle of a frame's drawing */
#define PROBE_TYPE_VIEW (probe_view_get_type())
G_DECLARE_FINAL_TYPE(ProbeView, probe_view, PROBE, VIEW, GtkTextView)

struct _ProbeView {
	GtkTextView parent_instance;
	void (*hook)(GtkTextView *view);
	int drawn; // times the text was drawn
};

G_DEFINE_FINAL_TYPE(ProbeView, probe_view, GTK_TYPE_TEXT_VIEW)

static void probe_view_snapshot_layer(GtkTextView *view, GtkTextViewLayer layer, GtkSnapshot *snapshot) {
	ProbeView *self = PROBE_VIEW(view);
	if (layer != GTK_TEXT_VIEW_LAYER_BELOW_TEXT)
		return;
	self->drawn++;
	if (self->hook) {
		void (*hook)(GtkTextView *) = self->hook;
		self->hook					= NULL;
		hook(view);
	}
}

static void probe_view_class_init(ProbeViewClass *klass) { GTK_TEXT_VIEW_CLASS(klass)->snapshot_layer = probe_view_snapshot_layer; }

static void probe_view_init(ProbeView *self) {}

typedef struct {
	TestLib *t;
	char *note;
	brs_editor_t *ed;
	GtkWidget *window;
	GtkWidget *scroll;
	GtkTextView *view;
	GtkTextBuffer *buffer;
	BerestaAttachmentPresenter *presenter;
	gboolean remote; // applying the core's change
	int del_start, del_end;
	int note_changed;
	int inserting_changes;
	guint refresh_source;
} Harness;

static void refresh(Harness *h) {
	const struct brs_attachment_ref_t *refs = NULL;
	size_t n								= 0;
	g_assert_cmpint(brs_editor_attachments(h->ed, &refs, &n), >=, 0);
	beresta_attachment_presenter_update(h->presenter, refs, n);
}

static gboolean refresh_later(gpointer data) {
	Harness *h		  = data;
	h->refresh_source = 0;
	refresh(h);
	return G_SOURCE_REMOVE;
}

// as the editor does: its styles first, then the attachments, after a batch of edits
static void schedule_refresh(Harness *h) {
	if (!h->refresh_source)
		h->refresh_source = g_idle_add_full(G_PRIORITY_HIGH_IDLE, refresh_later, h, NULL);
}

static void remote_edit(void *arg, size_t pos, size_t del, const char *ins, size_t ins_len) {
	Harness *h = arg;
	h->remote  = TRUE;
	GtkTextIter s, e;
	if (del) {
		gtk_text_buffer_get_iter_at_offset(h->buffer, &s, (int)pos);
		gtk_text_buffer_get_iter_at_offset(h->buffer, &e, (int)(pos + del));
		gtk_text_buffer_delete(h->buffer, &s, &e);
	}
	if (ins_len) {
		gtk_text_buffer_get_iter_at_offset(h->buffer, &s, (int)pos);
		gtk_text_buffer_insert(h->buffer, &s, ins, (int)ins_len);
	}
	h->remote = FALSE;
}

static void user_insert(GtkTextBuffer *buffer, GtkTextIter *at, char *text, int len, Harness *h) {
	if (h->remote)
		return;
	int n = (int)g_utf8_strlen(text, len);
	g_assert_cmpint(brs_editor_replace(h->ed, (size_t)(gtk_text_iter_get_offset(at) - n), 0, text, (size_t)len), >=, 0);
	schedule_refresh(h);
}

static void user_delete_before(GtkTextBuffer *buffer, GtkTextIter *s, GtkTextIter *e, Harness *h) {
	h->del_start = gtk_text_iter_get_offset(s);
	h->del_end	 = gtk_text_iter_get_offset(e);
}

static void user_delete_after(GtkTextBuffer *buffer, GtkTextIter *s, GtkTextIter *e, Harness *h) {
	if (h->remote)
		return;
	g_assert_cmpint(brs_editor_replace(h->ed, (size_t)h->del_start, (size_t)(h->del_end - h->del_start), NULL, 0), >=, 0);
	schedule_refresh(h);
}

static void on_note_changed(BerestaAttachmentPresenter *p, Harness *h) {
	h->note_changed++;
	refresh(h);
}

static void on_inserting(GObject *obj, GParamSpec *pspec, Harness *h) { h->inserting_changes++; }

static Harness *harness_new(const char *text, int width) {
	Harness *h				= g_new0(Harness, 1);
	h->t					= test_lib_new();
	g_autoptr(GError) error = NULL;
	h->note					= beresta_library_create_note(h->t->library, NULL, text, &error);
	g_assert_no_error(error);
	g_assert_cmpint(brs_editor_open(beresta_library_get_handle(h->t->library), h->note, BRS_UNIT_CODEPOINT, &h->ed), ==, BRS_OK);
	brs_editor_on_remote_edit(h->ed, remote_edit, h);

	h->window = gtk_window_new();
	gtk_window_set_default_size(GTK_WINDOW(h->window), 760, 640);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	h->scroll	   = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(h->scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(h->scroll, width, 600);
	gtk_widget_set_halign(h->scroll, GTK_ALIGN_START);
	h->view = GTK_TEXT_VIEW(g_object_new(PROBE_TYPE_VIEW, NULL));
	gtk_text_view_set_wrap_mode(h->view, GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(h->view, 24);
	gtk_text_view_set_right_margin(h->view, 24);
	gtk_text_view_set_top_margin(h->view, 12);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(h->scroll), GTK_WIDGET(h->view));
	gtk_box_append(GTK_BOX(box), h->scroll);
	gtk_window_set_child(GTK_WINDOW(h->window), box);
	h->buffer = gtk_text_view_get_buffer(h->view);

	const char *core = NULL;
	g_assert_cmpint(brs_editor_text(h->ed, &core, NULL), ==, BRS_OK);
	h->remote = TRUE;
	gtk_text_buffer_set_text(h->buffer, core, -1);
	h->remote = FALSE;
	g_signal_connect_after(h->buffer, "insert-text", G_CALLBACK(user_insert), h);
	g_signal_connect(h->buffer, "delete-range", G_CALLBACK(user_delete_before), h);
	g_signal_connect_after(h->buffer, "delete-range", G_CALLBACK(user_delete_after), h);

	h->presenter = beresta_attachment_presenter_new(h->t->library, h->view);
	beresta_attachment_presenter_set_editor(h->presenter, h->ed, TRUE);
	g_signal_connect(h->presenter, "note-changed", G_CALLBACK(on_note_changed), h);
	g_signal_connect(h->presenter, "notify::inserting", G_CALLBACK(on_inserting), h);
	refresh(h);
	gtk_window_present(GTK_WINDOW(h->window));
	test_spin(300);
	return h;
}

static void harness_free(Harness *h) {
	g_clear_handle_id(&h->refresh_source, g_source_remove);
	beresta_attachment_presenter_set_editor(h->presenter, NULL, FALSE);
	g_clear_object(&h->presenter);
	gtk_window_destroy(GTK_WINDOW(h->window));
	brs_editor_close(h->ed);
	test_spin(50);
	g_free(h->note);
	test_lib_free(h->t);
	g_free(h);
}

// attaches a file at pos the way the queue does, without it (setup)
static void attach(Harness *h, size_t pos, const char *path, const char *name, const char *mime) {
	BerestaImageInfo info = {0};
	if (g_str_has_prefix(mime, "image/"))
		g_assert_true(beresta_image_info_for_file(path, &info));
	gsize len		  = 0;
	const void *thumb = info.thumbnail ? g_bytes_get_data(info.thumbnail, &len) : NULL;
	g_assert_cmpint(brs_editor_attach(h->ed, pos, path, name, mime, thumb, len, info.width, info.height), ==, BRS_OK);
	beresta_image_info_clear(&info);
	refresh(h);
}

static char *buffer_text(Harness *h) {
	GtkTextIter s, e;
	gtk_text_buffer_get_bounds(h->buffer, &s, &e);
	return gtk_text_buffer_get_text(h->buffer, &s, &e, TRUE);
}

static int find(Harness *h, const char *needle) {
	g_autofree char *text = buffer_text(h);
	const char *at		  = strstr(text, needle);
	if (!at)
		g_error("“%s” not in “%s”", needle, text);
	return (int)g_utf8_pointer_to_offset(text, at);
}

static void collect(GtkWidget *w, GPtrArray *out) {
	for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
		if (BERESTA_IS_ATTACHMENT_VIEW(c))
			g_ptr_array_add(out, c);
		collect(c, out);
	}
}

// the boxes in the text view, in text order
static GPtrArray *boxes(Harness *h) {
	GPtrArray *out = g_ptr_array_new();
	collect(GTK_WIDGET(h->view), out);
	return out;
}

static gboolean all_placed(gpointer data) {
	Harness *h			   = data;
	g_autoptr(GPtrArray) v = boxes(h);
	for (guint i = 0; i < v->len; i++)
		if (gtk_widget_get_width(v->pdata[i]) <= 0)
			return FALSE;
	return TRUE;
}

// the edits' turn done and the boxes placed (the first frames take a while under ASan)
static void settle(Harness *h) {
	test_spin(100);
	g_assert_true(test_wait_until(all_placed, h, 5000));
	test_spin(100);
}

static graphene_rect_t bounds(Harness *h, GtkWidget *box) {
	graphene_rect_t r;
	g_assert_true(gtk_widget_compute_bounds(box, GTK_WIDGET(h->view), &r));
	return r;
}

// the caret's place before a character, in the text view's coordinates (get_iter_location
// counts hidden characters wrong)
static GdkRectangle char_at(Harness *h, int offset) {
	GtkTextIter it;
	GdkRectangle r;
	gtk_text_buffer_get_iter_at_offset(h->buffer, &it, offset);
	gtk_text_view_get_cursor_locations(h->view, &it, &r, NULL);
	gtk_text_view_buffer_to_window_coords(h->view, GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &r.x, &r.y);
	return r;
}

static gboolean has_tag(Harness *h, int offset, const char *name) {
	GtkTextIter it;
	gtk_text_buffer_get_iter_at_offset(h->buffer, &it, offset);
	GtkTextTag *tag = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(h->buffer), name);
	return tag && gtk_text_iter_has_tag(&it, tag);
}


/* ==== the room and the boxes ==== */

static void test_room(void) {
	Harness *h			   = harness_new("Before  after\n\nlast line", 700);
	g_autofree char *photo = write_image(h->t->dir, "photo.png", 300, 200, FALSE, "png");
	g_autofree char *doc   = write_text(h->t->dir, "report.txt", "hello");
	attach(h, 7, photo, "photo.png", "image/png");
	int doc_at = find(h, "\n\n") + 1;
	attach(h, (size_t)doc_at, doc, "report.txt", "text/plain");
	settle(h);

	int s = find(h, "![photo.png](blob:"), e = find(h, ") after") + 1;
	int start = -1, end = -1;
	g_assert_true(beresta_attachment_presenter_range_at(h->presenter, s, &start, &end));
	g_assert_cmpint(start, ==, s);
	g_assert_cmpint(end, ==, e);
	g_assert_true(beresta_attachment_presenter_range_at(h->presenter, e - 1, NULL, NULL));
	g_assert_false(beresta_attachment_presenter_range_at(h->presenter, e, NULL, NULL));
	g_assert_false(beresta_attachment_presenter_range_at(h->presenter, s - 1, NULL, NULL));
	// the link's characters: hidden but the guards ("![" and ")") and the spacer
	g_assert_true(has_tag(h, s, "beresta-attachment-guard"));
	g_assert_true(has_tag(h, s + 1, "beresta-attachment-guard"));
	g_assert_true(has_tag(h, s + 2, "beresta-attachment-hidden"));
	g_assert_true(has_tag(h, e - 3, "beresta-attachment-hidden"));
	g_assert_false(has_tag(h, e - 2, "beresta-attachment-hidden"));
	g_assert_true(has_tag(h, e - 2, "beresta-attachment-box-300x200"));
	g_assert_true(has_tag(h, e - 1, "beresta-attachment-guard"));
	g_assert_false(has_tag(h, e, "beresta-attachment-guard"));

	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 2);
	BerestaAttachmentView *image = views->pdata[0], *chip = views->pdata[1];
	g_assert_true(beresta_attachment_view_get_image(image));
	g_assert_false(beresta_attachment_view_get_image(chip));
	g_assert_cmpint(beresta_attachment_view_get_state(image), ==, BERESTA_ATTACHMENT_READY);
	g_assert_nonnull(beresta_attachment_view_get_picture(image));
	g_assert_cmpstr(beresta_attachment_view_get_name(chip), ==, "report.txt");
	g_assert_cmpstr(beresta_attachment_view_get_detail(chip), ==, "5 bytes");

	// the image at its pixels, after "Before ", the text after it to its right, on its baseline
	graphene_rect_t b = bounds(h, GTK_WIDGET(image));
	g_assert_cmpfloat(b.size.width, ==, 300);
	g_assert_cmpfloat(b.size.height, ==, 200);
	GdkRectangle before = char_at(h, s), after = char_at(h, e);
	g_assert_cmpfloat(b.origin.x, >=, before.x);
	g_assert_cmpfloat(b.origin.x, <=, before.x + 8);
	g_assert_cmpfloat(after.x, >=, b.origin.x + b.size.width);
	g_assert_cmpfloat(fabs(after.y + after.height - (b.origin.y + b.size.height)), <=, 8);
	// the line is as tall as the image and the gap above it
	GtkTextIter it;
	int y, height;
	gtk_text_buffer_get_iter_at_offset(h->buffer, &it, s);
	gtk_text_view_get_line_yrange(h->view, &it, &y, &height);
	g_assert_cmpint(height, >=, 204);
	int wy;
	gtk_text_view_buffer_to_window_coords(h->view, GTK_TEXT_WINDOW_WIDGET, 0, y, NULL, &wy);
	g_assert_cmpfloat(b.origin.y, >=, wy + 4);
	g_assert_cmpfloat(b.origin.y + b.size.height, <=, wy + height);

	// the chip: 320 x 48, on a line of its own, below the image
	graphene_rect_t c = bounds(h, GTK_WIDGET(chip));
	g_assert_cmpfloat(c.size.width, ==, 320);
	g_assert_cmpfloat(c.size.height, ==, 48);
	g_assert_cmpfloat(c.origin.y, >=, b.origin.y + b.size.height);
	harness_free(h);
}

static void test_follow_edits(void) {
	Harness *h			   = harness_new("Text: \nnext", 700);
	g_autofree char *photo = write_image(h->t->dir, "photo.png", 1600, 1200, FALSE, "png");
	attach(h, 6, photo, "photo.png", "image/png");
	settle(h);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 1);
	// smaller to fit the line: no wider than the text, no higher than 640
	graphene_rect_t b = bounds(h, views->pdata[0]);
	GdkRectangle visible;
	gtk_text_view_get_visible_rect(h->view, &visible);
	g_assert_cmpfloat(b.size.width, <=, visible.width - 48);
	g_assert_cmpfloat(b.size.width, >, 500);
	g_assert_cmpfloat(b.size.height, <=, 640);
	g_assert_cmpfloat(fabs(b.size.width / b.size.height - 4.0 / 3.0), <, 0.02);
	// at the start of a paragraph the image is on the first line
	int s = find(h, "![photo");

	// lines typed above move it down; its range follows at once
	GtkTextIter it;
	gtk_text_buffer_get_start_iter(h->buffer, &it);
	gtk_text_buffer_insert(h->buffer, &it, "A line\nanother\n", -1);
	g_assert_true(beresta_attachment_presenter_range_at(h->presenter, s + 15, NULL, NULL));
	g_assert_false(beresta_attachment_presenter_range_at(h->presenter, s, NULL, NULL));
	settle(h);
	graphene_rect_t moved = bounds(h, views->pdata[0]);
	g_assert_cmpfloat(moved.origin.y, >, b.origin.y + 20);
	g_assert_cmpfloat(moved.size.width, ==, b.size.width);

	// a narrower text view: the image shrinks with it
	gtk_widget_set_size_request(h->scroll, 420, 600);
	settle(h);
	test_spin(200);
	graphene_rect_t narrow = bounds(h, views->pdata[0]);
	gtk_text_view_get_visible_rect(h->view, &visible);
	g_assert_cmpint(visible.width, <=, 430);
	g_assert_cmpfloat(narrow.size.width, <=, visible.width - 48);
	g_assert_cmpfloat(narrow.size.width, <, b.size.width);
	// and the boxes stay inside the text view
	g_assert_cmpfloat(narrow.origin.x + narrow.size.width, <=, visible.width);
	harness_free(h);
}

// the vertical adjustment changes while the text is drawn (GTK validates its lines then)
static void change_adjustment(GtkTextView *view) { g_signal_emit_by_name(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view)), "changed"); }

static gboolean hook_ran(gpointer data) { return PROBE_VIEW(data)->hook == NULL; }

// a pixel of the window as drawn now (as GdkTexture's native byte order: B, G, R, A)
static guint32 pixel_at(GtkWidget *window, int x, int y) {
	int w = gtk_widget_get_width(window), h = gtk_widget_get_height(window);
	g_assert_true(x >= 0 && x < w && y >= 0 && y < h);
	g_autoptr(GdkPaintable) paintable = gtk_widget_paintable_new(window);
	GtkSnapshot *s					  = gtk_snapshot_new();
	gdk_paintable_snapshot(paintable, s, w, h);
	g_autoptr(GskRenderNode) node = gtk_snapshot_free_to_node(s);
	// a renderer of its own, on the CPU: Xvfb has no GPU for the window's
	g_autoptr(GskRenderer) renderer = gsk_cairo_renderer_new();
	g_assert_true(gsk_renderer_realize_for_display(renderer, gtk_widget_get_display(window), NULL));
	g_autoptr(GdkTexture) texture = gsk_renderer_render_texture(renderer, node, &GRAPHENE_RECT_INIT(0, 0, w, h));
	gsk_renderer_unrealize(renderer);
	g_autofree guchar *data = g_malloc((gsize)w * h * 4);
	gdk_texture_download(texture, data, (gsize)w * 4);
	guint32 px;
	memcpy(&px, data + ((gsize)y * w + x) * 4, 4);
	return px;
}

// the pixel of the window at the middle of a box (mid: where)
static guint32 box_pixel(Harness *h, GtkWidget *box, graphene_point_t *mid) {
	graphene_rect_t b = bounds(h, box);
	g_assert_true(gtk_widget_compute_point(GTK_WIDGET(h->view), h->window,
			&GRAPHENE_POINT_INIT(b.origin.x + b.size.width / 2, b.origin.y + b.size.height / 2), mid));
	return pixel_at(h->window, (int)mid->x, (int)mid->y);
}

/* A box stays drawn when the text view changes its adjustments while it draws: the layer must
 * not be flagged for a new allocation in the middle of the frame (GTK then skips drawing it,
 * "without a current allocation", and nothing draws it again: the room stays empty). */
static void test_changed_while_drawn(void) {
	Harness *h			   = harness_new("Photo: ", 700);
	g_autofree char *photo = write_image(h->t->dir, "photo.png", 200, 120, FALSE, "png");
	attach(h, 7, photo, "photo.png", "image/png");
	settle(h);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 1);
	graphene_rect_t b = bounds(h, views->pdata[0]);
	graphene_point_t mid;
	g_assert_true(gtk_widget_compute_point(GTK_WIDGET(h->view), h->window,
			&GRAPHENE_POINT_INIT(b.origin.x + b.size.width / 2, b.origin.y + b.size.height / 2), &mid));
	guint32 before = pixel_at(h->window, (int)mid.x, (int)mid.y);
	guint32 empty  = pixel_at(h->window, 5, 5);
	g_assert_cmpuint(before, !=, empty);

	PROBE_VIEW(h->view)->hook = change_adjustment;
	gtk_widget_queue_draw(GTK_WIDGET(h->view));
	g_assert_true(test_wait_until(hook_ran, h->view, 2000));
	test_spin(200);
	// the box is still there, drawn
	g_assert_cmpuint(pixel_at(h->window, (int)mid.x, (int)mid.y), ==, before);
	// and so after the text view draws again
	gtk_widget_queue_draw(GTK_WIDGET(h->view));
	test_spin(200);
	g_assert_cmpuint(pixel_at(h->window, (int)mid.x, (int)mid.y), ==, before);
	harness_free(h);
}

/* Whatever flags the layer or a box for an allocation while the text view draws (GTK then
 * skips it, "without a current allocation", and keeps drawing its parent without it), the box
 * is drawn again by the next frame at worst. */
static GtkWidget *lost_widget;

static void lose_allocation(GtkTextView *view) { gtk_widget_queue_allocate(lost_widget); }

static void lose_size(GtkTextView *view) { gtk_widget_queue_resize(lost_widget); }

static void check_lost(gboolean layer, void (*hook)(GtkTextView *)) {
	Harness *h			   = harness_new("Photo: ", 700);
	g_autofree char *photo = write_image(h->t->dir, "photo.png", 200, 120, FALSE, "png");
	attach(h, 7, photo, "photo.png", "image/png");
	settle(h);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 1);
	graphene_point_t mid;
	guint32 before = box_pixel(h, views->pdata[0], &mid);
	g_assert_cmpuint(before, !=, pixel_at(h->window, 5, 5));

	lost_widget				  = layer ? gtk_widget_get_parent(views->pdata[0]) : views->pdata[0];
	test_expected_warning	  = "without a current allocation";
	test_expected_warnings	  = 0;
	PROBE_VIEW(h->view)->hook = hook;
	gtk_widget_queue_draw(GTK_WIDGET(h->view));
	g_assert_true(test_wait_until(hook_ran, h->view, 2000));
	test_spin(200);
	// GTK did skip it (else the test proves nothing)
	g_assert_cmpint(test_expected_warnings, >=, 1);
	test_expected_warning = NULL;
	g_assert_cmpuint(pixel_at(h->window, (int)mid.x, (int)mid.y), ==, before);
	// and it stays: the text view drawn again, the caret's blink
	gtk_widget_queue_draw(GTK_WIDGET(h->view));
	test_spin(200);
	g_assert_cmpuint(pixel_at(h->window, (int)mid.x, (int)mid.y), ==, before);
	lost_widget = NULL;
	harness_free(h);
}

static void test_lost_allocation(void) {
	check_lost(TRUE, lose_allocation);
	check_lost(TRUE, lose_size);
	check_lost(FALSE, lose_allocation);
	check_lost(FALSE, lose_size);
}

static gboolean caret_gone(gpointer box) { return beresta_attachment_view_get_caret(box) == BERESTA_ATTACHMENT_CARET_NONE; }

// typed at the caret, as a key does; a box at offset's edge has the caret first (if focused)
static void type_at(Harness *h, int offset, const char *text) {
	GtkTextIter it;
	gtk_text_buffer_get_iter_at_offset(h->buffer, &it, offset);
	gtk_text_buffer_place_cursor(h->buffer, &it);
	test_spin(100);
	if (gtk_widget_has_focus(GTK_WIDGET(h->view))) {
		g_autoptr(GPtrArray) views = boxes(h);
		g_assert_false(caret_gone(views->pdata[0]));
	}
	g_signal_emit_by_name(h->view, "insert-at-cursor", text);
}

// the image is drawn at the middle of its box, now and frames later (the caret's blink)
static void check_drawn(Harness *h, guint32 image) {
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 1);
	graphene_point_t mid;
	for (int i = 0; i < 3; i++) {
		test_spin(i ? 700 : 50);
		g_assert_cmpuint(box_pixel(h, views->pdata[0], &mid), ==, image);
	}
}

/* A letter typed right after an image that ends the text, and right before one that starts it:
 * the caret moves to the box's edge and away, the text's own caret is hidden and shown, the
 * room moves; the image stays drawn. */
static void test_typed_at_edges(void) {
	Harness *h			   = harness_new("Photo: ", 700);
	g_autofree char *photo = write_image(h->t->dir, "photo.png", 200, 120, FALSE, "png");
	attach(h, 7, photo, "photo.png", "image/png");
	settle(h);
	gtk_widget_grab_focus(GTK_WIDGET(h->view));
	g_autoptr(GPtrArray) views = boxes(h);
	graphene_point_t mid;
	guint32 image = box_pixel(h, views->pdata[0], &mid);
	g_assert_cmpuint(image, !=, pixel_at(h->window, 5, 5));
	int end = (int)brs_editor_length(h->ed);
	g_assert_cmpint(find(h, ")"), ==, end - 1);
	type_at(h, end, "a");
	// the caret was the box's (when the window has the focus), and is the text's again
	if (gtk_widget_has_focus(GTK_WIDGET(h->view)))
		g_assert_true(test_wait_until(caret_gone, views->pdata[0], 2000));
	check_drawn(h, image);
	type_at(h, end, "b");
	check_drawn(h, image);
	g_assert_cmpint(find(h, ")ba"), ==, end - 1);
	harness_free(h);

	h						= harness_new("\nnext", 700);
	g_autofree char *photo2 = write_image(h->t->dir, "photo.png", 200, 120, FALSE, "png");
	attach(h, 0, photo2, "photo.png", "image/png");
	settle(h);
	gtk_widget_grab_focus(GTK_WIDGET(h->view));
	type_at(h, 0, "a");
	settle(h);
	check_drawn(h, image);
	g_assert_cmpint(find(h, "a![photo"), ==, 0);
	type_at(h, 1, "b");
	settle(h);
	check_drawn(h, image);
	g_assert_cmpint(find(h, "ab![photo"), ==, 0);
	harness_free(h);
}

static gboolean box_width_is(gpointer data) {
	Harness *h			   = data;
	g_autoptr(GPtrArray) v = boxes(h);
	return v->len == 1 && gtk_widget_get_width(v->pdata[0]) == 200;
}

// attached without a thumbnail or a size (the command line client): the decrypted file gives
// the size, never larger than it is
static void test_no_size(void) {
	Harness *h			   = harness_new("Photo: ", 700);
	g_autofree char *photo = write_image(h->t->dir, "photo.png", 200, 120, FALSE, "png");
	g_assert_cmpint(brs_editor_attach(h->ed, 7, photo, "photo.png", "image/png", NULL, 0, 0, 0), ==, BRS_OK);
	// decrypted already (opened once, or the note list's thumbnail): the presenter never decrypts
	// only to show
	g_autofree char *text	   = buffer_text(h);
	g_autofree char *id		   = g_strndup(strstr(text, "blob:") + 5, 32);
	g_autoptr(GError) error	   = NULL;
	g_autofree char *decrypted = beresta_library_open_attachment(h->t->library, id, &error);
	g_assert_no_error(error);
	refresh(h);
	g_assert_true(test_wait_until(box_width_is, h, 5000));
	settle(h);
	g_autoptr(GPtrArray) views = boxes(h);
	graphene_rect_t b		   = bounds(h, views->pdata[0]);
	g_assert_cmpfloat(b.size.width, ==, 200);
	g_assert_cmpfloat(b.size.height, ==, 120);
	GdkTexture *picture = beresta_attachment_view_get_picture(views->pdata[0]);
	g_assert_nonnull(picture);
	g_assert_cmpint(gdk_texture_get_width(picture), ==, 200);
	harness_free(h);
}

// a decrypted image that cannot be read (damaged, or of a kind without a loader) is tried once,
// not again at every change of the note
static void test_unreadable_image(void) {
	Harness *h			  = harness_new("Photo: ", 700);
	g_autofree char *path = g_build_filename(h->t->dir, "broken.png", NULL);
	g_assert_true(g_file_set_contents(path, "not a picture at all", -1, NULL));
	g_assert_cmpint(brs_editor_attach(h->ed, 7, path, "broken.png", "image/png", NULL, 0, 200, 120), ==, BRS_OK);
	g_autofree char *text	   = buffer_text(h);
	g_autofree char *id		   = g_strndup(strstr(text, "blob:") + 5, 32);
	g_autoptr(GError) error	   = NULL;
	g_autofree char *decrypted = beresta_library_open_attachment(h->t->library, id, &error);
	g_assert_no_error(error);
	refresh(h);
	settle(h);
	g_assert_cmpuint(beresta_attachment_presenter_get_full_loads(h->presenter), ==, 1);
	// typing around it, as the editor tells of every key
	for (int i = 0; i < 5; i++) {
		gtk_text_buffer_insert_at_cursor(h->buffer, "x", 1);
		refresh(h);
		settle(h);
	}
	g_assert_cmpuint(beresta_attachment_presenter_get_full_loads(h->presenter), ==, 1);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 1);
	harness_free(h);
}

static int cursor_offset(Harness *h) {
	GtkTextIter it;
	gtk_text_buffer_get_iter_at_mark(h->buffer, &it, gtk_text_buffer_get_insert(h->buffer));
	return gtk_text_iter_get_offset(&it);
}

static gboolean caret_at_box(gpointer data) { return beresta_attachment_view_get_caret(data) != BERESTA_ATTACHMENT_CARET_NONE; }

static void move(Harness *h, int from, int count) {
	GtkTextIter it;
	gtk_text_buffer_get_iter_at_offset(h->buffer, &it, from);
	gtk_text_buffer_place_cursor(h->buffer, &it);
	g_signal_emit_by_name(h->view, "move-cursor", GTK_MOVEMENT_VISUAL_POSITIONS, count, FALSE);
}

/* The caret at a link's edge: the box draws it as tall as itself, the text view's own is only
 * transparent. Never hidden by cursor-visible: GTK's arrow keys then scroll instead of moving
 * the caret, and it could not leave the link's edge (the editor puts it past the link once it
 * moved in). */
static void test_caret_at_edge(void) {
	Harness *h			   = harness_new("Photo: X\nnext", 700);
	g_autofree char *photo = write_image(h->t->dir, "photo.png", 200, 120, FALSE, "png");
	attach(h, 7, photo, "photo.png", "image/png");
	settle(h);
	int s = find(h, "![photo"), e = find(h, ")X") + 1;
	g_autoptr(GPtrArray) views = boxes(h);
	BerestaAttachmentView *box = views->pdata[0];
	gtk_widget_grab_focus(GTK_WIDGET(h->view));

	GtkTextIter it;
	gtk_text_buffer_get_iter_at_offset(h->buffer, &it, s);
	gtk_text_buffer_place_cursor(h->buffer, &it);
	if (gtk_widget_has_focus(GTK_WIDGET(h->view))) {
		g_assert_true(test_wait_until(caret_at_box, box, 2000));
		g_assert_cmpint(beresta_attachment_view_get_caret(box), ==, BERESTA_ATTACHMENT_CARET_BEFORE);
		g_assert_true(gtk_widget_has_css_class(GTK_WIDGET(h->view), "beresta-attachment-caret"));
	}
	g_assert_true(gtk_text_view_get_cursor_visible(h->view));
	// from either edge an arrow goes into the link
	move(h, s, 1);
	g_assert_cmpint(cursor_offset(h), >, s);
	g_assert_cmpint(cursor_offset(h), <, e);
	move(h, e, -1);
	g_assert_cmpint(cursor_offset(h), >, s);
	g_assert_cmpint(cursor_offset(h), <, e);
	move(h, e, 1);
	g_assert_cmpint(cursor_offset(h), ==, e + 1);
	test_spin(100);
	// away from the link: the text view's caret is its own again
	g_assert_false(gtk_widget_has_css_class(GTK_WIDGET(h->view), "beresta-attachment-caret"));
	g_assert_cmpint(beresta_attachment_view_get_caret(box), ==, BERESTA_ATTACHMENT_CARET_NONE);
	harness_free(h);
}

static void test_side_by_side(void) {
	Harness *h		   = harness_new("\n", 700);
	g_autofree char *a = write_image(h->t->dir, "a.png", 120, 90, FALSE, "png");
	g_autofree char *b = write_image(h->t->dir, "b.png", 100, 100, TRUE, "png");
	g_autofree char *c = write_image(h->t->dir, "c.png", 600, 100, FALSE, "png");
	attach(h, 0, a, "a.png", "image/png");
	attach(h, brs_editor_length(h->ed) - 1, b, "b.png", "image/png");
	settle(h);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 2);
	graphene_rect_t ra = bounds(h, views->pdata[0]), rb = bounds(h, views->pdata[1]);
	// on one line, on one baseline, one after the other
	g_assert_cmpfloat(ra.origin.y + ra.size.height, ==, rb.origin.y + rb.size.height);
	g_assert_cmpfloat(rb.origin.x, >=, ra.origin.x + ra.size.width);
	g_assert_cmpfloat(rb.origin.x - (ra.origin.x + ra.size.width), <, 12);

	// a letter typed between them is text: it pushes the second one aside (the guards of both
	// touch, and GTK would give it their 1 pt tag)
	int between = find(h, ")![b.png]") + 1;
	GtkTextIter at;
	gtk_text_buffer_get_iter_at_offset(h->buffer, &at, between);
	gtk_text_buffer_insert(h->buffer, &at, "W", -1);
	settle(h);
	g_assert_cmpint(find(h, ")W![b.png]"), ==, between - 1);
	g_assert_false(has_tag(h, between, "beresta-attachment-guard"));
	g_assert_true(has_tag(h, between - 1, "beresta-attachment-guard"));
	g_assert_true(has_tag(h, between + 1, "beresta-attachment-guard"));
	graphene_rect_t pushed = bounds(h, views->pdata[1]);
	g_assert_cmpfloat(pushed.origin.x, >, rb.origin.x + 5);
	gtk_text_buffer_get_iter_at_offset(h->buffer, &at, between);
	GtkTextIter after = at;
	gtk_text_iter_forward_char(&after);
	gtk_text_buffer_delete(h->buffer, &at, &after);
	settle(h);

	// a third after them: narrower, still on the line (docs/ui.md §5.10)
	attach(h, brs_editor_length(h->ed) - 1, c, "c.png", "image/png");
	settle(h);
	g_autoptr(GPtrArray) three = boxes(h);
	g_assert_cmpuint(three->len, ==, 3);
	graphene_rect_t rc = bounds(h, three->pdata[2]);
	GdkRectangle visible;
	gtk_text_view_get_visible_rect(h->view, &visible);
	g_assert_cmpfloat(rc.size.width, <, 600);
	g_assert_cmpfloat(rc.origin.y + rc.size.height, ==, rb.origin.y + rb.size.height);
	g_assert_cmpfloat(rc.origin.x + rc.size.width, <=, visible.width - 24);
	harness_free(h);
}

static void test_wrapped(void) {
	Harness *h		   = harness_new("\n", 700);
	g_autofree char *a = write_image(h->t->dir, "a.png", 2000, 100, FALSE, "png");
	g_autofree char *b = write_image(h->t->dir, "b.png", 100, 80, FALSE, "png");
	attach(h, 0, a, "a.png", "image/png");
	attach(h, brs_editor_length(h->ed) - 1, b, "b.png", "image/png");
	settle(h);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 2);
	graphene_rect_t ra = bounds(h, views->pdata[0]), rb = bounds(h, views->pdata[1]);
	// the first fills the line, the second goes to the next one at full size and starts it as the
	// first does (Pango gives a line's first glyph half its letter spacing: not the spacer's)
	g_assert_cmpfloat(rb.origin.y, >=, ra.origin.y + ra.size.height);
	g_assert_cmpfloat(rb.size.width, ==, 100);
	g_assert_cmpfloat(fabsf(rb.origin.x - ra.origin.x), <=, 2);
	// and the text after it comes after it
	int after = find(h, ")\n") + 1;
	GtkTextIter at;
	gtk_text_buffer_get_iter_at_offset(h->buffer, &at, after);
	gtk_text_buffer_insert(h->buffer, &at, "z", 1);
	settle(h);
	GdkRectangle z;
	gtk_text_buffer_get_iter_at_offset(h->buffer, &at, after);
	gtk_text_view_get_cursor_locations(h->view, &at, &z, NULL);
	g_assert_cmpint(z.x, >=, (int)(rb.origin.x + rb.size.width));
	harness_free(h);
}

static void test_words_before(void) {
	// three images after two words on a narrow line: the last one narrower, the words together (a
	// line may break after an image's "!" only: never inside the words' "Три поруч: !")
	Harness *h		   = harness_new("Три поруч: \n", 455);
	g_autofree char *a = write_image(h->t->dir, "a.png", 120, 80, FALSE, "png");
	g_autofree char *b = write_image(h->t->dir, "b.png", 100, 80, FALSE, "png");
	g_autofree char *c = write_image(h->t->dir, "c.png", 140, 80, FALSE, "png");
	attach(h, 11, a, "a.png", "image/png");
	attach(h, brs_editor_length(h->ed) - 1, b, "b.png", "image/png");
	attach(h, brs_editor_length(h->ed) - 1, c, "c.png", "image/png");
	settle(h);
	test_spin(300);
	GdkRectangle first = char_at(h, 0), second = char_at(h, 4);
	g_assert_cmpint(first.y, ==, second.y);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 3);
	graphene_rect_t ra = bounds(h, views->pdata[0]), rc = bounds(h, views->pdata[2]);
	g_assert_cmpfloat(rc.size.width, <, 140);
	g_assert_cmpfloat(ra.origin.y + ra.size.height, ==, rc.origin.y + rc.size.height);
	harness_free(h);
}

static void test_broken_link(void) {
	Harness *h			   = harness_new("x  y", 700);
	g_autofree char *photo = write_image(h->t->dir, "photo.png", 200, 100, FALSE, "png");
	attach(h, 2, photo, "photo.png", "image/png");
	test_spin(100);
	int s = find(h, "![photo"), e = find(h, ") y") + 1;
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 1);
	// the closing ")" deleted: not a link the moment the buffer changes, plain text after the turn
	GtkTextIter a, b;
	gtk_text_buffer_get_iter_at_offset(h->buffer, &a, e - 1);
	gtk_text_buffer_get_iter_at_offset(h->buffer, &b, e);
	gtk_text_buffer_delete(h->buffer, &a, &b);
	g_assert_false(beresta_attachment_presenter_range_at(h->presenter, s, NULL, NULL));
	test_spin(100);
	g_autoptr(GPtrArray) none = boxes(h);
	g_assert_cmpuint(none->len, ==, 0);
	for (int i = s; i < e - 1; i++) {
		g_assert_false(has_tag(h, i, "beresta-attachment-hidden"));
		g_assert_false(has_tag(h, i, "beresta-attachment-guard"));
	}
	// typed back: a link again
	gtk_text_buffer_get_iter_at_offset(h->buffer, &a, e - 1);
	gtk_text_buffer_insert(h->buffer, &a, ")", 1);
	test_spin(100);
	g_assert_true(beresta_attachment_presenter_range_at(h->presenter, s, NULL, NULL));
	g_autoptr(GPtrArray) again = boxes(h);
	g_assert_cmpuint(again->len, ==, 1);
	g_assert_true(has_tag(h, s + 2, "beresta-attachment-hidden"));
	harness_free(h);
}

static void test_unknown(void) {
	// another device's attachment before sync: a placeholder named from the link
	Harness *h = harness_new("![Holiday](blob:00112233445566778899aabbccddeeff)\n<blob:ffeeddccbbaa99887766554433221100>", 700);
	settle(h);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 2);
	BerestaAttachmentView *image = views->pdata[0], *file = views->pdata[1];
	g_assert_cmpint(beresta_attachment_view_get_state(image), ==, BERESTA_ATTACHMENT_UNKNOWN);
	g_assert_cmpstr(beresta_attachment_view_get_name(image), ==, "Holiday");
	g_assert_cmpstr(beresta_attachment_view_get_detail(image), ==, "Waiting for sync");
	g_assert_null(beresta_attachment_view_get_picture(image));
	graphene_rect_t b = bounds(h, GTK_WIDGET(image));
	g_assert_cmpfloat(b.size.width, ==, 240);
	g_assert_cmpfloat(b.size.height, ==, 160);
	g_assert_cmpstr(beresta_attachment_view_get_name(file), ==, "Attachment");
	harness_free(h);
}


/* ==== adding: paste ==== */

static gboolean not_inserting(gpointer data) {
	Harness *h = data;
	return h->inserting_changes >= 2 && !beresta_attachment_presenter_get_inserting(h->presenter);
}

static void count_flip(guint *flips) { (*flips)++; }

// the note goes while a pasted image is read for its size and thumbnail (off the main loop):
// nothing is attached to it, and the next paste works
static void test_paste_abandoned(void) {
	Harness *h				= harness_new("Start  end", 700);
	g_autofree char *photo	= write_image(h->t->dir, "big.png", 3000, 2000, FALSE, "png");
	GdkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(h->view));
	GFile *f				= g_file_new_for_path(photo);
	GSList list				= {f, NULL};
	GdkFileList *fl			= gdk_file_list_new_from_list(&list);
	gdk_clipboard_set(clipboard, GDK_TYPE_FILE_LIST, fl);
	g_boxed_free(GDK_TYPE_FILE_LIST, fl);

	beresta_attachment_presenter_paste(h->presenter, clipboard, 6);
	g_assert_true(beresta_attachment_presenter_get_inserting(h->presenter));
	test_spin(40); // the clipboard is read, the image is being decoded
	beresta_attachment_presenter_set_editor(h->presenter, NULL, FALSE);
	beresta_attachment_presenter_update(h->presenter, NULL, 0);
	g_assert_false(beresta_attachment_presenter_get_inserting(h->presenter));
	test_spin(1500);
	const char *core = NULL;
	g_assert_cmpint(brs_editor_text(h->ed, &core, NULL), ==, BRS_OK);
	g_assert_cmpstr(core, ==, "Start  end");

	// the same note again: the paste attaches the image with its size and thumbnail
	beresta_attachment_presenter_set_editor(h->presenter, h->ed, TRUE);
	refresh(h);
	h->inserting_changes = 0;
	beresta_attachment_presenter_paste(h->presenter, clipboard, 6);
	g_assert_true(test_wait_until(not_inserting, h, 20000));
	g_assert_cmpint(brs_editor_text(h->ed, &core, NULL), ==, BRS_OK);
	g_assert_true(g_str_has_prefix(core, "Start ![big.png](blob:"));
	settle(h);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 1);
	g_assert_nonnull(beresta_attachment_view_get_picture(views->pdata[0]));
	g_object_unref(f);
	harness_free(h);
}

static void test_paste_files(void) {
	Harness *h			   = harness_new("Start  end", 700);
	g_autofree char *photo = write_image(h->t->dir, "photo.jpg", 500, 300, FALSE, "jpeg");
	g_autofree char *doc   = write_text(h->t->dir, "notes.txt", "some notes");
	g_autofree char *dir   = g_build_filename(h->t->dir, "folder", NULL);
	g_assert_cmpint(g_mkdir(dir, 0700), ==, 0);
	GdkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(h->view));
	GFile *f1 = g_file_new_for_path(photo), *f2 = g_file_new_for_path(doc);
	GSList list = {f1, NULL}, list2 = {f2, NULL};
	list.next		= &list2;
	GdkFileList *fl = gdk_file_list_new_from_list(&list);
	gdk_clipboard_set(clipboard, GDK_TYPE_FILE_LIST, fl);
	g_boxed_free(GDK_TYPE_FILE_LIST, fl);
	g_assert_true(beresta_attachment_presenter_can_paste(h->presenter, gdk_clipboard_get_formats(clipboard)));

	// inserting from the paste on, through the clipboard read, to the last file: one change each way
	guint flips = 0;
	gulong id	= g_signal_connect_swapped(h->presenter, "notify::inserting", G_CALLBACK(count_flip), &flips);
	beresta_attachment_presenter_paste(h->presenter, clipboard, 6);
	g_assert_true(beresta_attachment_presenter_get_inserting(h->presenter));
	g_assert_true(test_wait_until(not_inserting, h, 5000));
	g_assert_cmpuint(flips, ==, 2);
	g_signal_handler_disconnect(h->presenter, id);
	g_assert_cmpint(h->note_changed, >=, 2);
	// in order, at the offset; the caret after the last
	g_autofree char *text = buffer_text(h);
	const char *img = strstr(text, "![photo.jpg](blob:"), *file = strstr(text, "[notes.txt](blob:");
	g_assert_nonnull(img);
	g_assert_nonnull(file);
	g_assert_true(g_str_has_prefix(text, "Start ![photo.jpg](blob:"));
	g_assert_true(img < file);
	g_assert_true(g_str_has_suffix(text, ") end"));
	GtkTextIter ins;
	gtk_text_buffer_get_iter_at_mark(h->buffer, &ins, gtk_text_buffer_get_insert(h->buffer));
	g_assert_cmpint(gtk_text_iter_get_offset(&ins), ==, g_utf8_strlen(text, -1) - 4);
	const char *core = NULL;
	g_assert_cmpint(brs_editor_text(h->ed, &core, NULL), ==, BRS_OK);
	g_assert_cmpstr(core, ==, text);
	settle(h);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 2);
	// the image got its size and thumbnail
	graphene_rect_t b = bounds(h, views->pdata[0]);
	g_assert_cmpfloat(b.size.width, ==, 500);
	g_assert_cmpfloat(b.size.height, ==, 300);
	g_assert_nonnull(beresta_attachment_view_get_picture(views->pdata[0]));

	// a folder is refused (and counted), files beside it are taken
	GFile *d	  = g_file_new_for_path(dir);
	GSList fold	  = {d, NULL};
	guint folders = 0, remote = 0;
	g_autoptr(GPtrArray) none = beresta_attachment_files_from_list(&fold, &folders, &remote);
	g_assert_cmpuint(none->len, ==, 0);
	g_assert_cmpuint(folders, ==, 1);
	g_object_unref(d);
	g_object_unref(f1);
	g_object_unref(f2);
	harness_free(h);
}

static void test_paste_image_and_link(void) {
	Harness *h				= harness_new("A\nB", 700);
	GdkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(h->view));
	// a screenshot: PNG bytes, no file: "Image.png"
	g_autoptr(GdkPixbuf) pixbuf = gradient(64, 48, FALSE);
	char *data					= NULL;
	gsize len					= 0;
	g_assert_true(gdk_pixbuf_save_to_buffer(pixbuf, &data, &len, "png", NULL, NULL));
	g_autoptr(GBytes) png				   = g_bytes_new_take(data, len);
	g_autoptr(GdkContentProvider) provider = gdk_content_provider_new_for_bytes("image/png", png);
	g_assert_true(gdk_clipboard_set_content(clipboard, provider));
	g_assert_true(beresta_attachment_presenter_can_paste(h->presenter, gdk_clipboard_get_formats(clipboard)));
	beresta_attachment_presenter_paste(h->presenter, clipboard, 1);
	g_assert_true(test_wait_until(not_inserting, h, 5000));
	int s = find(h, "![Image.png](blob:");
	g_assert_cmpint(s, ==, 1);
	int start, end;
	test_spin(50);
	g_assert_true(beresta_attachment_presenter_range_at(h->presenter, s, &start, &end));
	// the pasted data's temporary file went once attached
	g_autofree char *paste = g_build_filename(cache_dir, "beresta", "Beresta Paste", NULL);
	GDir *left			   = g_dir_open(paste, 0, NULL);
	if (left) {
		g_assert_null(g_dir_read_name(left));
		g_dir_close(left);
	}

	// a copied attachment: its link again, the same blob
	GtkTextIter a, b;
	gtk_text_buffer_get_iter_at_offset(h->buffer, &a, start);
	gtk_text_buffer_get_iter_at_offset(h->buffer, &b, end);
	g_autofree char *link				 = gtk_text_buffer_get_text(h->buffer, &a, &b, TRUE);
	g_autoptr(GBytes) bytes				 = g_bytes_new(link, strlen(link));
	g_autoptr(GdkContentProvider) copied = gdk_content_provider_new_for_bytes(BERESTA_ATTACHMENT_LINK_MIME, bytes);
	g_assert_true(gdk_clipboard_set_content(clipboard, copied));
	g_assert_true(beresta_attachment_presenter_can_paste(h->presenter, gdk_clipboard_get_formats(clipboard)));
	int count = h->note_changed;
	beresta_attachment_presenter_paste(h->presenter, clipboard, gtk_text_buffer_get_char_count(h->buffer));
	settle(h);
	g_assert_cmpint(h->note_changed, ==, count);
	g_autofree char *text	  = buffer_text(h);
	g_autofree char *expected = g_strconcat("A", link, "\nB", link, NULL);
	g_assert_cmpstr(text, ==, expected);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 2);
	harness_free(h);
}

static GdkContentFormats *formats_of(const char *const *mimes, GType gtype) {
	GdkContentFormatsBuilder *b = gdk_content_formats_builder_new();
	for (; mimes && *mimes; mimes++)
		gdk_content_formats_builder_add_mime_type(b, *mimes);
	if (gtype)
		gdk_content_formats_builder_add_gtype(b, gtype);
	return gdk_content_formats_builder_free_to_formats(b);
}

static gboolean can_paste(Harness *h, const char *const *mimes, GType gtype) {
	GdkContentFormats *f = formats_of(mimes, gtype);
	gboolean can		 = beresta_attachment_presenter_can_paste(h->presenter, f);
	gdk_content_formats_unref(f);
	return can;
}

static void test_can_paste(void) {
	Harness *h = harness_new("text", 700);
	g_assert_false(can_paste(h, (const char *[]){"text/plain;charset=utf-8", "text/plain", NULL}, 0));
	g_assert_false(can_paste(h, (const char *[]){"text/html", NULL}, 0));
	g_assert_true(can_paste(h, (const char *[]){BERESTA_ATTACHMENT_LINK_MIME, NULL}, 0));
	g_assert_true(can_paste(h, NULL, GDK_TYPE_FILE_LIST));
	g_assert_true(can_paste(h, (const char *[]){"x-special/gnome-copied-files", "text/plain", NULL}, 0));
	// GTK's file list: a uri-list and the paths as text
	g_assert_true(can_paste(h, (const char *[]){"text/uri-list", "text/plain;charset=utf-8", NULL}, 0));
	// a browser's address
	g_assert_false(can_paste(h, (const char *[]){"text/uri-list", "text/x-moz-url", "text/plain", NULL}, 0));
	g_assert_false(can_paste(h, (const char *[]){"text/uri-list", "_NETSCAPE_URL", NULL}, 0));
	// images without text; with text (a picture of copied text) it is text
	g_assert_true(can_paste(h, (const char *[]){"image/png", NULL}, 0));
	g_assert_true(can_paste(h, (const char *[]){"image/tiff", NULL}, 0));
	g_assert_true(can_paste(h, NULL, GDK_TYPE_TEXTURE));
	g_assert_false(can_paste(h, (const char *[]){"image/png", "text/plain", NULL}, 0));
	// not in a note in the trash, not without a note
	beresta_attachment_presenter_set_editor(h->presenter, h->ed, FALSE);
	g_assert_false(can_paste(h, NULL, GDK_TYPE_FILE_LIST));
	g_assert_false(can_paste(h, (const char *[]){BERESTA_ATTACHMENT_LINK_MIME, NULL}, 0));
	beresta_attachment_presenter_set_editor(h->presenter, NULL, FALSE);
	g_assert_false(can_paste(h, (const char *[]){"image/png", NULL}, 0));
	harness_free(h);
}


/* ==== open, preview, copy ==== */

typedef struct {
	GPtrArray *files;
	GArray *previews;
} Launched;

static void ignore_launch(GFile *file, gboolean preview, gpointer data) {}

static void on_launch(GFile *file, gboolean preview, gpointer data) {
	Launched *l = data;
	g_ptr_array_add(l->files, g_file_get_path(file));
	g_array_append_val(l->previews, preview);
}

// how many files and directories dir has, hidden ones too
static guint entries(const char *dir) {
	GDir *d = g_dir_open(dir, 0, NULL);
	g_assert_nonnull(d);
	guint n = 0;
	while (g_dir_read_name(d))
		n++;
	g_dir_close(d);
	return n;
}

typedef struct {
	Launched *l;
	guint n;
} LaunchWait;

static gboolean launched_n(gpointer data) {
	LaunchWait *w = data;
	return w->l->files->len >= w->n;
}

// n files reached the hook: each after its copy, on a later turn of the main loop
static gboolean wait_launched(Launched *l, guint n) {
	LaunchWait w = {l, n};
	return test_wait_until(launched_n, &w, 10000);
}

static gboolean clipboard_has_link(gpointer data) {
	GdkClipboard *c = data;
	return gdk_content_formats_contain_mime_type(gdk_clipboard_get_formats(c), BERESTA_ATTACHMENT_LINK_MIME);
}

static void test_open_and_copy(void) {
	Launched l = {g_ptr_array_new_with_free_func(g_free), g_array_new(FALSE, FALSE, sizeof(gboolean))};
	beresta_attachments_set_launch_hook(on_launch, FALSE, &l);
	Harness *h			   = harness_new("x ", 700);
	g_autofree char *photo = write_image(h->t->dir, "photo.png", 120, 80, FALSE, "png");
	attach(h, 2, photo, "Holiday: day 1.png", "image/png");
	settle(h);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 1);
	GtkWidget *box = views->pdata[0];
	g_assert_true(gtk_widget_activate_action(box, "attachment.open", NULL));
	// the copy is made off the main loop: nothing is opened on the click's own turn
	g_assert_cmpuint(l.files->len, ==, 0);
	g_assert_true(wait_launched(&l, 1));
	g_assert_cmpuint(l.files->len, ==, 1);
	g_assert_false(g_array_index(l.previews, gboolean, 0));
	// a copy named as the attachment in "Beresta Open/<id>/", private
	const char *copy	   = l.files->pdata[0];
	g_autofree char *open  = g_build_filename(cache_dir, "beresta", "Beresta Open", NULL);
	g_autofree char *base  = g_path_get_basename(copy);
	g_autofree char *dir   = g_path_get_dirname(copy);
	g_autofree char *above = g_path_get_dirname(dir);
	g_assert_cmpstr(base, ==, "Holiday: day 1.png");
	g_assert_cmpstr(above, ==, open);
	GStatBuf st;
	g_assert_cmpint(g_stat(dir, &st), ==, 0);
	g_assert_cmpint(st.st_mode & 0777, ==, 0700);
	g_assert_true(g_file_test(copy, G_FILE_TEST_IS_REGULAR));

	// with Sushi there, Quick Look previews
	beresta_attachments_set_launch_hook(on_launch, TRUE, &l);
	g_assert_true(gtk_widget_activate_action(box, "attachment.preview", NULL));
	g_assert_cmpuint(l.files->len, ==, 1);
	g_assert_true(wait_launched(&l, 2));
	g_assert_cmpuint(l.files->len, ==, 2);
	g_assert_true(g_array_index(l.previews, gboolean, 1));
	// a small file: no spinner while it is copied
	g_assert_true(gtk_widget_activate_action(box, "attachment.open", NULL));
	g_assert_false(beresta_attachment_view_get_busy(BERESTA_ATTACHMENT_VIEW(box)));
	g_assert_true(wait_launched(&l, 3));

	// copy: the file for other apps and the link for notes
	GdkClipboard *clipboard = gtk_widget_get_clipboard(box);
	gdk_clipboard_set_text(clipboard, "before");
	g_assert_true(gtk_widget_activate_action(box, "attachment.copy", NULL));
	g_assert_false(clipboard_has_link(clipboard));
	g_assert_true(test_wait_until(clipboard_has_link, clipboard, 10000));
	g_assert_true(gdk_content_formats_contain_gtype(gdk_clipboard_get_formats(clipboard), GDK_TYPE_FILE_LIST));
	g_assert_true(beresta_attachment_presenter_can_paste(h->presenter, gdk_clipboard_get_formats(clipboard)));
	// pasted back: the same link
	beresta_attachment_presenter_paste(h->presenter, clipboard, 0);
	settle(h);
	g_assert_cmpint(find(h, "![Holiday: day 1.png](blob:"), ==, 0);
	g_autofree char *text = buffer_text(h);
	g_assert_nonnull(strstr(text + 1, "x ![Holiday: day 1.png](blob:"));
	g_autoptr(GPtrArray) two = boxes(h);
	g_assert_cmpuint(two->len, ==, 2);

	beresta_attachments_set_launch_hook(ignore_launch, FALSE, NULL);
	g_ptr_array_unref(l.files);
	g_array_unref(l.previews);
	harness_free(h);
}

static gboolean has_alert(GtkWidget *w) {
	if (ADW_IS_ALERT_DIALOG(w))
		return TRUE;
	for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
		if (has_alert(c))
			return TRUE;
	return FALSE;
}

static gboolean alert_shown(gpointer data) {
	GListModel *tops = gtk_window_get_toplevels();
	for (guint i = 0; i < g_list_model_get_n_items(tops); i++) {
		g_autoptr(GtkWidget) w = g_list_model_get_item(tops, i);
		if (has_alert(w))
			return TRUE;
	}
	return FALSE;
}

static gboolean not_busy(gpointer data) { return !beresta_attachment_view_get_busy(data); }

static gboolean gone(gpointer data) { return *(gpointer *)data == NULL; }

// the note goes away while an attachment's file is copied for another app: opening and preview
// are dropped, a copy to the clipboard still gets there (one copies to paste in another note)
static void test_open_dropped(void) {
	Launched l = {g_ptr_array_new_with_free_func(g_free), g_array_new(FALSE, FALSE, sizeof(gboolean))};
	beresta_attachments_set_launch_hook(on_launch, TRUE, &l);
	Harness *h			   = harness_new("x ", 700);
	g_autofree char *photo = write_image(h->t->dir, "photo.png", 120, 80, FALSE, "png");
	attach(h, 2, photo, "photo.png", "image/png");
	settle(h);
	GdkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(h->view));
	gdk_clipboard_set_text(clipboard, "before");
	static const char *const actions[] = {"attachment.open", "attachment.preview", "attachment.copy"};
	for (guint i = 0; i < G_N_ELEMENTS(actions); i++) {
		g_autoptr(GPtrArray) views = boxes(h);
		g_assert_cmpuint(views->len, ==, 1);
		gpointer box = views->pdata[0];
		g_object_add_weak_pointer(box, &box);
		g_assert_true(gtk_widget_activate_action(box, actions[i], NULL));
		// another note, as the editor shows it: on the same turn, before the copy can be there
		beresta_attachment_presenter_set_editor(h->presenter, NULL, FALSE);
		beresta_attachment_presenter_update(h->presenter, NULL, 0);
		// the request holds the box until its copy has answered
		g_assert_true(test_wait_until(gone, &box, 10000));
		test_spin(50);
		g_assert_cmpuint(l.files->len, ==, 0);
		g_assert_cmpint(clipboard_has_link(clipboard), ==, g_str_equal(actions[i], "attachment.copy"));
		g_assert_false(alert_shown(NULL));
		beresta_attachment_presenter_set_editor(h->presenter, h->ed, TRUE);
		refresh(h);
		settle(h);
	}

	// the same note again: its attachments open as before
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 1);
	g_assert_true(gtk_widget_activate_action(views->pdata[0], "attachment.open", NULL));
	g_assert_true(wait_launched(&l, 1));

	// the editor itself goes while a file is copied
	g_assert_true(gtk_widget_activate_action(views->pdata[0], "attachment.open", NULL));
	gpointer presenter = h->presenter;
	g_object_add_weak_pointer(presenter, &presenter);
	harness_free(h);
	g_assert_true(test_wait_until(gone, &presenter, 10000));
	test_spin(50);
	g_assert_cmpuint(l.files->len, ==, 1);

	beresta_attachments_set_launch_hook(ignore_launch, FALSE, NULL);
	g_ptr_array_unref(l.files);
	g_array_unref(l.previews);
}

// ≥ 16 MB: the sheet while it is encrypted, the spinner while it is decrypted and copied
static void test_large_file(void) {
	Launched l = {g_ptr_array_new_with_free_func(g_free), g_array_new(FALSE, FALSE, sizeof(gboolean))};
	beresta_attachments_set_launch_hook(on_launch, FALSE, &l);
	Harness *h			  = harness_new("big: ", 700);
	g_autofree char *path = g_build_filename(h->t->dir, "movie.bin", NULL);
	gsize size			  = 16 * 1024 * 1024 + 1;
	g_autofree char *data = g_malloc(size);
	for (gsize i = 0; i < size; i++)
		data[i] = (char)(i * 2654435761u >> 24);
	g_assert_true(g_file_set_contents(path, data, (gssize)size, NULL));
	GdkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(h->view));
	GFile *f				= g_file_new_for_path(path);
	GSList list				= {f, NULL};
	GdkFileList *fl			= gdk_file_list_new_from_list(&list);
	gdk_clipboard_set(clipboard, GDK_TYPE_FILE_LIST, fl);
	g_boxed_free(GDK_TYPE_FILE_LIST, fl);
	g_object_unref(f);

	beresta_attachment_presenter_paste(h->presenter, clipboard, 5);
	g_assert_true(test_wait_until(alert_shown, NULL, 5000));
	g_assert_true(beresta_attachment_presenter_get_inserting(h->presenter));
	g_assert_true(test_wait_until(not_inserting, h, 20000));
	test_spin(100);
	g_assert_false(alert_shown(NULL));
	g_assert_cmpint(find(h, "[movie.bin](blob:"), ==, 5);
	settle(h);
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, ==, 1);
	BerestaAttachmentView *box = views->pdata[0];
	g_autofree char *shown	   = g_format_size(size);
	g_assert_cmpstr(beresta_attachment_view_get_detail(box), ==, shown);

	// opened: the spinner first, the file on the next turns
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(box), "attachment.open", NULL));
	g_assert_true(beresta_attachment_view_get_busy(box));
	g_assert_cmpuint(l.files->len, ==, 0);
	g_assert_true(test_wait_until(not_busy, box, 20000));
	g_assert_cmpuint(l.files->len, ==, 1);
	GStatBuf st;
	g_assert_cmpint(g_stat(l.files->pdata[0], &st), ==, 0);
	g_assert_cmpint(st.st_size, ==, (goffset)size);

	// opened again, decrypted by now: the copy alone, off the main loop, with the spinner too; a
	// second request waits for the first one's file
	const struct brs_attachment_ref_t *refs = NULL;
	size_t n								= 0;
	g_assert_cmpint(brs_editor_attachments(h->ed, &refs, &n), >=, 0);
	g_assert_cmpuint(n, ==, 1);
	BerestaAttachment *a = beresta_library_attachment(h->t->library, refs[0].id, NULL);
	g_assert_nonnull(a);
	g_assert_true(a->cached);
	beresta_attachment_free(a);
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(box), "attachment.open", NULL));
	g_assert_true(beresta_attachment_view_get_busy(box));
	g_assert_cmpuint(l.files->len, ==, 1);
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(box), "attachment.open", NULL));
	g_assert_true(test_wait_until(not_busy, box, 20000));
	test_spin(100);
	g_assert_cmpuint(l.files->len, ==, 2);
	g_assert_cmpint(g_stat(l.files->pdata[1], &st), ==, 0);
	g_assert_cmpint(st.st_size, ==, (goffset)size);

	// another note shown while it is copied: the spinner goes, nothing is opened
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(box), "attachment.open", NULL));
	g_assert_true(beresta_attachment_view_get_busy(box));
	beresta_attachment_presenter_set_editor(h->presenter, NULL, FALSE);
	g_assert_true(test_wait_until(not_busy, box, 20000));
	test_spin(100);
	g_assert_cmpuint(l.files->len, ==, 2);
	// and no part of a copy is left
	g_autofree char *copy_dir = g_path_get_dirname(l.files->pdata[1]);
	g_assert_cmpuint(entries(copy_dir), ==, 1);
	beresta_attachment_presenter_set_editor(h->presenter, h->ed, TRUE);

	beresta_attachments_set_launch_hook(ignore_launch, FALSE, NULL);
	g_ptr_array_unref(l.files);
	g_array_unref(l.previews);
	harness_free(h);
}

static void set_age(const char *path, gint64 seconds) {
	struct utimbuf t = {.actime = (time_t)(g_get_real_time() / G_USEC_PER_SEC - seconds),
			.modtime			= (time_t)(g_get_real_time() / G_USEC_PER_SEC - seconds)};
	g_assert_cmpint(utime(path, &t), ==, 0);
}

typedef struct {
	GFile *file;
	GError *error;
	gboolean done;
} Copied;

static void on_copied(GObject *src, GAsyncResult *res, gpointer data) {
	Copied *c = data;
	g_assert_false(c->done);
	c->file = beresta_attachment_named_copy_finish(res, &c->error);
	c->done = TRUE;
}

static gboolean copy_done(gpointer data) { return ((Copied *)data)->done; }

// the copy once it is there, or NULL and the error
static GFile *named_copy(const char *path, const char *id, const char *name, GError **error) {
	Copied c = {0};
	beresta_attachment_named_copy_async(path, id, name, NULL, on_copied, &c);
	// never on the caller's turn, an early failure neither
	g_assert_false(c.done);
	g_assert_true(test_wait_until(copy_done, &c, 10000));
	g_assert_true(!c.file != !c.error);
	if (error)
		*error = c.error;
	else
		g_clear_error(&c.error);
	return c.file;
}

static void assert_contents(GFile *file, const char *expected) {
	g_autofree char *text = NULL;
	g_assert_true(g_file_load_contents(file, NULL, &text, NULL, NULL, NULL));
	g_assert_cmpstr(text, ==, expected);
}

static void test_temporary_copies(void) {
	g_autofree char *open = beresta_attachments_temporary_dir(BERESTA_OPEN_DIR);
	g_autofree char *src  = g_build_filename(cache_dir, "source.bin", NULL);
	g_assert_true(g_file_set_contents(src, "data", 4, NULL));
	// a copy made two days ago goes with the next copy; the one on the clipboard stays
	g_autoptr(GFile) old  = named_copy(src, "old", "old.bin", NULL);
	g_autoptr(GFile) kept = named_copy(src, "kept", "kept.bin", NULL);
	g_assert_nonnull(old);
	g_assert_nonnull(kept);
	beresta_attachments_keep_copy(kept);
	g_autofree char *old_dir  = g_build_filename(open, "old", NULL);
	g_autofree char *kept_dir = g_build_filename(open, "kept", NULL);
	set_age(old_dir, 2 * 24 * 3600);
	set_age(kept_dir, 2 * 24 * 3600);
	g_autoptr(GFile) fresh = named_copy(src, "new", "a/b:c.bin", NULL);
	g_assert_nonnull(fresh);
	g_assert_false(g_file_test(old_dir, G_FILE_TEST_EXISTS));
	g_assert_true(g_file_test(kept_dir, G_FILE_TEST_IS_DIR));
	g_autofree char *name = g_file_get_basename(fresh);
	g_assert_cmpstr(name, ==, "a-b:c.bin");
	// a name that is not one: the id and the extension
	g_autoptr(GFile) unnamed = named_copy(src, "x1", "", NULL);
	g_autofree char *uname	 = g_file_get_basename(unnamed);
	g_assert_cmpstr(uname, ==, "x1.bin");

	// a fresh copy each time: what an app made of the last one is gone, and only the copy is there
	g_autofree char *fresh_path = g_file_get_path(fresh);
	g_autofree char *fresh_dir	= g_path_get_dirname(fresh_path);
	g_assert_true(g_file_set_contents(fresh_path, "changed by an app", -1, NULL));
	g_autoptr(GFile) again = named_copy(src, "new", "a/b:c.bin", NULL);
	g_assert_nonnull(again);
	g_assert_true(g_file_equal(again, fresh));
	assert_contents(again, "data");
	g_assert_cmpuint(entries(fresh_dir), ==, 1);
	// two copies of one attachment at once: each request gets the whole file
	Copied one = {0}, two = {0};
	beresta_attachment_named_copy_async(src, "new", "a/b:c.bin", NULL, on_copied, &one);
	beresta_attachment_named_copy_async(src, "new", "a/b:c.bin", NULL, on_copied, &two);
	g_assert_true(test_wait_until(copy_done, &one, 10000));
	g_assert_true(test_wait_until(copy_done, &two, 10000));
	g_assert_no_error(one.error);
	g_assert_no_error(two.error);
	assert_contents(one.file, "data");
	assert_contents(two.file, "data");
	g_assert_cmpuint(entries(fresh_dir), ==, 1);
	g_clear_object(&one.file);
	g_clear_object(&two.file);

	// cancelled: no copy for the request and no part of one left
	Copied cancelled			  = {0};
	g_autoptr(GCancellable) never = g_cancellable_new();
	beresta_attachment_named_copy_async(src, "cancelled", "c.bin", never, on_copied, &cancelled);
	g_cancellable_cancel(never);
	g_assert_true(test_wait_until(copy_done, &cancelled, 10000));
	g_assert_null(cancelled.file);
	g_assert_error(cancelled.error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
	g_clear_error(&cancelled.error);
	g_autofree char *cancelled_dir = g_build_filename(open, "cancelled", NULL);
	g_assert_cmpuint(entries(cancelled_dir), ==, 0);

	// failures come the same way: the file is not there; the directory cannot be made
	g_autofree char *missing = g_build_filename(cache_dir, "missing.bin", NULL);
	g_autoptr(GError) error	 = NULL;
	g_assert_null(named_copy(missing, "missing", "m.bin", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_autofree char *missing_dir = g_build_filename(open, "missing", NULL);
	g_assert_cmpuint(entries(missing_dir), ==, 0);
	g_autofree char *taken = g_build_filename(open, "taken", NULL);
	g_assert_true(g_file_set_contents(taken, "a file", -1, NULL));
	g_assert_null(named_copy(src, "taken", "t.bin", &error));
	g_assert_nonnull(error);
	g_clear_error(&error);

	// all at start and quit
	g_autofree char *paste = beresta_attachments_temporary_dir(BERESTA_PASTE_DIR);
	g_assert_cmpint(g_mkdir_with_parents(paste, 0700), ==, 0);
	beresta_attachments_remove_temporary_copies();
	g_assert_false(g_file_test(open, G_FILE_TEST_EXISTS));
	g_assert_false(g_file_test(paste, G_FILE_TEST_EXISTS));
	g_remove(src);
}


/* ==== import helpers ==== */

static void test_mime(void) {
	static const char *const cases[][2] = {
			{"photo.JPG",  "image/jpeg"			  },
			{"a.png",	  "image/png"				 },
			{"report.pdf", "application/pdf"			},
			{"notes.txt",  "text/plain"			  },
			{"noext",	  "application/octet-stream"},
	};
	for (gsize i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree char *mime = beresta_mime_type_for_name(cases[i][0]);
		g_assert_cmpstr(mime, ==, cases[i][1]);
	}
}

static gboolean starts_with(GBytes *b, const char *magic, gsize n) {
	gsize len		= 0;
	const guint8 *d = g_bytes_get_data(b, &len);
	return len >= n && !memcmp(d, magic, n);
}

static void test_image_info(void) {
	g_autofree char *dir = g_dir_make_tmp("beresta-image-XXXXXX", NULL);
	// EXIF orientation 6: 40 x 20 stored, 20 x 40 upright
	g_autofree char *rotated = write_rotated_jpeg(dir, 40, 20);
	BerestaImageInfo info	 = {0};
	g_assert_true(beresta_image_info_for_file(rotated, &info));
	g_assert_cmpuint(info.width, ==, 20);
	g_assert_cmpuint(info.height, ==, 40);
	g_assert_true(starts_with(info.thumbnail, "\xff\xd8", 2));
	g_autoptr(GdkPixbufLoader) loader = gdk_pixbuf_loader_new();
	g_assert_true(gdk_pixbuf_loader_write_bytes(loader, info.thumbnail, NULL));
	g_assert_true(gdk_pixbuf_loader_close(loader, NULL));
	g_assert_cmpint(gdk_pixbuf_get_width(gdk_pixbuf_loader_get_pixbuf(loader)), ==, 20);
	g_assert_cmpint(gdk_pixbuf_get_height(gdk_pixbuf_loader_get_pixbuf(loader)), ==, 40);
	beresta_image_info_clear(&info);
	// large: the thumbnail at most 400 px; transparency: PNG
	g_autofree char *big = write_image(dir, "big.png", 1200, 600, TRUE, "png");
	g_assert_true(beresta_image_info_for_file(big, &info));
	g_assert_cmpuint(info.width, ==, 1200);
	g_assert_true(starts_with(info.thumbnail, "\x89PNG", 4));
	g_autoptr(GdkPixbufLoader) l2 = gdk_pixbuf_loader_new();
	g_assert_true(gdk_pixbuf_loader_write_bytes(l2, info.thumbnail, NULL));
	g_assert_true(gdk_pixbuf_loader_close(l2, NULL));
	g_assert_cmpint(gdk_pixbuf_get_width(gdk_pixbuf_loader_get_pixbuf(l2)), ==, 400);
	beresta_image_info_clear(&info);
	// opaque with an alpha channel: JPEG
	g_autofree char *opaque = g_build_filename(dir, "opaque.png", NULL);
	g_autoptr(GdkPixbuf) p	= gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, 30, 30);
	gdk_pixbuf_fill(p, 0x336699ff);
	g_assert_true(gdk_pixbuf_save(p, opaque, "png", NULL, NULL));
	g_assert_true(beresta_image_info_for_file(opaque, &info));
	g_assert_true(starts_with(info.thumbnail, "\xff\xd8", 2));
	beresta_image_info_clear(&info);
	// not an image
	g_autofree char *text = write_text(dir, "x.png", "not a png");
	g_assert_false(beresta_image_info_for_file(text, &info));
	test_rm_rf(dir);
}


/* ==== pictures (BERESTA_SNAPSHOT_DIR) ==== */

static void save_png(GtkWidget *widget, const char *dir, const char *name) {
	int w = gtk_widget_get_width(widget), h = gtk_widget_get_height(widget);
	g_autoptr(GdkPaintable) paintable = gtk_widget_paintable_new(widget);
	GtkSnapshot *s					  = gtk_snapshot_new();
	gdk_paintable_snapshot(paintable, s, w, h);
	g_autoptr(GskRenderNode) node = gtk_snapshot_free_to_node(s);
	GskRenderer *renderer		  = gtk_native_get_renderer(gtk_widget_get_native(widget));
	g_autoptr(GdkTexture) texture = gsk_renderer_render_texture(renderer, node, &GRAPHENE_RECT_INIT(0, 0, w, h));
	g_autofree char *path		  = g_build_filename(dir, name, NULL);
	g_assert_true(gdk_texture_save_to_png(texture, path));
	g_print("%s\n", path);
}

// what a real note cannot show here: states of single boxes
static GtkWidget *states_window(const char *dir) {
	GtkWidget *window = gtk_window_new();
	gtk_window_set_default_size(GTK_WINDOW(window), 760, 260);
	GtkWidget *fixed = gtk_fixed_new();
	gtk_window_set_child(GTK_WINDOW(window), fixed);
	g_autofree char *pic		  = write_image(dir, "state.png", 200, 130, FALSE, "png");
	g_autoptr(GdkTexture) texture = gdk_texture_new_from_filename(pic, NULL);
	g_autoptr(GIcon) pdf		  = g_content_type_get_icon("application/pdf");
	struct {
		gboolean image;
		BerestaAttachmentState state;
		gboolean picture, selected, busy;
		BerestaAttachmentCaret caret;
		const char *name, *detail;
		int x, y, w, h;
	} cases[] = {
			{TRUE,  BERESTA_ATTACHMENT_MISSING, TRUE,	 FALSE, FALSE, BERESTA_ATTACHMENT_CARET_NONE,	  "beach.png",					   "",							   16,  16,  200, 130},
			{TRUE,  BERESTA_ATTACHMENT_READY,	 TRUE,  TRUE,	 FALSE, BERESTA_ATTACHMENT_CARET_NONE,   "beach.png",						"",							236, 16,	 200, 130},
			{TRUE,  BERESTA_ATTACHMENT_MISSING, FALSE, FALSE, FALSE, BERESTA_ATTACHMENT_CARET_AFTER,	"scan.png",
				"2,1 MB — Not downloaded yet",																															456, 16,	240, 160},
			{FALSE, BERESTA_ATTACHMENT_MISSING, FALSE, FALSE, FALSE, BERESTA_ATTACHMENT_CARET_NONE,
				"Quarterly report 2026 final version.pdf",																				 "1,2 MB — Not downloaded yet", 16,  190, 320, 48 },
			{FALSE, BERESTA_ATTACHMENT_READY,	  FALSE, FALSE, TRUE,  BERESTA_ATTACHMENT_CARET_BEFORE, "Very large video recording.pdf",
				"1,4 GB",																																				 356, 190, 320, 48 },
	};
	for (gsize i = 0; i < G_N_ELEMENTS(cases); i++) {
		GtkWidget *v				= beresta_attachment_view_new(cases[i].image);
		BerestaAttachmentView *view = BERESTA_ATTACHMENT_VIEW(v);
		beresta_attachment_view_set_state(view, cases[i].state);
		beresta_attachment_view_set_name(view, cases[i].name);
		beresta_attachment_view_set_detail(view, cases[i].detail);
		beresta_attachment_view_set_picture(view, cases[i].picture ? texture : NULL);
		beresta_attachment_view_set_icon(view, pdf);
		beresta_attachment_view_set_selected(view, cases[i].selected);
		beresta_attachment_view_set_busy(view, cases[i].busy);
		beresta_attachment_view_set_caret(view, cases[i].caret, TRUE, 4);
		gtk_widget_set_size_request(v, cases[i].w, cases[i].h);
		gtk_fixed_put(GTK_FIXED(fixed), v, cases[i].x, cases[i].y);
	}
	gtk_window_present(GTK_WINDOW(window));
	return window;
}

static void test_snapshot(void) {
	const char *dir = g_getenv("BERESTA_SNAPSHOT_DIR");
	if (!dir) {
		g_test_skip("BERESTA_SNAPSHOT_DIR not set");
		return;
	}
	g_mkdir_with_parents(dir, 0755);
	Harness *h =
			harness_new("# Trip\n\nThe view from the hotel: \nand a few more:\n\nThe plan  and the notes .\nFrom another device:\n\n", 720);
	gtk_widget_set_size_request(h->scroll, 720, 860);
	gtk_window_set_default_size(GTK_WINDOW(h->window), 760, 880);
	g_autofree char *photo = write_image(h->t->dir, "view.jpg", 900, 520, FALSE, "jpeg");
	g_autofree char *s1	   = write_image(h->t->dir, "s1.png", 96, 72, FALSE, "png");
	g_autofree char *s2	   = write_image(h->t->dir, "s2.png", 72, 72, TRUE, "png");
	g_autofree char *s3	   = write_image(h->t->dir, "s3.png", 120, 72, FALSE, "png");
	g_autofree char *pdf   = g_build_filename(h->t->dir, "plan.pdf", NULL);
	g_assert_true(g_file_set_contents(pdf, "%PDF-1.4\n%fake\n", -1, NULL));
	g_autofree char *txt = write_text(h->t->dir, "notes.txt", "packing list: passport, charger, sunscreen");
	attach(h, (size_t)find(h, ": \n") + 2, photo, "view.jpg", "image/jpeg");
	int more = find(h, "more:\n") + 6;
	attach(h, (size_t)more, s1, "s1.png", "image/png");
	attach(h, (size_t)find(h, "\nThe plan"), s2, "s2.png", "image/png");
	attach(h, (size_t)find(h, "\nThe plan"), s3, "s3.png", "image/png");
	attach(h, (size_t)find(h, "plan ") + 5, pdf, "Itinerary and bookings.pdf", "application/pdf");
	attach(h, (size_t)find(h, "notes .") + 6, txt, "notes.txt", "text/plain");
	GtkTextIter end;
	gtk_text_buffer_get_end_iter(h->buffer, &end);
	gtk_text_buffer_insert(h->buffer, &end,
			"![IMG_2041.HEIC](blob:00112233445566778899aabbccddeeff) [Budget.xlsx](blob:ffeeddccbbaa99887766554433221100)", -1);
	test_spin(300);
	// the second small image selected, the caret beside the first
	g_autoptr(GPtrArray) views = boxes(h);
	g_assert_cmpuint(views->len, >=, 6);
	int s = find(h, "![s2.png]"), e = find(h, "![s3.png]");
	GtkTextIter a, b;
	gtk_text_buffer_get_iter_at_offset(h->buffer, &a, s);
	gtk_text_buffer_get_iter_at_offset(h->buffer, &b, e);
	gtk_text_buffer_select_range(h->buffer, &a, &b);
	GtkWidget *states = states_window(h->t->dir);
	test_spin(800);
	save_png(h->window, dir, "attachments-light.png");
	save_png(states, dir, "attachment-states-light.png");
	adw_style_manager_set_color_scheme(adw_style_manager_get_default(), ADW_COLOR_SCHEME_FORCE_DARK);
	test_spin(800);
	save_png(h->window, dir, "attachments-dark.png");
	save_png(states, dir, "attachment-states-dark.png");
	adw_style_manager_set_color_scheme(adw_style_manager_get_default(), ADW_COLOR_SCHEME_DEFAULT);
	gtk_window_destroy(GTK_WINDOW(states));
	harness_free(h);
}


int main(int argc, char **argv) {
	// nothing reaches the desktop's portals or its gvfs; the temporary copies go to a directory
	// of the test
	g_setenv("GDK_DEBUG", "no-portals", FALSE);
	g_setenv("ADW_DISABLE_PORTAL", "1", FALSE);
	g_setenv("GIO_USE_VFS", "local", FALSE);
	cache_dir = g_dir_make_tmp("beresta-cache-XXXXXX", NULL);
	g_setenv("XDG_CACHE_HOME", cache_dir, TRUE);
	test_init(&argc, &argv);
	// our icons (the cloud) from the resources linked in
	g_assert_nonnull(beresta_get_resource());
	gtk_icon_theme_add_resource_path(gtk_icon_theme_get_for_display(gdk_display_get_default()), "/net/jlab13/beresta/icons");
	// never Sushi or the system's app from a test
	beresta_attachments_set_launch_hook(ignore_launch, FALSE, NULL);
	g_test_add_func("/attachments/room", test_room);
	g_test_add_func("/attachments/follow-edits", test_follow_edits);
	g_test_add_func("/attachments/side-by-side", test_side_by_side);
	g_test_add_func("/attachments/wrapped", test_wrapped);
	g_test_add_func("/attachments/words-before", test_words_before);
	g_test_add_func("/attachments/changed-while-drawn", test_changed_while_drawn);
	g_test_add_func("/attachments/lost-allocation", test_lost_allocation);
	g_test_add_func("/attachments/typed-at-edges", test_typed_at_edges);
	g_test_add_func("/attachments/no-size", test_no_size);
	g_test_add_func("/attachments/caret-at-edge", test_caret_at_edge);
	g_test_add_func("/attachments/broken-link", test_broken_link);
	g_test_add_func("/attachments/unknown", test_unknown);
	g_test_add_func("/attachments/paste-files", test_paste_files);
	g_test_add_func("/attachments/paste-image-and-link", test_paste_image_and_link);
	g_test_add_func("/attachments/can-paste", test_can_paste);
	g_test_add_func("/attachments/open-and-copy", test_open_and_copy);
	g_test_add_func("/attachments/open-dropped", test_open_dropped);
	g_test_add_func("/attachments/unreadable-image", test_unreadable_image);
	g_test_add_func("/attachments/paste-abandoned", test_paste_abandoned);
	g_test_add_func("/attachments/large-file", test_large_file);
	g_test_add_func("/attachments/temporary-copies", test_temporary_copies);
	g_test_add_func("/attachments/mime", test_mime);
	g_test_add_func("/attachments/image-info", test_image_info);
	g_test_add_func("/attachments/snapshot", test_snapshot);
	int rc = g_test_run();
	test_rm_rf(cache_dir);
	g_free(cache_dir);
	return rc;
}
