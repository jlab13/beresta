#include "notelist/note_list.h"

#include <string.h>

#include "app/actions.h"
#include "core/i18n.h"
#include "core/settings.h"
#include "notelist/note_files.h"
#include "notelist/note_format.h"
#include "notelist/note_pages.h"
#include "notelist/note_row.h"

// thumbnails kept in memory (attachment id -> texture)
#define THUMB_CACHE 500
// typing in the search field asks the core this long after its last key: each query builds the
// list anew (docs/ui.md §4.4)
#define SEARCH_DELAY_MS 120
// a list that could not be read is read again this long after
#define READ_RETRY_MS 2000
// thumbnails decoded at a time (each in a thread)
#define THUMB_LOADS 4
// rows kept for the view's next list items: it has about two hundred at a time
#define SPARE_ROWS 256
// a thumbnail is read this big at most (its shorter side): 42 px at 2x and some
#define THUMB_READ 128
// an image without a thumbnail of its own is decrypted for one only up to this size
#define THUMB_DECRYPT_MAX (32 * 1024 * 1024)

// the sizes and separators of docs/ui.md §4.1 over libadwaita's navigation-sidebar
static const char style[] =
		"listview.notes > row { padding: 0 6px; }\n"
		"listview.notes noterow { padding: 6px 0; min-height: 40px; border-top: 1px solid "
		"color-mix(in srgb, currentColor var(--border-opacity), transparent); }\n"
		"listview.notes.three-lines noterow { min-height: 56px; }\n"
		"listview.notes > row:first-child noterow, listview.notes > row:selected noterow, listview.notes > row:selected + row noterow,"
		" listview.notes > row:hover noterow, listview.notes > row:hover + row noterow { border-top-color: transparent; }\n";

struct _BerestaNoteList {
	AdwBin parent_instance;
	BerestaLibrary *library;
	BerestaTrashUndo *trash_undo;
	BerestaNotePages *pages;
	GtkSelectionModel *selection;
	AdwHeaderBar *header;
	GtkWidget *delete_button, *sort_button;
	GtkSearchEntry *search;
	guint search_timer; // a query typed and not asked yet
	guint read_retry;	// the library could not be read: again after a moment
	GtkListView *view;
	AdwStatusPage *empty;
	GtkWidget *menu; // the context menu, a child of the list
	GSimpleActionGroup *note_actions, *list_actions, *row_actions;

	// the selection, by id (docs/ui.md §4.6): the primary note is the one the editor shows
	char *primary;
	BerestaNote *primary_note; // as last seen: did it leave the list, or only stop matching?
	gint primary_row;		   // where it is; -1: not in the list
	GPtrArray *others;		   // the other selected notes (ids)
	char *told;				   // what the window heard last: the note shown, and how many
	guint told_count;
	gboolean quiet;	 // the selection model is changed by code
	gboolean picked; // "selection-changed" tells of the user's own choice

	char **menu_ids; // the notes of the context menu
	gboolean menu_from_list;
	GtkWidget *menu_focus; // weak: the focus before the menu, if not in the list
	guint menu_idle;
	GHashTable *rows;	 // the rows bound to a note (BerestaNoteRow)
	GHashTable *item_rows; // GtkListItem -> its BerestaNoteRow (a reference)
	GPtrArray *spare_rows; // rows the view dropped, for its next list items (setup_row())
	GHashTable *folders; // folder id -> name
	GHashTable *thumbs;	 // attachment id -> GdkTexture, NULL while there is none
	GHashTable *thumb_wanted;
	GQueue thumb_queue; // attachment ids to load
	guint thumb_idle;
	guint thumb_loading; // being decoded in threads
	gboolean disposed;
	guint day_timer;
};

G_DEFINE_FINAL_TYPE(BerestaNoteList, beresta_note_list, ADW_TYPE_BIN)

enum { SIGNAL_SELECTION_CHANGED, SIGNAL_ACTIVATE_NOTE, SIGNAL_FOCUS_SIDEBAR, SIGNAL_NOTE_CREATED, N_SIGNALS };
static guint signals[N_SIGNALS];


/* ==== what is listed ==== */

static gboolean searching(BerestaNoteList *self) { return beresta_note_pages_get_search(self->pages) != NULL; }

static const BerestaSource *source(BerestaNoteList *self) { return beresta_note_pages_get_source(self->pages); }

static guint n_notes(BerestaNoteList *self) { return g_list_model_get_n_items(G_LIST_MODEL(self->pages)); }

// the third line: the folder, except in a folder's own list (the trash: the days left)
static gboolean three_lines(BerestaNoteList *self) { return searching(self) || source(self)->kind != BERESTA_SOURCE_FOLDER; }

static enum brs_note_order_t settings_order(void) {
	switch (g_settings_get_enum(beresta_settings(), "sort-order")) {
	case 1:
		return BRS_ORDER_CREATED;
	case 2:
		return BRS_ORDER_TITLE;
	default:
		return BRS_ORDER_UPDATED;
	}
}

static const char *order_nick(enum brs_note_order_t order) {
	return order == BRS_ORDER_CREATED ? "created" : order == BRS_ORDER_TITLE ? "title" : "updated";
}

static const char *folder_name(BerestaFolder *f) { return beresta_folder_is_default(f) ? C_("NoteList", "Notes") : f->name; }

static void reload(BerestaNoteList *self);
static void render_all(BerestaNoteList *self);
static gboolean read_folders(BerestaNoteList *self);

static gboolean read_retry_cb(gpointer data) {
	BerestaNoteList *self = data;
	self->read_retry	  = 0;
	if (read_folders(self))
		render_all(self);
	reload(self);
	return G_SOURCE_REMOVE;
}

// the library could not be read (held by another program, a disk error): what is shown stays,
// and is read again after a moment
static void retry_read(BerestaNoteList *self) {
	if (!self->read_retry)
		self->read_retry = g_timeout_add(READ_RETRY_MS, read_retry_cb, self);
}

// the names of the folders; TRUE if they changed
static gboolean read_folders(BerestaNoteList *self) {
	beresta_library_take_read_error(self->library);
	g_autoptr(GPtrArray) folders = beresta_library_folders(self->library);
	if (beresta_library_take_read_error(self->library)) {
		retry_read(self);
		return FALSE;
	}
	gboolean changed			 = g_hash_table_size(self->folders) != folders->len;
	for (guint i = 0; i < folders->len && !changed; i++) {
		BerestaFolder *f = folders->pdata[i];
		changed			 = g_strcmp0(g_hash_table_lookup(self->folders, f->id), folder_name(f)) != 0;
	}
	if (!changed)
		return FALSE;
	g_hash_table_remove_all(self->folders);
	for (guint i = 0; i < folders->len; i++) {
		BerestaFolder *f = folders->pdata[i];
		g_hash_table_insert(self->folders, g_strdup(f->id), g_strdup(folder_name(f)));
	}
	return TRUE;
}

static void update_empty(BerestaNoteList *self) {
	adw_status_page_set_title(self->empty, searching(self) ? C_("NoteList", "No Results") : C_("NoteList", "No Notes"));
	gtk_widget_set_visible(GTK_WIDGET(self->empty), n_notes(self) == 0);
	if (three_lines(self))
		gtk_widget_add_css_class(GTK_WIDGET(self->view), "three-lines");
	else
		gtk_widget_remove_css_class(GTK_WIDGET(self->view), "three-lines");
}


/* ==== thumbnails ==== */

// the middle square of the image, its side THUMB_READ at most
static GdkTexture *read_thumbnail(const char *path) {
	int w = 0, h = 0;
	if (!gdk_pixbuf_get_file_info(path, &w, &h) || w <= 0 || h <= 0)
		return NULL;
	g_autoptr(GdkPixbuf) pixbuf = w <= h ? gdk_pixbuf_new_from_file_at_scale(path, MIN(w, THUMB_READ), -1, TRUE, NULL)
										 : gdk_pixbuf_new_from_file_at_scale(path, -1, MIN(h, THUMB_READ), TRUE, NULL);
	if (!pixbuf)
		return NULL;
	g_autoptr(GdkPixbuf) upright = gdk_pixbuf_apply_embedded_orientation(pixbuf);
	GdkPixbuf *image			 = upright ? upright : pixbuf;
	int iw = gdk_pixbuf_get_width(image), ih = gdk_pixbuf_get_height(image), side = MIN(iw, ih);
	if (side <= 0)
		return NULL;
	g_autoptr(GdkPixbuf) square = gdk_pixbuf_new_subpixbuf(image, (iw - side) / 2, (ih - side) / 2, side, side);
	return gdk_texture_new_for_pixbuf(square);
}

// the file a thumbnail is read from (the core's part: on the main loop), NULL if there is none yet
static char *thumbnail_path(BerestaNoteList *self, const char *id) {
	g_autoptr(BerestaAttachment) att = beresta_library_attachment(self->library, id, NULL);
	if (att && att->thumb)
		return g_strdup(att->thumb);
	if (att && att->cached && att->path)
		return g_strdup(att->path);
	// attached without a thumbnail (by another client, the CLI): the image itself
	if (att && att->local && att->size <= THUMB_DECRYPT_MAX && g_str_has_prefix(att->mime ? att->mime : "", "image/"))
		return beresta_library_open_attachment(self->library, id, NULL);
	// none yet: the attachment's change event comes when it arrives
	return NULL;
}

static void render(BerestaNoteList *self, BerestaNoteRow *row, BerestaNote *note);

