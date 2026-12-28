/* the main window: its columns fold on narrow windows, win.* actions, the sidebar remembered, undo
 * of deleting notes (docs/ui.md §4.8), also in a note's own window */

#include "app_test.h"

#include "app/actions.h"
#include "core/settings.h"
#include "editor/editor_view.h"
#include "editor/note_window.h"
#include "notelist/note_list.h"
#include "sidebar/sidebar.h"
#include "window/main_window.h"

static GtkApplication *app;

static GtkWidget *find_type(GtkWidget *widget, GType type) {
	if (G_TYPE_CHECK_INSTANCE_TYPE(widget, type))
		return widget;
	for (GtkWidget *c = gtk_widget_get_first_child(widget); c; c = gtk_widget_get_next_sibling(c)) {
		GtkWidget *found = find_type(c, type);
		if (found)
			return found;
	}
	return NULL;
}

static GtkWidget *new_window(TestLib *t, int width, int height) {
	GSettings *s = beresta_settings();
	g_settings_set_int(s, "window-width", width);
	g_settings_set_int(s, "window-height", height);
	g_settings_set_boolean(s, "window-maximized", FALSE);
	GtkWidget *w = beresta_main_window_new(app, t->library, NULL);
	gtk_window_present(GTK_WINDOW(w));
	test_spin(300);
	return w;
}

static void test_wide(void) {
	TestLib *t = test_lib_new();
	g_settings_set_boolean(beresta_settings(), "show-sidebar", TRUE);
	GtkWidget *w				  = new_window(t, 1100, 700);
	AdwOverlaySplitView *outer	  = ADW_OVERLAY_SPLIT_VIEW(find_type(w, ADW_TYPE_OVERLAY_SPLIT_VIEW));
	AdwNavigationSplitView *inner = ADW_NAVIGATION_SPLIT_VIEW(find_type(w, ADW_TYPE_NAVIGATION_SPLIT_VIEW));
	g_assert_false(adw_overlay_split_view_get_collapsed(outer));
	g_assert_false(adw_navigation_split_view_get_collapsed(inner));
	g_assert_true(adw_overlay_split_view_get_show_sidebar(outer));

	// F9 hides it, and that is remembered
	g_assert_true(gtk_widget_activate_action(w, "win.toggle-sidebar", NULL));
	g_assert_false(adw_overlay_split_view_get_show_sidebar(outer));
	g_assert_false(g_settings_get_boolean(beresta_settings(), "show-sidebar"));
	g_assert_true(gtk_widget_activate_action(w, "win.toggle-sidebar", NULL));
	g_assert_true(g_settings_get_boolean(beresta_settings(), "show-sidebar"));
	gtk_window_destroy(GTK_WINDOW(w));
	test_lib_free(t);
}

static void test_narrow(void) {
	TestLib *t = test_lib_new();
	g_settings_set_boolean(beresta_settings(), "show-sidebar", TRUE);
	GtkWidget *w				  = new_window(t, 700, 600);
	AdwOverlaySplitView *outer	  = ADW_OVERLAY_SPLIT_VIEW(find_type(w, ADW_TYPE_OVERLAY_SPLIT_VIEW));
	AdwNavigationSplitView *inner = ADW_NAVIGATION_SPLIT_VIEW(find_type(w, ADW_TYPE_NAVIGATION_SPLIT_VIEW));
	g_assert_true(adw_overlay_split_view_get_collapsed(outer));
	g_assert_false(adw_navigation_split_view_get_collapsed(inner));
	// folding hid the sidebar, but the user's choice stays
	g_assert_false(adw_overlay_split_view_get_show_sidebar(outer));
	g_assert_true(g_settings_get_boolean(beresta_settings(), "show-sidebar"));
	gtk_window_destroy(GTK_WINDOW(w));

	w	  = new_window(t, 400, 600);
	outer = ADW_OVERLAY_SPLIT_VIEW(find_type(w, ADW_TYPE_OVERLAY_SPLIT_VIEW));
	inner = ADW_NAVIGATION_SPLIT_VIEW(find_type(w, ADW_TYPE_NAVIGATION_SPLIT_VIEW));
	g_assert_true(adw_overlay_split_view_get_collapsed(outer));
	g_assert_true(adw_navigation_split_view_get_collapsed(inner));
	// Ctrl+1 brings the sidebar over the list
	g_assert_true(gtk_widget_activate_action(w, "win.focus-folders", NULL));
	g_assert_true(adw_overlay_split_view_get_show_sidebar(outer));
	gtk_window_destroy(GTK_WINDOW(w));
	test_lib_free(t);
}

