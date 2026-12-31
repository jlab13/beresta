#include "attachments/attachment_presenter.h"

#include <glib/gstdio.h>
#include <math.h>
#include <string.h>

#include "attachments/attachment_import.h"
#include "attachments/attachment_open.h"
#include "attachments/attachment_view.h"
#include "core/errors.h"
#include "core/i18n.h"

/* How a link becomes room (docs/api.md §8): the text of [s, e) stays in the buffer. Its first
 * and last characters (the guards) shrink to 1 pt and turn transparent, those between them are
 * invisible but one, the spacer (e - 2): 1 pt too, with a letter spacing as wide as the box and a
 * rise as high as it. Pango then gives the line the box's width and height at the spacer, and
 * the box stands there: a widget of a layer added as one overlay of the text view at buffer
 * (0, 0), which places its children whenever the layout may have moved. The guards keep the
 * spacer off the line's edges (Pango drops half the letter spacing there) and stay invisible
 * when selected (a selected glyph is drawn in the selection's colour whatever its tags say). An
 * image has two at its start, "![": a line may break after "!" (never before it, UAX #14), and
 * "[" holds on to the spacer, so a box that goes to the next line starts it with a guard. */

#define MAX_IMAGE_HEIGHT 640
#define MIN_IMAGE_WIDTH 24
#define MIN_CHIP_WIDTH 120 // narrower after text it goes to a line of its own
#define CHIP_WIDTH 320
#define CHIP_HEIGHT 48
#define PLACEHOLDER_WIDTH 240
#define PLACEHOLDER_HEIGHT 160
#define GAP_ABOVE 4
#define MARGIN 3		   // the room beside a box, each side
#define SAFETY 6		   // what the guards ("![", the spacer and ")": about a pixel each) and rounding take of a line
#define FALLBACK_WIDTH 480 // before the text view has a width
#define LARGE_FILE (16 * 1024 * 1024)
#define FULL_IMAGE 2048
#define PREVIEW_DELAY 300 // ms at most: a click previews once no second one came
#define SIZE_PASSES 4

#define HIDDEN_TAG "beresta-attachment-hidden"
#define GUARD_TAG "beresta-attachment-guard"
#define BOX_TAG_PREFIX "beresta-attachment-box-"
#define HIDE_CARET_CLASS "beresta-attachment-caret" // on the text view: its own caret transparent


/* ==== types ==== */

// an attachment link in the buffer
typedef struct {
	int start, end; // offsets, kept through the edits
	char *id;
	gboolean image;
	GtkWidget *view;   // BerestaAttachmentView, a child of the layer
	int width, height; // the box
	GtkTextTag *box;   // the spacer's tag (self->boxes)
	GdkRectangle rect; // where the box stands, buffer coordinates
	gboolean placed;
} Ref;

// what the library says of an attachment
typedef struct {
	BerestaAttachment *a; // NULL: not known (yet)
	GdkTexture *thumb;
	GdkTexture *full;  // sharper, from the decrypted file
	char *full_failed; // the file no picture could be made of: not tried again at every change
	int width, height; // the decrypted file's, for an image attached without its size
	gboolean loading;
	GIcon *icon;
} Info;

typedef struct {
	int start, end;
} Range;

typedef enum { ACT_PREVIEW, ACT_TOGGLE_PREVIEW, ACT_OPEN, ACT_SAVE, ACT_COPY } Act;

#define BERESTA_TYPE_ATTACHMENT_LAYER (beresta_attachment_layer_get_type())
G_DECLARE_FINAL_TYPE(BerestaAttachmentLayer, beresta_attachment_layer, BERESTA, ATTACHMENT_LAYER, GtkWidget)

enum { VIEW_BUFFER, VIEW_HADJ, VIEW_VADJ, VIEW_FOCUS, VIEW_CURSOR, VIEW_PREEDIT, N_VIEW_HANDLERS };

struct _BerestaAttachmentPresenter {
	GObject parent_instance;
	BerestaLibrary *library;
	GtkTextView *view;
	GtkTextBuffer *buffer;
	GtkWidget *layer;
	brs_editor_t *editor;
	gboolean editable;
	guint generation; // a new editor: what was asked for the last one is dropped

	GPtrArray *refs;   // Ref, in text order
	GArray *untag;	   // Range: broken links whose tags go in the next settle
	GHashTable *infos; // id -> Info
	GtkTextTag *hidden, *guard;
	GHashTable *boxes; // tag name -> GtkTextTag
	guint settle_source;
	guint place_source, caret_source;
	gulong buffer_handlers[7];
	gulong table_handler;
	gulong view_handlers[N_VIEW_HANDLERS];
	GtkAdjustment *hadj, *vadj;
	gulong hadj_handler, vadj_handler;
	gulong library_handler;
	GtkEventController *drop;
	GMenuModel *menu, *menu_no_preview;

	// the caret beside a box
	GtkWidget *caret_view; // weak
	BerestaAttachmentCaret caret_side;
	int caret_gap;
	int caret_offset;
	gboolean caret_on;
	guint blink_source;
	gint64 blink_since;
	gboolean hid_cursor; // the text view's caret made transparent (HIDE_CARET_CLASS)

	// a click's preview, once no second click came
	GtkWidget *preview_view; // weak
	guint preview_source;
	guint full_loads; // sharper pictures asked for (tests)
	// stops the copies being made for other apps to open or preview when the note goes (one made
	// for the clipboard goes on)
	GCancellable *copying;

	// the import queue: one file per turn
	GQueue queue; // BerestaAttachmentFile
	brs_cursor_t queue_cursor;
	guint queue_generation;
	guint queue_source;
	// the image at the head of the queue is being read for its size and thumbnail (in a thread),
	// or has been: prepared is for prepared_for
	gboolean preparing;
	guint prepare_serial; // another one after the queue was abandoned: a late answer is dropped
	BerestaAttachmentFile *prepared_for;
	BerestaImageInfo prepared;
	gboolean prepared_image;
	gboolean queue_inserted;
	gboolean preedit, waiting_preedit;
	GPtrArray *failed_names;
	GError *failure;
	gboolean queue_active;
	// paste, drop and Attach File… whose files are not in the queue yet (a clipboard read, the
	// file dialog open)
	guint requests;
	gboolean inserting;
	AdwDialog *progress;
	guint pulse_source;
};

G_DEFINE_FINAL_TYPE(BerestaAttachmentPresenter, beresta_attachment_presenter, G_TYPE_OBJECT)

enum { PROP_0, PROP_INSERTING, N_PROPS };
static GParamSpec *props[N_PROPS];
enum { SIGNAL_NOTE_CHANGED, N_SIGNALS };
static guint signals[N_SIGNALS];

static void place(BerestaAttachmentPresenter *self);
static void queue_caret(BerestaAttachmentPresenter *self);
static void queue_place(BerestaAttachmentPresenter *self);
static void schedule_settle(BerestaAttachmentPresenter *self);
static void update_caret(BerestaAttachmentPresenter *self);
static void act(BerestaAttachmentPresenter *self, GtkWidget *view, Act what);
static void configure(BerestaAttachmentPresenter *self, Ref *r);


/* ==== the layer: one overlay that holds the boxes ==== */

struct _BerestaAttachmentLayer {
	GtkWidget parent_instance;
	BerestaAttachmentPresenter *presenter; // weak: it removes the layer when it goes
	// allocated in this frame (due), drawn since; retried: allocated again after a frame that
	// did not draw it
	GdkFrameClock *clock;
	gulong after_paint;
	gboolean due, drawn, retried;
};

G_DEFINE_FINAL_TYPE(BerestaAttachmentLayer, beresta_attachment_layer, GTK_TYPE_WIDGET)

static void beresta_attachment_layer_measure(GtkWidget *w, GtkOrientation o, int for_size, int *min, int *nat, int *min_b, int *nat_b) {
	// the text view's child measures its overlays: the boxes must not widen the text view
	*min = *nat = 0;
}

/* Every allocation draws the layer again, through its parents: GTK skips a layer flagged for an
 * allocation in the middle of a frame (see beresta_attachment_view_redraw_up()), and this is the
 * allocation that follows. The frame's end checks that it did draw it. */
static void beresta_attachment_layer_size_allocate(GtkWidget *w, int width, int height, int baseline) {
	BerestaAttachmentLayer *self = BERESTA_ATTACHMENT_LAYER(w);
	if (self->presenter)
		place(self->presenter);
	beresta_attachment_view_redraw_up(w);
	self->due	= TRUE;
	self->drawn = FALSE;
}

static void beresta_attachment_layer_snapshot(GtkWidget *w, GtkSnapshot *snapshot) {
	BERESTA_ATTACHMENT_LAYER(w)->drawn = TRUE;
	GTK_WIDGET_CLASS(beresta_attachment_layer_parent_class)->snapshot(w, snapshot);
}

static void on_layer_after_paint(GdkFrameClock *clock, gpointer data) {
	BerestaAttachmentLayer *self = data;
	if (!self->due)
		return;
	self->due = FALSE;
	if (self->drawn) {
		self->retried = FALSE;
		return;
	}
	// allocated and not drawn: flagged again before its turn; once more, the flags set anew on
	// every parent (a resize, not an allocation, whose flags stop at the first one already set)
	if (self->retried)
		return;
	self->retried = TRUE;
	gtk_widget_queue_resize(GTK_WIDGET(self));
}

static void beresta_attachment_layer_map(GtkWidget *w) {
	BerestaAttachmentLayer *self = BERESTA_ATTACHMENT_LAYER(w);
	GTK_WIDGET_CLASS(beresta_attachment_layer_parent_class)->map(w);
	self->clock		  = g_object_ref(gtk_widget_get_frame_clock(w));
	self->after_paint = g_signal_connect(self->clock, "after-paint", G_CALLBACK(on_layer_after_paint), self);
}

static void beresta_attachment_layer_unmap(GtkWidget *w) {
	BerestaAttachmentLayer *self = BERESTA_ATTACHMENT_LAYER(w);
	if (self->clock) {
		g_clear_signal_handler(&self->after_paint, self->clock);
		g_clear_object(&self->clock);
	}
	self->due = self->retried = FALSE;
	GTK_WIDGET_CLASS(beresta_attachment_layer_parent_class)->unmap(w);
}

static gboolean beresta_attachment_layer_contains(GtkWidget *w, double x, double y) {
	// clicks between the boxes go to the text
	return FALSE;
}

static void beresta_attachment_layer_dispose(GObject *obj) {
	GtkWidget *child;
	while ((child = gtk_widget_get_first_child(GTK_WIDGET(obj))))
		gtk_widget_unparent(child);
	G_OBJECT_CLASS(beresta_attachment_layer_parent_class)->dispose(obj);
}

static void beresta_attachment_layer_class_init(BerestaAttachmentLayerClass *klass) {
	G_OBJECT_CLASS(klass)->dispose		   = beresta_attachment_layer_dispose;
	GTK_WIDGET_CLASS(klass)->measure	   = beresta_attachment_layer_measure;
	GTK_WIDGET_CLASS(klass)->size_allocate = beresta_attachment_layer_size_allocate;
	GTK_WIDGET_CLASS(klass)->snapshot	   = beresta_attachment_layer_snapshot;
	GTK_WIDGET_CLASS(klass)->map		   = beresta_attachment_layer_map;
	GTK_WIDGET_CLASS(klass)->unmap		   = beresta_attachment_layer_unmap;
	GTK_WIDGET_CLASS(klass)->contains	   = beresta_attachment_layer_contains;
	gtk_widget_class_set_css_name(GTK_WIDGET_CLASS(klass), "beresta-attachments");
}

static void beresta_attachment_layer_init(BerestaAttachmentLayer *self) { gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_VISIBLE); }


/* ==== helpers ==== */

static void iter_at(BerestaAttachmentPresenter *self, GtkTextIter *it, int offset) {
	gtk_text_buffer_get_iter_at_offset(self->buffer, it, offset);
}

static gboolean can_edit(BerestaAttachmentPresenter *self) { return self->editor && self->editable && self->buffer; }

static Ref *ref_of_view(BerestaAttachmentPresenter *self, GtkWidget *view) {
	for (guint i = 0; self->refs && i < self->refs->len; i++) {
		Ref *r = self->refs->pdata[i];
		if (r->view == view)
			return r;
	}
	return NULL;
}

static void ref_free(Ref *r) {
	if (r->view)
		gtk_widget_unparent(r->view);
	g_free(r->id);
	g_free(r);
}

static GtkWindow *window_of(BerestaAttachmentPresenter *self) {
	GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(self->view));
	return GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : NULL;
}

static void show_error(BerestaAttachmentPresenter *self, const char *title, const char *detail) {
	if (!gtk_widget_get_root(GTK_WIDGET(self->view)))
		return;
	AdwDialog *alert = adw_alert_dialog_new(title, detail);
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(alert), "ok", C_("Attachments", "OK"));
	adw_dialog_present(alert, GTK_WIDGET(self->view));
}

