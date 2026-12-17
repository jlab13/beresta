#include "editor/editor_view.h"

#include "app/actions.h"
#include "core/i18n.h"

/* a stand-in until the editor is written: the note's text, read-only */

struct _BerestaEditorView {
	AdwBin parent_instance;
	BerestaLibrary *library;
	gboolean in_window;
	AdwHeaderBar *header;
	GtkTextView *text;
	char *note;
	char *title;
};

G_DEFINE_FINAL_TYPE(BerestaEditorView, beresta_editor_view, ADW_TYPE_BIN)

enum { PROP_0, PROP_TITLE, N_PROPS };
static GParamSpec *props[N_PROPS];
enum { SIGNAL_FOCUS_LIST, SIGNAL_NOTE_GONE, N_SIGNALS };
static guint signals[N_SIGNALS];

static void beresta_editor_view_get_property(GObject *obj, guint id, GValue *value, GParamSpec *pspec) {
	BerestaEditorView *self = BERESTA_EDITOR_VIEW(obj);
	switch (id) {
	case PROP_TITLE:
		g_value_set_string(value, self->title ? self->title : "");
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
	}
}

static void beresta_editor_view_dispose(GObject *obj) {
	BerestaEditorView *self = BERESTA_EDITOR_VIEW(obj);
	g_clear_object(&self->library);
	g_clear_pointer(&self->note, g_free);
	g_clear_pointer(&self->title, g_free);
	G_OBJECT_CLASS(beresta_editor_view_parent_class)->dispose(obj);
}

static void beresta_editor_view_class_init(BerestaEditorViewClass *klass) {
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	object_class->dispose	   = beresta_editor_view_dispose;
	object_class->get_property = beresta_editor_view_get_property;
	props[PROP_TITLE]		   = g_param_spec_string("title", NULL, NULL, "", G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	g_object_class_install_properties(object_class, N_PROPS, props);
	signals[SIGNAL_FOCUS_LIST] =
			g_signal_new("focus-list", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_NOTE_GONE] = g_signal_new("note-gone", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void beresta_editor_view_init(BerestaEditorView *self) {
	GSimpleActionGroup *editor = g_simple_action_group_new();
	beresta_actions_register(GTK_WIDGET(self), "editor", G_ACTION_GROUP(editor));
	g_object_unref(editor);
	GSimpleActionGroup *note = g_simple_action_group_new();
	beresta_actions_register(GTK_WIDGET(self), "note", G_ACTION_GROUP(note));
	g_object_unref(note);

	GtkWidget *view = adw_toolbar_view_new();
	self->header	= ADW_HEADER_BAR(adw_header_bar_new());
	adw_header_bar_set_show_title(self->header, FALSE);
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), GTK_WIDGET(self->header));
	self->text = GTK_TEXT_VIEW(gtk_text_view_new());
	gtk_text_view_set_wrap_mode(self->text, GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_editable(self->text, FALSE);
	gtk_text_view_set_left_margin(self->text, 24);
	gtk_text_view_set_right_margin(self->text, 24);
	gtk_text_view_set_top_margin(self->text, 40);
	GtkWidget *scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(self->text));
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), scroll);
	adw_bin_set_child(ADW_BIN(self), view);
}

GtkWidget *beresta_editor_view_new(BerestaLibrary *library, gboolean in_window) {
	BerestaEditorView *self = g_object_new(BERESTA_TYPE_EDITOR_VIEW, NULL);
	self->library			= g_object_ref(library);
	self->in_window			= in_window;
	return GTK_WIDGET(self);
}

AdwHeaderBar *beresta_editor_view_get_header(BerestaEditorView *self) { return self->header; }

void beresta_editor_view_set_note(BerestaEditorView *self, const char *id) {
	g_free(self->note);
	self->note			  = g_strdup(id);
	g_autofree char *text = id ? beresta_library_note_text(self->library, id, NULL) : NULL;
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(self->text), text ? text : "", -1);
	g_autoptr(BerestaNote) note = id ? beresta_library_note(self->library, id) : NULL;
	g_free(self->title);
	self->title = g_strdup(note ? note->title : "");
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_TITLE]);
}

const char *beresta_editor_view_get_note(BerestaEditorView *self) { return self->note; }

void beresta_editor_view_show_selection_count(BerestaEditorView *self, guint n) { beresta_editor_view_set_note(self, NULL); }

void beresta_editor_view_focus_text(BerestaEditorView *self, BerestaFocus where) { gtk_widget_grab_focus(GTK_WIDGET(self->text)); }

const char *beresta_editor_view_get_title(BerestaEditorView *self) { return self->title ? self->title : ""; }