// a new window shows the list's first note in the editor at once
static void test_first_note_shown(void) {
	TestLib *t				= test_lib_new();
	g_autoptr(GError) error = NULL;
	g_autofree char *id		= beresta_library_create_note(t->library, NULL, "# First", &error);
	g_assert_no_error(error);
	test_spin(50);
	GtkWidget *w	  = new_window(t, 1100, 700);
	GtkWidget *list	  = find_type(w, BERESTA_TYPE_NOTE_LIST);
	GtkWidget *editor = find_type(w, BERESTA_TYPE_EDITOR_VIEW);
	g_assert_cmpstr(beresta_note_list_get_primary(BERESTA_NOTE_LIST(list)), ==, id);
	g_assert_cmpstr(beresta_editor_view_get_note(BERESTA_EDITOR_VIEW(editor)), ==, id);
	gtk_window_destroy(GTK_WINDOW(w));
	test_lib_free(t);
}

static void test_actions(void) {
	TestLib *t			= test_lib_new();
	GtkWidget *w		= new_window(t, 1100, 700);
	const char *names[] = {"focus-search", "focus-folders", "focus-list", "focus-note", "toggle-sidebar", "fullscreen", "close"};
	for (guint i = 0; i < G_N_ELEMENTS(names); i++)
		g_assert_true(g_action_group_has_action(G_ACTION_GROUP(w), names[i]));
	gtk_window_destroy(GTK_WINDOW(w));
	test_lib_free(t);
}


/* ==== undo of deleting notes ==== */

typedef struct {
	TestLib *t;
	GtkWidget *w;
	BerestaSidebar *sidebar;
	BerestaNoteList *list;
	BerestaEditorView *editor;
	char *work, *a, *b, *c; // a folder and its notes
} Undo;

static char *new_note(TestLib *t, const char *folder, const char *text) {
	g_autoptr(GError) error = NULL;
	char *id				= beresta_library_create_note(t->library, folder, text, &error);
	g_assert_no_error(error);
	return id;
}

static void undo_setup(Undo *u, int width) {
	g_autoptr(GError) error = NULL;
	g_settings_reset(beresta_settings(), "source");
	u->t	= test_lib_new();
	u->work = beresta_library_create_folder(u->t->library, "work", &error);
	g_assert_no_error(error);
	u->a	   = new_note(u->t, u->work, "# apple");
	u->b	   = new_note(u->t, u->work, "# banana");
	u->c	   = new_note(u->t, u->work, "# cherry");
	u->w	   = new_window(u->t, width, 700);
	u->sidebar = BERESTA_SIDEBAR(find_type(u->w, BERESTA_TYPE_SIDEBAR));
	u->list	   = BERESTA_NOTE_LIST(find_type(u->w, BERESTA_TYPE_NOTE_LIST));
	u->editor  = BERESTA_EDITOR_VIEW(find_type(u->w, BERESTA_TYPE_EDITOR_VIEW));
}

static void undo_teardown(Undo *u) {
	gtk_window_destroy(GTK_WINDOW(u->w));
	test_lib_free(u->t);
	g_free(u->work);
	g_free(u->a);
	g_free(u->b);
	g_free(u->c);
}

static gboolean trashed(Undo *u, const char *id) {
	g_autoptr(BerestaNote) n = beresta_library_note(u->t->library, id);
	g_assert_nonnull(n);
	return n->trashed;
}

// what Ctrl+Z ("editor.undo") and Ctrl+Shift+Z would do with the focus where it is
static gboolean can(GtkWidget *w, const char *action) {
	gboolean enabled	= FALSE;
	GtkWidget *focus	= gtk_root_get_focus(GTK_ROOT(w));
	GActionGroup *group = focus ? beresta_actions_lookup(focus, "editor") : NULL;
	return group && g_action_group_query_action(group, action, &enabled, NULL, NULL, NULL, NULL) && enabled;
}