// inserting from the request (paste, drop, Attach File…) to the last file attached: the editor
// places its caret after the links by it
static void update_inserting(BerestaAttachmentPresenter *self) {
	gboolean inserting = self->requests > 0 || self->queue_active;
	if (self->inserting == inserting)
		return;
	self->inserting = inserting;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_INSERTING]);
}


/* ==== what the library says ==== */

static void info_free(Info *info) {
	g_clear_pointer(&info->a, beresta_attachment_free);
	g_clear_object(&info->thumb);
	g_clear_object(&info->full);
	g_clear_object(&info->icon);
	g_free(info->full_failed);
	g_free(info);
}

static void info_set(Info *info, BerestaAttachment *a) {
	gboolean thumb_changed = !a || !info->a || g_strcmp0(a->thumb, info->a->thumb);
	g_clear_pointer(&info->a, beresta_attachment_free);
	info->a = a;
	if (thumb_changed) {
		g_clear_object(&info->thumb);
		// small (≈400 px): read here, the box shows it in the same frame
		if (a && a->thumb)
			info->thumb = gdk_texture_new_from_filename(a->thumb, NULL);
	}
	if (a && !info->icon) {
		g_autofree char *type = g_content_type_from_mime_type(a->mime);
		info->icon			  = g_content_type_get_icon(type ? type : "application/octet-stream");
	}
}

static void info_query(BerestaAttachmentPresenter *self, Info *info, const char *id) {
	// unknown (another device's, before sync) or the library closed: shown as waiting
	info_set(info, beresta_library_attachment(self->library, id, NULL));
}

static Info *info_for(BerestaAttachmentPresenter *self, const char *id) {
	Info *info = g_hash_table_lookup(self->infos, id);
	if (!info) {
		info = g_new0(Info, 1);
		g_hash_table_insert(self->infos, g_strdup(id), info);
		info_query(self, info, id);
	}
	return info;
}

static void refresh_id(BerestaAttachmentPresenter *self, const char *id) {
	Info *info = g_hash_table_lookup(self->infos, id);
	if (!info)
		return;
	info_query(self, info, id);
	for (guint i = 0; i < self->refs->len; i++) {
		Ref *r = self->refs->pdata[i];
		if (!strcmp(r->id, id))
			configure(self, r);
	}
}

// the name in the link's text, for an attachment not known yet: ![name](..), [name](..), [name][ref]
static char *link_name(BerestaAttachmentPresenter *self, Ref *r) {
	GtkTextIter s, e;
	iter_at(self, &s, r->start);
	iter_at(self, &e, r->end);
	g_autofree char *text = gtk_text_buffer_get_slice(self->buffer, &s, &e, TRUE);
	const char *p		  = text[0] == '!' ? text + 1 : text;
	if (*p != '[')
		return NULL;
	const char *close = g_strrstr(p, "](");
	const char *ref	  = g_strrstr(p, "][");
	if (!close || (ref && ref > close))
		close = ref;
	if (!close || close == p + 1)
		return NULL;
	GString *name = g_string_new(NULL);
	for (const char *c = p + 1; c < close; c++) {
		if (*c == '\\' && c + 1 < close)
			c++;
		g_string_append_c(name, *c);
	}
	return g_string_free(name, FALSE);
}


/* ==== the sharper image ==== */

typedef struct {
	char *id;
	char *path;
	int size;
	int width, height; // the file's, upright (from the thread)
} FullImage;

static void full_image_free(FullImage *f) {
	g_free(f->id);
	g_free(f->path);
	g_free(f);
}

static void full_image_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancellable) {
	FullImage *f = data;
	int w = 0, h = 0;
	// never larger than the file (gdk-pixbuf would scale a small one up to the size asked)
	if (!gdk_pixbuf_get_file_info(f->path, &w, &h) || w <= 0 || h <= 0) {
		g_task_return_pointer(task, NULL, NULL);
		return;
	}
	int size					 = MIN(f->size, MAX(w, h));
	g_autoptr(GdkPixbuf) pixbuf	 = gdk_pixbuf_new_from_file_at_scale(f->path, size, size, TRUE, NULL);
	g_autoptr(GdkPixbuf) upright = pixbuf ? gdk_pixbuf_apply_embedded_orientation(pixbuf) : NULL;
	if (!upright) {
		g_task_return_pointer(task, NULL, NULL);
		return;
	}
	// turned a quarter by its EXIF orientation: its width is the file's height
	gboolean turned			= gdk_pixbuf_get_width(upright) != gdk_pixbuf_get_width(pixbuf);
	f->width				= turned ? h : w;
	f->height				= turned ? w : h;
	g_autoptr(GBytes) bytes = gdk_pixbuf_read_pixel_bytes(upright);
	gboolean alpha			= gdk_pixbuf_get_has_alpha(upright);
	GdkTexture *texture		= gdk_memory_texture_new(gdk_pixbuf_get_width(upright), gdk_pixbuf_get_height(upright),
			alpha ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8, bytes, (gsize)gdk_pixbuf_get_rowstride(upright));
	g_task_return_pointer(task, texture, g_object_unref);
}

static void full_image_done(GObject *source, GAsyncResult *res, gpointer data) {
	BerestaAttachmentPresenter *self = BERESTA_ATTACHMENT_PRESENTER(source);
	FullImage *f					 = g_task_get_task_data(G_TASK(res));
	g_autoptr(GdkTexture) texture	 = g_task_propagate_pointer(G_TASK(res), NULL);
	Info *info						 = self->infos ? g_hash_table_lookup(self->infos, f->id) : NULL;
	if (!info)
		return;
	info->loading = FALSE;
	if (!texture) {
		// damaged, or of a kind without a loader: the thumbnail stays
		g_set_str(&info->full_failed, f->path);
		return;
	}
	g_set_object(&info->full, texture);
	gboolean sized = info->width == f->width && info->height == f->height;
	info->width	   = f->width;
	info->height   = f->height;
	for (guint i = 0; i < self->refs->len; i++) {
		Ref *r = self->refs->pdata[i];
		if (!strcmp(r->id, f->id))
			configure(self, r);
	}
	// attached without its size (the command line client): the box takes the file's
	if (!sized && !(info->a && info->a->width && info->a->height))
		schedule_settle(self);
}

// the thumbnail is blurred at the box's size: a sharper one from the decrypted file, if there
// is one (never decrypted only to be shown), decoded off the main loop
static void maybe_load_full(BerestaAttachmentPresenter *self, Ref *r, Info *info) {
	BerestaAttachment *a = info->a;
	if (!r->image || !a || !a->cached || !a->path || info->full || info->loading || !r->width)
		return;
	if (!g_strcmp0(info->full_failed, a->path))
		return;
	int pixels = r->width * gtk_widget_get_scale_factor(GTK_WIDGET(self->view));
	int have   = info->thumb ? gdk_texture_get_width(info->thumb) : 0;
	if (have >= pixels || (a->width && have >= (int)a->width))
		return;
	FullImage *f = g_new0(FullImage, 1);
	f->id		 = g_strdup(a->id);
	f->path		 = g_strdup(a->path);
	f->size		 = MIN(FULL_IMAGE, (int)MAX(a->width, a->height));
	if (f->size <= 0)
		f->size = FULL_IMAGE;
	info->loading = TRUE;
	self->full_loads++;
	g_autoptr(GTask) task = g_task_new(self, NULL, full_image_done, NULL);
	g_task_set_task_data(task, f, (GDestroyNotify)full_image_free);
	g_task_run_in_thread(task, full_image_thread);
}


/* ==== a box ==== */

static const char *const action_names[] = {"preview", "open", "save", "copy"};

static void set_actions_enabled(GtkWidget *view, gboolean ready) {
	GActionMap *group = g_object_get_data(G_OBJECT(view), "beresta-actions");
	for (gsize i = 0; group && i < G_N_ELEMENTS(action_names); i++)
		g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(group, action_names[i])), ready);
}

static void configure(BerestaAttachmentPresenter *self, Ref *r) {
	BerestaAttachmentView *view = BERESTA_ATTACHMENT_VIEW(r->view);
	Info *info					= info_for(self, r->id);
	BerestaAttachment *a		= info->a;
	if (!a) {
		g_autofree char *name = link_name(self, r);
		beresta_attachment_view_set_state(view, BERESTA_ATTACHMENT_UNKNOWN);
		beresta_attachment_view_set_name(view, name && *name ? name : C_("Attachments", "Attachment"));
		beresta_attachment_view_set_detail(view, C_("Attachments", "Waiting for sync"));
		beresta_attachment_view_set_picture(view, NULL);
		beresta_attachment_view_set_icon(view, NULL);
		set_actions_enabled(r->view, FALSE);
		return;
	}
	g_autofree char *size	= g_format_size(a->size);
	g_autofree char *detail = a->local ? g_strdup(size) : g_strdup_printf("%s — %s", size, C_("Attachments", "Not downloaded yet"));
	beresta_attachment_view_set_state(view, a->local ? BERESTA_ATTACHMENT_READY : BERESTA_ATTACHMENT_MISSING);
	beresta_attachment_view_set_name(view, a->name);
	beresta_attachment_view_set_detail(view, detail);
	beresta_attachment_view_set_picture(view, r->image ? (info->full ? info->full : info->thumb) : NULL);
	beresta_attachment_view_set_icon(view, info->icon);
	set_actions_enabled(r->view, a->local);
	maybe_load_full(self, r, info);
}

static void action_activated(GSimpleAction *action, GVariant *param, gpointer data) {
	GtkWidget *view					 = data;
	BerestaAttachmentPresenter *self = g_object_get_data(G_OBJECT(view), "beresta-presenter");
	const char *name				 = g_action_get_name(G_ACTION(action));
	Act what = !strcmp(name, "preview") ? ACT_PREVIEW : !strcmp(name, "open") ? ACT_OPEN : !strcmp(name, "save") ? ACT_SAVE : ACT_COPY;
	if (self)
		act(self, view, what);
}

static void select_link(BerestaAttachmentPresenter *self, Ref *r) {
	GtkTextIter s, e;
	iter_at(self, &s, r->start);
	iter_at(self, &e, r->end);
	gtk_text_buffer_select_range(self->buffer, &e, &s);
}

static void popup_menu(BerestaAttachmentPresenter *self, GtkWidget *view, double x, double y) {
	Ref *r = ref_of_view(self, view);
	if (!r)
		return;
	// the menu acts on the link: selected like a character (unless the selection holds it)
	GtkTextIter a, b;
	if (!gtk_text_buffer_get_selection_bounds(self->buffer, &a, &b) || gtk_text_iter_get_offset(&a) > r->start ||
			gtk_text_iter_get_offset(&b) < r->end)
		select_link(self, r);
	beresta_attachment_view_popup(BERESTA_ATTACHMENT_VIEW(view), beresta_attachments_can_preview() ? self->menu : self->menu_no_preview, x,
			y);
}

static gboolean preview_later(gpointer data) {
	BerestaAttachmentPresenter *self = data;
	self->preview_source			 = 0;
	GtkWidget *view					 = self->preview_view;
	g_clear_weak_pointer(&self->preview_view);
	if (view && ref_of_view(self, view))
		act(self, view, ACT_PREVIEW);
	return G_SOURCE_REMOVE;
}

static void cancel_preview(BerestaAttachmentPresenter *self) {
	g_clear_handle_id(&self->preview_source, g_source_remove);
	g_clear_weak_pointer(&self->preview_view);
}

static void extend_selection(BerestaAttachmentPresenter *self, Ref *r) {
	GtkTextIter ins, bound, s, e;
	gtk_text_buffer_get_iter_at_mark(self->buffer, &ins, gtk_text_buffer_get_insert(self->buffer));
	gtk_text_buffer_get_iter_at_mark(self->buffer, &bound, gtk_text_buffer_get_selection_bound(self->buffer));
	iter_at(self, &s, r->start);
	iter_at(self, &e, r->end);
	GtkTextIter lo = ins, hi = bound;
	gtk_text_iter_order(&lo, &hi);
	// the far end stays, the near one takes the link in
	if (gtk_text_iter_compare(&s, &lo) < 0)
		gtk_text_buffer_select_range(self->buffer, &s, &hi);
	else
		gtk_text_buffer_select_range(self->buffer, gtk_text_iter_compare(&e, &hi) > 0 ? &e : &hi, &lo);
}

