#include "sidebar/sidebar.h"

#include <string.h>

#include "app/actions.h"
#include "core/errors.h"
#include "core/i18n.h"
#include "core/settings.h"

// the line that shows where a dragged folder goes (libadwaita has none for a list box); the row
// under a drag is highlighted, not the whole list around it
static const char *const sidebar_css = ".beresta-sidebar row.drop-before { box-shadow: inset 0 2px var(--accent-bg-color); }\n"
									   ".beresta-sidebar row.drop-after { box-shadow: inset 0 -2px var(--accent-bg-color); }\n"
									   ".beresta-sidebar list:drop(active) { box-shadow: none; }\n";

// a folder dragged to another place among the folders: its id, within the sidebar only (notes
// dragged from the list are BERESTA_TYPE_NOTE_IDS)
static GType folder_drag_get_type(void) {
	static gsize type;
	if (g_once_init_enter(&type))
		g_once_init_leave(&type, g_boxed_type_register_static(g_intern_static_string("BerestaSidebarFolderDrag"), (GBoxedCopyFunc)g_strdup,
										 (GBoxedFreeFunc)g_free));
	return type;
}


/* ==== rows ==== */

typedef enum {
	ROW_HEADER, // a section's title: collapses it, never selected
	ROW_ALL,
	ROW_FOLDER,
	ROW_TRASH,
	ROW_TAG,
} RowKind;

enum { SECTION_FOLDERS, SECTION_TAGS, N_SECTIONS };

// a library that could not be read is read again this long after
#define READ_RETRY_MS 2000

#define BERESTA_TYPE_SIDEBAR_ROW (beresta_sidebar_row_get_type())
G_DECLARE_FINAL_TYPE(BerestaSidebarRow, beresta_sidebar_row, BERESTA, SIDEBAR_ROW, GtkListBoxRow)

struct _BerestaSidebarRow {
	GtkListBoxRow parent_instance;
	RowKind kind;
	int section;
	char *key;			   // the same row across reloads
	BerestaSource *source; // NULL for a header
	char *title;
	guint count;
	GtkBox *box;
	GtkImage *icon; // a header's: its arrow
	GtkLabel *label;
	GtkLabel *count_label; // NULL for a header
	GtkWidget *entry;	   // while the folder is renamed in place
	double drag_x, drag_y; // where a drag of the row started
};

G_DEFINE_FINAL_TYPE(BerestaSidebarRow, beresta_sidebar_row, GTK_TYPE_LIST_BOX_ROW)

static void beresta_sidebar_row_finalize(GObject *obj) {
	BerestaSidebarRow *row = BERESTA_SIDEBAR_ROW(obj);
	g_free(row->key);
	g_free(row->title);
	beresta_source_free(row->source);
	G_OBJECT_CLASS(beresta_sidebar_row_parent_class)->finalize(obj);
}

static void beresta_sidebar_row_class_init(BerestaSidebarRowClass *klass) {
	G_OBJECT_CLASS(klass)->finalize = beresta_sidebar_row_finalize;
}

static void beresta_sidebar_row_init(BerestaSidebarRow *row) {}

// the default folder ("Notes") is not renamed, moved or deleted
static gboolean row_is_user_folder(BerestaSidebarRow *row) { return row && row->kind == ROW_FOLDER && *row->source->value; }

// what a row shows, read from the library
typedef struct {
	RowKind kind;
	int section;
	BerestaSource *source; // NULL for a header
	char *title;
	guint count;
} Item;

// takes source and title
static Item *item_new(RowKind kind, int section, BerestaSource *source, char *title, guint count) {
	Item *it	= g_new0(Item, 1);
	it->kind	= kind;
	it->section = section;
	it->source	= source;
	it->title	= title;
	it->count	= count;
	return it;
}

static void item_free(Item *it) {
	beresta_source_free(it->source);
	g_free(it->title);
	g_free(it);
}

static char *key_of(RowKind kind, int section, const BerestaSource *src) {
	if (kind == ROW_HEADER)
		return g_strdup_printf("section:%d", section);
	// a tag is the same whatever its case
	if (src->kind == BERESTA_SOURCE_TAG) {
		g_autofree char *tag = g_utf8_casefold(src->value, -1);
		return g_strconcat("tag:", tag, NULL);
	}
	return beresta_source_to_string(src);
}

static const char *icon_of(RowKind kind) {
	switch (kind) {
	case ROW_ALL:
		return "text-x-generic-symbolic";
	case ROW_FOLDER:
		return "folder-symbolic";
	case ROW_TRASH:
		return "user-trash-symbolic";
	case ROW_TAG:
		return "hashtag-symbolic"; // ours (data/resources/icons): Adwaita has no "#"
	case ROW_HEADER:
		break;
	}
	return NULL;
}

static void row_set(BerestaSidebarRow *row, const Item *it) {
	if (g_strcmp0(row->title, it->title) != 0) {
		g_free(row->title);
		row->title = g_strdup(it->title);
		gtk_label_set_text(row->label, it->title);
	}
	if (it->source) { // a tag keeps the spelling the core gives now
		beresta_source_free(row->source);
		row->source = beresta_source_copy(it->source);
	}
	if (!row->count_label)
		return;
	row->count			 = it->count;
	g_autofree char *num = g_strdup_printf("%'u", it->count);
	gtk_label_set_text(row->count_label, num);
	gtk_widget_set_visible(GTK_WIDGET(row->count_label), it->count > 0 && !row->entry);
}

static void add_drag_source(BerestaSidebarRow *row);

static BerestaSidebarRow *row_new(const Item *it) {
	BerestaSidebarRow *row = g_object_new(BERESTA_TYPE_SIDEBAR_ROW, NULL);
	row->kind			   = it->kind;
	row->section		   = it->section;
	row->key			   = key_of(it->kind, it->section, it->source);
	row->box			   = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
	row->label			   = GTK_LABEL(gtk_label_new(NULL));
	gtk_label_set_xalign(row->label, 0);
	gtk_label_set_ellipsize(row->label, PANGO_ELLIPSIZE_END);
	gtk_widget_set_hexpand(GTK_WIDGET(row->label), TRUE);

	if (it->kind == ROW_HEADER) {
		gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
		gtk_widget_add_css_class(GTK_WIDGET(row), "section-header");
		gtk_widget_add_css_class(GTK_WIDGET(row->label), "caption-heading");
		gtk_widget_add_css_class(GTK_WIDGET(row->label), "dimmed");
		row->icon = GTK_IMAGE(gtk_image_new_from_icon_name("pan-down-symbolic"));
		gtk_widget_add_css_class(GTK_WIDGET(row->icon), "dimmed");
		gtk_box_append(row->box, GTK_WIDGET(row->label));
		gtk_box_append(row->box, GTK_WIDGET(row->icon));
		if (it->section > 0) // the sections apart
			gtk_widget_set_margin_top(GTK_WIDGET(row), 12);
	} else {
		row->icon = GTK_IMAGE(gtk_image_new_from_icon_name(icon_of(it->kind)));
		gtk_widget_set_size_request(GTK_WIDGET(row->icon), 18, -1);
		gtk_widget_set_margin_start(GTK_WIDGET(row->icon), 2);
		gtk_widget_set_margin_end(GTK_WIDGET(row->icon), 8);
		row->count_label = GTK_LABEL(gtk_label_new(NULL));
		gtk_label_set_xalign(row->count_label, 1);
		gtk_widget_set_margin_start(GTK_WIDGET(row->count_label), 6);
		gtk_widget_add_css_class(GTK_WIDGET(row->count_label), "numeric");
		gtk_widget_add_css_class(GTK_WIDGET(row->count_label), "caption");
		gtk_widget_add_css_class(GTK_WIDGET(row->count_label), "dimmed");
		gtk_box_append(row->box, GTK_WIDGET(row->icon));
		gtk_box_append(row->box, GTK_WIDGET(row->label));
		gtk_box_append(row->box, GTK_WIDGET(row->count_label));
	}
	gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), GTK_WIDGET(row->box));
	row_set(row, it);
	if (row_is_user_folder(row))
		add_drag_source(row);
	return row;
}