// the thumbnail of id is known (NULL: there is none): the rows that show it show it. Takes both
static void thumbnail_ready(BerestaNoteList *self, char *id, GdkTexture *texture) {
	g_hash_table_remove(self->thumb_wanted, id);
	if (g_hash_table_size(self->thumbs) >= THUMB_CACHE)
		g_hash_table_remove_all(self->thumbs);
	g_hash_table_insert(self->thumbs, id, texture);
	GHashTableIter it;
	gpointer row;
	g_hash_table_iter_init(&it, self->rows);
	while (g_hash_table_iter_next(&it, &row, NULL)) {
		BerestaNote *note = beresta_note_row_get_note(row);
		if (note && g_strcmp0(note->first_image, id) == 0)
			render(self, row, note);
	}
}

typedef struct {
	char *id;
	char *path;
} ThumbLoad;

static void thumb_load_free(ThumbLoad *l) {
	g_free(l->id);
	g_free(l->path);
	g_free(l);
}

// decoding is not the core's work, so it leaves the main loop: gdk-pixbuf may hand an image to a
// loader process (glycin) and wait for it, a fifth of the time the window took to come up
static void thumb_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancellable) {
	ThumbLoad *l = data;
	g_task_return_pointer(task, read_thumbnail(l->path), g_object_unref);
}

static gboolean load_thumbnails(gpointer data);

static void thumb_done(GObject *source, GAsyncResult *res, gpointer data) {
	BerestaNoteList *self = BERESTA_NOTE_LIST(source);
	ThumbLoad *l		  = g_task_get_task_data(G_TASK(res));
	GdkTexture *texture	  = g_task_propagate_pointer(G_TASK(res), NULL);
	self->thumb_loading--;
	if (self->disposed) {
		g_clear_object(&texture);
		return;
	}
	thumbnail_ready(self, g_strdup(l->id), texture);
	if (!self->thumb_idle && !g_queue_is_empty(&self->thumb_queue))
		self->thumb_idle = g_idle_add_full(G_PRIORITY_LOW, load_thumbnails, self, NULL);
}

// a few at a time, while the main loop has nothing else to do: a list of many images scrolls
static gboolean load_thumbnails(gpointer data) {
	BerestaNoteList *self = data;
	gint64 until		  = g_get_monotonic_time() + 8000;
	char *id;
	while (self->thumb_loading < THUMB_LOADS && (id = g_queue_pop_head(&self->thumb_queue))) {
		char *path = thumbnail_path(self, id);
		if (!path)
			thumbnail_ready(self, id, NULL);
		else {
			ThumbLoad *l = g_new0(ThumbLoad, 1);
			l->id		 = id;
			l->path		 = path;
			self->thumb_loading++;
			g_autoptr(GTask) task = g_task_new(self, NULL, thumb_done, NULL);
			g_task_set_task_data(task, l, (GDestroyNotify)thumb_load_free);
			g_task_run_in_thread(task, thumb_thread);
		}
		if (g_get_monotonic_time() > until)
			return G_SOURCE_CONTINUE;
	}
	// the rest when one of those under way is done
	self->thumb_idle = 0;
	return G_SOURCE_REMOVE;
}

// the thumbnail of an attachment: NULL while it loads, or if there is none
static GdkPaintable *thumbnail(BerestaNoteList *self, const char *id) {
	gpointer cached = NULL;
	if (g_hash_table_lookup_extended(self->thumbs, id, NULL, &cached))
		return cached;
	if (!g_hash_table_contains(self->thumb_wanted, id)) {
		g_hash_table_add(self->thumb_wanted, g_strdup(id));
		g_queue_push_tail(&self->thumb_queue, g_strdup(id));
	}
	if (!self->thumb_idle)
		self->thumb_idle = g_idle_add_full(G_PRIORITY_LOW, load_thumbnails, self, NULL);
	return NULL;
}


/* ==== rows ==== */

static char *format_date(gint64 ms) {
	if (ms <= 0)
		return g_strdup("");
	// in UTC: the format turns both to the local time itself
	g_autoptr(GDateTime) date = g_date_time_new_from_unix_utc_usec(ms * 1000);
	g_autoptr(GDateTime) now  = g_date_time_new_now_utc();
	return date ? beresta_note_list_format_date(date, now, beresta_note_list_clock_24h()) : g_strdup("");
}

static void render(BerestaNoteList *self, BerestaNoteRow *row, BerestaNote *note) {
	if (!*note->id)
		return; // a row not read yet: never drawn
	// sorted by creation, the list shows when each note was made
	gboolean by_created	  = beresta_note_pages_get_order(self->pages) == BRS_ORDER_CREATED && !searching(self);
	g_autofree char *date = format_date(by_created ? note->created : note->updated);
	g_autofree char *info = NULL;
	const char *icon	  = NULL;
	if (note->trashed && note->trashed_at) {
		info = beresta_note_list_format_days_left(note->trashed_at, g_get_real_time() / 1000);
		icon = "user-trash-symbolic";
	} else if (three_lines(self)) {
		const char *name = g_hash_table_lookup(self->folders, note->folder);
		info			 = g_strdup(name ? name : C_("NoteList", "Notes"));
		icon			 = "folder-symbolic";
	}
	GdkPaintable *thumb = note->first_image ? thumbnail(self, note->first_image) : NULL;
	beresta_note_row_show(row, note, date, info, icon, thumb);
	gtk_list_item_set_accessible_label(beresta_note_row_get_item(row), *note->title ? note->title : C_("NoteList", "New Note"));
}

// the rows shown again as they are (a folder renamed, a new day, a thumbnail arrived)
static void render_all(BerestaNoteList *self) {
	GHashTableIter it;
	gpointer row;
	g_hash_table_iter_init(&it, self->rows);
	while (g_hash_table_iter_next(&it, &row, NULL)) {
		BerestaNote *note = gtk_list_item_get_item(beresta_note_row_get_item(row));
		if (note)
			render(self, row, note);
	}
}

static BerestaNoteRow *row_at(BerestaNoteList *self, guint position) {
	GHashTableIter it;
	gpointer row;
	g_hash_table_iter_init(&it, self->rows);
	while (g_hash_table_iter_next(&it, &row, NULL))
		if (gtk_list_item_get_position(beresta_note_row_get_item(row)) == position)
			return row;
	return NULL;
}

// "Yesterday" and the days left in the trash change at midnight
static gboolean on_new_day(gpointer data);

static void schedule_new_day(BerestaNoteList *self) {
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autoptr(GDateTime) today =
			g_date_time_new_local(g_date_time_get_year(now), g_date_time_get_month(now), g_date_time_get_day_of_month(now), 0, 0, 0);
	g_autoptr(GDateTime) tomorrow = g_date_time_add_days(today, 1);
	gint64 seconds				  = g_date_time_difference(tomorrow, now) / G_USEC_PER_SEC + 1;
	self->day_timer				  = g_timeout_add_seconds((guint)CLAMP(seconds, 1, 24 * 3600), on_new_day, self);
}

static gboolean on_new_day(gpointer data) {
	BerestaNoteList *self = data;
	self->day_timer		  = 0;
	render_all(self);
	schedule_new_day(self);
	return G_SOURCE_REMOVE;
}

// a note changed where it stands (typing in it): the row that shows it shows it again
static void on_changed_in_place(BerestaNotePages *pages, BerestaNote *note, BerestaNoteList *self) {
	GHashTableIter it;
	gpointer row;
	g_hash_table_iter_init(&it, self->rows);
	while (g_hash_table_iter_next(&it, &row, NULL))
		if (gtk_list_item_get_item(beresta_note_row_get_item(row)) == (gpointer)note)
			render(self, row, note);
}

static void bind_row(GtkSignalListItemFactory *factory, GtkListItem *item, BerestaNoteList *self) {
	BerestaNoteRow *row = BERESTA_NOTE_ROW(gtk_list_item_get_child(item));
	render(self, row, gtk_list_item_get_item(item));
	g_hash_table_add(self->rows, row);
}

static void unbind_row(GtkSignalListItemFactory *factory, GtkListItem *item, BerestaNoteList *self) {
	g_hash_table_remove(self->rows, gtk_list_item_get_child(item));
}


/* ==== actions enabled ==== */

static void enable(GSimpleActionGroup *group, const char *name, gboolean on) {
	g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(group), name)), on);
}

static guint n_selected(BerestaNoteList *self) { return self->primary ? 1 + self->others->len : 0; }

// docs/ui.md §7.4: the last one selected decides
static void update_actions(BerestaNoteList *self) {
	guint n			  = n_selected(self);
	BerestaNote *last = self->primary_note;
	gboolean trashed  = last && last->trashed;
	gboolean search	  = searching(self);
	enable(self->note_actions, "open-in-window", n > 0);
	enable(self->note_actions, "export", n > 0);
	enable(self->note_actions, "pin", last && !trashed);
	enable(self->note_actions, "trash", n > 0);
	enable(self->note_actions, "restore", trashed);
	enable(self->note_actions, "purge", trashed);
	enable(self->list_actions, "new-note", source(self)->kind != BERESTA_SOURCE_TRASH || search);
	enable(self->list_actions, "sort", !search);
	enable(self->list_actions, "copy", n > 0);
	gtk_widget_set_sensitive(self->sort_button, !search);
}


/* ==== the selection ==== */

static void reload(BerestaNoteList *self);

// the window hears of a change of what the editor shows: a note, none, or a count
static void tell(BerestaNoteList *self) {
	guint count		  = n_selected(self);
	const char *shown = count == 1 ? self->primary : NULL;
	if (g_strcmp0(shown, self->told) == 0 && count == self->told_count)
		return;
	g_free(self->told);
	self->told		 = g_strdup(shown);
	self->told_count = count;
	g_signal_emit(self, signals[SIGNAL_SELECTION_CHANGED], 0);
}

static gboolean is_selected(BerestaNoteList *self, const char *id) {
	if (g_strcmp0(id, self->primary) == 0)
		return TRUE;
	for (guint i = 0; i < self->others->len; i++)
		if (strcmp(self->others->pdata[i], id) == 0)
			return TRUE;
	return FALSE;
}

