#include "window/main_window.h"

#include "app/actions.h"
#include "core/i18n.h"
#include "core/settings.h"
#include "editor/editor_view.h"
#include "notelist/note_list.h"
#include "sidebar/sidebar.h"
#include "window/trash_toast.h"

struct _BerestaMainWindow {
	AdwApplicationWindow parent_instance;
	BerestaLibrary *library;
	BerestaSync *sync;
	BerestaTrashUndo *trash_undo;
	AdwOverlaySplitView *outer;
	AdwNavigationSplitView *inner;
	AdwNavigationPage *list_page;
	AdwNavigationPage *note_page;
	BerestaSidebar *sidebar;
	BerestaNoteList *list;
	BerestaEditorView *editor;
	BerestaActionRouter *routers[4];
};

G_DEFINE_FINAL_TYPE(BerestaMainWindow, beresta_main_window, ADW_TYPE_APPLICATION_WINDOW)


/* ==== the columns talk to each other ==== */

static void update_list_title(BerestaMainWindow *self) {
	const char *title = beresta_sidebar_get_title(self->sidebar, beresta_sidebar_get_source(self->sidebar));
	adw_navigation_page_set_title(self->list_page, title ? title : "");
}

static void update_note_title(BerestaMainWindow *self) {
	const char *title = beresta_editor_view_get_title(self->editor);
	adw_navigation_page_set_title(self->note_page, *title ? title : C_("Window", "Note"));
}

static void on_source_changed(BerestaSidebar *sidebar, BerestaMainWindow *self) {
	update_list_title(self);
	beresta_note_list_set_source(self->list, beresta_sidebar_get_source(sidebar));
	// narrow: the sidebar is over the list, out of the way once a source is picked
	if (adw_overlay_split_view_get_collapsed(self->outer))
		adw_overlay_split_view_set_show_sidebar(self->outer, FALSE);
}

static void on_selection_changed(BerestaNoteList *list, BerestaMainWindow *self) {
	guint n = beresta_note_list_get_n_selected(list);
	if (n >= 2) {
		beresta_editor_view_show_selection_count(self->editor, n);
		return;
	}
	const char *id = beresta_note_list_get_primary(list);
	// none: also to take away "N notes selected", which has no note either
	if (!id || g_strcmp0(id, beresta_editor_view_get_note(self->editor)) != 0)
		beresta_editor_view_set_note(self->editor, id);
	// folded into pages: a note the user picked opens its page
	if (id && adw_navigation_split_view_get_collapsed(self->inner) && beresta_note_list_get_picked(list))
		adw_navigation_split_view_set_show_content(self->inner, TRUE);
}

static void focus_note(BerestaMainWindow *self, BerestaFocus where) {
	if (!beresta_editor_view_get_note(self->editor))
		return;
	adw_navigation_split_view_set_show_content(self->inner, TRUE);
	beresta_editor_view_focus_text(self->editor, where);
}

static void on_activate_note(BerestaNoteList *list, BerestaMainWindow *self) { focus_note(self, BERESTA_FOCUS_FROM_LIST); }

static void on_note_created(BerestaNoteList *list, const char *id, BerestaMainWindow *self) {
	if (g_strcmp0(id, beresta_editor_view_get_note(self->editor)) != 0)
		beresta_editor_view_set_note(self->editor, id);
	focus_note(self, BERESTA_FOCUS_START);
}

static void focus_sidebar(BerestaMainWindow *self) {
	adw_overlay_split_view_set_show_sidebar(self->outer, TRUE);
	beresta_sidebar_focus(self->sidebar);
}

static void focus_list(BerestaMainWindow *self) {
	adw_navigation_split_view_set_show_content(self->inner, FALSE);
	beresta_note_list_focus(self->list);
}

static void on_focus_sidebar(gpointer sender, BerestaMainWindow *self) { focus_sidebar(self); }

static void on_focus_list(gpointer sender, BerestaMainWindow *self) { focus_list(self); }