/* ==== the sidebar ==== */

struct _BerestaSidebar {
	AdwBin parent_instance;
	BerestaLibrary *library;
	BerestaTrashUndo *trash_undo;
	GSimpleActionGroup *actions;
	GtkListBox *list;
	GtkPopoverMenu *menu;
	BerestaSource *source;
	guint all_count, trash_count;
	gboolean collapsed[N_SECTIONS]; // until the app quits
	gboolean quiet;					// the selection changes by code, not by the user
	gboolean stale;					// a change came while a folder was renamed
	guint reload_idle;
	guint read_retry; // the library could not be read: again after a moment
	guint rename_idle;
	guint rename_left;			  // the focus left the name: the rename ends on the next turn
	char *rename_later;			  // a folder to rename once the click or menu is done
	BerestaSidebarRow *renaming;  // the row renamed in place
	BerestaSidebarRow *drop_line; // the row that shows where a dragged folder goes
};

G_DEFINE_FINAL_TYPE(BerestaSidebar, beresta_sidebar, ADW_TYPE_BIN)

enum { SIGNAL_SOURCE_CHANGED, SIGNAL_FOCUS_LIST, N_SIGNALS };
static guint signals[N_SIGNALS];

static void end_rename(BerestaSidebar *self, gboolean commit);

static BerestaSidebarRow *row_at(BerestaSidebar *self, int i) {
	GtkListBoxRow *r = gtk_list_box_get_row_at_index(self->list, i);
	return r ? BERESTA_SIDEBAR_ROW(r) : NULL;
}

static BerestaSidebarRow *row_at_y(BerestaSidebar *self, double y) {
	GtkListBoxRow *r = gtk_list_box_get_row_at_y(self->list, (int)y);
	return r ? BERESTA_SIDEBAR_ROW(r) : NULL;
}

static BerestaSidebarRow *row_for(BerestaSidebar *self, const BerestaSource *src) {
	BerestaSidebarRow *row;
	for (int i = 0; (row = row_at(self, i)); i++)
		if (row->source && beresta_source_equal(row->source, src))
			return row;
	return NULL;
}

static BerestaSidebarRow *row_for_folder(BerestaSidebar *self, const char *id) {
	if (!id)
		return NULL;
	g_autoptr(BerestaSource) src = beresta_source_new(BERESTA_SOURCE_FOLDER, id);
	return row_for(self, src);
}

static BerestaSidebarRow *row_with_key(BerestaSidebar *self, const char *key, int from) {
	BerestaSidebarRow *row;
	for (int i = from; (row = row_at(self, i)); i++)
		if (strcmp(row->key, key) == 0)
			return row;
	return NULL;
}

// the row that has the focus (or a widget in it), NULL if the focus is elsewhere
static BerestaSidebarRow *focus_row(BerestaSidebar *self) {
	GtkRoot *root	 = gtk_widget_get_root(GTK_WIDGET(self));
	GtkWidget *focus = root ? gtk_root_get_focus(root) : NULL;
	GtkWidget *row	 = focus ? gtk_widget_get_ancestor(focus, BERESTA_TYPE_SIDEBAR_ROW) : NULL;
	return row && gtk_widget_is_ancestor(row, GTK_WIDGET(self->list)) ? BERESTA_SIDEBAR_ROW(row) : NULL;
}

static void set_source(BerestaSidebar *self, const BerestaSource *src) {
	BerestaSource *old = self->source;
	self->source	   = beresta_source_copy(src);
	beresta_source_free(old);
	g_autofree char *text = beresta_source_to_string(self->source);
	g_settings_set_string(beresta_settings(), "source", text);
}

static void show_selection(BerestaSidebar *self) {
	BerestaSidebarRow *row = row_for(self, self->source);
	self->quiet			   = TRUE;
	if (!row)
		gtk_list_box_unselect_all(self->list);
	else if (gtk_list_box_get_selected_row(self->list) != GTK_LIST_BOX_ROW(row))
		gtk_list_box_select_row(self->list, GTK_LIST_BOX_ROW(row));
	self->quiet = FALSE;
}

// the rows of collapsed sections hidden, the headers' arrows
static void update_sections(BerestaSidebar *self) {
	BerestaSidebarRow *row;
	for (int i = 0; (row = row_at(self, i)); i++) {
		gboolean collapsed = self->collapsed[row->section];
		if (row->kind != ROW_HEADER) {
			gtk_widget_set_visible(GTK_WIDGET(row), !collapsed);
			continue;
		}
		gtk_image_set_from_icon_name(row->icon, collapsed ? "pan-end-symbolic" : "pan-down-symbolic");
		gtk_accessible_update_state(GTK_ACCESSIBLE(row), GTK_ACCESSIBLE_STATE_EXPANDED, !collapsed, -1);
	}
}


/* ==== reading the library ==== */

static GPtrArray *read_items(BerestaSidebar *self) {
	GPtrArray *items				= g_ptr_array_new_with_free_func((GDestroyNotify)item_free);
	g_autoptr(BerestaSource) trash	= beresta_source_new(BERESTA_SOURCE_TRASH, NULL);
	const struct brs_note_query_t q = beresta_source_query(trash, BRS_ORDER_UPDATED);
	self->all_count					= beresta_library_note_count(self->library, NULL);
	self->trash_count				= beresta_library_note_count(self->library, &q);

	g_ptr_array_add(items, item_new(ROW_HEADER, SECTION_FOLDERS, NULL, g_strdup(C_("Sidebar", "Folders")), 0));
	g_ptr_array_add(items, item_new(ROW_ALL, SECTION_FOLDERS, beresta_source_new(BERESTA_SOURCE_ALL, NULL),
								   g_strdup(C_("Sidebar", "All Notes")), self->all_count));
	g_autoptr(GPtrArray) folders = beresta_library_folders(self->library);
	for (guint i = 0; i < folders->len; i++) {
		BerestaFolder *f = folders->pdata[i];
		g_ptr_array_add(items, item_new(ROW_FOLDER, SECTION_FOLDERS, beresta_source_new(BERESTA_SOURCE_FOLDER, f->id),
									   g_strdup(beresta_folder_is_default(f) ? C_("Sidebar", "Notes") : f->name), f->notes));
	}
	// an empty Recently Deleted stays while selected, not to pull the ground from under the user
	if (self->trash_count || self->source->kind == BERESTA_SOURCE_TRASH)
		g_ptr_array_add(items, item_new(ROW_TRASH, SECTION_FOLDERS, beresta_source_new(BERESTA_SOURCE_TRASH, NULL),
									   g_strdup(C_("Sidebar", "Recently Deleted")), self->trash_count));

	g_autoptr(GPtrArray) tags = beresta_library_tags(self->library);
	if (tags->len)
		g_ptr_array_add(items, item_new(ROW_HEADER, SECTION_TAGS, NULL, g_strdup(C_("Sidebar", "Tags")), 0));
	for (guint i = 0; i < tags->len; i++) {
		BerestaTag *t = tags->pdata[i];
		g_ptr_array_add(items, item_new(ROW_TAG, SECTION_TAGS, beresta_source_new(BERESTA_SOURCE_TAG, t->name),
									   g_strconcat("#", t->name, NULL), t->notes));
	}
	return items;
}

