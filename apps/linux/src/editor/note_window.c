#include "editor/note_window.h"

#include "app/actions.h"
#include "core/i18n.h"
#include "editor/editor_view.h"
#include "window/trash_toast.h"

#define NOTE_KEY "beresta-note-id"

typedef struct {
	BerestaEditorView *editor;
	BerestaActionRouter *routers[2];
} NoteWindow;

static void note_window_free(gpointer data) {
	NoteWindow *w = data;
	for (guint i = 0; i < G_N_ELEMENTS(w->routers); i++)
		g_clear_object(&w->routers[i]);
	g_free(w);
}

// the note's title, or "New Note" while it has none
static void update_title(BerestaEditorView *editor, GParamSpec *pspec, GtkWindow *window) {
	const char *title = beresta_editor_view_get_title(editor);
	gtk_window_set_title(window, *title ? title : C_("Editor", "New Note"));
}

static gboolean destroy_later(gpointer data) {
	GtkWindow *window = g_weak_ref_get(data);
	if (window) {
		gtk_window_destroy(window);
		g_object_unref(window);
	}
	g_weak_ref_clear(data);
	g_free(data);
	return G_SOURCE_REMOVE;
}

// the note was purged: the window goes, after the editor is done with its signal
static void on_note_gone(BerestaEditorView *editor, GtkWindow *window) {
	GWeakRef *ref = g_new0(GWeakRef, 1);
	g_weak_ref_init(ref, window);
	g_idle_add(destroy_later, ref);
}

static void close_activated(GSimpleAction *action, GVariant *param, gpointer window) { gtk_window_close(window); }

static GtkWindow *find_window(GtkApplication *app, const char *id) {
	for (GList *l = gtk_application_get_windows(app); l; l = l->next)
		if (!g_strcmp0(g_object_get_data(l->data, NOTE_KEY), id))
			return l->data;
	return NULL;
}

GtkWindow *beresta_note_window_present(GtkApplication *app, BerestaLibrary *library, const char *id) {
	if (!id)
		return NULL;
	GtkWindow *found = find_window(app, id);
	if (found) {
		gtk_window_present(found);
		return found;
	}
	g_autoptr(BerestaNote) note = beresta_library_note(library, id);
	if (!note)
		return NULL;

	GtkWindow *window = GTK_WINDOW(adw_application_window_new(app));
	NoteWindow *w	  = g_new0(NoteWindow, 1);
	g_object_set_data_full(G_OBJECT(window), NOTE_KEY, g_strdup(id), g_free);
	g_object_set_data_full(G_OBJECT(window), "beresta-note-window", w, note_window_free);
	gtk_window_set_default_size(window, 560, 640);
	gtk_widget_set_size_request(GTK_WIDGET(window), 320, 240);
	static const GActionEntry win_entries[] = {
			{"close", close_activated},
	};
	g_action_map_add_action_entries(G_ACTION_MAP(window), win_entries, G_N_ELEMENTS(win_entries), window);

	// the editor first: the routers find its groups from the focus (app/actions.h); the note's
	// actions fall back to the editor's note wherever the focus is in the window
	w->editor = BERESTA_EDITOR_VIEW(beresta_editor_view_new(library, TRUE));
	// a deletion here is undone here (docs/ui.md §4.8), also with the focus on the button of the menu
	// that deleted
	g_autoptr(BerestaTrashUndo) undo = beresta_trash_undo_new(library);
	beresta_editor_view_set_trash_undo(w->editor, undo);
	GActionGroup *note_group = beresta_actions_lookup(GTK_WIDGET(w->editor), "note");
	w->routers[0]			 = beresta_action_router_new(window, "editor", beresta_trash_undo_get_actions(undo));
	w->routers[1]			 = beresta_action_router_new(window, "note", note_group);
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(window), beresta_trash_toast_new(undo, GTK_WIDGET(w->editor)));
	g_signal_connect_object(w->editor, "notify::title", G_CALLBACK(update_title), window, 0);
	g_signal_connect_object(w->editor, "note-gone", G_CALLBACK(on_note_gone), window, 0);
	beresta_editor_view_set_note(w->editor, id);
	update_title(w->editor, NULL, window);
	if (!beresta_editor_view_get_note(w->editor)) {
		gtk_window_destroy(window);
		return NULL;
	}
	gtk_window_present(window);
	// the focus in the text, the caret at the start (as macOS; docs/ui.md §11)
	beresta_editor_view_focus_text(w->editor, BERESTA_FOCUS_START);
	for (guint i = 0; i < G_N_ELEMENTS(w->routers); i++)
		beresta_action_router_update(w->routers[i]);
	return window;
}

void beresta_note_window_close_all(GtkApplication *app) {
	GList *windows = g_list_copy(gtk_application_get_windows(app));
	for (GList *l = windows; l; l = l->next)
		if (g_object_get_data(l->data, NOTE_KEY))
			gtk_window_destroy(l->data);
	g_list_free(windows);
}