static void press(GtkWidget *w, const char *name) {
	g_assert_true(gtk_widget_activate_action(w, name, NULL));
	test_spin(100);
}

static gboolean focus_in(GtkWidget *w, gpointer part) {
	GtkWidget *focus = gtk_root_get_focus(GTK_ROOT(w));
	return focus && (focus == part || gtk_widget_is_ancestor(focus, part));
}

// the title of the toast shown, NULL when none
static const char *toast(GtkWidget *w) {
	GtkWidget *found = find_type(w, g_type_from_name("AdwToastWidget"));
	if (!found)
		return NULL;
	AdwToast *t = NULL;
	g_object_get(found, "toast", &t, NULL);
	const char *title = adw_toast_get_title(t);
	g_object_unref(t);
	return title;
}

// the button of the toast shown
static void click_toast(GtkWidget *w) {
	GtkWidget *button = find_type(find_type(w, g_type_from_name("AdwToastWidget")), GTK_TYPE_BUTTON);
	g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(button)), ==, "Undo");
	g_signal_emit_by_name(button, "clicked");
	test_spin(100);
}

static void test_undo_deletion(void) {
	Undo u;
	undo_setup(&u, 1100);
	press(u.w, "win.focus-list");
	g_assert_false(can(u.w, "undo"));

	// from the text of the note: the focus goes to the list, so Ctrl+Z is the deletion's
	beresta_note_list_select(u.list, u.b);
	press(u.w, "win.focus-note");
	g_assert_true(focus_in(u.w, beresta_editor_view_get_text_view(u.editor)));
	gtk_text_buffer_insert_at_cursor(gtk_text_view_get_buffer(beresta_editor_view_get_text_view(u.editor)), "x", 1);
	test_spin(50);
	press(u.w, "note.trash");
	g_assert_true(trashed(&u, u.b));
	g_assert_true(focus_in(u.w, u.list));
	g_assert_cmpstr(beresta_note_list_get_primary(u.list), !=, u.b);
	g_assert_cmpstr(toast(u.w), ==, "Note deleted");
	g_assert_true(can(u.w, "undo"));
	g_assert_false(can(u.w, "redo"));
	// in the text and in the search Ctrl+Z stays theirs
	press(u.w, "win.focus-note");
	g_assert_false(can(u.w, "undo"));
	press(u.w, "win.focus-search");
	g_assert_false(can(u.w, "undo"));
	press(u.w, "win.focus-list");
	press(u.w, "editor.undo");
	g_assert_false(trashed(&u, u.b));
	g_assert_cmpstr(beresta_note_list_get_primary(u.list), ==, u.b);
	g_assert_cmpstr(beresta_editor_view_get_note(u.editor), ==, u.b);
	g_assert_false(can(u.w, "undo"));
	g_assert_true(can(u.w, "redo"));

	// again, and back by the toast's button
	press(u.w, "editor.redo");
	g_assert_true(trashed(&u, u.b));
	click_toast(u.w);
	g_assert_false(trashed(&u, u.b));
	g_assert_cmpstr(beresta_note_list_get_primary(u.list), ==, u.b);
	g_assert_true(focus_in(u.w, u.list));
	undo_teardown(&u);
}