// the rows become the items: a row that stays is kept (and its focus), moved if it must be
static void set_rows(BerestaSidebar *self, GPtrArray *items) {
	self->quiet = TRUE;
	for (guint i = 0; i < items->len; i++) {
		const Item *it		   = items->pdata[i];
		g_autofree char *key   = key_of(it->kind, it->section, it->source);
		BerestaSidebarRow *row = row_at(self, (int)i);
		if (!row || strcmp(row->key, key) != 0) {
			BerestaSidebarRow *old = row_with_key(self, key, (int)i + 1);
			if (old) {
				// a folder put elsewhere
				g_object_ref(old);
				gtk_list_box_remove(self->list, GTK_WIDGET(old));
				gtk_list_box_insert(self->list, GTK_WIDGET(old), (int)i);
				g_object_unref(old);
				row = old;
			} else {
				row = row_new(it);
				gtk_list_box_insert(self->list, GTK_WIDGET(row), (int)i);
			}
		}
		row_set(row, it);
	}
	// what is left after them is gone
	for (BerestaSidebarRow *row; (row = row_at(self, (int)items->len));) {
		if (row == self->drop_line)
			self->drop_line = NULL;
		gtk_list_box_remove(self->list, GTK_WIDGET(row));
	}
	self->quiet = FALSE;
	update_sections(self);
}

static void reload(BerestaSidebar *self);

static gboolean read_retry_cb(gpointer data) {
	BerestaSidebar *self = data;
	self->read_retry	 = 0;
	reload(self);
	return G_SOURCE_REMOVE;
}

static void reload(BerestaSidebar *self) {
	// not under the user's fingers: after the rename
	if (self->renaming) {
		self->stale = TRUE;
		return;
	}
	self->stale = FALSE;
	g_clear_handle_id(&self->reload_idle, g_source_remove);

	BerestaSidebarRow *had	 = focus_row(self);
	g_autofree char *had_key = had ? g_strdup(had->key) : NULL;
	const guint had_all = self->all_count, had_trash = self->trash_count;
	beresta_library_take_read_error(self->library);
	g_autoptr(GPtrArray) items = read_items(self);
	if (beresta_library_take_read_error(self->library)) {
		// not read (the database held by another program, a disk error): what came is not the
		// library, its folders and tags would look gone. The rows stay, read again after a moment
		self->all_count	  = had_all;
		self->trash_count = had_trash;
		if (!self->read_retry)
			self->read_retry = g_timeout_add(READ_RETRY_MS, read_retry_cb, self);
		return;
	}
	set_rows(self, items);
	gboolean gone = !row_for(self, self->source);
	if (gone) {
		// the folder was deleted (here or on another device), the tag left its last note
		g_autoptr(BerestaSource) all = beresta_source_new(BERESTA_SOURCE_ALL, NULL);
		set_source(self, all);
	}
	show_selection(self);
	// a row with the focus went (or moved): the focus stays in the sidebar
	if (had_key && !focus_row(self)) {
		BerestaSidebarRow *row = row_with_key(self, had_key, 0);
		if (!row || !gtk_widget_get_visible(GTK_WIDGET(row)))
			row = row_for(self, self->source);
		if (row)
			gtk_widget_grab_focus(GTK_WIDGET(row));
	}
	if (gone)
		g_signal_emit(self, signals[SIGNAL_SOURCE_CHANGED], 0);
}

static gboolean reload_now(gpointer data) {
	BerestaSidebar *self = data;
	self->reload_idle	 = 0;
	reload(self);
	return G_SOURCE_REMOVE;
}

// not inside a signal of the list box or of a row that may go
static void reload_later(BerestaSidebar *self) {
	if (!self->reload_idle)
		self->reload_idle = g_idle_add(reload_now, self);
}

static void on_changed(BerestaLibrary *library, const BerestaChanges *changes, BerestaSidebar *self) {
	gboolean changed = g_hash_table_size(changes->folders) || changes->tags || g_hash_table_size(changes->gone);
	// typing changes a note every second: then only when a count moved
	if (!changed && g_hash_table_size(changes->notes)) {
		g_autoptr(BerestaSource) trash	= beresta_source_new(BERESTA_SOURCE_TRASH, NULL);
		const struct brs_note_query_t q = beresta_source_query(trash, BRS_ORDER_UPDATED);
		changed							= beresta_library_note_count(library, NULL) != self->all_count ||
				  beresta_library_note_count(library, &q) != self->trash_count;
	}
	if (changed)
		reload(self);
}


/* ==== selection ==== */

static void on_row_selected(GtkListBox *list, GtkListBoxRow *r, BerestaSidebar *self) {
	if (self->quiet || !r)
		return;
	BerestaSidebarRow *row = BERESTA_SIDEBAR_ROW(r);
	if (!row->source || beresta_source_equal(row->source, self->source))
		return;
	gboolean from_trash = self->source->kind == BERESTA_SOURCE_TRASH;
	set_source(self, row->source);
	g_signal_emit(self, signals[SIGNAL_SOURCE_CHANGED], 0);
	// the empty Recently Deleted was there only while selected
	if (from_trash && !self->trash_count)
		reload_later(self);
}

// a section's header collapses or expands it
static void on_row_activated(GtkListBox *list, GtkListBoxRow *r, BerestaSidebar *self) {
	BerestaSidebarRow *row = BERESTA_SIDEBAR_ROW(r);
	if (row->kind != ROW_HEADER)
		return;
	self->collapsed[row->section] = !self->collapsed[row->section];
	update_sections(self);
}

// the user's choice, as a click would make it
static void choose(BerestaSidebar *self, BerestaSidebarRow *row) {
	if (beresta_source_equal(row->source, self->source))
		return;
	gboolean from_trash = self->source->kind == BERESTA_SOURCE_TRASH;
	set_source(self, row->source);
	show_selection(self);
	g_signal_emit(self, signals[SIGNAL_SOURCE_CHANGED], 0);
	if (from_trash && !self->trash_count)
		reload_later(self);
}


/* ==== dialogs ==== */

static void present(BerestaSidebar *self, AdwDialog *dialog) {
	adw_dialog_present(dialog, gtk_widget_get_root(GTK_WIDGET(self)) ? GTK_WIDGET(self) : NULL);
}

static void begin_rename(BerestaSidebar *self, BerestaSidebarRow *row);
static void reveal(BerestaSidebar *self);