// where a note is (-1: not in the list); now: the note as the library has it, if it was read
static gint locate(BerestaNoteList *self, const char *id, gint hint, BerestaNote **now) {
	*now	 = NULL;
	gint row = id ? beresta_note_pages_find(self->pages, id, hint) : -1;
	if (row >= 0 || !id)
		return row;
	*now = beresta_library_note(self->library, id);
	return *now ? beresta_note_pages_locate(self->pages, *now, hint) : -1;
}

// the selection model shows the notes selected (others no longer in the list are dropped)
static void show_selection(BerestaNoteList *self) {
	g_autoptr(GtkBitset) rows = gtk_bitset_new_empty();
	if (self->primary_row < 0)
		g_ptr_array_set_size(self->others, 0);
	for (guint i = self->others->len; i-- > 0;) {
		gint row = beresta_note_pages_find(self->pages, self->others->pdata[i], self->primary_row);
		if (row >= 0)
			gtk_bitset_add(rows, (guint)row);
		else
			g_ptr_array_remove_index(self->others, i);
	}
	if (self->primary_row >= 0)
		gtk_bitset_add(rows, (guint)self->primary_row);
	g_autoptr(GtkBitset) all = gtk_bitset_new_range(0, n_notes(self));
	self->quiet				 = TRUE;
	gtk_selection_model_set_selection(self->selection, rows, all);
	self->quiet = FALSE;
}

static gboolean focus_in_list(BerestaNoteList *self) {
	return (gtk_widget_get_state_flags(GTK_WIDGET(self->view)) & GTK_STATE_FLAG_FOCUS_WITHIN) != 0;
}

// the selection is now id (note, at row; -1: not in the list) with the others as they are;
// scroll: its row is brought into view (with the keyboard cursor, if the list has the focus)
static void select_note(BerestaNoteList *self, const char *id, BerestaNote *note, gint row, gboolean scroll) {
	char *keep = g_strdup(id);
	g_free(self->primary);
	self->primary = keep;
	if (note)
		g_object_ref(note);
	g_clear_object(&self->primary_note);
	self->primary_note = note;
	self->primary_row  = self->primary ? row : -1;
	for (guint i = 0; self->primary && i < self->others->len; i++)
		if (strcmp(self->others->pdata[i], self->primary) == 0)
			g_ptr_array_remove_index(self->others, i--);
	show_selection(self);
	if (scroll && self->primary_row >= 0) {
		// the keyboard cursor goes there; a note alone is selected by the list's own call, so
		// Shift extends from it
		GtkListScrollFlags flags = GTK_LIST_SCROLL_FOCUS | (self->others->len ? GTK_LIST_SCROLL_NONE : GTK_LIST_SCROLL_SELECT);
		self->quiet				 = TRUE;
		gtk_list_view_scroll_to(self->view, (guint)self->primary_row, flags, NULL);
		self->quiet = FALSE;
	}
	tell(self);
	update_actions(self);
}

static void select_first(BerestaNoteList *self) {
	g_ptr_array_set_size(self->others, 0);
	BerestaNote *first = beresta_note_pages_peek(self->pages, 0);
	select_note(self, first ? first->id : NULL, first, first ? 0 : -1, TRUE);
}

void beresta_note_list_select(BerestaNoteList *self, const char *id) {
	g_ptr_array_set_size(self->others, 0);
	g_autoptr(BerestaNote) now = NULL;
	gint row				   = locate(self, id, self->primary_row, &now);
	select_note(self, id, row >= 0 ? beresta_note_pages_peek(self->pages, (guint)row) : now, row, TRUE);
}

gboolean beresta_note_list_select_listed(BerestaNoteList *self, const char *const *ids) {
	reload(self);
	g_autoptr(GPtrArray) listed = g_ptr_array_new();
	for (const char *const *id = ids; id && *id; id++) {
		g_autoptr(BerestaNote) now = NULL;
		if (locate(self, *id, -1, &now) >= 0)
			g_ptr_array_add(listed, (gpointer)*id);
	}
	if (!listed->len)
		return FALSE;
	const char *last = listed->pdata[listed->len - 1];
	g_ptr_array_set_size(self->others, 0);
	for (guint i = 0; i + 1 < listed->len; i++)
		g_ptr_array_add(self->others, g_strdup(listed->pdata[i]));
	gint row = beresta_note_pages_find(self->pages, last, -1);
	select_note(self, last, beresta_note_pages_peek(self->pages, (guint)row), row, TRUE);
	return TRUE;
}

// the row with the keyboard focus, -1 if the focus is not on a row
static gint focused_row(BerestaNoteList *self) {
	GtkRoot *root	 = gtk_widget_get_root(GTK_WIDGET(self));
	GtkWidget *focus = root ? gtk_root_get_focus(root) : NULL;
	if (!focus || !gtk_widget_is_ancestor(focus, GTK_WIDGET(self->view)))
		return -1;
	for (GtkWidget *w = focus; w && w != GTK_WIDGET(self->view); w = gtk_widget_get_parent(w)) {
		GtkWidget *child = gtk_widget_get_first_child(w);
		if (BERESTA_IS_NOTE_ROW(child)) {
			guint position = gtk_list_item_get_position(beresta_note_row_get_item(BERESTA_NOTE_ROW(child)));
			return position == GTK_INVALID_LIST_POSITION ? -1 : (gint)position;
		}
	}
	return -1;
}

// the user selected: the primary note is the one clicked (the row with the focus), else the one
// that was, else the last one
static void on_selection_changed(GtkSelectionModel *model, guint position, guint n_items, BerestaNoteList *self) {
	if (self->quiet)
		return;
	g_autoptr(GtkBitset) rows = gtk_selection_model_get_selection(model);
	gint row = -1, focus = focused_row(self);
	if (focus >= 0 && gtk_bitset_contains(rows, (guint)focus))
		row = focus;
	else if (self->primary_row >= 0 && gtk_bitset_contains(rows, (guint)self->primary_row))
		row = self->primary_row;
	else if (!gtk_bitset_is_empty(rows))
		row = (gint)gtk_bitset_get_maximum(rows);
	BerestaNote *note = row >= 0 ? beresta_note_pages_peek(self->pages, (guint)row) : NULL;
	if (note && !*note->id)
		note = NULL;
	g_free(self->primary);
	self->primary = note ? g_strdup(note->id) : NULL;
	g_set_object(&self->primary_note, note);
	self->primary_row = note ? row : -1;
	g_ptr_array_set_size(self->others, 0);
	GtkBitsetIter it;
	guint r;
	for (gboolean ok = gtk_bitset_iter_init_first(&it, rows, &r); ok; ok = gtk_bitset_iter_next(&it, &r)) {
		BerestaNote *other = (gint)r == row ? NULL : beresta_note_pages_peek(self->pages, r);
		if (other && *other->id)
			g_ptr_array_add(self->others, g_strdup(other->id));
	}
	self->picked = TRUE;
	tell(self);
	self->picked = FALSE;
	update_actions(self);
}

char **beresta_note_list_get_selected(BerestaNoteList *self) {
	GStrvBuilder *b = g_strv_builder_new();
	for (guint i = 0; i < self->others->len; i++)
		g_strv_builder_add(b, self->others->pdata[i]);
	if (self->primary)
		g_strv_builder_add(b, self->primary);
	char **ids = g_strv_builder_end(b);
	g_strv_builder_unref(b);
	return ids;
}


/* ==== changes of the library ==== */

// after the rows changed: the selected note stays wherever it went; one that left the list only
// by its text stays in the editor; one moved, trashed, restored or purged hands its row on
static void reselect(BerestaNoteList *self, const char *selected, BerestaNote *was, gint was_row, gboolean had_focus) {
	const char *id			   = selected;
	BerestaNote *note		   = NULL;
	g_autoptr(BerestaNote) now = NULL;
	gint row				   = locate(self, selected, was_row, &now);
	guint n					   = n_notes(self);
	if (row >= 0)
		note = beresta_note_pages_peek(self->pages, (guint)row);
	else if (selected && now && was && now->trashed == was->trashed && strcmp(now->folder, was->folder) == 0)
		note = now;
	else if (selected && n) {
		row	 = CLAMP(was_row, 0, (gint)n - 1);
		note = beresta_note_pages_peek(self->pages, (guint)row);
		id	 = note->id;
		g_ptr_array_set_size(self->others, 0);
	} else
		id = NULL;
	// a focused row that went away leaves the focus nowhere: back to the list (Delete again), on
	// the row that took its place; else the scroll stays where the user left it
	gboolean lost = had_focus && !focus_in_list(self);
	if (lost)
		gtk_widget_grab_focus(GTK_WIDGET(self->view));
	g_autofree char *keep = g_strdup(id);
	select_note(self, keep, note, row, had_focus && (lost || g_strcmp0(id, selected) != 0));
}

static void reload(BerestaNoteList *self) {
	g_autofree char *selected  = g_strdup(self->primary);
	g_autoptr(BerestaNote) was = self->primary_note ? g_object_ref(self->primary_note) : NULL;
	gint was_row			   = self->primary_row;
	gboolean had_focus		   = focus_in_list(self);
	self->quiet				   = TRUE;
	beresta_note_pages_reload(self->pages);
	self->quiet = FALSE;
	update_empty(self);
	reselect(self, selected, was, was_row, had_focus);
}