// several at once are one step; the folders' Ctrl+Z is the same
static void test_undo_several(void) {
	Undo u;
	undo_setup(&u, 1100);
	press(u.w, "win.focus-list");
	gtk_selection_model_select_all(beresta_note_list_get_selection(u.list));
	press(u.w, "note.trash");
	g_assert_true(trashed(&u, u.a) && trashed(&u, u.b) && trashed(&u, u.c));
	g_assert_cmpstr(toast(u.w), ==, "3 notes deleted");
	g_assert_cmpuint(beresta_note_list_get_n_selected(u.list), ==, 0);
	g_assert_true(can(u.w, "undo")); // the empty list keeps the focus
	// nor does the editor count the notes that were selected
	GtkStack *stack = GTK_STACK(gtk_widget_get_ancestor(GTK_WIDGET(beresta_editor_view_get_text_view(u.editor)), GTK_TYPE_STACK));
	g_assert_cmpstr(gtk_stack_get_visible_child_name(stack), ==, "empty");
	press(u.w, "win.focus-folders");
	g_assert_true(can(u.w, "undo"));
	press(u.w, "editor.undo");
	g_assert_false(trashed(&u, u.a) || trashed(&u, u.b) || trashed(&u, u.c));
	g_assert_cmpuint(beresta_note_list_get_n_selected(u.list), ==, 3);
	g_assert_true(focus_in(u.w, u.sidebar));

	// dropped onto Recently Deleted: one step; those there already are not a part of it
	g_autoptr(BerestaSource) trash = beresta_source_new(BERESTA_SOURCE_TRASH, NULL);
	const char *ids[]			   = {u.a, u.b, NULL};
	g_assert_true(beresta_sidebar_drop_notes(u.sidebar, ids, trash, NULL));
	g_assert_false(beresta_sidebar_drop_notes(u.sidebar, ids, trash, NULL));
	test_spin(100);
	g_assert_true(can(u.w, "undo"));
	press(u.w, "editor.undo");
	g_assert_false(trashed(&u, u.a) || trashed(&u, u.b));
	g_assert_false(can(u.w, "undo"));

	// a folder's name being typed has the Ctrl+Z of its field
	g_assert_true(beresta_sidebar_drop_notes(u.sidebar, ids, trash, NULL));
	test_spin(100);
	press(u.w, "sidebar.new-folder");
	g_assert_nonnull(beresta_sidebar_get_rename_entry(u.sidebar));
	g_assert_true(focus_in(u.w, beresta_sidebar_get_rename_entry(u.sidebar)));
	g_assert_false(can(u.w, "undo"));
	undo_teardown(&u);
}

// another source, a search: the window goes to the note's folder
static void test_undo_elsewhere(void) {
	Undo u;
	undo_setup(&u, 1100);
	g_autoptr(BerestaSource) trash	= beresta_source_new(BERESTA_SOURCE_TRASH, NULL);
	g_autoptr(BerestaSource) folder = beresta_source_new(BERESTA_SOURCE_FOLDER, u.work);
	press(u.w, "win.focus-list");
	beresta_note_list_select(u.list, u.a);
	press(u.w, "note.trash");
	// the note open in the trash is read-only: Ctrl+Z in its text is the deletion's
	beresta_sidebar_select(u.sidebar, trash);
	press(u.w, "win.focus-note");
	g_assert_true(focus_in(u.w, beresta_editor_view_get_text_view(u.editor)));
	g_assert_true(can(u.w, "undo"));
	press(u.w, "editor.undo");
	g_assert_false(trashed(&u, u.a));
	g_assert_true(beresta_source_equal(beresta_sidebar_get_source(u.sidebar), folder));
	g_assert_cmpstr(beresta_note_list_get_primary(u.list), ==, u.a);
	g_assert_true(focus_in(u.w, u.list));

	// a search that does not list it, in the folder it is in
	press(u.w, "note.trash");
	beresta_note_list_search(u.list, "banana");
	press(u.w, "win.focus-list");
	press(u.w, "editor.undo");
	g_assert_cmpstr(beresta_note_list_get_primary(u.list), ==, u.a);
	g_assert_cmpuint(g_list_model_get_n_items(beresta_note_list_get_model(u.list)), ==, 3);
	undo_teardown(&u);
}