static void on_error_closed(AdwDialog *dialog, BerestaSidebar *self) {
	// the name was refused: the user types another
	begin_rename(self, row_for_folder(self, g_object_get_data(G_OBJECT(dialog), "rename")));
}

// what went wrong (the core's message under it); rename: the folder whose rename failed, renamed
// again once the alert is closed
static void show_error_about(BerestaSidebar *self, const char *heading, const GError *error, const char *rename) {
	AdwDialog *dialog;
	if (beresta_error_code(error) == BRS_ERR_CONFLICT)
		dialog = adw_alert_dialog_new(C_("Sidebar", "A folder with this name already exists."),
				C_("Sidebar", "Please choose a different name."));
	else
		dialog = adw_alert_dialog_new(heading, error ? error->message : NULL);
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "ok", C_("Sidebar", "OK"));
	if (rename) {
		g_object_set_data_full(G_OBJECT(dialog), "rename", g_strdup(rename), g_free);
		g_signal_connect_object(dialog, "closed", G_CALLBACK(on_error_closed), self, 0);
	}
	present(self, dialog);
}

static void show_error(BerestaSidebar *self, const GError *error, const char *rename) {
	show_error_about(self, C_("Sidebar", "The folder could not be changed."), error, rename);
}

static void on_delete_response(AdwAlertDialog *dialog, const char *response, BerestaSidebar *self) {
	g_autoptr(GError) error = NULL;
	if (!beresta_sidebar_delete_folder(self, g_object_get_data(G_OBJECT(dialog), "folder"), &error))
		show_error(self, error, NULL);
}

static void ask_delete(BerestaSidebar *self, BerestaSidebarRow *row) {
	if (!row_is_user_folder(row))
		return;
	g_autofree char *heading = g_strdup_printf(C_("Sidebar", "Delete the folder “%s”?"), row->title);
	AdwDialog *dialog = adw_alert_dialog_new(heading, row->count ? C_("Sidebar", "Its notes will be moved to Recently Deleted.") : NULL);
	AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog);
	adw_alert_dialog_add_responses(alert, "cancel", C_("Sidebar", "Cancel"), "delete", C_("Sidebar", "Delete"), NULL);
	adw_alert_dialog_set_response_appearance(alert, "delete", ADW_RESPONSE_DESTRUCTIVE);
	// GNOME HIG: a destructive response is never the default one
	adw_alert_dialog_set_default_response(alert, "cancel");
	adw_alert_dialog_set_close_response(alert, "cancel");
	g_object_set_data_full(G_OBJECT(dialog), "folder", g_strdup(row->source->value), g_free);
	g_signal_connect_object(dialog, "response::delete", G_CALLBACK(on_delete_response), self, 0);
	present(self, dialog);
}


/* ==== renaming in place ==== */

static void on_rename_activate(GtkEntry *entry, BerestaSidebar *self) { end_rename(self, TRUE); }

// Escape gives the old name back
static gboolean on_rename_key(GtkEventControllerKey *keys, guint keyval, guint keycode, GdkModifierType state, BerestaSidebar *self) {
	if (keyval != GDK_KEY_Escape)
		return FALSE;
	end_rename(self, FALSE);
	return TRUE;
}

static gboolean rename_left(gpointer data) {
	BerestaSidebar *self = data;
	self->rename_left	 = 0;
	end_rename(self, TRUE);
	return G_SOURCE_REMOVE;
}

// the focus goes elsewhere: the name is taken. On the next turn: GTK is still walking from the
// entry up its parents to tell them the focus left, and ending the rename here takes the entry
// from under it (a critical in a window that is active, and the entry's memory read after it
// was freed)
static void on_rename_leave(GtkEventControllerFocus *focus, BerestaSidebar *self) {
	if (self->renaming && !self->rename_left)
		self->rename_left = g_idle_add(rename_left, self);
}

static void begin_rename(BerestaSidebar *self, BerestaSidebarRow *row) {
	if (!row_is_user_folder(row) || row == self->renaming)
		return;
	end_rename(self, TRUE);
	// the folder renamed is the one shown, in an open section (the window hides a sidebar over
	// the list as the source changes: shown again for the name)
	choose(self, row);
	reveal(self);
	if (self->collapsed[row->section]) {
		self->collapsed[row->section] = FALSE;
		update_sections(self);
	}
	GtkWidget *entry = gtk_entry_new();
	// Ctrl+Z in the name is the entry's own, not the deleted notes'
	g_autoptr(GSimpleActionGroup) none = g_simple_action_group_new();
	beresta_actions_register_lookup(entry, "editor", G_ACTION_GROUP(none));
	gtk_editable_set_text(GTK_EDITABLE(entry), row->title);
	gtk_widget_set_hexpand(entry, TRUE);
	gtk_accessible_update_property(GTK_ACCESSIBLE(entry), GTK_ACCESSIBLE_PROPERTY_LABEL, C_("Sidebar", "Rename Folder"), -1);
	g_signal_connect(entry, "activate", G_CALLBACK(on_rename_activate), self);
	GtkEventController *keys = gtk_event_controller_key_new();
	g_signal_connect(keys, "key-pressed", G_CALLBACK(on_rename_key), self);
	gtk_widget_add_controller(entry, keys);
	GtkEventController *focus = gtk_event_controller_focus_new();
	g_signal_connect(focus, "leave", G_CALLBACK(on_rename_leave), self);
	gtk_widget_add_controller(entry, focus);

	gtk_widget_set_visible(GTK_WIDGET(row->label), FALSE);
	gtk_widget_set_visible(GTK_WIDGET(row->count_label), FALSE);
	gtk_box_insert_child_after(row->box, entry, GTK_WIDGET(row->label));
	row->entry	   = entry;
	self->renaming = g_object_ref(row);
	gtk_widget_grab_focus(entry);
	gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
}

// commit: Return or the focus going elsewhere (a name, trimmed, that differs); else Escape
static void end_rename(BerestaSidebar *self, gboolean commit) {
	g_clear_handle_id(&self->rename_left, g_source_remove);
	BerestaSidebarRow *row = self->renaming;
	if (!row)
		return;
	self->renaming		  = NULL; // the entry's focus leaves as it goes: not again
	GtkWidget *entry	  = g_steal_pointer(&row->entry);
	g_autofree char *name = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(entry))));
	GtkRoot *root		  = gtk_widget_get_root(entry);
	GtkWidget *focus	  = root ? gtk_root_get_focus(root) : NULL;
	gboolean had_focus	  = focus && (focus == entry || gtk_widget_is_ancestor(focus, entry));
	gtk_box_remove(row->box, entry);
	gtk_widget_set_visible(GTK_WIDGET(row->label), TRUE);
	gtk_widget_set_visible(GTK_WIDGET(row->count_label), row->count > 0);
	if (had_focus)
		gtk_widget_grab_focus(GTK_WIDGET(row));

	if (commit && *name && strcmp(name, row->title) != 0 && self->library) {
		g_autoptr(GError) error = NULL;
		if (beresta_library_rename_folder(self->library, row->source->value, name, &error)) {
			// shown now, not a turn later with the change event
			g_free(row->title);
			row->title = g_strdup(name);
			gtk_label_set_text(row->label, name);
		} else
			show_error(self, error, row->source->value);
	}
	if (self->stale)
		reload_later(self);
	g_object_unref(row);
}