static void on_library_changed(BerestaLibrary *library, const BerestaChanges *changes, BerestaNoteList *self) {
	gboolean redraw = FALSE;
	if (g_hash_table_size(changes->attachments)) {
		GHashTableIter it;
		gpointer id;
		g_hash_table_iter_init(&it, changes->attachments);
		while (g_hash_table_iter_next(&it, &id, NULL))
			redraw = g_hash_table_remove(self->thumbs, id) || redraw;
	}
	if (g_hash_table_size(changes->folders) && read_folders(self))
		redraw = redraw || three_lines(self);
	// an edit moves the note in the order: the list is read again, not patched
	if (g_hash_table_size(changes->notes) || g_hash_table_size(changes->gone))
		reload(self);
	if (redraw)
		render_all(self);
}


/* ==== source, search, order ==== */

static void clear_search_field(BerestaNoteList *self) {
	g_clear_handle_id(&self->search_timer, g_source_remove);
	g_signal_handlers_block_matched(self->search, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, self);
	gtk_editable_set_text(GTK_EDITABLE(self->search), "");
	g_signal_handlers_unblock_matched(self->search, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, self);
}

void beresta_note_list_set_source(BerestaNoteList *self, const BerestaSource *src) {
	clear_search_field(self);
	read_folders(self);
	self->quiet = TRUE;
	beresta_note_pages_set_source(self->pages, src, settings_order());
	self->quiet = FALSE;
	update_empty(self);
	select_first(self);
}

// docs/ui.md §4.4: the note in the editor stays if it is listed, else the best match (the first)
static void set_query(BerestaNoteList *self, const char *query) {
	gboolean was = searching(self);
	self->quiet	 = TRUE;
	beresta_note_pages_set_search(self->pages, query);
	self->quiet = FALSE;
	if (!was && !searching(self))
		return;
	// the rows that stayed look different (the folder line, the date)
	if (was != searching(self))
		render_all(self);
	update_empty(self);
	g_ptr_array_set_size(self->others, 0);
	g_autoptr(BerestaNote) now = NULL;
	gint row				   = locate(self, self->primary, self->primary_row, &now);
	if (row >= 0)
		select_note(self, self->primary, beresta_note_pages_peek(self->pages, (guint)row), row, TRUE);
	else
		select_first(self);
}

// the field's text as it is now becomes the query
static void search_now(BerestaNoteList *self) {
	g_clear_handle_id(&self->search_timer, g_source_remove);
	g_autofree char *query = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(self->search))));
	set_query(self, query);
}

// a query typed and not asked yet is asked: before what depends on whether the list is a search
static void flush_search(BerestaNoteList *self) {
	if (self->search_timer)
		search_now(self);
}

static gboolean search_timer_cb(gpointer data) {
	BerestaNoteList *self = data;
	self->search_timer	  = 0;
	search_now(self);
	return G_SOURCE_REMOVE;
}

// typing: the query waits for a pause (a list of two hundred rows built at every letter made the
// field lag behind the keys); an emptied field gives the source's list back at once
static void on_search_text(GtkEditable *entry, BerestaNoteList *self) {
	g_clear_handle_id(&self->search_timer, g_source_remove);
	if (!*gtk_editable_get_text(entry))
		search_now(self);
	else
		self->search_timer = g_timeout_add(SEARCH_DELAY_MS, search_timer_cb, self);
}

static void on_stop_search(GtkSearchEntry *entry, BerestaNoteList *self) { gtk_editable_set_text(GTK_EDITABLE(entry), ""); }

// Return in the field: on to the results
static void on_search_activate(GtkSearchEntry *entry, BerestaNoteList *self) {
	flush_search(self);
	beresta_note_list_focus(self);
}

void beresta_note_list_search(BerestaNoteList *self, const char *query) {
	gtk_editable_set_text(GTK_EDITABLE(self->search), query ? query : "");
	flush_search(self);
}

static void on_order_changed(GSettings *settings, const char *key, BerestaNoteList *self) {
	enum brs_note_order_t order = settings_order();
	g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(self->list_actions), "sort")),
			g_variant_new_string(order_nick(order)));
	if (order == beresta_note_pages_get_order(self->pages))
		return;
	self->quiet = TRUE;
	beresta_note_pages_set_order(self->pages, order);
	self->quiet = FALSE;
	// the dates may be the other ones now
	render_all(self);
	// the selected notes stay selected, the primary one brought into view
	g_autoptr(BerestaNote) now = NULL;
	gint row				   = locate(self, self->primary, -1, &now);
	g_autofree char *keep	   = g_strdup(self->primary);
	select_note(self, keep, row >= 0 ? beresta_note_pages_peek(self->pages, (guint)row) : self->primary_note, row, TRUE);
}


/* ==== errors ==== */

static void show_error(BerestaNoteList *self, const GError *error) {
	AdwDialog *alert = adw_alert_dialog_new(error ? error->message : C_("NoteList", "The note could not be changed."), NULL);
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(alert), "close", C_("NoteList", "OK"));
	adw_dialog_present(alert, GTK_WIDGET(self));
}

static gboolean dismissed(const GError *error) {
	return g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) ||
		   g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED);
}


/* ==== what the actions do ==== */

static char **one_id(const char *id) {
	char **ids = g_new0(char *, 2);
	ids[0]	   = g_strdup(id);
	return ids;
}

// the notes as they are now (gone ones left out), in the order of ids
static GPtrArray *notes_of(BerestaNoteList *self, char **ids) {
	GPtrArray *notes = g_ptr_array_new_with_free_func(g_object_unref);
	for (char **id = ids; id && *id; id++) {
		BerestaNote *note = beresta_library_note(self->library, *id);
		if (note)
			g_ptr_array_add(notes, note);
	}
	return notes;
}

static void open_notes(BerestaNoteList *self, char **ids) {
	for (char **id = ids; id && *id; id++)
		gtk_widget_activate_action(GTK_WIDGET(self), "app.open-note", "s", *id);
}

// pins them all unless all are pinned (docs/ui.md §4.7); notes in the trash are skipped
static gboolean all_pinned(GPtrArray *notes) {
	gboolean any = FALSE;
	for (guint i = 0; i < notes->len; i++) {
		BerestaNote *n = notes->pdata[i];
		if (n->trashed)
			continue;
		if (!n->pinned)
			return FALSE;
		any = TRUE;
	}
	return any;
}

static void pin_notes(BerestaNoteList *self, char **ids) {
	g_autoptr(GPtrArray) notes = notes_of(self, ids);
	gboolean pin			   = !all_pinned(notes);
	g_autoptr(GError) first	   = NULL;
	for (guint i = 0; i < notes->len; i++) {
		BerestaNote *n = notes->pdata[i];
		if (!n->trashed && n->pinned != pin)
			beresta_library_pin_note(self->library, n->id, pin, first ? NULL : &first);
	}
	if (first)
		show_error(self, first);
}

static void restore_notes(BerestaNoteList *self, char **ids) {
	g_autoptr(GPtrArray) notes = notes_of(self, ids);
	g_autoptr(GError) first	   = NULL;
	for (guint i = 0; i < notes->len; i++) {
		BerestaNote *n = notes->pdata[i];
		if (n->trashed)
			beresta_library_restore_note(self->library, n->id, first ? NULL : &first);
	}
	if (first)
		show_error(self, first);
}

// notes from the trash come back first
static void move_notes(BerestaNoteList *self, char **ids, const char *folder) {
	g_autoptr(GPtrArray) notes = notes_of(self, ids);
	g_autoptr(GError) first	   = NULL;
	for (guint i = 0; i < notes->len; i++) {
		BerestaNote *n		= notes->pdata[i];
		g_autoptr(GError) e = NULL;
		if ((!n->trashed || beresta_library_restore_note(self->library, n->id, &e)) &&
				beresta_library_move_note(self->library, n->id, folder, &e))
			continue;
		if (!first)
			first = g_steal_pointer(&e);
	}
	if (first)
		show_error(self, first);
}

static void on_purge_response(AdwAlertDialog *alert, const char *response, gpointer data) {
	BerestaNoteList *self = g_object_get_data(G_OBJECT(alert), "list");
	char **ids			  = data;
	if (g_strcmp0(response, "delete") != 0)
		return;
	g_autoptr(GError) first = NULL;
	for (char **id = ids; *id; id++)
		beresta_library_purge_note(self->library, *id, first ? NULL : &first);
	if (first)
		show_error(self, first);
}

// for good, from the trash: asks first
static void purge_notes(BerestaNoteList *self, char **ids) {
	g_autoptr(GPtrArray) notes = notes_of(self, ids);
	GStrvBuilder *b			   = g_strv_builder_new();
	BerestaNote *last		   = NULL;
	guint n					   = 0;
	for (guint i = 0; i < notes->len; i++) {
		BerestaNote *note = notes->pdata[i];
		if (note->trashed) {
			g_strv_builder_add(b, note->id);
			last = note;
			n++;
		}
	}
	char **purged = g_strv_builder_end(b);
	g_strv_builder_unref(b);
	if (!n) {
		g_strfreev(purged);
		return;
	}
	g_autofree char *heading =
			n == 1 ? g_strdup_printf(C_("NoteList", "Delete “%s” permanently?"), *last->title ? last->title : C_("NoteList", "New Note"))
				   : g_strdup_printf(NPC_("NoteList", "Delete %lu notes permanently?", "Delete %lu notes permanently?", n),
							 (unsigned long)n);
	AdwDialog *alert = adw_alert_dialog_new(heading, C_("NoteList", "You can’t undo this action."));
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(alert), "cancel", C_("NoteList", "Cancel"), "delete", C_("NoteList", "Delete"), NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(alert), "delete", ADW_RESPONSE_DESTRUCTIVE);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(alert), "cancel");
	adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(alert), "cancel");
	g_object_set_data_full(G_OBJECT(alert), "list", g_object_ref(self), g_object_unref);
	g_signal_connect_data(alert, "response", G_CALLBACK(on_purge_response), purged, (GClosureNotify)(void (*)(void))g_strfreev, 0);
	adw_dialog_present(alert, GTK_WIDGET(self));
}