static void on_editor_title(GObject *editor, GParamSpec *pspec, BerestaMainWindow *self) { update_note_title(self); }

static void on_library_changed(BerestaLibrary *library, const BerestaChanges *changes, BerestaMainWindow *self) {
	if (g_hash_table_size(changes->folders))
		update_list_title(self);
}


/* ==== a deletion and its undo (docs/ui.md §4.8) ==== */

// Ctrl+Z where the focus is brings the notes deleted back (the list, the folders)
static gboolean undo_at_focus(BerestaMainWindow *self) {
	GtkWidget *focus = gtk_root_get_focus(GTK_ROOT(self));
	return focus && beresta_actions_lookup(focus, "editor") == beresta_trash_undo_get_actions(self->trash_undo);
}

// the focus goes to the list, so that Ctrl+Z is for the deletion, not for the text of the note that
// took its place (the folders keep it: Ctrl+Z is the same there)
static void on_trashed(BerestaTrashUndo *undo, BerestaMainWindow *self) {
	if (!undo_at_focus(self))
		focus_list(self);
}

// where they are listed already (a search too), else in the folder of the last one
static void on_restored(BerestaTrashUndo *undo, const char *const *ids, BerestaMainWindow *self) {
	GtkWidget *focus		  = gtk_root_get_focus(GTK_ROOT(self));
	const gboolean in_sidebar = focus && gtk_widget_is_ancestor(focus, GTK_WIDGET(self->sidebar));
	if (!beresta_note_list_select_listed(self->list, ids)) {
		g_autoptr(BerestaNote) note = beresta_library_note(self->library, ids[g_strv_length((char **)ids) - 1]);
		if (!note)
			return;
		g_autoptr(BerestaSource) folder = beresta_source_new(BERESTA_SOURCE_FOLDER, note->folder);
		beresta_sidebar_select(self->sidebar, folder);
		// the folder was the source already, under a search: the sidebar has nothing to tell
		if (!beresta_note_list_select_listed(self->list, ids)) {
			beresta_note_list_set_source(self->list, beresta_sidebar_get_source(self->sidebar));
			beresta_note_list_select_listed(self->list, ids);
		}
	}
	// the list takes the focus as it shows the notes; the folders keep it
	if (in_sidebar && adw_overlay_split_view_get_show_sidebar(self->outer))
		beresta_sidebar_focus(self->sidebar);
	// from the toast's button, or from a note in the trash open in the editor
	if (!undo_at_focus(self))
		focus_list(self);
}


static void on_show_sidebar(AdwOverlaySplitView *outer, GParamSpec *pspec, BerestaMainWindow *self) {
	if (!adw_overlay_split_view_get_collapsed(outer))
		g_settings_set_boolean(beresta_settings(), "show-sidebar", adw_overlay_split_view_get_show_sidebar(outer));
}


/* ==== win.* ==== */

static void win_focus_search(GSimpleAction *a, GVariant *p, gpointer data) {
	BerestaMainWindow *self = data;
	adw_navigation_split_view_set_show_content(self->inner, FALSE);
	beresta_note_list_focus_search(self->list);
}

static void win_focus_folders(GSimpleAction *a, GVariant *p, gpointer data) { focus_sidebar(data); }

static void win_focus_list(GSimpleAction *a, GVariant *p, gpointer data) { focus_list(data); }

static void win_focus_note(GSimpleAction *a, GVariant *p, gpointer data) { focus_note(data, BERESTA_FOCUS_FROM_LIST); }

static void win_toggle_sidebar(GSimpleAction *a, GVariant *p, gpointer data) {
	BerestaMainWindow *self = data;
	adw_overlay_split_view_set_show_sidebar(self->outer, !adw_overlay_split_view_get_show_sidebar(self->outer));
}

static void win_fullscreen(GSimpleAction *a, GVariant *p, gpointer data) {
	GtkWindow *window = data;
	if (gtk_window_is_fullscreen(window))
		gtk_window_unfullscreen(window);
	else
		gtk_window_fullscreen(window);
}