// steps with nothing left in the trash are forgotten, and their toast goes
static void test_undo_stale(void) {
	Undo u;
	undo_setup(&u, 1100);
	press(u.w, "win.focus-list");
	beresta_note_list_select(u.list, u.a);
	press(u.w, "note.trash");
	beresta_note_list_select(u.list, u.b);
	press(u.w, "note.trash");
	// purged: the step before is the one to undo now
	g_assert_true(beresta_library_purge_note(u.t->library, u.b, NULL));
	test_spin(500);
	g_assert_null(toast(u.w));
	g_assert_true(can(u.w, "undo"));
	// recovered by hand: nothing is left
	g_assert_true(beresta_library_restore_note(u.t->library, u.a, NULL));
	test_spin(100);
	g_assert_false(can(u.w, "undo"));

	// purged notes of a step are passed over
	const char *ids[]			   = {u.a, u.c, NULL};
	g_autoptr(BerestaSource) trash = beresta_source_new(BERESTA_SOURCE_TRASH, NULL);
	g_assert_true(beresta_sidebar_drop_notes(u.sidebar, ids, trash, NULL));
	g_assert_true(beresta_library_purge_note(u.t->library, u.a, NULL));
	test_spin(100);
	press(u.w, "editor.undo");
	g_assert_false(trashed(&u, u.c));
	g_assert_cmpstr(beresta_note_list_get_primary(u.list), ==, u.c);

	// a deleted folder's notes are not a step
	g_assert_true(beresta_library_delete_folder(u.t->library, u.work, NULL));
	test_spin(100);
	g_assert_true(trashed(&u, u.c));
	g_assert_false(can(u.w, "undo"));
	undo_teardown(&u);
}

// folded into pages: a deletion goes back to the list, and stays there
static void test_undo_narrow(void) {
	Undo u;
	undo_setup(&u, 400);
	AdwNavigationSplitView *inner = ADW_NAVIGATION_SPLIT_VIEW(find_type(u.w, ADW_TYPE_NAVIGATION_SPLIT_VIEW));
	beresta_note_list_select(u.list, u.b);
	press(u.w, "win.focus-note");
	test_spin(400);
	g_assert_true(adw_navigation_split_view_get_show_content(inner));
	press(u.w, "note.trash");
	test_spin(400);
	g_assert_false(adw_navigation_split_view_get_show_content(inner));
	g_assert_true(can(u.w, "undo"));
	press(u.w, "editor.undo");
	test_spin(400);
	g_assert_false(trashed(&u, u.b));
	g_assert_cmpstr(beresta_note_list_get_primary(u.list), ==, u.b);
	g_assert_false(adw_navigation_split_view_get_show_content(inner));
	undo_teardown(&u);
}

// a note's own window has a stack of its own
static void test_undo_note_window(void) {
	Undo u;
	undo_setup(&u, 1100);
	GtkWidget *own = GTK_WIDGET(beresta_note_window_present(app, u.t->library, u.a));
	test_spin(200);
	press(own, "note.trash");
	g_assert_true(trashed(&u, u.a));
	g_assert_cmpstr(toast(own), ==, "Note deleted");
	g_assert_null(toast(u.w));
	press(u.w, "win.focus-list");
	g_assert_false(can(u.w, "undo"));
	g_assert_true(can(own, "undo"));
	// also from the header, where the menu that deleted leaves the focus
	gtk_widget_grab_focus(
			find_type(GTK_WIDGET(beresta_editor_view_get_header(BERESTA_EDITOR_VIEW(find_type(own, BERESTA_TYPE_EDITOR_VIEW)))),
					GTK_TYPE_MENU_BUTTON));
	press(own, "editor.undo");
	g_assert_false(trashed(&u, u.a));
	g_assert_false(can(own, "undo"));
	test_spin(500); // the first toast is gone from the screen
	press(own, "note.trash");
	click_toast(own);
	g_assert_false(trashed(&u, u.a));
	gtk_window_destroy(GTK_WINDOW(own));
	undo_teardown(&u);
}

int main(int argc, char **argv) {
	test_init(&argc, &argv);
	app = GTK_APPLICATION(adw_application_new("net.jlab13.beresta.test", G_APPLICATION_NON_UNIQUE));
	g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
	g_test_add_func("/window/wide", test_wide);
	g_test_add_func("/window/narrow", test_narrow);
	g_test_add_func("/window/actions", test_actions);
	g_test_add_func("/window/first-note-shown", test_first_note_shown);
	g_test_add_func("/window/undo-deletion", test_undo_deletion);
	g_test_add_func("/window/undo-several", test_undo_several);
	g_test_add_func("/window/undo-elsewhere", test_undo_elsewhere);
	g_test_add_func("/window/undo-stale", test_undo_stale);
	g_test_add_func("/window/undo-narrow", test_undo_narrow);
	g_test_add_func("/window/undo-note-window", test_undo_note_window);
	int rc = g_test_run();
	g_object_unref(app);
	return rc;
}