// to the trash; in the trash (the last one selected decides) delete means for good
static void trash_notes(BerestaNoteList *self, char **ids) {
	g_autoptr(GPtrArray) notes = notes_of(self, ids);
	if (!notes->len)
		return;
	if (((BerestaNote *)notes->pdata[notes->len - 1])->trashed) {
		purge_notes(self, ids);
		return;
	}
	g_autoptr(GError) first = NULL;
	if (!beresta_trash_undo_trash(self->trash_undo, (const char *const *)ids, &first))
		show_error(self, first);
}

GdkContentProvider *beresta_note_list_content(BerestaNoteList *self, const char *const *ids) {
	GString *text = g_string_new(NULL);
	for (const char *const *id = ids; id && *id; id++) {
		g_autofree char *md = beresta_library_note_text(self->library, *id, NULL);
		if (!md)
			continue;
		// several notes: a blank line between them
		if (text->len)
			g_string_append(text, text->str[text->len - 1] == '\n' ? "\n" : "\n\n");
		g_string_append(text, md);
	}
	GdkContentProvider *both[2] = {
			gdk_content_provider_new_typed(BERESTA_TYPE_NOTE_IDS, ids),
			gdk_content_provider_new_typed(G_TYPE_STRING, text->str),
	};
	g_string_free(text, TRUE);
	return gdk_content_provider_new_union(both, 2);
}

static void copy_notes(BerestaNoteList *self, char **ids) {
	if (!ids || !*ids)
		return;
	g_autoptr(GdkContentProvider) content = beresta_note_list_content(self, (const char *const *)ids);
	gdk_clipboard_set_content(gtk_widget_get_clipboard(GTK_WIDGET(self)), content);
}


/* ==== export and import ==== */

typedef struct {
	BerestaNoteList *self;
	char **ids;
} FileJob;

static FileJob *file_job_new(BerestaNoteList *self, char **ids) {
	FileJob *job = g_new0(FileJob, 1);
	job->self	 = g_object_ref(self);
	job->ids	 = g_strdupv(ids);
	return job;
}

static void file_job_free(FileJob *job) {
	g_object_unref(job->self);
	g_strfreev(job->ids);
	g_free(job);
}

static GtkWindow *parent_window(BerestaNoteList *self) {
	GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(self));
	return GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : NULL;
}

static GtkFileFilter *markdown_filter(gboolean text) {
	GtkFileFilter *filter = gtk_file_filter_new();
	gtk_file_filter_set_name(filter, text ? C_("NoteList", "Markdown and Text") : C_("NoteList", "Markdown"));
	gtk_file_filter_add_mime_type(filter, "text/markdown");
	gtk_file_filter_add_suffix(filter, "md");
	gtk_file_filter_add_suffix(filter, "markdown");
	if (text)
		gtk_file_filter_add_mime_type(filter, "text/plain");
	return filter;
}

static void on_export_file(GObject *dialog, GAsyncResult *result, gpointer data) {
	FileJob *job			= data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GFile) file	= gtk_file_dialog_save_finish(GTK_FILE_DIALOG(dialog), result, &error);
	if (file ? !beresta_note_list_export_note(job->self->library, job->ids[0], file, &error) : !dismissed(error))
		show_error(job->self, error);
	file_job_free(job);
}

static void on_export_folder(GObject *dialog, GAsyncResult *result, gpointer data) {
	FileJob *job			= data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GFile) dir	= gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(dialog), result, &error);
	if (dir ? !beresta_note_list_export_notes(job->self->library, (const char *const *)job->ids, dir, &error) : !dismissed(error))
		show_error(job->self, error);
	file_job_free(job);
}

// one note: a file to save; several: a folder, a file each (docs/ui.md §4.10)
static void export_notes(BerestaNoteList *self, char **ids) {
	g_autoptr(GPtrArray) notes = notes_of(self, ids);
	if (!notes->len)
		return;
	GStrvBuilder *b = g_strv_builder_new();
	for (guint i = 0; i < notes->len; i++)
		g_strv_builder_add(b, ((BerestaNote *)notes->pdata[i])->id);
	g_auto(GStrv) live = g_strv_builder_end(b);
	g_strv_builder_unref(b);
	g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
	gtk_file_dialog_set_modal(dialog, TRUE);
	if (notes->len == 1) {
		g_autofree char *name			= beresta_note_list_file_name(((BerestaNote *)notes->pdata[0])->title);
		g_autoptr(GtkFileFilter) filter = markdown_filter(FALSE);
		gtk_file_dialog_set_initial_name(dialog, name);
		gtk_file_dialog_set_default_filter(dialog, filter);
		gtk_file_dialog_save(dialog, parent_window(self), NULL, on_export_file, file_job_new(self, live));
		return;
	}
	gtk_file_dialog_set_title(dialog, C_("NoteList", "Each note becomes a Markdown file in the folder."));
	gtk_file_dialog_set_accept_label(dialog, C_("NoteList", "Export"));
	gtk_file_dialog_select_folder(dialog, parent_window(self), NULL, on_export_folder, file_job_new(self, live));
}

static void on_import_files(GObject *dialog, GAsyncResult *result, gpointer data) {
	FileJob *job				= data;
	BerestaNoteList *self		= job->self;
	g_autoptr(GError) error		= NULL;
	g_autoptr(GListModel) files = gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(dialog), result, &error);
	if (files) {
		const char *folder		 = beresta_source_folder_for_new_note(source(self));
		g_autoptr(GPtrArray) ids = beresta_note_list_import_files(self->library, files, folder, &error);
		// the last one made is selected
		if (ids->len) {
			clear_search_field(self);
			set_query(self, NULL);
			reload(self);
			beresta_note_list_select(self, ids->pdata[ids->len - 1]);
		}
		if (error)
			show_error(self, error);
	} else if (!dismissed(error))
		show_error(self, error);
	file_job_free(job);
}

static void import_markdown(BerestaNoteList *self) {
	g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
	g_autoptr(GtkFileFilter) filter = markdown_filter(TRUE);
	gtk_file_dialog_set_modal(dialog, TRUE);
	gtk_file_dialog_set_title(dialog, C_("NoteList", "Each file becomes a note."));
	gtk_file_dialog_set_accept_label(dialog, C_("NoteList", "Import"));
	gtk_file_dialog_set_default_filter(dialog, filter);
	gtk_file_dialog_open_multiple(dialog, parent_window(self), NULL, on_import_files, file_job_new(self, NULL));
}


/* ==== new note ==== */

void beresta_note_list_new_note(BerestaNoteList *self) {
	flush_search(self);
	// a search is cleared first; in the trash a note is made only from a search (docs/ui.md §11)
	if (searching(self)) {
		clear_search_field(self);
		set_query(self, NULL);
	} else if (source(self)->kind == BERESTA_SOURCE_TRASH)
		return;
	const BerestaSource *src = source(self);
	// a tag's note carries the tag under its title line, so it stays in the tag's list
	g_autofree char *text	= src->kind == BERESTA_SOURCE_TAG && src->value ? g_strdup_printf("\n#%s ", src->value) : NULL;
	g_autoptr(GError) error = NULL;
	g_autofree char *id		= beresta_library_create_note(self->library, beresta_source_folder_for_new_note(src), text, &error);
	if (!id) {
		show_error(self, error);
		return;
	}
	reload(self);
	beresta_note_list_select(self, id);
	g_signal_emit(self, signals[SIGNAL_NOTE_CREATED], 0, id);
}


/* ==== the action groups ==== */

static void note_open(GSimpleAction *a, GVariant *p, gpointer data) {
	g_auto(GStrv) ids = beresta_note_list_get_selected(data);
	open_notes(data, ids);
}

static void note_export(GSimpleAction *a, GVariant *p, gpointer data) {
	g_auto(GStrv) ids = beresta_note_list_get_selected(data);
	export_notes(data, ids);
}

static void note_pin(GSimpleAction *a, GVariant *p, gpointer data) {
	g_auto(GStrv) ids = beresta_note_list_get_selected(data);
	pin_notes(data, ids);
}

static void note_trash(GSimpleAction *a, GVariant *p, gpointer data) {
	g_auto(GStrv) ids = beresta_note_list_get_selected(data);
	trash_notes(data, ids);
}

static void note_restore(GSimpleAction *a, GVariant *p, gpointer data) {
	g_auto(GStrv) ids = beresta_note_list_get_selected(data);
	restore_notes(data, ids);
}

static void note_purge(GSimpleAction *a, GVariant *p, gpointer data) {
	g_auto(GStrv) ids = beresta_note_list_get_selected(data);
	purge_notes(data, ids);
}

static const GActionEntry note_entries[] = {
		{.name = "open-in-window", .activate = note_open	},
		{.name = "export",		   .activate = note_export },
		{.name = "pin",			.activate = note_pin	},
		{.name = "trash",		  .activate = note_trash	},
		{.name = "restore",		.activate = note_restore},
		{.name = "purge",		  .activate = note_purge	},
};

static void list_new_note(GSimpleAction *a, GVariant *p, gpointer data) { beresta_note_list_new_note(data); }

static void list_import(GSimpleAction *a, GVariant *p, gpointer data) { import_markdown(data); }

static void list_sort(GSimpleAction *a, GVariant *p, gpointer data) {
	g_settings_set_string(beresta_settings(), "sort-order", g_variant_get_string(p, NULL));
}

static void list_copy(GSimpleAction *a, GVariant *p, gpointer data) {
	g_auto(GStrv) ids = beresta_note_list_get_selected(data);
	copy_notes(data, ids);
}

static const GActionEntry list_entries[] = {
		{.name = "new-note", .activate = list_new_note},
		{.name = "import-markdown", .activate = list_import},
		{.name = "sort", .activate = list_sort, .parameter_type = "s", .state = "'updated'"},
		{.name = "copy", .activate = list_copy},
};