static void win_close(GSimpleAction *a, GVariant *p, gpointer data) { gtk_window_close(data); }

static const GActionEntry win_entries[] = {
		{.name = "focus-search",	 .activate = win_focus_search	 },
		{.name = "focus-folders",  .activate = win_focus_folders },
		{.name = "focus-list",	   .activate = win_focus_list	 },
		{.name = "focus-note",	   .activate = win_focus_note	 },
		{.name = "toggle-sidebar", .activate = win_toggle_sidebar},
		{.name = "fullscreen",	   .activate = win_fullscreen	 },
		{.name = "close",		  .activate = win_close		   },
};


/* ==== building it ==== */

static GMenuModel *main_menu(void) {
	GMenu *menu = g_menu_new();
	GMenu *s	= g_menu_new();
	g_menu_append(s, C_("Menu", "New Folder"), "sidebar.new-folder");
	g_menu_append_section(menu, NULL, G_MENU_MODEL(s));
	g_object_unref(s);
	s = g_menu_new();
	g_menu_append(s, C_("Menu", "Import Markdown…"), "list.import-markdown");
	g_menu_append(s, C_("Menu", "Export as Markdown…"), "note.export");
	g_menu_append_section(menu, NULL, G_MENU_MODEL(s));
	g_object_unref(s);
	s = g_menu_new();
	g_menu_append(s, C_("Menu", "Sync Now"), "app.sync-now");
	g_menu_append(s, C_("Menu", "Show Recovery Key…"), "app.show-recovery-key");
	g_menu_append(s, C_("Menu", "Add Another Device…"), "app.add-device");
	g_menu_append_section(menu, NULL, G_MENU_MODEL(s));
	g_object_unref(s);
	s = g_menu_new();
	g_menu_append(s, C_("Menu", "Preferences"), "app.preferences");
	g_menu_append(s, C_("Menu", "Keyboard Shortcuts"), "app.shortcuts");
	g_menu_append(s, C_("Menu", "About Beresta"), "app.about");
	g_menu_append_section(menu, NULL, G_MENU_MODEL(s));
	g_object_unref(s);
	return G_MENU_MODEL(menu);
}

static GtkWidget *sidebar_column(BerestaMainWindow *self) {
	GtkWidget *view	  = adw_toolbar_view_new();
	GtkWidget *header = adw_header_bar_new();
	adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), adw_window_title_new("Beresta", NULL));
	GtkWidget *menu = gtk_menu_button_new();
	gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu), "open-menu-symbolic");
	gtk_menu_button_set_primary(GTK_MENU_BUTTON(menu), TRUE); // F10
	gtk_widget_set_tooltip_text(menu, C_("Window", "Main Menu"));
	g_autoptr(GMenuModel) model = main_menu();
	gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu), model);
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), menu);
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), GTK_WIDGET(self->sidebar));
	if (self->sync)
		adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(view), beresta_sync_status_new(self->sync));
	return view;
}