static void on_pressed(GtkGestureClick *gesture, int n_press, double x, double y, gpointer data) {
	GtkWidget *view					 = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
	BerestaAttachmentPresenter *self = data;
	Ref *r							 = ref_of_view(self, view);
	guint button					 = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture));
	GdkModifierType mods =
			gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture)) & gtk_accelerator_get_default_mod_mask();
	// the text view's own gestures (selection by dragging) stay out
	gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
	if (!r)
		return;
	if (button == GDK_BUTTON_SECONDARY) {
		cancel_preview(self);
		gtk_widget_grab_focus(view);
		popup_menu(self, view, x, y);
		return;
	}
	if (button != GDK_BUTTON_PRIMARY)
		return;
	if (mods & GDK_SHIFT_MASK) {
		extend_selection(self, r);
		gtk_widget_grab_focus(GTK_WIDGET(self->view));
		return;
	}
	if (n_press >= 2) {
		cancel_preview(self);
		act(self, view, ACT_OPEN);
		return;
	}
	select_link(self, r);
	gtk_widget_grab_focus(view);
	cancel_preview(self);
	// without Sushi a click only selects (docs/ui.md §11): opening takes a double click
	if (!beresta_attachments_can_preview() || beresta_attachment_view_get_state(BERESTA_ATTACHMENT_VIEW(view)) != BERESTA_ATTACHMENT_READY)
		return;
	int interval = 400;
	g_object_get(gtk_widget_get_settings(view), "gtk-double-click-time", &interval, NULL);
	g_set_weak_pointer(&self->preview_view, view);
	self->preview_source = g_timeout_add((guint)MIN(interval, PREVIEW_DELAY), preview_later, self);
}

static gboolean on_key_pressed(GtkEventControllerKey *controller, guint keyval, guint keycode, GdkModifierType state, gpointer data) {
	GtkWidget *view					 = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller));
	BerestaAttachmentPresenter *self = data;
	Ref *r							 = ref_of_view(self, view);
	if (!r)
		return FALSE;
	GdkModifierType mods = state & gtk_accelerator_get_default_mod_mask();
	switch (keyval) {
	case GDK_KEY_space:
		if (mods)
			break;
		cancel_preview(self);
		act(self, view, beresta_attachments_can_preview() ? ACT_TOGGLE_PREVIEW : ACT_OPEN);
		return TRUE;
	case GDK_KEY_Return:
	case GDK_KEY_KP_Enter:
	case GDK_KEY_ISO_Enter:
		if (mods)
			break;
		act(self, view, ACT_OPEN);
		return TRUE;
	case GDK_KEY_Escape: {
		GtkTextIter e;
		iter_at(self, &e, r->end);
		gtk_text_buffer_place_cursor(self->buffer, &e);
		gtk_widget_grab_focus(GTK_WIDGET(self->view));
		return TRUE;
	}
	case GDK_KEY_Menu:
		popup_menu(self, view, gtk_widget_get_width(view) / 2.0, gtk_widget_get_height(view) / 2.0);
		return TRUE;
	case GDK_KEY_F10:
		if (mods != GDK_SHIFT_MASK)
			break;
		popup_menu(self, view, gtk_widget_get_width(view) / 2.0, gtk_widget_get_height(view) / 2.0);
		return TRUE;
	case GDK_KEY_c:
	case GDK_KEY_C:
	case GDK_KEY_Insert:
		if (mods != GDK_CONTROL_MASK)
			break;
		act(self, view, ACT_COPY);
		return TRUE;
	default:
		break;
	}
	GdkEvent *event = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(controller));
	if (event && gdk_key_event_is_modifier(event))
		return FALSE;
	// any other key acts on the link as on a selected character: the text view takes it
	select_link(self, r);
	gtk_widget_grab_focus(GTK_WIDGET(self->view));
	return gtk_event_controller_key_forward(controller, GTK_WIDGET(self->view));
}

static GtkWidget *make_view(BerestaAttachmentPresenter *self, gboolean image) {
	GtkWidget *view = beresta_attachment_view_new(image);
	g_object_set_data(G_OBJECT(view), "beresta-presenter", self);
	// the menu's actions, before the menu (a child) exists
	GSimpleActionGroup *group = g_simple_action_group_new();
	for (gsize i = 0; i < G_N_ELEMENTS(action_names); i++) {
		GSimpleAction *action = g_simple_action_new(action_names[i], NULL);
		g_signal_connect(action, "activate", G_CALLBACK(action_activated), view);
		g_action_map_add_action(G_ACTION_MAP(group), G_ACTION(action));
		g_object_unref(action);
	}
	gtk_widget_insert_action_group(view, "attachment", G_ACTION_GROUP(group));
	g_object_set_data_full(G_OBJECT(view), "beresta-actions", group, g_object_unref);
	GtkGesture *click = gtk_gesture_click_new();
	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
	g_signal_connect(click, "pressed", G_CALLBACK(on_pressed), self);
	gtk_widget_add_controller(view, GTK_EVENT_CONTROLLER(click));
	GtkEventController *keys = gtk_event_controller_key_new();
	g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), self);
	gtk_widget_add_controller(view, keys);
	gtk_widget_set_parent(view, self->layer);
	return view;
}


/* ==== the room: tags ==== */

static gboolean is_own_tag(BerestaAttachmentPresenter *self, GtkTextTag *tag) {
	if (tag == self->hidden || tag == self->guard)
		return TRUE;
	g_autofree char *name = NULL;
	g_object_get(tag, "name", &name, NULL);
	return name && g_str_has_prefix(name, BOX_TAG_PREFIX);
}

/* 1 pt, transparent, no decoration: what the editor's styles might add is overridden (a
 * background would fill the whole room). Not quite transparent: to Pango an alpha of 0 means
 * "none set", and GTK then draws the colour opaque. */
// breaks allowed: Pango takes them away inside a run that forbids them, and "![" is one run
static void set_tiny(GtkTextTag *tag) {
	const GdkRGBA clear = {0, 0, 0, 2.0 / 65535};
	g_object_set(tag, "size", PANGO_SCALE, "scale", 1.0, "foreground-rgba", &clear, "background-rgba", &clear, "underline",
			PANGO_UNDERLINE_NONE, "strikethrough", FALSE, "allow-breaks", TRUE, "letter-spacing", 0, "rise", 0, "invisible", FALSE, NULL);
}

static void make_tags(BerestaAttachmentPresenter *self) {
	GtkTextTagTable *table = gtk_text_buffer_get_tag_table(self->buffer);
	self->hidden		   = gtk_text_tag_table_lookup(table, HIDDEN_TAG);
	if (!self->hidden)
		self->hidden = gtk_text_buffer_create_tag(self->buffer, HIDDEN_TAG, "invisible", TRUE, NULL);
	self->guard = gtk_text_tag_table_lookup(table, GUARD_TAG);
	if (!self->guard) {
		self->guard = gtk_text_buffer_create_tag(self->buffer, GUARD_TAG, NULL);
		set_tiny(self->guard);
	}
}

static GtkTextTag *box_tag(BerestaAttachmentPresenter *self, int width, int height) {
	g_autofree char *name = g_strdup_printf(BOX_TAG_PREFIX "%dx%d", width, height);
	GtkTextTag *tag		  = g_hash_table_lookup(self->boxes, name);
	if (tag)
		return tag;
	tag = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(self->buffer), name);
	if (!tag) {
		tag = gtk_text_buffer_create_tag(self->buffer, name, NULL);
		set_tiny(tag);
		g_object_set(tag, "letter-spacing", (width + 2 * MARGIN) * PANGO_SCALE, "rise", (height + GAP_ABOVE) * PANGO_SCALE, NULL);
	}
	g_hash_table_insert(self->boxes, g_steal_pointer(&name), g_object_ref(tag));
	return tag;
}

static void untag_range(BerestaAttachmentPresenter *self, int start, int end) {
	int len = gtk_text_buffer_get_char_count(self->buffer);
	start	= CLAMP(start, 0, len);
	end		= CLAMP(end, start, len);
	if (start == end)
		return;
	GtkTextIter s, e;
	iter_at(self, &s, start);
	iter_at(self, &e, end);
	gtk_text_buffer_remove_tag(self->buffer, self->hidden, &s, &e);
	gtk_text_buffer_remove_tag(self->buffer, self->guard, &s, &e);
	GHashTableIter it;
	gpointer tag;
	g_hash_table_iter_init(&it, self->boxes);
	while (g_hash_table_iter_next(&it, NULL, &tag))
		gtk_text_buffer_remove_tag(self->buffer, tag, &s, &e);
}

static void flush_untag(BerestaAttachmentPresenter *self) {
	if (!self->buffer)
		return;
	for (guint i = 0; i < self->untag->len; i++) {
		Range *rg = &g_array_index(self->untag, Range, i);
		untag_range(self, rg->start, rg->end);
	}
	g_array_set_size(self->untag, 0);
}

static gboolean has_tag_at(BerestaAttachmentPresenter *self, int offset, GtkTextTag *tag) {
	GtkTextIter it;
	iter_at(self, &it, offset);
	return tag && gtk_text_iter_has_tag(&it, tag);
}

static void tag_one(BerestaAttachmentPresenter *self, GtkTextTag *tag, int start, int end) {
	GtkTextIter s, e;
	iter_at(self, &s, start);
	iter_at(self, &e, end);
	gtk_text_buffer_apply_tag(self->buffer, tag, &s, &e);
}

// the guards at the start: "![" of an image (see the top), "[" of a file
static int head_of(Ref *r) { return r->image && r->end - r->start >= 5 ? 2 : 1; }

// the guards and the hidden middle; the spacer's tag comes with the box's size
static void tag_ref(BerestaAttachmentPresenter *self, Ref *r) {
	const int head = head_of(r);
	if (has_tag_at(self, r->start, self->guard) && has_tag_at(self, r->start + head - 1, self->guard) &&
			has_tag_at(self, r->end - 1, self->guard) &&
			(r->end - r->start <= head + 2 ||
					(has_tag_at(self, r->start + head, self->hidden) && has_tag_at(self, r->end - 3, self->hidden))) &&
			(!r->box || has_tag_at(self, r->end - 2, r->box)))
		return;
	untag_range(self, r->start, r->end);
	tag_one(self, self->guard, r->start, r->start + head);
	tag_one(self, self->guard, r->end - 1, r->end);
	if (r->end - r->start > head + 2)
		tag_one(self, self->hidden, r->start + head, r->end - 2);
	if (r->box)
		tag_one(self, r->box, r->end - 2, r->end - 1);
}

// the editor may make tags after these: they must win over its styles
static void raise_tags(BerestaAttachmentPresenter *self) {
	GtkTextTagTable *table = gtk_text_buffer_get_tag_table(self->buffer);
	int size = gtk_text_tag_table_get_size(table), own = 2 + (int)g_hash_table_size(self->boxes);
	int lowest = MIN(gtk_text_tag_get_priority(self->hidden), gtk_text_tag_get_priority(self->guard));
	GHashTableIter it;
	gpointer tag;
	g_hash_table_iter_init(&it, self->boxes);
	while (g_hash_table_iter_next(&it, NULL, &tag))
		lowest = MIN(lowest, gtk_text_tag_get_priority(tag));
	if (lowest >= size - own)
		return;
	gtk_text_tag_set_priority(self->hidden, size - 1);
	gtk_text_tag_set_priority(self->guard, size - 1);
	g_hash_table_iter_init(&it, self->boxes);
	while (g_hash_table_iter_next(&it, NULL, &tag))
		gtk_text_tag_set_priority(tag, size - 1);
}

// box tags no link uses any more leave the table
static void prune_boxes(BerestaAttachmentPresenter *self) {
	GHashTableIter it;
	gpointer tag;
	g_hash_table_iter_init(&it, self->boxes);
	while (g_hash_table_iter_next(&it, NULL, &tag)) {
		gboolean used = FALSE;
		for (guint i = 0; i < self->refs->len && !used; i++)
			used = ((Ref *)self->refs->pdata[i])->box == tag;
		if (used)
			continue;
		gtk_text_tag_table_remove(gtk_text_buffer_get_tag_table(self->buffer), tag);
		g_hash_table_iter_remove(&it);
	}
}


/* ==== the room: sizes ==== */

/* Where things are: the caret's place before a character (x, and the top and height of the run
 * it stands in). gtk_text_view_get_iter_location() is not used: GTK 4.18 looks the character up
 * by its byte in the line, invisible ones counted, so after hidden text it points elsewhere. */
static GdkRectangle location(BerestaAttachmentPresenter *self, int offset) {
	GtkTextIter it;
	GdkRectangle rect;
	iter_at(self, &it, offset);
	gtk_text_view_get_cursor_locations(self->view, &it, &rect, NULL);
	return rect;
}

// where the character at offset ends, on its own line (also when the next one wrapped)
static int right_of(BerestaAttachmentPresenter *self, int offset) {
	GtkTextIter it;
	iter_at(self, &it, offset);
	if (gtk_text_iter_get_line_index(&it) == gtk_text_iter_get_visible_line_index(&it)) {
		GdkRectangle rect;
		gtk_text_view_get_iter_location(self->view, &it, &rect);
		return rect.x + rect.width;
	}
	// hidden text before it: the next character's place if on the same line (else no width)
	GdkRectangle at = location(self, offset), next = location(self, offset + 1);
	return next.y == at.y && next.x > at.x ? next.x : at.x;
}