static gboolean rename_now(gpointer data) {
	BerestaSidebar *self	= data;
	self->rename_idle		= 0;
	g_autofree char *folder = g_steal_pointer(&self->rename_later);
	begin_rename(self, row_for_folder(self, folder));
	return G_SOURCE_REMOVE;
}

// once the click or the menu that asked for it is done with the focus
static void rename_later(BerestaSidebar *self, const char *id) {
	g_free(self->rename_later);
	self->rename_later = g_strdup(id);
	if (!self->rename_idle)
		self->rename_idle = g_idle_add(rename_now, self);
}

// a double click renames a folder
static void on_click_released(GtkGestureClick *click, int n, double x, double y, BerestaSidebar *self) {
	BerestaSidebarRow *row = row_at_y(self, y);
	if (n == 2 && row_is_user_folder(row) && row != self->renaming)
		rename_later(self, row->source->value);
}


/* ==== the context menu ==== */

static void popup_menu(BerestaSidebar *self, BerestaSidebarRow *row, const GdkRectangle *at) {
	end_rename(self, TRUE);
	g_autoptr(GMenu) menu = g_menu_new();
	g_menu_append(menu, C_("Sidebar", "New Folder"), "sidebar.new-folder");
	// for the folder clicked, not the one selected
	if (row_is_user_folder(row)) {
		g_autoptr(GMenu) folder		= g_menu_new();
		g_autoptr(GMenuItem) rename = g_menu_item_new(C_("Sidebar", "Rename Folder"), NULL);
		g_autoptr(GMenuItem) del	= g_menu_item_new(C_("Sidebar", "Delete Folder"), NULL);
		g_menu_item_set_action_and_target_value(rename, "sidebar.rename-folder", g_variant_new_string(row->source->value));
		g_menu_item_set_action_and_target_value(del, "sidebar.delete-folder", g_variant_new_string(row->source->value));
		g_menu_append_item(folder, rename);
		g_menu_append_item(folder, del);
		g_menu_append_section(menu, NULL, G_MENU_MODEL(folder));
	}
	gtk_popover_menu_set_menu_model(self->menu, G_MENU_MODEL(menu));
	gtk_popover_set_pointing_to(GTK_POPOVER(self->menu), at);
	gtk_popover_popup(GTK_POPOVER(self->menu));
}

// on any row or the empty space under them; on the release, as one on the press would keep the
// row pressed (the menu takes the release)
static void on_right_click(GtkGestureClick *click, int n, double x, double y, BerestaSidebar *self) {
	BerestaSidebarRow *row = row_at_y(self, y);
	if (row && row == self->renaming) // the entry's own menu
		return;
	gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
	popup_menu(self, row, &(GdkRectangle){(int)x, (int)y, 1, 1});
}

static void on_long_press(GtkGestureLongPress *press, double x, double y, BerestaSidebar *self) {
	popup_menu(self, row_at_y(self, y), &(GdkRectangle){(int)x, (int)y, 1, 1});
}


/* ==== keys of the list (text fields need them: not app accelerators) ==== */

static gboolean on_delete_key(GtkWidget *widget, GVariant *args, gpointer data) {
	BerestaSidebar *self = data;
	if (self->renaming)
		return FALSE;
	// on All Notes, the default folder, Recently Deleted and tags: nothing
	ask_delete(self, row_for(self, self->source));
	return TRUE;
}

static gboolean on_rename_key_f2(GtkWidget *widget, GVariant *args, gpointer data) {
	BerestaSidebar *self = data;
	if (self->renaming)
		return FALSE;
	begin_rename(self, row_for(self, self->source));
	return TRUE;
}

static gboolean on_tab(GtkWidget *widget, GVariant *args, gpointer data) {
	g_signal_emit(data, signals[SIGNAL_FOCUS_LIST], 0);
	return TRUE;
}

// Return on a folder or a tag goes on to its notes, as Tab does (on a section's header it folds
// the section, in the name's field it ends the renaming: both theirs). Before the list box sees
// the key: it would only activate the row
static gboolean on_key_pressed(GtkEventControllerKey *keys, guint keyval, guint keycode, GdkModifierType state, BerestaSidebar *self) {
	if (keyval != GDK_KEY_Return && keyval != GDK_KEY_KP_Enter && keyval != GDK_KEY_ISO_Enter)
		return FALSE;
	if (self->renaming || (state & gtk_accelerator_get_default_mod_mask()))
		return FALSE;
	BerestaSidebarRow *row = focus_row(self);
	if (!row || row->kind == ROW_HEADER)
		return FALSE;
	g_signal_emit(self, signals[SIGNAL_FOCUS_LIST], 0);
	return TRUE;
}

static gboolean on_menu_key(GtkWidget *widget, GVariant *args, gpointer data) {
	BerestaSidebar *self = data;
	if (self->renaming)
		return FALSE;
	BerestaSidebarRow *row = focus_row(self);
	if (!row)
		row = row_for(self, self->source);
	graphene_rect_t b;
	if (!row || !gtk_widget_compute_bounds(GTK_WIDGET(row), GTK_WIDGET(self->list), &b))
		return FALSE;
	popup_menu(self, row, &(GdkRectangle){(int)b.origin.x, (int)b.origin.y, (int)b.size.width, (int)b.size.height});
	return TRUE;
}

static void add_key(GtkShortcutController *keys, const char *trigger, GtkShortcutFunc func, BerestaSidebar *self) {
	gtk_shortcut_controller_add_shortcut(keys,
			gtk_shortcut_new(gtk_shortcut_trigger_parse_string(trigger), gtk_callback_action_new(func, self, NULL)));
}


/* ==== dragging folders, dropping notes ==== */

static GdkContentProvider *on_drag_prepare(GtkDragSource *source, double x, double y, BerestaSidebarRow *row) {
	BerestaSidebar *self = BERESTA_SIDEBAR(gtk_widget_get_ancestor(GTK_WIDGET(row), BERESTA_TYPE_SIDEBAR));
	if (!self || self->renaming || !row_is_user_folder(row))
		return NULL;
	row->drag_x = x;
	row->drag_y = y;
	return gdk_content_provider_new_typed(folder_drag_get_type(), row->source->value);
}

static void on_drag_begin(GtkDragSource *source, GdkDrag *drag, BerestaSidebarRow *row) {
	g_autoptr(GdkPaintable) icon = gtk_widget_paintable_new(GTK_WIDGET(row));
	gtk_drag_source_set_icon(source, icon, (int)row->drag_x, (int)row->drag_y);
}

static gboolean dragging(GtkDropTarget *target, GType type) {
	GdkDrop *drop = gtk_drop_target_get_current_drop(target);
	return drop && gdk_content_formats_contain_gtype(gdk_drop_get_formats(drop), type);
}

// a row of the folders of a kind next to row, by step (+1, -1), NULL if there is none
static BerestaSidebarRow *user_folder_from(BerestaSidebar *self, int i, int step) {
	for (BerestaSidebarRow *row; (row = row_at(self, i)); i += step) {
		if (row_is_user_folder(row))
			return row;
		if (row->kind == ROW_TRASH || row->kind == ROW_HEADER)
			return NULL;
	}
	return NULL;
}