static void build(BerestaMainWindow *self) {
	// the parts first, unparented, so the routers can be inserted before any child exists
	self->sidebar = BERESTA_SIDEBAR(beresta_sidebar_new(self->library));
	self->list	  = BERESTA_NOTE_LIST(beresta_note_list_new(self->library));
	self->editor  = BERESTA_EDITOR_VIEW(beresta_editor_view_new(self->library, FALSE));
	g_object_ref_sink(self->sidebar);
	g_object_ref_sink(self->list);
	g_object_ref_sink(self->editor);
	self->trash_undo = beresta_trash_undo_new(self->library);
	beresta_sidebar_set_trash_undo(self->sidebar, self->trash_undo);
	beresta_note_list_set_trash_undo(self->list, self->trash_undo);
	beresta_editor_view_set_trash_undo(self->editor, self->trash_undo);

	g_action_map_add_action_entries(G_ACTION_MAP(self), win_entries, G_N_ELEMENTS(win_entries), self);
	GtkWindow *w	 = GTK_WINDOW(self);
	self->routers[0] = beresta_action_router_new(w, "note", beresta_actions_lookup(GTK_WIDGET(self->list), "note"));
	self->routers[1] = beresta_action_router_new(w, "list", beresta_actions_lookup(GTK_WIDGET(self->list), "list"));
	self->routers[2] = beresta_action_router_new(w, "sidebar", beresta_actions_lookup(GTK_WIDGET(self->sidebar), "sidebar"));
	self->routers[3] = beresta_action_router_new(w, "editor", NULL);

	// the sidebar toggle: at the start of the list's header (F9)
	GtkWidget *toggle = gtk_toggle_button_new();
	gtk_button_set_icon_name(GTK_BUTTON(toggle), "sidebar-show-symbolic");
	gtk_widget_set_tooltip_text(toggle, C_("Window", "Show Sidebar"));
	adw_header_bar_pack_start(beresta_note_list_get_header(self->list), toggle);

	self->list_page = adw_navigation_page_new(GTK_WIDGET(self->list), "");
	adw_navigation_page_set_tag(self->list_page, "list");
	self->note_page = adw_navigation_page_new(GTK_WIDGET(self->editor), C_("Window", "Note"));
	adw_navigation_page_set_tag(self->note_page, "note");
	self->inner = ADW_NAVIGATION_SPLIT_VIEW(adw_navigation_split_view_new());
	adw_navigation_split_view_set_sidebar(self->inner, self->list_page);
	adw_navigation_split_view_set_content(self->inner, self->note_page);
	adw_navigation_split_view_set_min_sidebar_width(self->inner, 220);
	adw_navigation_split_view_set_max_sidebar_width(self->inner, 420);
	adw_navigation_split_view_set_sidebar_width_fraction(self->inner, 0.36);

	self->outer = ADW_OVERLAY_SPLIT_VIEW(adw_overlay_split_view_new());
	adw_overlay_split_view_set_sidebar(self->outer, sidebar_column(self));
	adw_overlay_split_view_set_content(self->outer, GTK_WIDGET(self->inner));
	adw_overlay_split_view_set_min_sidebar_width(self->outer, 180);
	adw_overlay_split_view_set_max_sidebar_width(self->outer, 320);
	adw_overlay_split_view_set_sidebar_width_fraction(self->outer, 0.2);
	g_object_bind_property(self->outer, "show-sidebar", toggle, "active", G_BINDING_SYNC_CREATE | G_BINDING_BIDIRECTIONAL);
	// remembered only as the user leaves it in a wide window: folding hides it on its own
	adw_overlay_split_view_set_show_sidebar(self->outer, g_settings_get_boolean(beresta_settings(), "show-sidebar"));
	g_signal_connect(self->outer, "notify::show-sidebar", G_CALLBACK(on_show_sidebar), self);

	// narrow windows fold the columns
	AdwBreakpoint *fold_sidebar = adw_breakpoint_new(adw_breakpoint_condition_parse("max-width: 860sp"));
	adw_breakpoint_add_setters(fold_sidebar, G_OBJECT(self->outer), "collapsed", TRUE, NULL);
	adw_application_window_add_breakpoint(ADW_APPLICATION_WINDOW(self), fold_sidebar);
	AdwBreakpoint *fold_all = adw_breakpoint_new(adw_breakpoint_condition_parse("max-width: 560sp"));
	adw_breakpoint_add_setters(fold_all, G_OBJECT(self->outer), "collapsed", TRUE, G_OBJECT(self->inner), "collapsed", TRUE, NULL);
	adw_application_window_add_breakpoint(ADW_APPLICATION_WINDOW(self), fold_all);

	adw_application_window_set_content(ADW_APPLICATION_WINDOW(self), beresta_trash_toast_new(self->trash_undo, GTK_WIDGET(self->outer)));

	g_signal_connect(self->sidebar, "source-changed", G_CALLBACK(on_source_changed), self);
	g_signal_connect(self->sidebar, "focus-list", G_CALLBACK(on_focus_list), self);
	g_signal_connect(self->list, "selection-changed", G_CALLBACK(on_selection_changed), self);
	g_signal_connect(self->list, "activate-note", G_CALLBACK(on_activate_note), self);
	g_signal_connect(self->list, "focus-sidebar", G_CALLBACK(on_focus_sidebar), self);
	g_signal_connect(self->list, "note-created", G_CALLBACK(on_note_created), self);
	g_signal_connect(self->editor, "focus-list", G_CALLBACK(on_focus_list), self);
	g_signal_connect(self->editor, "notify::title", G_CALLBACK(on_editor_title), self);
	g_signal_connect(self->library, "changed", G_CALLBACK(on_library_changed), self);
	g_signal_connect(self->trash_undo, "trashed", G_CALLBACK(on_trashed), self);
	g_signal_connect(self->trash_undo, "restored", G_CALLBACK(on_restored), self);

	update_list_title(self);
	beresta_note_list_set_source(self->list, beresta_sidebar_get_source(self->sidebar));
	// the list selected its first note before these signals were connected
	on_selection_changed(self->list, self);
}