// the context menu's: on the notes it was opened for
static char **menu_ids(gpointer data) { return BERESTA_NOTE_LIST(data)->menu_ids; }

static void row_open(GSimpleAction *a, GVariant *p, gpointer data) { open_notes(data, menu_ids(data)); }

static void row_pin(GSimpleAction *a, GVariant *p, gpointer data) { pin_notes(data, menu_ids(data)); }

static void row_move(GSimpleAction *a, GVariant *p, gpointer data) { move_notes(data, menu_ids(data), g_variant_get_string(p, NULL)); }

static void row_export(GSimpleAction *a, GVariant *p, gpointer data) { export_notes(data, menu_ids(data)); }

static void row_copy(GSimpleAction *a, GVariant *p, gpointer data) { copy_notes(data, menu_ids(data)); }

static void row_trash(GSimpleAction *a, GVariant *p, gpointer data) {
	BerestaNoteList *self = data;
	trash_notes(self, menu_ids(self));
	// the closed menu does not give the focus back to the text: Ctrl+Z is the deletion's now
	if (beresta_actions_lookup(self->menu_focus, "editor") != beresta_trash_undo_get_actions(self->trash_undo))
		self->menu_from_list = TRUE;
}

static void row_restore(GSimpleAction *a, GVariant *p, gpointer data) { restore_notes(data, menu_ids(data)); }

static void row_purge(GSimpleAction *a, GVariant *p, gpointer data) { purge_notes(data, menu_ids(data)); }

static const GActionEntry row_entries[] = {
		{.name = "open-in-window", .activate = row_open},
		{.name = "pin", .activate = row_pin},
		{.name = "move-to", .activate = row_move, .parameter_type = "s"},
		{.name = "export", .activate = row_export},
		{.name = "copy", .activate = row_copy},
		{.name = "trash", .activate = row_trash},
		{.name = "restore", .activate = row_restore},
		{.name = "purge", .activate = row_purge},
};


/* ==== the context menu ==== */

static void append_section(GMenu *menu, GMenu *section) {
	g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
	g_object_unref(section);
}

// docs/ui.md §7.3; note: the one clicked
static GMenuModel *context_menu(BerestaNoteList *self, BerestaNote *note) {
	g_autoptr(GPtrArray) notes = notes_of(self, self->menu_ids);
	GMenu *menu				   = g_menu_new();
	GMenu *s				   = g_menu_new();
	g_menu_append(s, C_("NoteList", "Open in New Window"), "row.open-in-window");
	append_section(menu, s);

	s = g_menu_new();
	if (!note->trashed)
		g_menu_append(s, all_pinned(notes) ? C_("NoteList", "Unpin Note") : C_("NoteList", "Pin Note"), "row.pin");
	// the folders but the clicked note's own (from the trash: all of them); GTK shows no icons
	// in menus (the GNOME way)
	GMenu *to					 = g_menu_new();
	g_autoptr(GPtrArray) folders = beresta_library_folders(self->library);
	for (guint i = 0; i < folders->len; i++) {
		BerestaFolder *f = folders->pdata[i];
		if (!note->trashed && strcmp(note->folder, f->id) == 0)
			continue;
		g_autoptr(GMenuItem) item = g_menu_item_new(folder_name(f), NULL);
		g_menu_item_set_action_and_target_value(item, "row.move-to", g_variant_new_string(f->id));
		g_menu_append_item(to, item);
	}
	if (g_menu_model_get_n_items(G_MENU_MODEL(to)))
		g_menu_append_submenu(s, C_("NoteList", "Move To"), G_MENU_MODEL(to));
	g_object_unref(to);
	g_menu_append(s, C_("NoteList", "Export as Markdown…"), "row.export");
	g_menu_append(s, C_("NoteList", "Copy"), "row.copy");
	append_section(menu, s);

	s = g_menu_new();
	if (note->trashed) {
		g_menu_append(s, C_("NoteList", "Recover"), "row.restore");
		g_menu_append(s, C_("NoteList", "Delete Permanently…"), "row.purge");
	} else
		g_menu_append(s, C_("NoteList", "Delete"), "row.trash");
	append_section(menu, s);
	return G_MENU_MODEL(menu);
}

// a closed popover gives the focus to its parent, the column, which passes it on to whatever
// takes it: it goes back where it was, unless a dialog of the menu's item has it
static gboolean restore_focus(gpointer data) {
	BerestaNoteList *self = data;
	self->menu_idle		  = 0;
	GtkRoot *root		  = gtk_widget_get_root(GTK_WIDGET(self));
	GtkWidget *focus	  = root ? gtk_root_get_focus(root) : NULL;
	if (focus && gtk_widget_get_ancestor(focus, ADW_TYPE_DIALOG))
		return G_SOURCE_REMOVE;
	if (self->menu_from_list)
		gtk_widget_grab_focus(GTK_WIDGET(self->view));
	else if (self->menu_focus && gtk_widget_get_mapped(self->menu_focus))
		gtk_widget_grab_focus(self->menu_focus);
	return G_SOURCE_REMOVE;
}

static void on_menu_closed(GtkPopover *menu, BerestaNoteList *self) {
	if (!self->menu_idle)
		self->menu_idle = g_idle_add(restore_focus, self);
}

// the menu of a row at (x, y) of the list: for its note, or for all the selected ones if it is
// one of them (docs/ui.md §4.7)
static void popup_menu(BerestaNoteList *self, BerestaNoteRow *row, double x, double y) {
	BerestaNote *shown = beresta_note_row_get_note(row);
	if (!shown || !*shown->id)
		return;
	g_autoptr(BerestaNote) note = beresta_library_note(self->library, shown->id);
	if (!note)
		return;
	g_strfreev(self->menu_ids);
	self->menu_ids = is_selected(self, note->id) ? beresta_note_list_get_selected(self) : one_id(note->id);
	if (self->menu)
		gtk_widget_unparent(self->menu);
	// where the focus goes back to when the menu closes
	GtkRoot *root		 = gtk_widget_get_root(GTK_WIDGET(self));
	GtkWidget *focus	 = root ? gtk_root_get_focus(root) : NULL;
	self->menu_from_list = focus_in_list(self);
	g_set_weak_pointer(&self->menu_focus, self->menu_from_list ? NULL : focus);
	g_autoptr(GMenuModel) model = context_menu(self, note);
	self->menu					= gtk_popover_menu_new_from_model_full(model, GTK_POPOVER_MENU_NESTED);
	gtk_widget_set_parent(self->menu, GTK_WIDGET(self));
	gtk_popover_set_has_arrow(GTK_POPOVER(self->menu), FALSE);
	gtk_widget_set_halign(self->menu, GTK_ALIGN_START);
	gtk_popover_set_pointing_to(GTK_POPOVER(self->menu), &(GdkRectangle){(int)x, (int)y, 1, 1});
	g_signal_connect(self->menu, "closed", G_CALLBACK(on_menu_closed), self);
	gtk_popover_popup(GTK_POPOVER(self->menu));
}

static BerestaNoteRow *row_under(BerestaNoteList *self, double x, double y) {
	for (GtkWidget *w = gtk_widget_pick(GTK_WIDGET(self->view), x, y, GTK_PICK_DEFAULT); w && w != GTK_WIDGET(self->view);
			w		  = gtk_widget_get_parent(w)) {
		if (BERESTA_IS_NOTE_ROW(w))
			return BERESTA_NOTE_ROW(w);
		GtkWidget *child = gtk_widget_get_first_child(w);
		if (BERESTA_IS_NOTE_ROW(child))
			return BERESTA_NOTE_ROW(child);
	}
	return NULL;
}

static void on_secondary_click(GtkGestureClick *gesture, int n_press, double x, double y, BerestaNoteList *self) {
	BerestaNoteRow *row = row_under(self, x, y);
	if (!row)
		return; // no menu on the empty space
	gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
	graphene_point_t at;
	if (gtk_widget_compute_point(GTK_WIDGET(self->view), GTK_WIDGET(self), &GRAPHENE_POINT_INIT((float)x, (float)y), &at))
		popup_menu(self, row, at.x, at.y);
}

// a click below the rows keeps the selection and puts the focus in the list, as in Notes
static void on_primary_click(GtkGestureClick *gesture, int n_press, double x, double y, BerestaNoteList *self) {
	if (!row_under(self, x, y))
		gtk_widget_grab_focus(GTK_WIDGET(self->view));
}

// a click on the note selected already changes nothing in the list, but the window may have to show
// it (folded into pages)
static void on_row_clicked(GtkGestureClick *gesture, int n_press, double x, double y, BerestaNoteList *self) {
	BerestaNoteRow *row = row_under(self, x, y);
	BerestaNote *note	= row ? beresta_note_row_get_note(row) : NULL;
	const GdkModifierType state =
			gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture)) & (GDK_CONTROL_MASK | GDK_SHIFT_MASK);
	if (!note || state || n_selected(self) != 1 || g_strcmp0(note->id, self->primary) != 0)
		return;
	self->picked = TRUE;
	g_signal_emit(self, signals[SIGNAL_SELECTION_CHANGED], 0);
	self->picked = FALSE;
}

// a double click (Return is a key of the list's own)
static void on_activate(GtkListView *view, guint position, BerestaNoteList *self) {
	BerestaNote *note = beresta_note_pages_peek(self->pages, position);
	if (note && *note->id)
		gtk_widget_activate_action(GTK_WIDGET(self), "app.open-note", "s", note->id);
}


/* ==== keys of the list ==== */

static gboolean key_delete(GtkWidget *widget, GVariant *args, gpointer data) {
	g_auto(GStrv) ids = beresta_note_list_get_selected(data);
	trash_notes(data, ids);
	return TRUE;
}