// where a folder dropped at y goes: before the row returned, or after it (*after; the end); NULL:
// nowhere. The default folder stays first: nothing goes before it
static BerestaSidebarRow *folder_spot(BerestaSidebar *self, double y, gboolean *after) {
	*after				   = FALSE;
	BerestaSidebarRow *row = row_at_y(self, y);
	if (!row || (row->kind != ROW_FOLDER && row->kind != ROW_TRASH))
		return NULL;
	int i = gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(row));
	if (row->kind == ROW_TRASH) {
		*after = TRUE;
		return user_folder_from(self, i - 1, -1);
	}
	if (!row_is_user_folder(row))
		return user_folder_from(self, i + 1, +1);
	graphene_rect_t b;
	if (!gtk_widget_compute_bounds(GTK_WIDGET(row), GTK_WIDGET(self->list), &b) || y < b.origin.y + b.size.height / 2)
		return row;
	BerestaSidebarRow *next = user_folder_from(self, i + 1, +1);
	if (next && gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(next)) == i + 1)
		return next;
	*after = TRUE;
	return row;
}

static void show_drop_line(BerestaSidebar *self, BerestaSidebarRow *row, gboolean after) {
	if (self->drop_line) {
		gtk_widget_remove_css_class(GTK_WIDGET(self->drop_line), "drop-before");
		gtk_widget_remove_css_class(GTK_WIDGET(self->drop_line), "drop-after");
	}
	self->drop_line = row;
	if (row)
		gtk_widget_add_css_class(GTK_WIDGET(row), after ? "drop-after" : "drop-before");
}

static void clear_drop(BerestaSidebar *self) {
	show_drop_line(self, NULL, FALSE);
	gtk_list_box_drag_unhighlight_row(self->list);
}

static GdkDragAction on_drop_motion(GtkDropTarget *target, double x, double y, BerestaSidebar *self) {
	GdkDrop *drop		   = gtk_drop_target_get_current_drop(target);
	GdkDragAction action   = drop && !(gdk_drop_get_actions(drop) & GDK_ACTION_MOVE) ? GDK_ACTION_COPY : GDK_ACTION_MOVE;
	BerestaSidebarRow *row = row_at_y(self, y);
	if (dragging(target, folder_drag_get_type())) {
		gboolean after;
		BerestaSidebarRow *spot = folder_spot(self, y, &after);
		show_drop_line(self, spot, after);
		return spot ? GDK_ACTION_MOVE : 0;
	}
	// notes: onto a folder or Recently Deleted
	if (row && (row->kind == ROW_FOLDER || row->kind == ROW_TRASH)) {
		gtk_list_box_drag_highlight_row(self->list, GTK_LIST_BOX_ROW(row));
		return action;
	}
	gtk_list_box_drag_unhighlight_row(self->list);
	return 0;
}

static void on_drop_leave(GtkDropTarget *target, BerestaSidebar *self) { clear_drop(self); }

static gboolean move_folder(BerestaSidebar *self, const char *id, const char *before, GError **error);
static gboolean drop_notes(BerestaSidebar *self, const char *const *ids, const BerestaSource *on, GError **error);

// the rows follow with the change event: not inside the drop, the dragged row is in it
static gboolean on_drop(GtkDropTarget *target, const GValue *value, double x, double y, BerestaSidebar *self) {
	clear_drop(self);
	g_autoptr(GError) error = NULL;
	if (G_VALUE_HOLDS(value, folder_drag_get_type())) {
		const char *id = g_value_get_boxed(value);
		gboolean after;
		BerestaSidebarRow *spot = folder_spot(self, y, &after);
		if (!id || !spot)
			return FALSE;
		// before the first folder at or after the spot that is not the dragged one; none: the end
		const char *before = NULL;
		BerestaSidebarRow *row;
		for (int i = gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(spot)); !after && (row = row_at(self, i)) && row_is_user_folder(row);
				i++) {
			if (strcmp(row->source->value, id) != 0) {
				before = row->source->value;
				break;
			}
		}
		if (move_folder(self, id, before, &error))
			return TRUE;
	} else if (G_VALUE_HOLDS(value, BERESTA_TYPE_NOTE_IDS)) {
		BerestaSidebarRow *row = row_at_y(self, y);
		if (!row || !row->source)
			return FALSE;
		g_autoptr(BerestaSource) on = beresta_source_copy(row->source);
		if (drop_notes(self, g_value_get_boxed(value), on, &error))
			return TRUE;
		if (error)
			show_error_about(self, C_("NoteList", "The note could not be changed."), error, NULL);
		return FALSE;
	}
	if (error)
		show_error(self, error, NULL);
	return FALSE;
}


/* ==== folders ==== */

static char *unique_folder_name(BerestaSidebar *self) {
	g_autoptr(GHashTable) taken	 = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autoptr(GPtrArray) folders = beresta_library_folders(self->library);
	for (guint i = 0; i < folders->len; i++)
		g_hash_table_add(taken, g_utf8_casefold(((BerestaFolder *)folders->pdata[i])->name, -1));
	const char *base = C_("Sidebar", "New Folder");
	char *name		 = g_strdup(base);
	for (guint i = 2;; i++) {
		g_autofree char *key = g_utf8_casefold(name, -1);
		if (!g_hash_table_contains(taken, key))
			return name;
		g_free(name);
		name = g_strdup_printf("%s %u", base, i);
	}
}

static gboolean move_folder(BerestaSidebar *self, const char *id, const char *before, GError **error) {
	return beresta_library_move_folder(self->library, id, before, error);
}

static gboolean drop_notes(BerestaSidebar *self, const char *const *ids, const BerestaSource *on, GError **error) {
	if (on->kind != BERESTA_SOURCE_FOLDER && on->kind != BERESTA_SOURCE_TRASH)
		return FALSE;
	if (on->kind == BERESTA_SOURCE_TRASH) {
		// one step to undo
		const guint before = beresta_trash_undo_get_step(self->trash_undo, NULL);
		return beresta_trash_undo_trash(self->trash_undo, ids, error) && beresta_trash_undo_get_step(self->trash_undo, NULL) != before;
	}
	gboolean done = FALSE;
	for (const char *const *id = ids; id && *id; id++) {
		g_autoptr(BerestaNote) note = beresta_library_note(self->library, *id);
		if (!note)
			continue;
		g_autoptr(GError) e = NULL;
		if (!note->trashed && g_strcmp0(note->folder, on->value) == 0)
			continue;
		// out of the trash, into the folder
		gboolean ok = (!note->trashed || beresta_library_restore_note(self->library, *id, &e)) &&
					  beresta_library_move_note(self->library, *id, on->value, &e);
		done |= ok;
		if (!ok && error && !*error)
			*error = g_steal_pointer(&e);
	}
	return done && !(error && *error);
}

// the sidebar of an AdwOverlaySplitView may be hidden (F9, a narrow window): renaming in place
// needs it
static void reveal(BerestaSidebar *self) {
	GtkWidget *split = gtk_widget_get_ancestor(GTK_WIDGET(self), ADW_TYPE_OVERLAY_SPLIT_VIEW);
	if (!split)
		return;
	GtkWidget *side = adw_overlay_split_view_get_sidebar(ADW_OVERLAY_SPLIT_VIEW(split));
	if (side && (side == GTK_WIDGET(self) || gtk_widget_is_ancestor(GTK_WIDGET(self), side)))
		adw_overlay_split_view_set_show_sidebar(ADW_OVERLAY_SPLIT_VIEW(split), TRUE);
}