/* ==== the window's size, remembered ==== */

static gboolean on_close_request(GtkWindow *window) {
	GSettings *s = beresta_settings();
	if (!gtk_window_is_maximized(window) && !gtk_window_is_fullscreen(window)) {
		int w = 0, h = 0;
		gtk_window_get_default_size(window, &w, &h);
		g_settings_set_int(s, "window-width", w);
		g_settings_set_int(s, "window-height", h);
	}
	g_settings_set_boolean(s, "window-maximized", gtk_window_is_maximized(window));
	return GTK_WINDOW_CLASS(beresta_main_window_parent_class)->close_request(window);
}

static void beresta_main_window_dispose(GObject *obj) {
	BerestaMainWindow *self = BERESTA_MAIN_WINDOW(obj);
	if (self->library)
		g_signal_handlers_disconnect_by_data(self->library, self);
	if (self->trash_undo)
		g_signal_handlers_disconnect_by_data(self->trash_undo, self);
	for (guint i = 0; i < G_N_ELEMENTS(self->routers); i++)
		g_clear_object(&self->routers[i]);
	g_clear_object(&self->trash_undo);
	g_clear_object(&self->sidebar);
	g_clear_object(&self->list);
	g_clear_object(&self->editor);
	g_clear_object(&self->library);
	g_clear_object(&self->sync);
	G_OBJECT_CLASS(beresta_main_window_parent_class)->dispose(obj);
}

static void beresta_main_window_class_init(BerestaMainWindowClass *klass) {
	G_OBJECT_CLASS(klass)->dispose		   = beresta_main_window_dispose;
	GTK_WINDOW_CLASS(klass)->close_request = on_close_request;
}

static void beresta_main_window_init(BerestaMainWindow *self) {}

GtkWidget *beresta_main_window_new(GtkApplication *app, BerestaLibrary *library, BerestaSync *sync) {
	BerestaMainWindow *self = g_object_new(BERESTA_TYPE_MAIN_WINDOW, "application", app, "title", "Beresta", NULL);
	self->library			= g_object_ref(library);
	self->sync				= sync ? g_object_ref(sync) : NULL;
	GSettings *s			= beresta_settings();
	gtk_window_set_default_size(GTK_WINDOW(self), g_settings_get_int(s, "window-width"), g_settings_get_int(s, "window-height"));
	if (g_settings_get_boolean(s, "window-maximized"))
		gtk_window_maximize(GTK_WINDOW(self));
	gtk_widget_set_size_request(GTK_WIDGET(self), 360, 400);
	build(self);
	return GTK_WIDGET(self);
}