static gboolean key_enter(GtkWidget *widget, GVariant *args, gpointer data) {
	if (n_selected(data) == 1)
		g_signal_emit(data, signals[SIGNAL_ACTIVATE_NOTE], 0);
	return TRUE;
}

static gboolean key_tab(GtkWidget *widget, GVariant *args, gpointer data) {
	// no note for the editor: Tab moves the focus on as usual
	if (n_selected(data) != 1)
		return FALSE;
	g_signal_emit(data, signals[SIGNAL_ACTIVATE_NOTE], 0);
	return TRUE;
}

static gboolean key_back_tab(GtkWidget *widget, GVariant *args, gpointer data) {
	g_signal_emit(data, signals[SIGNAL_FOCUS_SIDEBAR], 0);
	return TRUE;
}

static gboolean key_copy(GtkWidget *widget, GVariant *args, gpointer data) {
	g_auto(GStrv) ids = beresta_note_list_get_selected(data);
	copy_notes(data, ids);
	return *ids != NULL;
}

static gboolean key_menu(GtkWidget *widget, GVariant *args, gpointer data) {
	BerestaNoteList *self = data;
	gint position		  = focused_row(self);
	if (position < 0)
		position = self->primary_row;
	BerestaNoteRow *row = position >= 0 ? row_at(self, (guint)position) : NULL;
	graphene_rect_t bounds;
	if (!row || !gtk_widget_compute_bounds(GTK_WIDGET(row), GTK_WIDGET(self), &bounds))
		return FALSE;
	popup_menu(self, row, bounds.origin.x + 24, bounds.origin.y + bounds.size.height / 2);
	return TRUE;
}

static void add_key(GtkShortcutController *keys, const char *triggers, GtkShortcutFunc func, gpointer data) {
	gtk_shortcut_controller_add_shortcut(keys,
			gtk_shortcut_new(gtk_shortcut_trigger_parse_string(triggers), gtk_callback_action_new(func, data, NULL)));
}


/* ==== drag ==== */

static GdkContentProvider *on_drag_prepare(GtkDragSource *drag, double x, double y, BerestaNoteList *self) {
	BerestaNoteRow *row = BERESTA_NOTE_ROW(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(drag)));
	BerestaNote *note	= beresta_note_row_get_note(row);
	if (!note || !*note->id)
		return NULL;
	// a selected row takes the whole selection along
	g_auto(GStrv) ids			 = is_selected(self, note->id) ? beresta_note_list_get_selected(self) : one_id(note->id);
	g_autoptr(GdkPaintable) icon = gtk_widget_paintable_new(GTK_WIDGET(row));
	gtk_drag_source_set_icon(drag, icon, (int)x, (int)y);
	return beresta_note_list_content(self, (const char *const *)ids);
}

// GtkListView keeps some two hundred rows around the visible ones and drops them all when the
// list changes whole (another folder, a search): the rows it drops wait here for its next list
// items rather than being built anew
static void setup_row(GtkSignalListItemFactory *factory, GtkListItem *item, BerestaNoteList *self) {
	GtkWidget *row;
	if (self->spare_rows->len) {
		row = g_ptr_array_steal_index(self->spare_rows, self->spare_rows->len - 1);
		beresta_note_row_set_item(BERESTA_NOTE_ROW(row), item);
	} else {
		row = g_object_ref_sink(beresta_note_row_new(item));
		// inside the app a move (onto a folder or the trash), outside a copy
		GtkDragSource *drag = gtk_drag_source_new();
		gtk_drag_source_set_actions(drag, GDK_ACTION_MOVE | GDK_ACTION_COPY);
		g_signal_connect(drag, "prepare", G_CALLBACK(on_drag_prepare), self);
		gtk_widget_add_controller(row, GTK_EVENT_CONTROLLER(drag));
	}
	gtk_list_item_set_child(item, row);
	g_hash_table_insert(self->item_rows, item, row);
}

// the list item has given its child up by now: the row is known by the item
static void teardown_row(GtkSignalListItemFactory *factory, GtkListItem *item, BerestaNoteList *self) {
	BerestaNoteRow *row = NULL;
	if (!g_hash_table_steal_extended(self->item_rows, item, NULL, (gpointer *)&row))
		return;
	gtk_list_item_set_child(item, NULL);
	beresta_note_row_set_item(row, NULL);
	if (self->spare_rows->len < SPARE_ROWS)
		g_ptr_array_add(self->spare_rows, row);
	else
		g_object_unref(row);
}


/* ==== the object ==== */

// the Delete button goes after the sidebar toggle, which the window packs before it shows the list
static void on_root(GObject *obj, GParamSpec *pspec, gpointer data) {
	BerestaNoteList *self = BERESTA_NOTE_LIST(obj);
	if (gtk_widget_get_root(GTK_WIDGET(self)) && !gtk_widget_get_parent(self->delete_button))
		adw_header_bar_pack_start(self->header, self->delete_button);
}

static GtkWidget *header_button(const char *icon, const char *tooltip, const char *action) {
	GtkWidget *b = gtk_button_new_from_icon_name(icon);
	gtk_widget_set_tooltip_text(b, tooltip);
	gtk_actionable_set_action_name(GTK_ACTIONABLE(b), action);
	// the list keeps the focus (Delete again, the arrows)
	gtk_widget_set_focus_on_click(b, FALSE);
	return b;
}

static GMenuModel *sort_menu(void) {
	GMenu *menu = g_menu_new();
	GMenu *s	= g_menu_new();
	g_menu_append(s, C_("Menu", "Date Edited"), "list.sort::updated");
	g_menu_append(s, C_("Menu", "Date Created"), "list.sort::created");
	g_menu_append(s, C_("Menu", "Sort by Title"), "list.sort::title");
	g_menu_append_section(menu, C_("Menu", "Sort Notes By"), G_MENU_MODEL(s));
	g_object_unref(s);
	return G_MENU_MODEL(menu);
}

static void load_style(void) {
	static gboolean loaded;
	GdkDisplay *display = gdk_display_get_default();
	if (loaded || !display)
		return;
	loaded				= TRUE;
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_string(css, style);
	gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);
}

static void beresta_note_list_dispose(GObject *obj) {
	BerestaNoteList *self = BERESTA_NOTE_LIST(obj);
	if (self->library)
		g_signal_handlers_disconnect_by_data(self->library, self);
	g_signal_handlers_disconnect_by_data(beresta_settings(), self);
	if (self->selection)
		g_signal_handlers_disconnect_by_data(self->selection, self);
	g_clear_handle_id(&self->day_timer, g_source_remove);
	g_clear_handle_id(&self->thumb_idle, g_source_remove);
	g_clear_handle_id(&self->search_timer, g_source_remove);
	g_clear_handle_id(&self->read_retry, g_source_remove);
	self->disposed = TRUE; // a thumbnail still being decoded holds the list until it is done
	g_clear_handle_id(&self->menu_idle, g_source_remove);
	g_clear_weak_pointer(&self->menu_focus);
	if (self->menu) {
		gtk_widget_unparent(self->menu);
		self->menu = NULL;
	}
	G_OBJECT_CLASS(beresta_note_list_parent_class)->dispose(obj);
	g_clear_object(&self->delete_button);
	g_clear_object(&self->selection);
	g_clear_object(&self->pages);
	g_clear_object(&self->trash_undo);
	g_clear_object(&self->library);
	g_clear_object(&self->primary_note);
	g_clear_object(&self->note_actions);
	g_clear_object(&self->list_actions);
	g_clear_object(&self->row_actions);
}

static void beresta_note_list_finalize(GObject *obj) {
	BerestaNoteList *self = BERESTA_NOTE_LIST(obj);
	g_free(self->primary);
	g_free(self->told);
	g_ptr_array_unref(self->others);
	g_strfreev(self->menu_ids);
	g_hash_table_unref(self->rows);
	g_hash_table_unref(self->item_rows);
	g_ptr_array_unref(self->spare_rows);
	g_hash_table_unref(self->folders);
	g_hash_table_unref(self->thumbs);
	g_hash_table_unref(self->thumb_wanted);
	g_queue_clear_full(&self->thumb_queue, g_free);
	G_OBJECT_CLASS(beresta_note_list_parent_class)->finalize(obj);
}