// the width a box at r may take: the rest of the line after text (if not too little), else
// a whole line
static int available_width(BerestaAttachmentPresenter *self, Ref *r) {
	GdkRectangle visible;
	gtk_text_view_get_visible_rect(self->view, &visible);
	if (visible.width < 50)
		return FALLBACK_WIDTH;
	// the layout is a pixel narrower than the window (room for the caret)
	int right = visible.width - 1 - gtk_text_view_get_right_margin(self->view) - 2 * MARGIN - SAFETY;
	GtkTextIter s;
	iter_at(self, &s, r->start);
	if (gtk_text_iter_starts_line(&s))
		return MAX(right - location(self, r->start).x, MIN_IMAGE_WIDTH);
	GtkTextIter line = s;
	if (!gtk_text_view_starts_display_line(self->view, &line))
		gtk_text_view_backward_display_line_start(self->view, &line);
	int whole = MAX(right - location(self, gtk_text_iter_get_offset(&line)).x, MIN_IMAGE_WIDTH);
	// after text: where the previous character ends, also when the box went to the next line
	int rest = right - right_of(self, r->start - 1);
	return rest >= (r->image ? MIN_IMAGE_WIDTH : MIN_CHIP_WIDTH) ? MIN(rest, whole) : whole;
}

static void box_size(BerestaAttachmentPresenter *self, Ref *r, int avail, int *width, int *height) {
	if (!r->image) {
		*width	= MAX(MIN(CHIP_WIDTH, avail), MIN_IMAGE_WIDTH);
		*height = CHIP_HEIGHT;
		return;
	}
	Info *info = info_for(self, r->id);
	double w = 0, h = 0;
	if (info->a && info->a->width && info->a->height) {
		w = info->a->width;
		h = info->a->height;
	} else if (info->width && info->height) {
		w = info->width;
		h = info->height;
	} else if (info->thumb) {
		w = gdk_texture_get_width(info->thumb);
		h = gdk_texture_get_height(info->thumb);
	}
	if (w <= 0 || h <= 0) {
		*width	= MAX(MIN(PLACEHOLDER_WIDTH, avail), MIN_IMAGE_WIDTH);
		*height = PLACEHOLDER_HEIGHT;
		return;
	}
	// pixels as points, smaller to fit the line and at most 640 high
	double scale = MIN(1.0, MIN(avail / w, MAX_IMAGE_HEIGHT / h));
	*width		 = MAX((int)floor(w * scale), MIN_IMAGE_WIDTH);
	*height		 = MAX((int)floor(h * scale), 1);
}

// TRUE if a box changed: the place of those after it on the line depends on it
static gboolean size_pass(BerestaAttachmentPresenter *self) {
	gboolean changed = FALSE;
	for (guint i = 0; i < self->refs->len; i++) {
		Ref *r = self->refs->pdata[i];
		int w, h;
		box_size(self, r, available_width(self, r), &w, &h);
		if (r->box && r->width == w && r->height == h)
			continue;
		GtkTextTag *tag = box_tag(self, w, h);
		if (r->box && r->box != tag) {
			GtkTextIter s, e;
			iter_at(self, &s, r->end - 2);
			iter_at(self, &e, r->end - 1);
			gtk_text_buffer_remove_tag(self->buffer, r->box, &s, &e);
		}
		r->box	  = tag;
		r->width  = w;
		r->height = h;
		tag_one(self, tag, r->end - 2, r->end - 1);
		changed = TRUE;
	}
	return changed;
}

static void apply_sizes(BerestaAttachmentPresenter *self) {
	if (!self->buffer)
		return;
	for (int pass = 0; pass < SIZE_PASSES && size_pass(self); pass++)
		;
	prune_boxes(self);
	for (guint i = 0; i < self->refs->len; i++) {
		Ref *r = self->refs->pdata[i];
		maybe_load_full(self, r, info_for(self, r->id));
	}
	queue_place(self);
}


/* ==== placing the boxes ==== */

static void place(BerestaAttachmentPresenter *self) {
	if (!self->buffer)
		return;
	for (guint i = 0; i < self->refs->len; i++) {
		Ref *r = self->refs->pdata[i];
		if (!r->box) {
			gtk_widget_set_child_visible(r->view, FALSE);
			r->placed = FALSE;
			continue;
		}
		// the room: from the spacer to the closing guard; the spacer's run is raised by the box's
		// height and the gap, so the box stands on the baseline
		GdkRectangle sp = location(self, r->end - 2), guard = location(self, r->end - 1);
		int room  = guard.y == sp.y || guard.x > sp.x ? guard.x - sp.x : r->width + 2 * MARGIN;
		r->rect	  = (GdkRectangle){sp.x + (room - r->width) / 2, sp.y + sp.height + GAP_ABOVE, r->width, r->height};
		r->placed = TRUE;
		gtk_widget_set_child_visible(r->view, TRUE);
		gtk_widget_size_allocate(r->view, &r->rect, -1);
	}
	// not here: the caret may hide the text view's own, and that changes its layout in the middle
	// of the frame (which it then validates while it draws, see queue_place())
	queue_caret(self);
}


/* ==== the selection and the caret ==== */

static void update_selection(BerestaAttachmentPresenter *self) {
	if (!self->buffer)
		return;
	GtkTextIter a, b;
	gboolean any = gtk_text_buffer_get_selection_bounds(self->buffer, &a, &b);
	int sa = gtk_text_iter_get_offset(&a), sb = gtk_text_iter_get_offset(&b);
	for (guint i = 0; i < self->refs->len; i++) {
		Ref *r = self->refs->pdata[i];
		beresta_attachment_view_set_selected(BERESTA_ATTACHMENT_VIEW(r->view), any && sa < r->end && r->start < sb);
	}
}

/* The text view's own caret, hidden by its colour: never by cursor-visible, with which GTK's
 * arrow keys scroll the view instead of moving the caret (gtk_text_view_move_cursor()), and
 * which is the editor's (FALSE in the trash). */
static void hide_text_caret(BerestaAttachmentPresenter *self, gboolean hide) {
	if (self->hid_cursor == hide)
		return;
	self->hid_cursor = hide;
	if (!hide) {
		gtk_widget_remove_css_class(GTK_WIDGET(self->view), HIDE_CARET_CLASS);
		return;
	}
	GdkDisplay *display = gtk_widget_get_display(GTK_WIDGET(self->view));
	if (!g_object_get_data(G_OBJECT(display), HIDE_CARET_CLASS)) {
		GtkCssProvider *css = gtk_css_provider_new();
		gtk_css_provider_load_from_string(css,
				"textview." HIDE_CARET_CLASS " { caret-color: transparent; -gtk-secondary-caret-color: transparent; }");
		gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
		g_object_set_data_full(G_OBJECT(display), HIDE_CARET_CLASS, css, g_object_unref);
	}
	gtk_widget_add_css_class(GTK_WIDGET(self->view), HIDE_CARET_CLASS);
}

static void show_caret(BerestaAttachmentPresenter *self) {
	if (self->caret_view)
		beresta_attachment_view_set_caret(BERESTA_ATTACHMENT_VIEW(self->caret_view), self->caret_side, self->caret_on, self->caret_gap);
}

static void blink_settings(BerestaAttachmentPresenter *self, gboolean *enabled, int *time, int *timeout) {
	*enabled = TRUE;
	*time	 = 1200;
	*timeout = 10;
	g_object_get(gtk_widget_get_settings(GTK_WIDGET(self->view)), "gtk-cursor-blink", enabled, "gtk-cursor-blink-time", time,
			"gtk-cursor-blink-timeout", timeout, NULL);
}

static gboolean blink(gpointer data) {
	BerestaAttachmentPresenter *self = data;
	self->blink_source				 = 0;
	if (!self->caret_view)
		return G_SOURCE_REMOVE;
	gboolean enabled;
	int time, timeout;
	blink_settings(self, &enabled, &time, &timeout);
	// as the text view's: on two thirds of the time, off one, steady after the timeout
	if (!enabled || time <= 0 || g_get_monotonic_time() - self->blink_since > (gint64)timeout * G_USEC_PER_SEC) {
		self->caret_on = TRUE;
		show_caret(self);
		return G_SOURCE_REMOVE;
	}
	self->caret_on = !self->caret_on;
	show_caret(self);
	self->blink_source = g_timeout_add((guint)(self->caret_on ? time * 2 / 3 : time / 3), blink, self);
	return G_SOURCE_REMOVE;
}

static void restart_blink(BerestaAttachmentPresenter *self) {
	g_clear_handle_id(&self->blink_source, g_source_remove);
	self->caret_on	  = TRUE;
	self->blink_since = g_get_monotonic_time();
	show_caret(self);
	gboolean enabled;
	int time, timeout;
	blink_settings(self, &enabled, &time, &timeout);
	if (enabled && time > 0)
		self->blink_source = g_timeout_add((guint)(time * 2 / 3), blink, self);
}

// the text's caret beside a box is as tall as its 1 pt guard: the box draws one as tall as itself
static void update_caret(BerestaAttachmentPresenter *self) {
	GtkWidget *target			= NULL;
	BerestaAttachmentCaret side = BERESTA_ATTACHMENT_CARET_NONE;
	int gap = 0, offset = -1;
	gboolean shown = gtk_text_view_get_cursor_visible(self->view);
	if (self->buffer && self->refs->len && shown && gtk_text_view_get_editable(self->view) &&
			gtk_widget_has_focus(GTK_WIDGET(self->view)) && !gtk_text_buffer_get_has_selection(self->buffer)) {
		GtkTextIter ins;
		gtk_text_buffer_get_iter_at_mark(self->buffer, &ins, gtk_text_buffer_get_insert(self->buffer));
		offset			= gtk_text_iter_get_offset(&ins);
		GdkRectangle at = location(self, offset);
		// before a link rather than after the one before it
		for (guint i = 0; i < self->refs->len && !target; i++) {
			Ref *r = self->refs->pdata[i];
			if (r->placed && r->start == offset) {
				target = r->view;
				side   = BERESTA_ATTACHMENT_CARET_BEFORE;
				gap	   = r->rect.x - at.x;
			}
		}
		for (guint i = 0; i < self->refs->len && !target; i++) {
			Ref *r = self->refs->pdata[i];
			// after the link but on the next line (wrapped): the text's own caret is right there
			if (!r->placed || r->end != offset || at.y >= r->rect.y + r->rect.height || at.y + at.height <= r->rect.y)
				continue;
			target = r->view;
			side   = BERESTA_ATTACHMENT_CARET_AFTER;
			gap	   = at.x - (r->rect.x + r->rect.width);
		}
	}
	if (self->caret_view && self->caret_view != target)
		beresta_attachment_view_set_caret(BERESTA_ATTACHMENT_VIEW(self->caret_view), BERESTA_ATTACHMENT_CARET_NONE, FALSE, 0);
	if (!target) {
		g_clear_weak_pointer(&self->caret_view);
		g_clear_handle_id(&self->blink_source, g_source_remove);
		hide_text_caret(self, FALSE);
		return;
	}
	gboolean moved = target != self->caret_view || side != self->caret_side || offset != self->caret_offset;
	g_set_weak_pointer(&self->caret_view, target);
	self->caret_side   = side;
	self->caret_gap	   = gap;
	self->caret_offset = offset;
	hide_text_caret(self, TRUE);
	if (moved)
		restart_blink(self);
	else
		show_caret(self);
}


/* ==== following the buffer ==== */

static void remove_ref(BerestaAttachmentPresenter *self, guint i) {
	Ref *r = g_ptr_array_steal_index(self->refs, i);
	if (r->view == self->caret_view)
		g_clear_weak_pointer(&self->caret_view);
	ref_free(r);
}

static void add_untag(BerestaAttachmentPresenter *self, int start, int end) {
	Range rg = {start, end};
	if (start < end)
		g_array_append_val(self->untag, rg);
}

/* Edits come before the buffer changes (these handlers run before the default one); tags are
 * not touched here (the iterators of the emission would break): a link an edit cuts into stops
 * being one at once, its tags go in the next settle. */
static void on_insert_text(GtkTextBuffer *buffer, GtkTextIter *at, char *text, int len, gpointer data) {
	BerestaAttachmentPresenter *self = data;
	int pos = gtk_text_iter_get_offset(at), n = (int)g_utf8_strlen(text, len);
	if (n <= 0)
		return;
	gboolean edge = FALSE;
	for (guint i = 0; i < self->refs->len;) {
		Ref *r = self->refs->pdata[i];
		edge |= pos == r->start || pos == r->end;
		if (pos <= r->start) {
			r->start += n;
			r->end += n;
		} else if (pos < r->end) {
			// typed inside: the new text takes the tags around it
			add_untag(self, r->start, r->end + n);
			remove_ref(self, i);
			continue;
		}
		i++;
	}
	for (guint i = 0; i < self->untag->len; i++) {
		Range *rg = &g_array_index(self->untag, Range, i);
		if (pos <= rg->start) {
			rg->start += n;
			rg->end += n;
		} else if (pos < rg->end)
			rg->end += n;
	}
	// typed between two links: the guards of both are one range of the tag, which GTK extends
	// over the new text (1 pt, transparent); it is text, never theirs
	if (edge)
		add_untag(self, pos, pos + n);
}

