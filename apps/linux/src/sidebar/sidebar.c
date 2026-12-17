#include "sidebar/sidebar.h"

#include "core/i18n.h"

/* a stand-in until the sidebar is written: "All Notes" and the folders */

struct _BerestaSidebar {
	AdwBin parent_instance;
	BerestaLibrary *library;
	GtkListBox *list;
	BerestaSource *source;
};

G_DEFINE_FINAL_TYPE(BerestaSidebar, beresta_sidebar, ADW_TYPE_BIN)

enum { SIGNAL_SOURCE_CHANGED, SIGNAL_FOCUS_LIST, N_SIGNALS };
static guint signals[N_SIGNALS];

static GtkWidget *row_new(const char *icon, const char *name, BerestaSource *src) {
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_box_append(GTK_BOX(box), gtk_image_new_from_icon_name(icon));
	gtk_box_append(GTK_BOX(box), gtk_label_new(name));
	GtkWidget *row = gtk_list_box_row_new();
	gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
	g_object_set_data_full(G_OBJECT(row), "source", src, (GDestroyNotify)beresta_source_free);
	return row;
}

static void reload(BerestaSidebar *self) {
	gtk_list_box_remove_all(self->list);
	gtk_list_box_append(self->list,
			row_new("view-list-symbolic", C_("Sidebar", "All Notes"), beresta_source_new(BERESTA_SOURCE_ALL, NULL)));
	g_autoptr(GPtrArray) folders = beresta_library_folders(self->library);
	for (guint i = 0; i < folders->len; i++) {
		BerestaFolder *f = folders->pdata[i];
		gtk_list_box_append(self->list, row_new("folder-symbolic", beresta_folder_is_default(f) ? C_("Sidebar", "Notes") : f->name,
												beresta_source_new(BERESTA_SOURCE_FOLDER, f->id)));
	}
}

static void on_row_selected(GtkListBox *list, GtkListBoxRow *row, BerestaSidebar *self) {
	if (!row)
		return;
	BerestaSource *src = g_object_get_data(G_OBJECT(row), "source");
	if (beresta_source_equal(src, self->source))
		return;
	beresta_source_free(self->source);
	self->source = beresta_source_copy(src);
	g_signal_emit(self, signals[SIGNAL_SOURCE_CHANGED], 0);
}

static void beresta_sidebar_dispose(GObject *obj) {
	BerestaSidebar *self = BERESTA_SIDEBAR(obj);
	g_clear_object(&self->library);
	g_clear_pointer(&self->source, beresta_source_free);
	G_OBJECT_CLASS(beresta_sidebar_parent_class)->dispose(obj);
}

static void beresta_sidebar_class_init(BerestaSidebarClass *klass) {
	G_OBJECT_CLASS(klass)->dispose = beresta_sidebar_dispose;
	signals[SIGNAL_SOURCE_CHANGED] =
			g_signal_new("source-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_FOCUS_LIST] =
			g_signal_new("focus-list", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void beresta_sidebar_init(BerestaSidebar *self) {
	self->source = beresta_source_new(BERESTA_SOURCE_ALL, NULL);
	self->list	 = GTK_LIST_BOX(gtk_list_box_new());
	gtk_widget_add_css_class(GTK_WIDGET(self->list), "navigation-sidebar");
	g_signal_connect(self->list, "row-selected", G_CALLBACK(on_row_selected), self);
	GtkWidget *scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(self->list));
	adw_bin_set_child(ADW_BIN(self), scroll);
}

GtkWidget *beresta_sidebar_new(BerestaLibrary *library) {
	BerestaSidebar *self = g_object_new(BERESTA_TYPE_SIDEBAR, NULL);
	self->library		 = g_object_ref(library);
	reload(self);
	gtk_list_box_select_row(self->list, gtk_list_box_get_row_at_index(self->list, 0));
	return GTK_WIDGET(self);
}

const BerestaSource *beresta_sidebar_get_source(BerestaSidebar *self) { return self->source; }

void beresta_sidebar_select(BerestaSidebar *self, const BerestaSource *src) {}

void beresta_sidebar_new_folder(BerestaSidebar *self) {}

void beresta_sidebar_focus(BerestaSidebar *self) { gtk_widget_grab_focus(GTK_WIDGET(self->list)); }