static void beresta_note_list_class_init(BerestaNoteListClass *klass) {
	G_OBJECT_CLASS(klass)->dispose	= beresta_note_list_dispose;
	G_OBJECT_CLASS(klass)->finalize = beresta_note_list_finalize;
	signals[SIGNAL_SELECTION_CHANGED] =
			g_signal_new("selection-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_ACTIVATE_NOTE] =
			g_signal_new("activate-note", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_FOCUS_SIDEBAR] =
			g_signal_new("focus-sidebar", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_NOTE_CREATED] =
			g_signal_new("note-created", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static GtkWidget *build_header(BerestaNoteList *self) {
	self->header		= ADW_HEADER_BAR(adw_header_bar_new());
	self->delete_button = g_object_ref_sink(header_button("user-trash-symbolic", C_("Window", "Delete"), "note.trash"));
	adw_header_bar_pack_end(self->header, header_button("document-edit-symbolic", C_("Window", "New Note"), "list.new-note"));
	self->sort_button = gtk_menu_button_new();
	gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(self->sort_button), "view-sort-descending-symbolic");
	gtk_widget_set_tooltip_text(self->sort_button, C_("Menu", "Sort Notes By"));
	g_autoptr(GMenuModel) sort = sort_menu();
	gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(self->sort_button), sort);
	gtk_widget_set_focus_on_click(self->sort_button, FALSE);
	adw_header_bar_pack_end(self->header, self->sort_button);
	g_signal_connect(self, "notify::root", G_CALLBACK(on_root), NULL);
	return GTK_WIDGET(self->header);
}

// the search, under the header (docs/ui.md §7.2); a pause after the last key (§4.4), which is
// ours: "search-changed" would delay the emptied field too
static GtkWidget *build_search(BerestaNoteList *self) {
	self->search = GTK_SEARCH_ENTRY(gtk_search_entry_new());
	gtk_search_entry_set_placeholder_text(self->search, C_("Window", "Search"));
	gtk_widget_set_hexpand(GTK_WIDGET(self->search), TRUE);
	// Ctrl+Z in the field is its own, not the deleted notes'
	g_autoptr(GSimpleActionGroup) none = g_simple_action_group_new();
	beresta_actions_register_lookup(GTK_WIDGET(self->search), "editor", G_ACTION_GROUP(none));
	g_signal_connect(self->search, "changed", G_CALLBACK(on_search_text), self);
	g_signal_connect(self->search, "stop-search", G_CALLBACK(on_stop_search), self);
	g_signal_connect(self->search, "activate", G_CALLBACK(on_search_activate), self);
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_margin_start(bar, 12);
	gtk_widget_set_margin_end(bar, 12);
	gtk_widget_set_margin_bottom(bar, 6);
	gtk_box_append(GTK_BOX(bar), GTK_WIDGET(self->search));
	return bar;
}

static GtkWidget *build_rows(BerestaNoteList *self) {
	GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
	g_signal_connect(factory, "setup", G_CALLBACK(setup_row), self);
	g_signal_connect(factory, "bind", G_CALLBACK(bind_row), self);
	g_signal_connect(factory, "unbind", G_CALLBACK(unbind_row), self);
	g_signal_connect(factory, "teardown", G_CALLBACK(teardown_row), self);
	self->view = GTK_LIST_VIEW(gtk_list_view_new(NULL, factory));
	gtk_widget_add_css_class(GTK_WIDGET(self->view), "navigation-sidebar");
	gtk_widget_add_css_class(GTK_WIDGET(self->view), "notes");
	gtk_accessible_update_property(GTK_ACCESSIBLE(self->view), GTK_ACCESSIBLE_PROPERTY_LABEL, C_("NoteList", "Notes"), -1);
	g_signal_connect(self->view, "activate", G_CALLBACK(on_activate), self);

	GtkGesture *secondary = gtk_gesture_click_new();
	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(secondary), GDK_BUTTON_SECONDARY);
	g_signal_connect(secondary, "pressed", G_CALLBACK(on_secondary_click), self);
	gtk_widget_add_controller(GTK_WIDGET(self->view), GTK_EVENT_CONTROLLER(secondary));
	GtkGesture *primary = gtk_gesture_click_new();
	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(primary), GDK_BUTTON_PRIMARY);
	g_signal_connect(primary, "pressed", G_CALLBACK(on_primary_click), self);
	gtk_widget_add_controller(GTK_WIDGET(self->view), GTK_EVENT_CONTROLLER(primary));

	// sees the click before the row takes it, and leaves it to the row
	GtkGesture *again = gtk_gesture_click_new();
	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(again), GDK_BUTTON_PRIMARY);
	gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(again), GTK_PHASE_CAPTURE);
	g_signal_connect(again, "released", G_CALLBACK(on_row_clicked), self);
	gtk_widget_add_controller(GTK_WIDGET(self->view), GTK_EVENT_CONTROLLER(again));

	// before the rows' own keys (Return activates a row); local, so text fields keep theirs
	GtkShortcutController *keys = GTK_SHORTCUT_CONTROLLER(gtk_shortcut_controller_new());
	gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(keys), GTK_PHASE_CAPTURE);
	add_key(keys, "Delete|KP_Delete|BackSpace", key_delete, self);
	add_key(keys, "Return|KP_Enter|ISO_Enter", key_enter, self);
	add_key(keys, "<Shift>Tab|<Shift>ISO_Left_Tab|<Shift>KP_Tab", key_back_tab, self);
	add_key(keys, "Tab|KP_Tab", key_tab, self);
	add_key(keys, "<Control>c|<Control>Insert", key_copy, self);
	add_key(keys, "<Shift>F10|Menu", key_menu, self);
	gtk_widget_add_controller(GTK_WIDGET(self->view), GTK_EVENT_CONTROLLER(keys));

	GtkWidget *scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(self->view));

	// the empty list says so in its middle (docs/ui.md §4.12)
	self->empty = ADW_STATUS_PAGE(adw_status_page_new());
	gtk_widget_add_css_class(GTK_WIDGET(self->empty), "compact");
	gtk_widget_add_css_class(GTK_WIDGET(self->empty), "dim-label");
	gtk_widget_set_can_target(GTK_WIDGET(self->empty), FALSE);
	gtk_widget_set_visible(GTK_WIDGET(self->empty), FALSE);
	GtkWidget *overlay = gtk_overlay_new();
	gtk_overlay_set_child(GTK_OVERLAY(overlay), scroll);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), GTK_WIDGET(self->empty));
	return overlay;
}

static void unref_maybe(gpointer object) {
	if (object)
		g_object_unref(object);
}

static GSimpleActionGroup *action_group(const GActionEntry *entries, gsize n, BerestaNoteList *self) {
	GSimpleActionGroup *group = g_simple_action_group_new();
	g_action_map_add_action_entries(G_ACTION_MAP(group), entries, (gint)n, self);
	return group;
}

static void beresta_note_list_init(BerestaNoteList *self) {
	load_style();
	self->primary_row  = -1;
	self->others	   = g_ptr_array_new_with_free_func(g_free);
	self->rows		   = g_hash_table_new(NULL, NULL);
	self->item_rows	   = g_hash_table_new_full(NULL, NULL, NULL, g_object_unref);
	self->spare_rows   = g_ptr_array_new_with_free_func(g_object_unref);
	self->folders	   = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->thumbs	   = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, unref_maybe);
	self->thumb_wanted = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

	// the groups before any child (app/actions.h)
	self->note_actions = action_group(note_entries, G_N_ELEMENTS(note_entries), self);
	self->list_actions = action_group(list_entries, G_N_ELEMENTS(list_entries), self);
	self->row_actions  = action_group(row_entries, G_N_ELEMENTS(row_entries), self);
	beresta_actions_register(GTK_WIDGET(self), "note", G_ACTION_GROUP(self->note_actions));
	beresta_actions_register(GTK_WIDGET(self), "list", G_ACTION_GROUP(self->list_actions));
	gtk_widget_insert_action_group(GTK_WIDGET(self), "row", G_ACTION_GROUP(self->row_actions));

	GtkWidget *view = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), build_header(self));
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), build_search(self));
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), build_rows(self));
	adw_bin_set_child(ADW_BIN(self), view);
}

GtkWidget *beresta_note_list_new(BerestaLibrary *library) {
	BerestaNoteList *self			 = g_object_new(BERESTA_TYPE_NOTE_LIST, NULL);
	self->library					 = g_object_ref(library);
	g_autoptr(BerestaTrashUndo) undo = beresta_trash_undo_new(library);
	beresta_note_list_set_trash_undo(self, undo);
	self->pages		= beresta_note_pages_new(library);
	g_signal_connect(self->pages, "changed-in-place", G_CALLBACK(on_changed_in_place), self);
	g_signal_connect_swapped(self->pages, "read-failed", G_CALLBACK(retry_read), self);
	self->selection = GTK_SELECTION_MODEL(gtk_multi_selection_new(G_LIST_MODEL(g_object_ref(self->pages))));
	g_signal_connect(self->selection, "selection-changed", G_CALLBACK(on_selection_changed), self);
	gtk_list_view_set_model(self->view, self->selection);

	g_signal_connect(beresta_settings(), "changed::sort-order", G_CALLBACK(on_order_changed), self);
	g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(self->list_actions), "sort")),
			g_variant_new_string(order_nick(settings_order())));
	g_signal_connect(library, "changed", G_CALLBACK(on_library_changed), self);
	schedule_new_day(self);

	g_autoptr(BerestaSource) all = beresta_source_new(BERESTA_SOURCE_ALL, NULL);
	beresta_note_list_set_source(self, all);
	return GTK_WIDGET(self);
}

void beresta_note_list_set_trash_undo(BerestaNoteList *self, BerestaTrashUndo *undo) {
	g_set_object(&self->trash_undo, undo);
	beresta_actions_register_lookup(GTK_WIDGET(self), "editor", beresta_trash_undo_get_actions(undo));
}

gboolean beresta_note_list_get_picked(BerestaNoteList *self) { return self->picked; }

AdwHeaderBar *beresta_note_list_get_header(BerestaNoteList *self) { return self->header; }

const char *beresta_note_list_get_primary(BerestaNoteList *self) { return self->primary; }

guint beresta_note_list_get_n_selected(BerestaNoteList *self) { return n_selected(self); }

GListModel *beresta_note_list_get_model(BerestaNoteList *self) { return G_LIST_MODEL(self->pages); }

GtkSelectionModel *beresta_note_list_get_selection(BerestaNoteList *self) { return self->selection; }

void beresta_note_list_focus(BerestaNoteList *self) {
	gtk_widget_grab_focus(GTK_WIDGET(self->view));
	if (self->primary_row >= 0)
		gtk_list_view_scroll_to(self->view, (guint)self->primary_row, GTK_LIST_SCROLL_FOCUS, NULL);
	else if (n_notes(self))
		gtk_list_view_scroll_to(self->view, 0, GTK_LIST_SCROLL_FOCUS | GTK_LIST_SCROLL_SELECT, NULL);
}

void beresta_note_list_focus_search(BerestaNoteList *self) { gtk_widget_grab_focus(GTK_WIDGET(self->search)); }
