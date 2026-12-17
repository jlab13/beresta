#include "notelist/note_list.h"

#include "app/actions.h"
#include "core/i18n.h"

/* a stand-in until the list is written: the titles of the source's notes */

struct _BerestaNoteList {
	AdwBin parent_instance;
	BerestaLibrary *library;
	AdwHeaderBar *header;
	GtkSearchEntry *search;
	GtkListBox *list;
	BerestaSource *source;
	char *primary;
};

G_DEFINE_FINAL_TYPE(BerestaNoteList, beresta_note_list, ADW_TYPE_BIN)

enum { SIGNAL_SELECTION_CHANGED, SIGNAL_ACTIVATE_NOTE, SIGNAL_FOCUS_SIDEBAR, SIGNAL_NOTE_CREATED, N_SIGNALS };
static guint signals[N_SIGNALS];

static void reload(BerestaNoteList *self) {
	gtk_list_box_remove_all(self->list);
	struct brs_note_query_t q  = beresta_source_query(self->source, BRS_ORDER_UPDATED);
	g_autoptr(GPtrArray) notes = beresta_library_notes(self->library, &q, 100, 0);
	for (guint i = 0; i < notes->len; i++) {
		BerestaNote *n	 = notes->pdata[i];
		GtkWidget *label = gtk_label_new(*n->title ? n->title : C_("NoteList", "New Note"));
		gtk_label_set_xalign(GTK_LABEL(label), 0);
		gtk_widget_set_margin_top(label, 12);
		gtk_widget_set_margin_bottom(label, 12);
		gtk_list_box_append(self->list, label);
		g_object_set_data_full(G_OBJECT(gtk_widget_get_parent(label)), "id", g_strdup(n->id), g_free);
	}
}

static void on_row_selected(GtkListBox *list, GtkListBoxRow *row, BerestaNoteList *self) {
	g_free(self->primary);
	self->primary = row ? g_strdup(g_object_get_data(G_OBJECT(row), "id")) : NULL;
	g_signal_emit(self, signals[SIGNAL_SELECTION_CHANGED], 0);
}

static void on_changed(BerestaLibrary *library, const BerestaChanges *changes, BerestaNoteList *self) {}

static void beresta_note_list_dispose(GObject *obj) {
	BerestaNoteList *self = BERESTA_NOTE_LIST(obj);
	if (self->library)
		g_signal_handlers_disconnect_by_data(self->library, self);
	g_clear_object(&self->library);
	g_clear_pointer(&self->source, beresta_source_free);
	g_clear_pointer(&self->primary, g_free);
	G_OBJECT_CLASS(beresta_note_list_parent_class)->dispose(obj);
}

static void beresta_note_list_class_init(BerestaNoteListClass *klass) {
	G_OBJECT_CLASS(klass)->dispose = beresta_note_list_dispose;
	signals[SIGNAL_SELECTION_CHANGED] =
			g_signal_new("selection-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_ACTIVATE_NOTE] =
			g_signal_new("activate-note", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_FOCUS_SIDEBAR] =
			g_signal_new("focus-sidebar", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_NOTE_CREATED] =
			g_signal_new("note-created", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void beresta_note_list_init(BerestaNoteList *self) {
	GSimpleActionGroup *note = g_simple_action_group_new();
	beresta_actions_register(GTK_WIDGET(self), "note", G_ACTION_GROUP(note));
	g_object_unref(note);
	GSimpleActionGroup *list = g_simple_action_group_new();
	beresta_actions_register(GTK_WIDGET(self), "list", G_ACTION_GROUP(list));
	g_object_unref(list);

	self->source	= beresta_source_new(BERESTA_SOURCE_ALL, NULL);
	GtkWidget *view = adw_toolbar_view_new();
	self->header	= ADW_HEADER_BAR(adw_header_bar_new());
	self->search	= GTK_SEARCH_ENTRY(gtk_search_entry_new());
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), GTK_WIDGET(self->header));
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), GTK_WIDGET(self->search));
	self->list = GTK_LIST_BOX(gtk_list_box_new());
	gtk_widget_add_css_class(GTK_WIDGET(self->list), "navigation-sidebar");
	g_signal_connect(self->list, "row-selected", G_CALLBACK(on_row_selected), self);
	GtkWidget *scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(self->list));
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), scroll);
	adw_bin_set_child(ADW_BIN(self), view);
}

GtkWidget *beresta_note_list_new(BerestaLibrary *library) {
	BerestaNoteList *self = g_object_new(BERESTA_TYPE_NOTE_LIST, NULL);
	self->library		  = g_object_ref(library);
	g_signal_connect(library, "changed", G_CALLBACK(on_changed), self);
	reload(self);
	return GTK_WIDGET(self);
}

AdwHeaderBar *beresta_note_list_get_header(BerestaNoteList *self) { return self->header; }

void beresta_note_list_set_source(BerestaNoteList *self, const BerestaSource *src) {
	beresta_source_free(self->source);
	self->source = beresta_source_copy(src);
	reload(self);
	gtk_list_box_select_row(self->list, gtk_list_box_get_row_at_index(self->list, 0));
}

const char *beresta_note_list_get_primary(BerestaNoteList *self) { return self->primary; }

guint beresta_note_list_get_n_selected(BerestaNoteList *self) { return self->primary ? 1 : 0; }

void beresta_note_list_new_note(BerestaNoteList *self) {}

void beresta_note_list_focus(BerestaNoteList *self) { gtk_widget_grab_focus(GTK_WIDGET(self->list)); }

void beresta_note_list_focus_search(BerestaNoteList *self) { gtk_widget_grab_focus(GTK_WIDGET(self->search)); }