/* ==== actions ==== */

// the folder an action is for: its parameter's, "" the selected one
static BerestaSidebarRow *target_folder(BerestaSidebar *self, GVariant *param) {
	const char *id		   = param ? g_variant_get_string(param, NULL) : "";
	BerestaSidebarRow *row = *id ? row_for_folder(self, id) : row_for(self, self->source);
	return row_is_user_folder(row) ? row : NULL;
}

static void act_new_folder(GSimpleAction *a, GVariant *p, gpointer data) { beresta_sidebar_new_folder(data); }

static void act_rename_folder(GSimpleAction *a, GVariant *p, gpointer data) {
	BerestaSidebarRow *row = target_folder(data, p);
	if (row)
		rename_later(data, row->source->value);
}

static void act_delete_folder(GSimpleAction *a, GVariant *p, gpointer data) { ask_delete(data, target_folder(data, p)); }

static const GActionEntry action_entries[] = {
		{.name = "new-folder", .activate = act_new_folder},
		{.name = "rename-folder", .activate = act_rename_folder, .parameter_type = "s"},
		{.name = "delete-folder", .activate = act_delete_folder, .parameter_type = "s"},
};


/* ==== the object ==== */

static void beresta_sidebar_dispose(GObject *obj) {
	BerestaSidebar *self = BERESTA_SIDEBAR(obj);
	self->quiet			 = TRUE;
	g_clear_object(&self->renaming); // its entry's focus leaves as the rows go
	if (self->library)
		g_signal_handlers_disconnect_by_data(self->library, self);
	if (self->list)
		g_signal_handlers_disconnect_by_data(self->list, self);
	g_clear_handle_id(&self->reload_idle, g_source_remove);
	g_clear_handle_id(&self->read_retry, g_source_remove);
	g_clear_handle_id(&self->rename_idle, g_source_remove);
	g_clear_handle_id(&self->rename_left, g_source_remove);
	g_clear_pointer(&self->rename_later, g_free);
	if (self->menu) {
		gtk_widget_unparent(GTK_WIDGET(self->menu));
		self->menu = NULL;
	}
	// a router may hold the group a little longer
	if (self->actions) {
		for (guint i = 0; i < G_N_ELEMENTS(action_entries); i++)
			g_action_map_remove_action(G_ACTION_MAP(self->actions), action_entries[i].name);
		g_clear_object(&self->actions);
	}
	g_clear_object(&self->trash_undo);
	g_clear_object(&self->library);
	G_OBJECT_CLASS(beresta_sidebar_parent_class)->dispose(obj);
}

static void beresta_sidebar_finalize(GObject *obj) {
	beresta_source_free(BERESTA_SIDEBAR(obj)->source);
	G_OBJECT_CLASS(beresta_sidebar_parent_class)->finalize(obj);
}

static void beresta_sidebar_class_init(BerestaSidebarClass *klass) {
	G_OBJECT_CLASS(klass)->dispose	= beresta_sidebar_dispose;
	G_OBJECT_CLASS(klass)->finalize = beresta_sidebar_finalize;
	signals[SIGNAL_SOURCE_CHANGED] =
			g_signal_new("source-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_FOCUS_LIST] =
			g_signal_new("focus-list", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);

	GdkDisplay *display = gdk_display_get_default();
	if (display) {
		g_autoptr(GtkCssProvider) css = gtk_css_provider_new();
		gtk_css_provider_load_from_string(css, sidebar_css);
		gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	}
}

static void beresta_sidebar_init(BerestaSidebar *self) {
	// before the children: theirs would not see it later
	self->actions = g_simple_action_group_new();
	g_action_map_add_action_entries(G_ACTION_MAP(self->actions), action_entries, G_N_ELEMENTS(action_entries), self);
	beresta_actions_register(GTK_WIDGET(self), "sidebar", G_ACTION_GROUP(self->actions));

	self->source = beresta_source_new(BERESTA_SOURCE_ALL, NULL);
	gtk_widget_add_css_class(GTK_WIDGET(self), "beresta-sidebar");
	self->list = GTK_LIST_BOX(gtk_list_box_new());
	gtk_list_box_set_selection_mode(self->list, GTK_SELECTION_BROWSE);
	gtk_widget_add_css_class(GTK_WIDGET(self->list), "navigation-sidebar");
	gtk_accessible_update_property(GTK_ACCESSIBLE(self->list), GTK_ACCESSIBLE_PROPERTY_LABEL, C_("Sidebar", "Folders"), -1);
	g_signal_connect(self->list, "row-selected", G_CALLBACK(on_row_selected), self);
	g_signal_connect(self->list, "row-activated", G_CALLBACK(on_row_activated), self);

	GtkGesture *click = gtk_gesture_click_new();
	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
	g_signal_connect(click, "released", G_CALLBACK(on_click_released), self);
	gtk_widget_add_controller(GTK_WIDGET(self->list), GTK_EVENT_CONTROLLER(click));
	GtkGesture *menu_click = gtk_gesture_click_new();
	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(menu_click), GDK_BUTTON_SECONDARY);
	g_signal_connect(menu_click, "released", G_CALLBACK(on_right_click), self);
	gtk_widget_add_controller(GTK_WIDGET(self->list), GTK_EVENT_CONTROLLER(menu_click));
	GtkGesture *press = gtk_gesture_long_press_new();
	gtk_gesture_single_set_touch_only(GTK_GESTURE_SINGLE(press), TRUE);
	g_signal_connect(press, "pressed", G_CALLBACK(on_long_press), self);
	gtk_widget_add_controller(GTK_WIDGET(self->list), GTK_EVENT_CONTROLLER(press));

	GtkShortcutController *keys = GTK_SHORTCUT_CONTROLLER(gtk_shortcut_controller_new());
	add_key(keys, "Delete|KP_Delete|BackSpace", on_delete_key, self);
	add_key(keys, "F2", on_rename_key_f2, self);
	add_key(keys, "Tab", on_tab, self);
	add_key(keys, "<Shift>F10|Menu", on_menu_key, self);
	gtk_widget_add_controller(GTK_WIDGET(self->list), GTK_EVENT_CONTROLLER(keys));
	GtkEventController *enter = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(enter, GTK_PHASE_CAPTURE);
	g_signal_connect(enter, "key-pressed", G_CALLBACK(on_key_pressed), self);
	gtk_widget_add_controller(GTK_WIDGET(self->list), enter);

	GtkDropTarget *drop = gtk_drop_target_new(G_TYPE_INVALID, GDK_ACTION_MOVE | GDK_ACTION_COPY);
	gtk_drop_target_set_gtypes(drop, (GType[]){BERESTA_TYPE_NOTE_IDS, folder_drag_get_type()}, 2);
	g_signal_connect(drop, "enter", G_CALLBACK(on_drop_motion), self);
	g_signal_connect(drop, "motion", G_CALLBACK(on_drop_motion), self);
	g_signal_connect(drop, "leave", G_CALLBACK(on_drop_leave), self);
	g_signal_connect(drop, "drop", G_CALLBACK(on_drop), self);
	gtk_widget_add_controller(GTK_WIDGET(self->list), GTK_EVENT_CONTROLLER(drop));

	self->menu = GTK_POPOVER_MENU(gtk_popover_menu_new_from_model(NULL));
	gtk_popover_set_has_arrow(GTK_POPOVER(self->menu), FALSE);
	gtk_widget_set_halign(GTK_WIDGET(self->menu), GTK_ALIGN_START);
	gtk_widget_set_parent(GTK_WIDGET(self->menu), GTK_WIDGET(self->list));

	GtkWidget *scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(self->list));
	adw_bin_set_child(ADW_BIN(self), scroll);
}

