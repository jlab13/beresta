/* the main window: its columns fold on narrow windows, win.* actions, the sidebar remembered */

#include "app_test.h"

#include "core/settings.h"
#include "editor/editor_view.h"
#include "notelist/note_list.h"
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

int main(int argc, char **argv) {
	test_init(&argc, &argv);
	app = GTK_APPLICATION(adw_application_new("net.jlab13.beresta.test", G_APPLICATION_NON_UNIQUE));
	g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
	g_test_add_func("/window/wide", test_wide);
	g_test_add_func("/window/narrow", test_narrow);
	g_test_add_func("/window/actions", test_actions);
	g_test_add_func("/window/first-note-shown", test_first_note_shown);
	int rc = g_test_run();
	g_object_unref(app);
	return rc;
}