static int shift_deleted(int x, int a, int b) { return x <= a ? x : x >= b ? x - (b - a) : a; }

static void on_delete_range(GtkTextBuffer *buffer, GtkTextIter *start, GtkTextIter *end, gpointer data) {
	BerestaAttachmentPresenter *self = data;
	int a = gtk_text_iter_get_offset(start), b = gtk_text_iter_get_offset(end);
	if (a > b) {
		int t = a;
		a	  = b;
		b	  = t;
	}
	if (a == b)
		return;
	for (guint i = 0; i < self->refs->len;) {
		Ref *r = self->refs->pdata[i];
		if (b <= r->start) {
			r->start -= b - a;
			r->end -= b - a;
		} else if (a < r->end) {
			// a part deleted: the rest shows as text
			if (a > r->start || b < r->end)
				add_untag(self, shift_deleted(r->start, a, b), shift_deleted(r->end, a, b));
			remove_ref(self, i);
			continue;
		}
		i++;
	}
	for (guint i = 0; i < self->untag->len;) {
		Range *rg = &g_array_index(self->untag, Range, i);
		rg->start = shift_deleted(rg->start, a, b);
		rg->end	  = shift_deleted(rg->end, a, b);
		if (rg->start >= rg->end) {
			g_array_remove_index(self->untag, i);
			continue;
		}
		i++;
	}
}

static gboolean place_later(gpointer data) {
	BerestaAttachmentPresenter *self = data;
	self->place_source				 = 0;
	gtk_widget_queue_allocate(self->layer);
	return G_SOURCE_REMOVE;
}

/* The boxes' places again, on the next turn of the main loop (still before the next frame):
 * never from inside a frame. GTK validates the text view's lines while it draws it (the first
 * validation, gtk_text_view_paint()) and sets its adjustments there; the layer flagged then for
 * an allocation is skipped by that drawing ("without a current allocation") and, its draw already
 * queued, never drawn again: the boxes vanish, their room stays. */
static void queue_place(BerestaAttachmentPresenter *self) {
	if (!self->place_source)
		self->place_source = g_idle_add_full(G_PRIORITY_HIGH_IDLE + 10, place_later, self, NULL);
}

static gboolean caret_later(gpointer data) {
	BerestaAttachmentPresenter *self = data;
	self->caret_source				 = 0;
	update_caret(self);
	return G_SOURCE_REMOVE;
}

static void queue_caret(BerestaAttachmentPresenter *self) {
	if (!self->caret_source)
		self->caret_source = g_idle_add_full(G_PRIORITY_HIGH_IDLE + 10, caret_later, self, NULL);
}

static void on_changed(GtkTextBuffer *buffer, gpointer data) {
	BerestaAttachmentPresenter *self = data;
	// the text before a box on its line moved it (or the room left for it)
	queue_place(self);
	schedule_settle(self);
}

static void on_tag_toggled(GtkTextBuffer *buffer, GtkTextTag *tag, GtkTextIter *s, GtkTextIter *e, gpointer data) {
	BerestaAttachmentPresenter *self = data;
	if (is_own_tag(self, tag))
		return;
	queue_place(self);
	schedule_settle(self);
}

static void on_tag_changed(GtkTextTagTable *table, GtkTextTag *tag, gboolean size_changed, gpointer data) {
	BerestaAttachmentPresenter *self = data;
	if (!size_changed || is_own_tag(self, tag))
		return;
	queue_place(self);
	schedule_settle(self);
}

static void on_mark_set(GtkTextBuffer *buffer, GtkTextIter *at, GtkTextMark *mark, gpointer data) {
	BerestaAttachmentPresenter *self = data;
	if (mark != gtk_text_buffer_get_insert(buffer) && mark != gtk_text_buffer_get_selection_bound(buffer))
		return;
	update_selection(self);
	update_caret(self);
}

static void on_has_selection(GObject *obj, GParamSpec *pspec, gpointer data) {
	BerestaAttachmentPresenter *self = data;
	update_selection(self);
	update_caret(self);
}

static gboolean settle(gpointer data) {
	BerestaAttachmentPresenter *self = data;
	self->settle_source				 = 0;
	flush_untag(self);
	apply_sizes(self);
	update_selection(self);
	update_caret(self);
	return G_SOURCE_REMOVE;
}

// before the frame is drawn
static void schedule_settle(BerestaAttachmentPresenter *self) {
	if (!self->settle_source)
		self->settle_source = g_idle_add_full(G_PRIORITY_HIGH_IDLE + 10, settle, self, NULL);
}

static void on_adjustment_changed(GtkAdjustment *adj, gpointer data) {
	// the layout's height changed: lines moved (this comes while the text view draws, too)
	queue_place(data);
}

static void on_page_size(GObject *obj, GParamSpec *pspec, gpointer data) {
	// the width: the boxes fit the line again
	schedule_settle(data);
}

static void watch_adjustments(BerestaAttachmentPresenter *self) {
	GtkAdjustment *h = gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(self->view));
	GtkAdjustment *v = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(self->view));
	if (h != self->hadj) {
		if (self->hadj)
			g_signal_handler_disconnect(self->hadj, self->hadj_handler);
		g_set_object(&self->hadj, h);
		self->hadj_handler = h ? g_signal_connect(h, "notify::page-size", G_CALLBACK(on_page_size), self) : 0;
	}
	if (v != self->vadj) {
		if (self->vadj)
			g_signal_handler_disconnect(self->vadj, self->vadj_handler);
		g_set_object(&self->vadj, v);
		self->vadj_handler = v ? g_signal_connect(v, "changed", G_CALLBACK(on_adjustment_changed), self) : 0;
	}
}

static void unwatch_adjustments(BerestaAttachmentPresenter *self) {
	if (self->hadj)
		g_signal_handler_disconnect(self->hadj, self->hadj_handler);
	if (self->vadj)
		g_signal_handler_disconnect(self->vadj, self->vadj_handler);
	g_clear_object(&self->hadj);
	g_clear_object(&self->vadj);
}

static void unbind_buffer(BerestaAttachmentPresenter *self) {
	if (!self->buffer)
		return;
	for (gsize i = 0; i < G_N_ELEMENTS(self->buffer_handlers); i++)
		g_clear_signal_handler(&self->buffer_handlers[i], self->buffer);
	GtkTextTagTable *table = gtk_text_buffer_get_tag_table(self->buffer);
	g_clear_signal_handler(&self->table_handler, table);
	while (self->refs->len)
		remove_ref(self, self->refs->len - 1);
	g_array_set_size(self->untag, 0);
	// a buffer shown again later gets them from the next update
	gtk_text_tag_table_remove(table, self->hidden);
	gtk_text_tag_table_remove(table, self->guard);
	GHashTableIter it;
	gpointer name, tag;
	g_hash_table_iter_init(&it, self->boxes);
	while (g_hash_table_iter_next(&it, &name, &tag))
		if (gtk_text_tag_table_lookup(table, name) == tag)
			gtk_text_tag_table_remove(table, tag);
	g_hash_table_remove_all(self->boxes);
	self->hidden = self->guard = NULL;
	g_clear_object(&self->buffer);
}

static void bind_buffer(BerestaAttachmentPresenter *self) {
	unbind_buffer(self);
	GtkTextBuffer *buffer = gtk_text_view_get_buffer(self->view);
	if (!buffer)
		return;
	self->buffer = g_object_ref(buffer);
	make_tags(self);
	gulong *h			= self->buffer_handlers;
	h[0]				= g_signal_connect(buffer, "insert-text", G_CALLBACK(on_insert_text), self);
	h[1]				= g_signal_connect(buffer, "delete-range", G_CALLBACK(on_delete_range), self);
	h[2]				= g_signal_connect_after(buffer, "changed", G_CALLBACK(on_changed), self);
	h[3]				= g_signal_connect_after(buffer, "apply-tag", G_CALLBACK(on_tag_toggled), self);
	h[4]				= g_signal_connect_after(buffer, "remove-tag", G_CALLBACK(on_tag_toggled), self);
	h[5]				= g_signal_connect_after(buffer, "mark-set", G_CALLBACK(on_mark_set), self);
	h[6]				= g_signal_connect(buffer, "notify::has-selection", G_CALLBACK(on_has_selection), self);
	self->table_handler = g_signal_connect(gtk_text_buffer_get_tag_table(buffer), "tag-changed", G_CALLBACK(on_tag_changed), self);
}

static void on_view_buffer(GObject *obj, GParamSpec *pspec, gpointer data) { bind_buffer(data); }

static void on_view_adjustment(GObject *obj, GParamSpec *pspec, gpointer data) { watch_adjustments(data); }

static void on_view_focus(GObject *obj, GParamSpec *pspec, gpointer data) { update_caret(data); }

// the editor shows or hides the caret (the trash): the box's goes with it
static void on_cursor_visible(GObject *obj, GParamSpec *pspec, gpointer data) { queue_caret(data); }


/* ==== update ==== */

static gboolean single_line(BerestaAttachmentPresenter *self, int start, int end) {
	GtkTextIter s, e;
	iter_at(self, &s, start);
	iter_at(self, &e, end);
	return gtk_text_iter_get_line(&s) == gtk_text_iter_get_line(&e);
}

void beresta_attachment_presenter_update(BerestaAttachmentPresenter *self, const struct brs_attachment_ref_t *refs, size_t n) {
	g_return_if_fail(BERESTA_IS_ATTACHMENT_PRESENTER(self));
	if (!self->buffer)
		return;
	flush_untag(self);
	int len			 = gtk_text_buffer_get_char_count(self->buffer);
	GPtrArray *old	 = self->refs;
	GPtrArray *fresh = g_ptr_array_new();
	self->refs		 = g_ptr_array_new();
	guint from		 = 0; // both in text order: a match is after the last one
	for (size_t i = 0; refs && i < n; i++) {
		const struct brs_attachment_ref_t *c = &refs[i];
		if (!c->id || c->end > (size_t)len || c->start + 3 > c->end)
			continue;
		int s = (int)c->start, e = (int)c->end;
		if ((self->refs->len && s < ((Ref *)self->refs->pdata[self->refs->len - 1])->end) || !single_line(self, s, e))
			continue;
		Ref *r = NULL;
		for (guint j = from; j < old->len && !r; j++) {
			Ref *o = old->pdata[j];
			if (o && o->start == s && o->end == e && o->image == c->image && !strcmp(o->id, c->id)) {
				r			  = o;
				old->pdata[j] = NULL;
				from		  = j + 1;
			}
		}
		if (!r) {
			r		 = g_new0(Ref, 1);
			r->start = s;
			r->end	 = e;
			r->id	 = g_strdup(c->id);
			r->image = c->image;
			g_ptr_array_add(fresh, r);
		}
		g_ptr_array_add(self->refs, r);
	}
	// links gone show as text again (first: a new link may stand where an old one was)
	for (guint j = 0; j < old->len; j++) {
		Ref *o = old->pdata[j];
		if (!o)
			continue;
		if (o->view == self->caret_view)
			g_clear_weak_pointer(&self->caret_view);
		untag_range(self, o->start, o->end);
		ref_free(o);
	}
	g_ptr_array_free(old, TRUE);
	for (guint i = 0; i < self->refs->len; i++)
		tag_ref(self, self->refs->pdata[i]);
	for (guint i = 0; i < fresh->len; i++) {
		Ref *r	= fresh->pdata[i];
		r->view = make_view(self, r->image);
		configure(self, r);
	}
	g_ptr_array_free(fresh, TRUE);
	apply_sizes(self);
	raise_tags(self);
	update_selection(self);
	update_caret(self);
}

guint beresta_attachment_presenter_get_full_loads(BerestaAttachmentPresenter *self) { return self->full_loads; }

gboolean beresta_attachment_presenter_range_at(BerestaAttachmentPresenter *self, int offset, int *start, int *end) {
	g_return_val_if_fail(BERESTA_IS_ATTACHMENT_PRESENTER(self), FALSE);
	for (guint i = 0; i < self->refs->len; i++) {
		Ref *r = self->refs->pdata[i];
		if (r->start > offset)
			break;
		if (offset < r->end) {
			if (start)
				*start = r->start;
			if (end)
				*end = r->end;
			return TRUE;
		}
	}
	return FALSE;
}

static void on_library_changed(BerestaLibrary *library, const BerestaChanges *changes, gpointer data) {
	BerestaAttachmentPresenter *self = data;
	if (!changes->attachments || !g_hash_table_size(changes->attachments))
		return;
	gboolean any = FALSE;
	GHashTableIter it;
	gpointer id, info;
	g_hash_table_iter_init(&it, self->infos);
	while (g_hash_table_iter_next(&it, &id, &info))
		if (g_hash_table_contains(changes->attachments, id)) {
			info_query(self, info, id);
			any = TRUE;
		}
	if (!any)
		return;
	for (guint i = 0; i < self->refs->len; i++) {
		Ref *r = self->refs->pdata[i];
		if (g_hash_table_contains(changes->attachments, r->id))
			configure(self, r);
	}
	// an image's size may be known now
	schedule_settle(self);
}