// a user folder's row is dragged to another place among the folders
static void add_drag_source(BerestaSidebarRow *row) {
	GtkDragSource *drag = gtk_drag_source_new();
	gtk_drag_source_set_actions(drag, GDK_ACTION_MOVE);
	g_signal_connect(drag, "prepare", G_CALLBACK(on_drag_prepare), row);
	g_signal_connect(drag, "drag-begin", G_CALLBACK(on_drag_begin), row);
	gtk_widget_add_controller(GTK_WIDGET(row), GTK_EVENT_CONTROLLER(drag));
}


/* ==== the API ==== */

GtkWidget *beresta_sidebar_new(BerestaLibrary *library) {
	BerestaSidebar *self			 = g_object_new(BERESTA_TYPE_SIDEBAR, NULL);
	self->library					 = g_object_ref(library);
	g_autoptr(BerestaTrashUndo) undo = beresta_trash_undo_new(library);
	beresta_sidebar_set_trash_undo(self, undo);
	g_signal_connect(library, "changed", G_CALLBACK(on_changed), self);
	// the rows with All Notes selected, so an empty Recently Deleted is not restored
	reload(self);
	g_autofree char *saved		 = g_settings_get_string(beresta_settings(), "source");
	g_autoptr(BerestaSource) src = beresta_source_parse(saved);
	BerestaSidebarRow *row		 = row_for(self, src);
	if (row) {
		beresta_source_free(self->source);
		self->source = beresta_source_copy(row->source);
	}
	show_selection(self);
	return GTK_WIDGET(self);
}

void beresta_sidebar_set_trash_undo(BerestaSidebar *self, BerestaTrashUndo *undo) {
	g_set_object(&self->trash_undo, undo);
	beresta_actions_register_lookup(GTK_WIDGET(self), "editor", beresta_trash_undo_get_actions(undo));
}

const BerestaSource *beresta_sidebar_get_source(BerestaSidebar *self) { return self->source; }

void beresta_sidebar_select(BerestaSidebar *self, const BerestaSource *src) {
	end_rename(self, TRUE);
	// Recently Deleted shows while selected, even empty
	gboolean trash				 = src->kind == BERESTA_SOURCE_TRASH;
	BerestaSidebarRow *row		 = row_for(self, src);
	g_autoptr(BerestaSource) all = beresta_source_new(BERESTA_SOURCE_ALL, NULL);
	g_autoptr(BerestaSource) to	 = beresta_source_copy(row ? row->source : trash ? src : all);
	if (beresta_source_equal(to, self->source)) {
		show_selection(self);
		return;
	}
	gboolean from_trash = self->source->kind == BERESTA_SOURCE_TRASH;
	set_source(self, to);
	if ((trash || from_trash) && !self->trash_count)
		reload(self); // its row comes or goes
	show_selection(self);
	g_signal_emit(self, signals[SIGNAL_SOURCE_CHANGED], 0);
}

void beresta_sidebar_new_folder(BerestaSidebar *self) {
	g_autoptr(GError) error = NULL;
	g_autofree char *id		= beresta_sidebar_create_folder(self, &error);
	if (!id) {
		show_error(self, error, NULL);
		return;
	}
	begin_rename(self, row_for_folder(self, id));
}

void beresta_sidebar_focus(BerestaSidebar *self) {
	BerestaSidebarRow *row = row_for(self, self->source);
	// in a collapsed section: its header
	for (int i = row ? gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(row)) : 0; row && !gtk_widget_get_visible(GTK_WIDGET(row)); i--)
		row = row_at(self, i - 1);
	if (row)
		gtk_widget_grab_focus(GTK_WIDGET(row));
	else
		gtk_widget_child_focus(GTK_WIDGET(self->list), GTK_DIR_TAB_FORWARD);
}

const char *beresta_sidebar_get_title(BerestaSidebar *self, const BerestaSource *src) {
	BerestaSidebarRow *row = row_for(self, src);
	return row ? row->title : NULL;
}

char *beresta_sidebar_create_folder(BerestaSidebar *self, GError **error) {
	// a rename in progress ends first, so the new row is there to rename
	end_rename(self, TRUE);
	g_autofree char *name = unique_folder_name(self);
	char *id			  = beresta_library_create_folder(self->library, name, error);
	if (!id)
		return NULL;
	g_autoptr(BerestaSource) src	 = beresta_source_new(BERESTA_SOURCE_FOLDER, id);
	self->collapsed[SECTION_FOLDERS] = FALSE;
	set_source(self, src);
	reload(self);
	g_signal_emit(self, signals[SIGNAL_SOURCE_CHANGED], 0);
	return id;
}

gboolean beresta_sidebar_rename_folder(BerestaSidebar *self, const char *id, const char *name, GError **error) {
	if (!beresta_library_rename_folder(self->library, id, name, error))
		return FALSE;
	reload(self);
	return TRUE;
}

gboolean beresta_sidebar_delete_folder(BerestaSidebar *self, const char *id, GError **error) {
	if (!beresta_library_delete_folder(self->library, id, error))
		return FALSE;
	reload(self);
	return TRUE;
}

gboolean beresta_sidebar_move_folder(BerestaSidebar *self, const char *id, const char *before, GError **error) {
	if (!move_folder(self, id, before, error))
		return FALSE;
	reload(self);
	return TRUE;
}

gboolean beresta_sidebar_drop_notes(BerestaSidebar *self, const char *const *ids, const BerestaSource *on, GError **error) {
	gboolean done = drop_notes(self, ids, on, error);
	reload(self);
	return done;
}

void beresta_sidebar_reload(BerestaSidebar *self) { reload(self); }

GPtrArray *beresta_sidebar_get_sources(BerestaSidebar *self) {
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)beresta_source_free);
	BerestaSidebarRow *row;
	for (int i = 0; (row = row_at(self, i)); i++)
		if (row->source)
			g_ptr_array_add(out, beresta_source_copy(row->source));
	return out;
}

int beresta_sidebar_get_count(BerestaSidebar *self, const BerestaSource *src) {
	BerestaSidebarRow *row = row_for(self, src);
	return row ? (int)row->count : -1;
}

const char *beresta_sidebar_get_renaming(BerestaSidebar *self) { return self->renaming ? self->renaming->source->value : NULL; }

GtkEditable *beresta_sidebar_get_rename_entry(BerestaSidebar *self) { return self->renaming ? GTK_EDITABLE(self->renaming->entry) : NULL; }

GtkListBox *beresta_sidebar_get_list(BerestaSidebar *self) { return self->list; }