/* ==== open, preview, save, copy ==== */

static const char *act_title(Act what) {
	switch (what) {
	case ACT_SAVE:
		return C_("Attachments", "The attachment could not be saved.");
	case ACT_COPY:
		return C_("Attachments", "The attachment could not be copied.");
	default:
		return C_("Attachments", "The attachment could not be opened.");
	}
}

static void act_error(BerestaAttachmentPresenter *self, Act what, const GError *error) {
	show_error(self, act_title(what), error ? error->message : NULL);
}

typedef struct {
	BerestaAttachmentPresenter *self;
	char *path;
} SaveCall;

static void save_call_free(SaveCall *c) {
	g_object_unref(c->self);
	g_free(c->path);
	g_free(c);
}

static void saved(GObject *src, GAsyncResult *res, gpointer data) {
	SaveCall *c				= data;
	g_autoptr(GError) error = NULL;
	if (!g_file_copy_finish(G_FILE(src), res, &error))
		act_error(c->self, ACT_SAVE, error);
	save_call_free(c);
}

static void save_chosen(GObject *src, GAsyncResult *res, gpointer data) {
	SaveCall *c			  = data;
	g_autoptr(GFile) dest = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(src), res, NULL);
	if (!dest) {
		save_call_free(c);
		return;
	}
	g_autoptr(GFile) file = g_file_new_for_path(c->path);
	g_file_copy_async(file, dest, G_FILE_COPY_OVERWRITE, G_PRIORITY_DEFAULT, NULL, NULL, NULL, saved, c);
}

static void launched(GError *error, gpointer data) {
	BerestaAttachmentPresenter *self = data;
	if (error)
		act_error(self, ACT_OPEN, error);
	g_object_unref(self);
}

static void copy_to_clipboard(BerestaAttachmentPresenter *self, GFile *file, const char *link) {
	// the file for other apps, the link for notes: pasted there it shows the same blob again
	GSList files			   = {file, NULL};
	GdkFileList *list		   = gdk_file_list_new_from_list(&files);
	g_autoptr(GBytes) bytes	   = g_bytes_new(link, strlen(link));
	GdkContentProvider *all[2] = {gdk_content_provider_new_typed(GDK_TYPE_FILE_LIST, list),
			gdk_content_provider_new_for_bytes(BERESTA_ATTACHMENT_LINK_MIME, bytes)};
	g_boxed_free(GDK_TYPE_FILE_LIST, list);
	g_autoptr(GdkContentProvider) provider = gdk_content_provider_new_union(all, 2);
	gdk_clipboard_set_content(gtk_widget_get_clipboard(GTK_WIDGET(self->view)), provider);
	beresta_attachments_keep_copy(file);
}

typedef struct {
	BerestaAttachmentPresenter *self;
	guint generation;
	GtkWidget *view;
	Act what;
	char *link;
} CopyCall;

static void copied(GObject *src, GAsyncResult *res, gpointer data) {
	CopyCall *c						 = data;
	BerestaAttachmentPresenter *self = c->self;
	g_autoptr(GError) error			 = NULL;
	g_autoptr(GFile) copy			 = beresta_attachment_named_copy_finish(res, &error);
	beresta_attachment_view_set_busy(BERESTA_ATTACHMENT_VIEW(c->view), FALSE);
	// another note is shown by now (or none): what was asked for the last one is dropped. But a
	// copy to the clipboard: one copies in a note to paste in the next
	gboolean wanted = self->library && (c->what == ACT_COPY || c->generation == self->generation);
	if (wanted && !copy)
		act_error(self, c->what, error);
	else if (wanted)
		switch (c->what) {
		case ACT_PREVIEW:
		case ACT_TOGGLE_PREVIEW:
			beresta_attachment_preview(window_of(self), copy, c->what == ACT_TOGGLE_PREVIEW);
			break;
		case ACT_OPEN:
			beresta_attachment_launch(window_of(self), copy, launched, g_object_ref(self));
			break;
		case ACT_COPY:
			copy_to_clipboard(self, copy, c->link);
			break;
		default:
			break;
		}
	g_object_unref(c->self);
	g_object_unref(c->view);
	g_free(c->link);
	g_free(c);
}

static void cancel_copies(BerestaAttachmentPresenter *self) {
	if (self->copying)
		g_cancellable_cancel(self->copying);
	g_clear_object(&self->copying);
}

// view: the attachment's box; its spinner, if it shows one, goes when the file is there
static void with_file(BerestaAttachmentPresenter *self, GtkWidget *view, Act what, const BerestaAttachment *a, const char *path,
		const char *link) {
	if (what == ACT_SAVE) {
		beresta_attachment_view_set_busy(BERESTA_ATTACHMENT_VIEW(view), FALSE);
		g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
		gtk_file_dialog_set_initial_name(dialog, a->name);
		gtk_file_dialog_set_modal(dialog, TRUE);
		SaveCall *c = g_new0(SaveCall, 1);
		c->self		= g_object_ref(self);
		c->path		= g_strdup(path);
		gtk_file_dialog_save(dialog, window_of(self), NULL, save_chosen, c);
		return;
	}
	// other apps get a copy named as the attachment (the cache's file has the blob's name), made
	// off the main loop: where files cannot share their blocks a large one takes seconds. The
	// action follows it
	CopyCall *c	  = g_new0(CopyCall, 1);
	c->self		  = g_object_ref(self);
	c->generation = self->generation;
	c->view		  = g_object_ref(view);
	c->what		  = what;
	c->link		  = g_strdup(link);
	// as for the decryption: a small file is there before a spinner would show
	if (a->size >= LARGE_FILE)
		beresta_attachment_view_set_busy(BERESTA_ATTACHMENT_VIEW(view), TRUE);
	if (!self->copying)
		self->copying = g_cancellable_new();
	beresta_attachment_named_copy_async(path, a->id, a->name, what == ACT_COPY ? NULL : self->copying, copied, c);
}

static void decrypt(BerestaAttachmentPresenter *self, GtkWidget *view, Act what, const BerestaAttachment *a, const char *link) {
	g_autoptr(GError) error = NULL;
	g_autofree char *path	= beresta_library_open_attachment(self->library, a->id, &error);
	if (!path) {
		beresta_attachment_view_set_busy(BERESTA_ATTACHMENT_VIEW(view), FALSE);
		act_error(self, what, error);
		return;
	}
	with_file(self, view, what, a, path, link);
	// decrypted now: a sharper picture can be made of it
	refresh_id(self, a->id);
}

typedef struct {
	BerestaAttachmentPresenter *self;
	guint generation;
	GtkWidget *view;
	Act what;
	BerestaAttachment *a;
	char *link;
} Decrypt;

static gboolean decrypt_later(gpointer data) {
	Decrypt *d = data;
	if (d->self->library && d->generation == d->self->generation)
		decrypt(d->self, d->view, d->what, d->a, d->link);
	else
		beresta_attachment_view_set_busy(BERESTA_ATTACHMENT_VIEW(d->view), FALSE);
	g_object_unref(d->self);
	g_object_unref(d->view);
	beresta_attachment_free(d->a);
	g_free(d->link);
	g_free(d);
	return G_SOURCE_REMOVE;
}

static void act(BerestaAttachmentPresenter *self, GtkWidget *view, Act what) {
	Ref *r = ref_of_view(self, view);
	if (!r || beresta_attachment_view_get_busy(BERESTA_ATTACHMENT_VIEW(view)))
		return;
	GtkTextIter s, e;
	iter_at(self, &s, r->start);
	iter_at(self, &e, r->end);
	g_autofree char *link	= gtk_text_buffer_get_slice(self->buffer, &s, &e, TRUE);
	g_autoptr(GError) error = NULL;
	BerestaAttachment *a	= beresta_library_attachment(self->library, r->id, &error);
	if (a && !a->local)
		error = beresta_error_new(BRS_ERR_MISSING);
	if (!a || error) {
		act_error(self, what, error);
		g_clear_pointer(&a, beresta_attachment_free);
		return;
	}
	if (a->cached && a->path && g_file_test(a->path, G_FILE_TEST_IS_REGULAR)) {
		with_file(self, view, what, a, a->path, link);
		beresta_attachment_free(a);
		return;
	}
	if (a->size >= LARGE_FILE) {
		// decrypted on the main loop: the spinner is drawn first
		Decrypt *d	  = g_new0(Decrypt, 1);
		d->self		  = g_object_ref(self);
		d->generation = self->generation;
		d->view		  = g_object_ref(view);
		d->what		  = what;
		d->a		  = a;
		d->link		  = g_steal_pointer(&link);
		beresta_attachment_view_set_busy(BERESTA_ATTACHMENT_VIEW(view), TRUE);
		g_timeout_add(50, decrypt_later, d);
		return;
	}
	decrypt(self, view, what, a, link);
	beresta_attachment_free(a);
}


/* ==== the import queue ==== */

static gboolean pulse(gpointer bar) {
	gtk_progress_bar_pulse(bar);
	return G_SOURCE_CONTINUE;
}

// TRUE if the dialog was not shown before
static gboolean show_progress(BerestaAttachmentPresenter *self, BerestaAttachmentFile *f) {
	g_autofree char *text = g_strdup_printf(C_("Attachments", "Attaching “%s”…"), f->name);
	if (self->progress) {
		adw_alert_dialog_set_heading(ADW_ALERT_DIALOG(self->progress), text);
		return FALSE;
	}
	if (!gtk_widget_get_root(GTK_WIDGET(self->view)))
		return FALSE;
	AdwDialog *dialog = adw_alert_dialog_new(text, NULL);
	GtkWidget *bar	  = gtk_progress_bar_new();
	adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), bar);
	adw_dialog_set_can_close(dialog, FALSE);
	self->progress = g_object_ref(dialog);
	adw_dialog_present(dialog, GTK_WIDGET(self->view));
	self->pulse_source = g_timeout_add(100, pulse, bar);
	return TRUE;
}

static void hide_progress(BerestaAttachmentPresenter *self) {
	g_clear_handle_id(&self->pulse_source, g_source_remove);
	if (!self->progress)
		return;
	adw_dialog_force_close(self->progress);
	g_clear_object(&self->progress);
}

static void remove_queued(BerestaAttachmentPresenter *self) {
	BerestaAttachmentFile *f;
	while ((f = g_queue_pop_head(&self->queue))) {
		beresta_attachment_file_remove_temporary(f);
		beresta_attachment_file_free(f);
	}
}

static void forget_prepared(BerestaAttachmentPresenter *self) {
	self->prepare_serial++;
	self->preparing	   = FALSE;
	self->prepared_for = NULL;
	beresta_image_info_clear(&self->prepared);
}

// the note went away (another one shown, the trash): the rest is not attached
static void abandon_queue(BerestaAttachmentPresenter *self) {
	forget_prepared(self);
	remove_queued(self);
	g_clear_handle_id(&self->queue_source, g_source_remove);
	self->waiting_preedit = FALSE;
	g_ptr_array_set_size(self->failed_names, 0);
	g_clear_error(&self->failure);
	hide_progress(self);
	self->queue_active = FALSE;
	update_inserting(self);
}

static void finish_queue(BerestaAttachmentPresenter *self) {
	hide_progress(self);
	if (self->queue_inserted && self->queue_generation == self->generation && self->editor && self->buffer) {
		size_t pos = 0;
		if (brs_editor_cursor_pos(self->editor, &self->queue_cursor, &pos) >= 0 &&
				pos <= (size_t)gtk_text_buffer_get_char_count(self->buffer)) {
			GtkTextIter it;
			iter_at(self, &it, (int)pos);
			gtk_text_buffer_place_cursor(self->buffer, &it);
			gtk_text_view_scroll_mark_onscreen(self->view, gtk_text_buffer_get_insert(self->buffer));
		}
		beresta_library_note_edited(self->library);
		g_signal_emit(self, signals[SIGNAL_NOTE_CHANGED], 0);
	}
	if (self->failed_names->len) {
		g_autofree char *title = self->failed_names->len == 1 ? g_strdup_printf(C_("Attachments", "“%s” could not be attached."),
																		(char *)self->failed_names->pdata[0])
															  : g_strdup(C_("Attachments", "Some files could not be attached."));
		show_error(self, title, self->failure ? self->failure->message : NULL);
	}
	g_ptr_array_set_size(self->failed_names, 0);
	g_clear_error(&self->failure);
	self->queue_active = FALSE;
	update_inserting(self);
}

static void attach(BerestaAttachmentPresenter *self, BerestaAttachmentFile *f) {
	brs_editor_t *ed = self->editor;
	size_t len = brs_editor_length(ed), pos = len;
	if (brs_editor_cursor_pos(ed, &self->queue_cursor, &pos) < 0)
		pos = len;
	pos = MIN(pos, len);
	// an image's size and thumbnail were worked out off the main loop (prepare())
	BerestaImageInfo image = {0};
	if (self->prepared_for == f && self->prepared_image)
		image = self->prepared;
	gsize thumb_len	  = 0;
	const void *thumb = image.thumbnail ? g_bytes_get_data(image.thumbnail, &thumb_len) : NULL;
	brs_editor_break_undo(ed);
	int rc = brs_editor_attach(ed, pos, f->path, f->name, f->mime, thumb, thumb_len, image.width, image.height);
	self->prepared_for = NULL;
	beresta_image_info_clear(&self->prepared);
	if (rc < 0) {
		g_ptr_array_add(self->failed_names, g_strdup(f->name));
		g_clear_error(&self->failure);
		self->failure = beresta_error_new(rc);
		return;
	}
	brs_editor_break_undo(ed);
	// the link came through the remote-edit callback at pos: the next one goes after it
	brs_editor_cursor_save(ed, pos + (brs_editor_length(ed) - len), &self->queue_cursor);
	self->queue_inserted = TRUE;
	g_signal_emit(self, signals[SIGNAL_NOTE_CHANGED], 0);
}

static void schedule_next(BerestaAttachmentPresenter *self);
static gboolean attach_next(gpointer data);

typedef struct {
	char *path;
	BerestaAttachmentFile *file; // the queue's head: only compared
	guint serial;
	BerestaImageInfo info;
	gboolean image;
} Prepare;

static void prepare_free(gpointer data) {
	Prepare *p = data;
	g_free(p->path);
	beresta_image_info_clear(&p->info);
	g_free(p);
}

static void prepare_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancellable) {
	Prepare *p = data;
	p->image   = beresta_image_info_for_file(p->path, &p->info);
	g_task_return_boolean(task, TRUE);
}

static void prepare_done(GObject *source, GAsyncResult *res, gpointer data) {
	BerestaAttachmentPresenter *self = BERESTA_ATTACHMENT_PRESENTER(source);
	Prepare *p						 = g_task_get_task_data(G_TASK(res));
	if (p->serial != self->prepare_serial)
		return; // the queue was abandoned meanwhile
	self->preparing		 = FALSE;
	self->prepared_for	 = p->file;
	self->prepared		 = p->info;
	self->prepared_image = p->image;
	p->info.thumbnail	 = NULL; // ours now
	if (!self->queue_source)
		self->queue_source = g_idle_add(attach_next, self);
}

// decoding an image and making its thumbnail is not the core's work and takes a while (half a
// second for a photo, more for a large PNG): in a thread, the queue goes on when it is done
static void prepare(BerestaAttachmentPresenter *self, BerestaAttachmentFile *f) {
	Prepare *p			  = g_new0(Prepare, 1);
	p->path				  = g_strdup(f->path);
	p->file				  = f;
	p->serial			  = self->prepare_serial;
	self->preparing		  = TRUE;
	g_autoptr(GTask) task = g_task_new(self, NULL, prepare_done, NULL);
	g_task_set_task_data(task, p, prepare_free);
	g_task_run_in_thread(task, prepare_thread);
}

static gboolean attach_next(gpointer data) {
	BerestaAttachmentPresenter *self = data;
	self->queue_source				 = 0;
	BerestaAttachmentFile *f		 = g_queue_peek_head(&self->queue);
	if (!f) {
		finish_queue(self);
		return G_SOURCE_REMOVE;
	}
	// another note, or this one went read-only (the trash): the rest is not attached
	if (self->queue_generation != self->generation || !can_edit(self)) {
		abandon_queue(self);
		return G_SOURCE_REMOVE;
	}
	// the link would come as a remote edit in the middle of a composition: it waits for its end
	if (self->preedit) {
		self->waiting_preedit = TRUE;
		return G_SOURCE_REMOVE;
	}
	if (self->preparing)
		return G_SOURCE_REMOVE; // its answer comes back here
	if (g_str_has_prefix(f->mime, "image/") && self->prepared_for != f) {
		prepare(self, f);
		return G_SOURCE_REMOVE;
	}
	g_queue_pop_head(&self->queue);
	attach(self, f);
	beresta_attachment_file_remove_temporary(f);
	beresta_attachment_file_free(f);
	schedule_next(self);
	return G_SOURCE_REMOVE;
}

static void schedule_next(BerestaAttachmentPresenter *self) {
	BerestaAttachmentFile *f = g_queue_peek_head(&self->queue);
	if (!f) {
		finish_queue(self);
		return;
	}
	GStatBuf st;
	guint delay = 0;
	// the dialog is drawn before the encryption holds the main loop
	if (g_stat(f->path, &st) == 0 && st.st_size >= LARGE_FILE)
		delay = show_progress(self, f) ? 300 : 50;
	self->queue_source = delay ? g_timeout_add(delay, attach_next, self) : g_idle_add(attach_next, self);
}

// takes the files out of the array
static void enqueue(BerestaAttachmentPresenter *self, GPtrArray *files, size_t pos) {
	if (!files->len || !can_edit(self)) {
		for (guint i = 0; i < files->len; i++)
			beresta_attachment_file_remove_temporary(files->pdata[i]);
		return;
	}
	gboolean running = !g_queue_is_empty(&self->queue) || self->queue_source || self->waiting_preedit || self->preparing;
	while (files->len)
		g_queue_push_tail(&self->queue, g_ptr_array_steal_index(files, 0));
	if (running)
		// still attaching others: these follow them
		return;
	self->queue_generation = self->generation;
	self->queue_inserted   = FALSE;
	g_ptr_array_set_size(self->failed_names, 0);
	g_clear_error(&self->failure);
	if (brs_editor_cursor_save(self->editor, MIN(pos, brs_editor_length(self->editor)), &self->queue_cursor) < 0) {
		abandon_queue(self);
		return;
	}
	self->queue_active = TRUE;
	update_inserting(self);
	schedule_next(self);
}

static void on_preedit(GtkTextView *view, const char *preedit, gpointer data) {
	BerestaAttachmentPresenter *self = data;
	self->preedit					 = preedit && *preedit;
	if (!self->preedit && self->waiting_preedit && !self->queue_source) {
		self->waiting_preedit = FALSE;
		self->queue_source	  = g_idle_add(attach_next, self);
	}
}


/* ==== paste, drop, Attach File… ==== */

static void refuse_folders(BerestaAttachmentPresenter *self) {
	show_error(self, C_("Attachments", "The file could not be attached."), C_("Attachments", "Folders cannot be attached."));
}

// a request whose answer comes later: the place it was made for follows the edits
typedef struct {
	BerestaAttachmentPresenter *self;
	guint generation;
	brs_cursor_t cursor;
	char *name; // of an image read as bytes
} Pending;

static Pending *pending_new(BerestaAttachmentPresenter *self, int offset) {
	Pending *p	  = g_new0(Pending, 1);
	p->self		  = g_object_ref(self);
	p->generation = self->generation;
	if (self->editor)
		brs_editor_cursor_save(self->editor, MIN((size_t)MAX(offset, 0), brs_editor_length(self->editor)), &p->cursor);
	self->requests++;
	update_inserting(self);
	return p;
}

// after its files went into the queue: inserting stays TRUE across
static void pending_free(Pending *p) {
	p->self->requests--;
	update_inserting(p->self);
	g_object_unref(p->self);
	g_free(p->name);
	g_free(p);
}

// the editor is the same one still and can be edited: where to insert
static gboolean pending_pos(Pending *p, size_t *pos) {
	BerestaAttachmentPresenter *self = p->self;
	if (p->generation != self->generation || !can_edit(self))
		return FALSE;
	size_t len = brs_editor_length(self->editor);
	if (brs_editor_cursor_pos(self->editor, &p->cursor, pos) < 0)
		*pos = len;
	*pos = MIN(*pos, len);
	return TRUE;
}

static void insert_files(Pending *p, GPtrArray *files, guint folders) {
	size_t pos;
	if (!pending_pos(p, &pos)) {
		for (guint i = 0; i < files->len; i++)
			beresta_attachment_file_remove_temporary(files->pdata[i]);
		return;
	}
	if (folders)
		refuse_folders(p->self);
	enqueue(p->self, files, pos);
}

static void insert_list(Pending *p, GSList *list) {
	guint folders = 0, remote = 0;
	g_autoptr(GPtrArray) files = beresta_attachment_files_from_list(list, &folders, &remote);
	insert_files(p, files, folders);
}

static void insert_image_bytes(Pending *p, GBytes *bytes, const char *name) {
	g_autoptr(GError) error			   = NULL;
	g_autoptr(BerestaAttachmentFile) f = beresta_attachment_file_from_bytes(bytes, name, &error);
	if (!f) {
		show_error(p->self, C_("Attachments", "The file could not be attached."), error->message);
		return;
	}
	g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func((GDestroyNotify)beresta_attachment_file_free);
	g_ptr_array_add(files, g_steal_pointer(&f));
	insert_files(p, files, 0);
}

// "Image.png": the name a pasted picture gets, translated (docs/ui.md §11)
static char *image_name(const char *ext) { return g_strconcat(C_("Attachments", "Image"), ".", ext, NULL); }

static void insert_texture(Pending *p, GdkTexture *texture) {
	g_autoptr(GBytes) png = gdk_texture_save_to_png_bytes(texture);
	g_autofree char *name = image_name("png");
	if (png)
		insert_image_bytes(p, png, name);
}

static void link_read(GObject *src, GAsyncResult *res, gpointer data) {
	Pending *p						 = data;
	BerestaAttachmentPresenter *self = p->self;
	gboolean ok						 = g_output_stream_splice_finish(G_OUTPUT_STREAM(src), res, NULL) >= 0;
	g_autoptr(GBytes) bytes			 = g_memory_output_stream_steal_as_bytes(G_MEMORY_OUTPUT_STREAM(src));
	gsize len						 = 0;
	const char *text				 = ok ? g_bytes_get_data(bytes, &len) : NULL;
	size_t pos;
	if (text && len && len < G_MAXINT && g_utf8_validate(text, (gssize)len, NULL) && pending_pos(p, &pos)) {
		// a copied attachment: its link again, typed like any text, shows the same file
		GtkTextIter it;
		iter_at(self, &it, (int)MIN(pos, (size_t)gtk_text_buffer_get_char_count(self->buffer)));
		gtk_text_buffer_begin_user_action(self->buffer);
		gtk_text_buffer_insert_interactive(self->buffer, &it, text, (int)len, TRUE);
		gtk_text_buffer_end_user_action(self->buffer);
	}
	pending_free(p);
}

static void image_bytes_read(GObject *src, GAsyncResult *res, gpointer data) {
	Pending *p				= data;
	gboolean ok				= g_output_stream_splice_finish(G_OUTPUT_STREAM(src), res, NULL) >= 0;
	g_autoptr(GBytes) bytes = g_memory_output_stream_steal_as_bytes(G_MEMORY_OUTPUT_STREAM(src));
	if (ok && g_bytes_get_size(bytes))
		insert_image_bytes(p, bytes, p->name);
	pending_free(p);
}

// the whole stream into memory, then done
static void read_stream(GObject *src, GAsyncResult *res, Pending *p, GAsyncReadyCallback done) {
	g_autoptr(GInputStream) stream = gdk_clipboard_read_finish(GDK_CLIPBOARD(src), res, NULL, NULL);
	if (!stream) {
		pending_free(p);
		return;
	}
	g_autoptr(GOutputStream) out = g_memory_output_stream_new_resizable();
	g_output_stream_splice_async(out, stream, G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET, G_PRIORITY_DEFAULT,
			NULL, done, p);
}

static void link_stream(GObject *src, GAsyncResult *res, gpointer data) { read_stream(src, res, data, link_read); }

static void image_stream(GObject *src, GAsyncResult *res, gpointer data) { read_stream(src, res, data, image_bytes_read); }

static void files_read(GObject *src, GAsyncResult *res, gpointer data) {
	Pending *p			= data;
	const GValue *value = gdk_clipboard_read_value_finish(GDK_CLIPBOARD(src), res, NULL);
	if (value && G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST) && g_value_get_boxed(value)) {
		GSList *list = gdk_file_list_get_files(g_value_get_boxed(value));
		insert_list(p, list);
		g_slist_free(list);
	}
	pending_free(p);
}

static void texture_read(GObject *src, GAsyncResult *res, gpointer data) {
	Pending *p					  = data;
	g_autoptr(GdkTexture) texture = gdk_clipboard_read_texture_finish(GDK_CLIPBOARD(src), res, NULL);
	if (texture)
		insert_texture(p, texture);
	pending_free(p);
}

gboolean beresta_attachment_presenter_can_paste(BerestaAttachmentPresenter *self, GdkContentFormats *formats) {
	g_return_val_if_fail(BERESTA_IS_ATTACHMENT_PRESENTER(self), FALSE);
	if (!can_edit(self) || !formats)
		return FALSE;
	return gdk_content_formats_contain_mime_type(formats, BERESTA_ATTACHMENT_LINK_MIME) || beresta_formats_have_files(formats) ||
		   beresta_formats_have_image(formats);
}

void beresta_attachment_presenter_paste(BerestaAttachmentPresenter *self, GdkClipboard *clipboard, int offset) {
	g_return_if_fail(BERESTA_IS_ATTACHMENT_PRESENTER(self));
	GdkContentFormats *formats = gdk_clipboard_get_formats(clipboard);
	if (!beresta_attachment_presenter_can_paste(self, formats))
		return;
	Pending *p = pending_new(self, offset);
	if (gdk_content_formats_contain_mime_type(formats, BERESTA_ATTACHMENT_LINK_MIME)) {
		const char *types[] = {BERESTA_ATTACHMENT_LINK_MIME, NULL};
		gdk_clipboard_read_async(clipboard, types, G_PRIORITY_DEFAULT, NULL, link_stream, p);
	} else if (beresta_formats_have_files(formats))
		gdk_clipboard_read_value_async(clipboard, GDK_TYPE_FILE_LIST, G_PRIORITY_DEFAULT, NULL, files_read, p);
	else if (beresta_formats_image_mime(formats)) {
		// PNG and JPEG as they are; anything else becomes PNG
		const char *mime	= beresta_formats_image_mime(formats);
		const char *types[] = {mime, NULL};
		p->name				= image_name(!strcmp(mime, "image/jpeg") ? "jpg" : "png");
		gdk_clipboard_read_async(clipboard, types, G_PRIORITY_DEFAULT, NULL, image_stream, p);
	} else
		gdk_clipboard_read_texture_async(clipboard, NULL, texture_read, p);
}

static void files_chosen(GObject *src, GAsyncResult *res, gpointer data) {
	Pending *p				   = data;
	g_autoptr(GListModel) list = gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(src), res, NULL);
	if (list) {
		GSList *files = NULL;
		for (guint i = g_list_model_get_n_items(list); i > 0; i--)
			files = g_slist_prepend(files, g_list_model_get_item(list, i - 1));
		insert_list(p, files);
		g_slist_free_full(files, g_object_unref);
	}
	pending_free(p);
}

void beresta_attachment_presenter_choose_files(BerestaAttachmentPresenter *self, int offset) {
	g_return_if_fail(BERESTA_IS_ATTACHMENT_PRESENTER(self));
	if (!can_edit(self))
		return;
	// GtkFileDialog has no message line: the explanation is its title
	g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
	gtk_file_dialog_set_title(dialog, C_("Attachments", "Choose files to attach to the note."));
	gtk_file_dialog_set_accept_label(dialog, C_("Attachments", "Attach"));
	gtk_file_dialog_set_modal(dialog, TRUE);
	gtk_file_dialog_open_multiple(dialog, window_of(self), NULL, files_chosen, pending_new(self, offset));
}

gboolean beresta_attachment_presenter_get_inserting(BerestaAttachmentPresenter *self) {
	g_return_val_if_fail(BERESTA_IS_ATTACHMENT_PRESENTER(self), FALSE);
	return self->inserting;
}

static gboolean on_drop_accept(GtkDropTarget *target, GdkDrop *drop, gpointer data) {
	BerestaAttachmentPresenter *self = data;
	GdkContentFormats *formats		 = gdk_drop_get_formats(drop);
	// text is the text view's own drop; nothing goes into a note in the trash
	return can_edit(self) && (beresta_formats_have_files(formats) || beresta_formats_have_image(formats));
}

// where a drop at (x, y) of the text view goes: never inside a link
static int drop_offset(BerestaAttachmentPresenter *self, double x, double y) {
	int bx, by, trailing = 0;
	gtk_text_view_window_to_buffer_coords(self->view, GTK_TEXT_WINDOW_WIDGET, (int)x, (int)y, &bx, &by);
	GtkTextIter it;
	gtk_text_view_get_iter_at_position(self->view, &it, &trailing, bx, by);
	int offset = gtk_text_iter_get_offset(&it) + trailing;
	for (guint i = 0; i < self->refs->len; i++) {
		Ref *r = self->refs->pdata[i];
		if (offset <= r->start || offset >= r->end)
			continue;
		// the nearer edge of the box
		if (r->placed)
			return bx < r->rect.x + r->rect.width / 2 ? r->start : r->end;
		return offset - r->start <= r->end - offset ? r->start : r->end;
	}
	return offset;
}

static gboolean on_drop(GtkDropTarget *target, const GValue *value, double x, double y, gpointer data) {
	BerestaAttachmentPresenter *self = data;
	if (!can_edit(self))
		return FALSE;
	Pending *p	   = pending_new(self, drop_offset(self, x, y));
	gboolean taken = FALSE;
	if (G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST) && g_value_get_boxed(value)) {
		GSList *list = gdk_file_list_get_files(g_value_get_boxed(value));
		taken		 = list != NULL;
		insert_list(p, list);
		g_slist_free(list);
	} else if (G_VALUE_HOLDS(value, GDK_TYPE_TEXTURE) && g_value_get_object(value)) {
		insert_texture(p, g_value_get_object(value));
		taken = TRUE;
	}
	pending_free(p);
	return taken;
}


/* ==== the object ==== */

static GMenuModel *make_menu(gboolean preview) {
	GMenu *menu = g_menu_new(), *open = g_menu_new(), *copy = g_menu_new();
	if (preview)
		g_menu_append(open, C_("Attachments", "Quick Look"), "attachment.preview");
	g_menu_append(open, C_("Attachments", "Open"), "attachment.open");
	g_menu_append(open, C_("Attachments", "Save As…"), "attachment.save");
	g_menu_append(copy, C_("Attachments", "Copy"), "attachment.copy");
	g_menu_append_section(menu, NULL, G_MENU_MODEL(open));
	g_menu_append_section(menu, NULL, G_MENU_MODEL(copy));
	g_object_unref(open);
	g_object_unref(copy);
	return G_MENU_MODEL(menu);
}

static void beresta_attachment_presenter_get_property(GObject *obj, guint id, GValue *value, GParamSpec *pspec) {
	BerestaAttachmentPresenter *self = BERESTA_ATTACHMENT_PRESENTER(obj);
	switch (id) {
	case PROP_INSERTING:
		g_value_set_boolean(value, self->inserting);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
	}
}

static void beresta_attachment_presenter_dispose(GObject *obj) {
	BerestaAttachmentPresenter *self = BERESTA_ATTACHMENT_PRESENTER(obj);
	abandon_queue(self);
	cancel_preview(self);
	cancel_copies(self);
	g_clear_handle_id(&self->blink_source, g_source_remove);
	g_clear_handle_id(&self->settle_source, g_source_remove);
	g_clear_handle_id(&self->place_source, g_source_remove);
	g_clear_handle_id(&self->caret_source, g_source_remove);
	g_clear_weak_pointer(&self->caret_view);
	if (self->view) {
		for (int i = 0; i < N_VIEW_HANDLERS; i++)
			g_clear_signal_handler(&self->view_handlers[i], self->view);
		hide_text_caret(self, FALSE);
		unbind_buffer(self);
		unwatch_adjustments(self);
		if (self->drop)
			gtk_widget_remove_controller(GTK_WIDGET(self->view), self->drop);
		self->drop = NULL;
		// GTK 4.18 cannot take an overlay out (gtk_text_view_remove() knows anchored children
		// only): the layer stays, empty and hidden
		BERESTA_ATTACHMENT_LAYER(self->layer)->presenter = NULL;
		gtk_widget_set_visible(self->layer, FALSE);
		g_clear_object(&self->layer);
		g_clear_object(&self->view);
	}
	if (self->library)
		g_clear_signal_handler(&self->library_handler, self->library);
	g_clear_object(&self->library);
	g_clear_pointer(&self->infos, g_hash_table_unref);
	g_clear_object(&self->menu);
	g_clear_object(&self->menu_no_preview);
	G_OBJECT_CLASS(beresta_attachment_presenter_parent_class)->dispose(obj);
}

static void beresta_attachment_presenter_finalize(GObject *obj) {
	BerestaAttachmentPresenter *self = BERESTA_ATTACHMENT_PRESENTER(obj);
	g_ptr_array_free(self->refs, TRUE);
	g_array_free(self->untag, TRUE);
	g_hash_table_unref(self->boxes);
	g_ptr_array_free(self->failed_names, TRUE);
	g_clear_error(&self->failure);
	G_OBJECT_CLASS(beresta_attachment_presenter_parent_class)->finalize(obj);
}

static void beresta_attachment_presenter_class_init(BerestaAttachmentPresenterClass *klass) {
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	object_class->dispose	   = beresta_attachment_presenter_dispose;
	object_class->finalize	   = beresta_attachment_presenter_finalize;
	object_class->get_property = beresta_attachment_presenter_get_property;
	props[PROP_INSERTING]	   = g_param_spec_boolean("inserting", NULL, NULL, FALSE, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	g_object_class_install_properties(object_class, N_PROPS, props);
	signals[SIGNAL_NOTE_CHANGED] =
			g_signal_new("note-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void beresta_attachment_presenter_init(BerestaAttachmentPresenter *self) {
	self->refs			  = g_ptr_array_new();
	self->untag			  = g_array_new(FALSE, FALSE, sizeof(Range));
	self->infos			  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)info_free);
	self->boxes			  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
	self->failed_names	  = g_ptr_array_new_with_free_func(g_free);
	self->menu			  = make_menu(TRUE);
	self->menu_no_preview = make_menu(FALSE);
	g_queue_init(&self->queue);
}

BerestaAttachmentPresenter *beresta_attachment_presenter_new(BerestaLibrary *library, GtkTextView *view) {
	g_return_val_if_fail(BERESTA_IS_LIBRARY(library) && GTK_IS_TEXT_VIEW(view), NULL);
	BerestaAttachmentPresenter *self = g_object_new(BERESTA_TYPE_ATTACHMENT_PRESENTER, NULL);
	self->library					 = g_object_ref(library);
	self->view						 = g_object_ref(view);
	self->library_handler			 = g_signal_connect(library, "changed", G_CALLBACK(on_library_changed), self);

	BerestaAttachmentLayer *layer = g_object_new(BERESTA_TYPE_ATTACHMENT_LAYER, NULL);
	layer->presenter			  = self;
	self->layer					  = g_object_ref_sink(GTK_WIDGET(layer));
	gtk_text_view_add_overlay(view, self->layer, 0, 0);

	gulong *h		= self->view_handlers;
	h[VIEW_BUFFER]	= g_signal_connect(view, "notify::buffer", G_CALLBACK(on_view_buffer), self);
	h[VIEW_HADJ]	= g_signal_connect(view, "notify::hadjustment", G_CALLBACK(on_view_adjustment), self);
	h[VIEW_VADJ]	= g_signal_connect(view, "notify::vadjustment", G_CALLBACK(on_view_adjustment), self);
	h[VIEW_FOCUS]	= g_signal_connect(view, "notify::has-focus", G_CALLBACK(on_view_focus), self);
	h[VIEW_CURSOR]	= g_signal_connect(view, "notify::cursor-visible", G_CALLBACK(on_cursor_visible), self);
	h[VIEW_PREEDIT] = g_signal_connect(view, "preedit-changed", G_CALLBACK(on_preedit), self);
	bind_buffer(self);
	watch_adjustments(self);

	// files and images, before the text view's own target (text stays its)
	GtkDropTarget *drop = gtk_drop_target_new(G_TYPE_INVALID, GDK_ACTION_COPY);
	gtk_drop_target_set_gtypes(drop, (GType[]){GDK_TYPE_FILE_LIST, GDK_TYPE_TEXTURE}, 2);
	gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(drop), GTK_PHASE_CAPTURE);
	g_signal_connect(drop, "accept", G_CALLBACK(on_drop_accept), self);
	g_signal_connect(drop, "drop", G_CALLBACK(on_drop), self);
	self->drop = GTK_EVENT_CONTROLLER(drop);
	gtk_widget_add_controller(GTK_WIDGET(view), self->drop);

	// whether Sushi is there: asked now, known by the first click
	beresta_attachments_can_preview();
	return self;
}

void beresta_attachment_presenter_set_editor(BerestaAttachmentPresenter *self, brs_editor_t *editor, gboolean editable) {
	g_return_if_fail(BERESTA_IS_ATTACHMENT_PRESENTER(self));
	if (editor != self->editor) {
		self->generation++;
		abandon_queue(self);
		cancel_preview(self);
		cancel_copies(self);
		beresta_attachment_preview_close();
	} else if (!editable && self->editable)
		abandon_queue(self);
	self->editor   = editor;
	self->editable = editable;
}
