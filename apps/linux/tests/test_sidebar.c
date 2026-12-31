/* the sidebar (docs/ui.md §3): its rows, the selection across changes, folders, drops */

#include <string.h>

#include "app_test.h"

#include "core/errors.h"
#include "core/settings.h"
#include "sidebar/sidebar.h"

typedef struct {
	TestLib *t;
	BerestaSidebar *sidebar;
	int told;			// source-changed
	const char *wanted; // a folder a test waits for
} Fixture;

static void on_source_changed(BerestaSidebar *sidebar, Fixture *f) { f->told++; }

static BerestaSidebar *make_sidebar(Fixture *f) {
	BerestaSidebar *s = BERESTA_SIDEBAR(beresta_sidebar_new(f->t->library));
	g_object_ref_sink(s);
	g_signal_connect(s, "source-changed", G_CALLBACK(on_source_changed), f);
	return s;
}

static void setup(Fixture *f, gconstpointer data) {
	g_settings_reset(beresta_settings(), "source");
	f->t = test_lib_new();
}

static void teardown(Fixture *f, gconstpointer data) {
	g_clear_object(&f->sidebar);
	test_lib_free(f->t);
}

static char *folder(Fixture *f, const char *name) {
	g_autoptr(GError) error = NULL;
	char *id				= beresta_library_create_folder(f->t->library, name, &error);
	g_assert_no_error(error);
	return id;
}

static char *note(Fixture *f, const char *text, const char *in) {
	g_autoptr(GError) error = NULL;
	char *id				= beresta_library_create_note(f->t->library, in, text, &error);
	g_assert_no_error(error);
	return id;
}

// the rows' sources as "all|folder:|folder:<id>|trash|tag:<name>"
static char *sources(BerestaSidebar *s) {
	g_autoptr(GPtrArray) all = beresta_sidebar_get_sources(s);
	g_autoptr(GString) out	 = g_string_new(NULL);
	for (guint i = 0; i < all->len; i++) {
		g_autofree char *one = beresta_source_to_string(all->pdata[i]);
		g_string_append_printf(out, "%s%s", i ? "|" : "", one);
	}
	return g_strdup(out->str);
}

static char *source(BerestaSidebar *s) { return beresta_source_to_string(beresta_sidebar_get_source(s)); }

static BerestaSource *folder_src(const char *id) { return beresta_source_new(BERESTA_SOURCE_FOLDER, id); }

static gboolean is_trashed(BerestaLibrary *lib, const char *id) {
	g_autoptr(BerestaNote) n = beresta_library_note(lib, id);
	return n && n->trashed;
}


/* ==== rows ==== */

static void test_rows_and_counts(Fixture *f, gconstpointer data) {
	g_autofree char *work = folder(f, "Робота");
	g_autofree char *a = note(f, "one", NULL), *b = note(f, "two", NULL), *c = note(f, "plan #дім", work);
	f->sidebar				= make_sidebar(f);
	BerestaSidebar *s		= f->sidebar;
	g_autofree char *got	= sources(s);
	g_autofree char *expect = g_strdup_printf("all|folder:|folder:%s|tag:дім", work); // no Recently Deleted while empty
	g_assert_cmpstr(got, ==, expect);
	g_autoptr(BerestaSource) all	 = beresta_source_new(BERESTA_SOURCE_ALL, NULL);
	g_autoptr(BerestaSource) notes	 = folder_src("");
	g_autoptr(BerestaSource) in_work = folder_src(work);
	g_autoptr(BerestaSource) tag	 = beresta_source_new(BERESTA_SOURCE_TAG, "ДІМ"); // whatever the case
	g_autoptr(BerestaSource) trash	 = beresta_source_new(BERESTA_SOURCE_TRASH, NULL);
	g_assert_cmpint(beresta_sidebar_get_count(s, all), ==, 3);
	g_assert_cmpint(beresta_sidebar_get_count(s, notes), ==, 2);
	g_assert_cmpint(beresta_sidebar_get_count(s, in_work), ==, 1);
	g_assert_cmpint(beresta_sidebar_get_count(s, trash), ==, -1);
	g_assert_cmpstr(beresta_sidebar_get_title(s, notes), ==, "Notes");
	g_assert_cmpstr(beresta_sidebar_get_title(s, in_work), ==, "Робота");
	g_assert_cmpstr(beresta_sidebar_get_title(s, tag), ==, "#дім");
	g_assert_cmpstr(beresta_sidebar_get_title(s, all), ==, "All Notes");

	// two section headers that cannot be selected, All Notes selected
	GtkListBox *list = beresta_sidebar_get_list(s);
	g_assert_false(gtk_list_box_row_get_selectable(gtk_list_box_get_row_at_index(list, 0)));
	g_assert_false(gtk_list_box_row_get_selectable(gtk_list_box_get_row_at_index(list, 4)));
	g_assert_null(gtk_list_box_get_row_at_index(list, 6));
	g_assert_true(gtk_list_box_get_selected_row(list) == gtk_list_box_get_row_at_index(list, 1));
	g_autofree char *selected = source(s);
	g_assert_cmpstr(selected, ==, "all");

	// a note goes to the trash: Recently Deleted shows, the counts follow
	g_autofree char *d = note(f, "three", NULL);
	g_assert_true(beresta_library_trash_note(f->t->library, d, NULL));
	test_spin(50);
	g_assert_cmpint(beresta_sidebar_get_count(s, trash), ==, 1);
	g_assert_cmpint(beresta_sidebar_get_count(s, all), ==, 3);
	g_assert_cmpstr(beresta_sidebar_get_title(s, trash), ==, "Recently Deleted");
	g_assert_cmpint(f->told, ==, 0);
}


/* ==== selection ==== */

static void test_selection_is_told_and_restored(Fixture *f, gconstpointer data) {
	g_autofree char *work = folder(f, "Робота");
	f->sidebar			  = make_sidebar(f);
	BerestaSidebar *s	  = f->sidebar;
	// the user clicks the folder: rows header, All Notes, Notes, Робота
	GtkListBox *list = beresta_sidebar_get_list(s);
	gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, 3));
	g_assert_cmpint(f->told, ==, 1);
	g_autofree char *now	= source(s);
	g_autofree char *expect = g_strconcat("folder:", work, NULL);
	g_assert_cmpstr(now, ==, expect);
	g_autofree char *saved = g_settings_get_string(beresta_settings(), "source");
	g_assert_cmpstr(saved, ==, expect);

	// a section header is never selected
	gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, 0));
	g_assert_true(gtk_list_box_get_selected_row(list) == gtk_list_box_get_row_at_index(list, 3));

	// the next launch starts there
	BerestaSidebar *again	  = BERESTA_SIDEBAR(g_object_ref_sink(beresta_sidebar_new(f->t->library)));
	g_autofree char *restored = source(again);
	g_assert_cmpstr(restored, ==, expect);
	g_object_unref(again);

	// select() tells when it changes, and only then
	g_autoptr(BerestaSource) all = beresta_source_new(BERESTA_SOURCE_ALL, NULL);
	beresta_sidebar_select(s, all);
	g_assert_cmpint(f->told, ==, 2);
	beresta_sidebar_select(s, all);
	g_assert_cmpint(f->told, ==, 2);
	g_assert_true(gtk_list_box_get_selected_row(list) == gtk_list_box_get_row_at_index(list, 1));
	// a source that is not there: All Notes
	g_autoptr(BerestaSource) nothing = beresta_source_new(BERESTA_SOURCE_TAG, "nothing");
	beresta_sidebar_select(s, nothing);
	g_autofree char *after = source(s);
	g_assert_cmpstr(after, ==, "all");
}

static void test_restore_falls_back(Fixture *f, gconstpointer data) {
	g_autofree char *work			 = folder(f, "Робота");
	f->sidebar						 = make_sidebar(f);
	g_autoptr(BerestaSource) in_work = folder_src(work);
	beresta_sidebar_select(f->sidebar, in_work);
	g_assert_true(beresta_library_delete_folder(f->t->library, work, NULL));
	BerestaSidebar *again = BERESTA_SIDEBAR(g_object_ref_sink(beresta_sidebar_new(f->t->library)));
	g_autofree char *one  = source(again);
	g_assert_cmpstr(one, ==, "all");
	g_object_unref(again);

	// an empty Recently Deleted is not restored either
	g_autoptr(BerestaSource) trash = beresta_source_new(BERESTA_SOURCE_TRASH, NULL);
	beresta_sidebar_select(f->sidebar, trash);
	g_autofree char *saved = g_settings_get_string(beresta_settings(), "source");
	g_assert_cmpstr(saved, ==, "trash");
	again				 = BERESTA_SIDEBAR(g_object_ref_sink(beresta_sidebar_new(f->t->library)));
	g_autofree char *two = source(again);
	g_assert_cmpstr(two, ==, "all");
	g_object_unref(again);
}

static void test_deleted_folder_falls_back(Fixture *f, gconstpointer data) {
	g_autofree char *work			 = folder(f, "Робота");
	g_autofree char *id				 = note(f, "in work", work);
	f->sidebar						 = make_sidebar(f);
	g_autoptr(BerestaSource) in_work = folder_src(work);
	beresta_sidebar_select(f->sidebar, in_work);
	f->told = 0;
	// deleted elsewhere (another device): the change event does it
	g_assert_true(beresta_library_delete_folder(f->t->library, work, NULL));
	test_spin(50);
	g_autofree char *now = source(f->sidebar);
	g_assert_cmpstr(now, ==, "all");
	g_assert_cmpint(f->told, ==, 1);
	g_assert_null(beresta_sidebar_get_title(f->sidebar, in_work));
	// its notes went to Recently Deleted
	g_assert_true(is_trashed(f->t->library, id));
	g_autoptr(BerestaSource) trash = beresta_source_new(BERESTA_SOURCE_TRASH, NULL);
	g_assert_cmpint(beresta_sidebar_get_count(f->sidebar, trash), ==, 1);
	GtkListBox *list = beresta_sidebar_get_list(f->sidebar);
	g_assert_true(gtk_list_box_get_selected_row(list) == gtk_list_box_get_row_at_index(list, 1));
}

static void test_tag_that_leaves_its_last_note(Fixture *f, gconstpointer data) {
	g_autofree char *id			 = note(f, "plan #дім", NULL);
	f->sidebar					 = make_sidebar(f);
	g_autoptr(BerestaSource) tag = beresta_source_new(BERESTA_SOURCE_TAG, "дім");
	beresta_sidebar_select(f->sidebar, tag);
	f->told = 0;
	g_assert_true(beresta_library_trash_note(f->t->library, id, NULL));
	test_spin(50);
	g_assert_null(beresta_sidebar_get_title(f->sidebar, tag));
	g_autofree char *now = source(f->sidebar);
	g_assert_cmpstr(now, ==, "all");
	g_assert_cmpint(f->told, ==, 1);
}

static gboolean has_folder(gpointer data) {
	Fixture *f					= data;
	g_autoptr(BerestaSource) fs = folder_src(f->wanted);
	return beresta_sidebar_get_title(f->sidebar, fs) != NULL;
}

// the library cannot be read for a while (held by another program, a disk error): the folders
// and tags do not look gone, the selected tag stays, and they are read again
static void test_read_failure_keeps_the_rows(Fixture *f, gconstpointer data) {
	g_autofree char *home		 = folder(f, "Дім");
	g_autofree char *id			 = note(f, "plan #дім", home);
	f->sidebar					 = make_sidebar(f);
	g_autoptr(BerestaSource) tag = beresta_source_new(BERESTA_SOURCE_TAG, "дім");
	beresta_sidebar_select(f->sidebar, tag);
	g_autofree char *before = sources(f->sidebar);
	f->told					= 0;

	beresta_library_fail_reads(f->t->library, BRS_ERR_BUSY);
	g_autofree char *work = folder(f, "Робота"); // a change the sidebar reads the library for
	test_spin(100);
	g_autofree char *during = sources(f->sidebar);
	g_assert_cmpstr(during, ==, before);
	g_autofree char *selected = source(f->sidebar);
	g_assert_cmpstr(selected, ==, "tag:дім");
	g_assert_cmpint(f->told, ==, 0);
	g_assert_cmpint(beresta_sidebar_get_count(f->sidebar, tag), ==, 1);

	// readable again: read by itself after a moment
	beresta_library_fail_reads(f->t->library, 0);
	f->wanted = work;
	g_assert_true(test_wait_until(has_folder, f, 6000));
	g_autofree char *still = source(f->sidebar);
	g_assert_cmpstr(still, ==, "tag:дім");
}

static void test_empty_trash_stays_while_selected(Fixture *f, gconstpointer data) {
	g_autofree char *id = note(f, "gone soon", NULL);
	g_assert_true(beresta_library_trash_note(f->t->library, id, NULL));
	f->sidebar					   = make_sidebar(f);
	g_autoptr(BerestaSource) trash = beresta_source_new(BERESTA_SOURCE_TRASH, NULL);
	beresta_sidebar_select(f->sidebar, trash);
	f->told = 0;
	g_assert_true(beresta_library_purge_note(f->t->library, id, NULL));
	test_spin(50);
	g_autofree char *now = source(f->sidebar);
	g_assert_cmpstr(now, ==, "trash");
	g_assert_cmpint(beresta_sidebar_get_count(f->sidebar, trash), ==, 0);
	g_assert_cmpint(f->told, ==, 0);
	// once left (a click), it goes
	GtkListBox *list = beresta_sidebar_get_list(f->sidebar);
	gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, 1));
	test_spin(50);
	g_assert_cmpint(beresta_sidebar_get_count(f->sidebar, trash), ==, -1);
	g_assert_cmpint(f->told, ==, 1);
}

// typing changes a note, not a count: the rows stay as they are
static void test_typing_keeps_the_rows(Fixture *f, gconstpointer data) {
	g_autofree char *id = note(f, "one", NULL);
	f->sidebar			= make_sidebar(f);
	test_spin(50);
	GtkListBox *list	= beresta_sidebar_get_list(f->sidebar);
	GtkListBoxRow *rows = gtk_list_box_get_row_at_index(list, 2);
	brs_lib_t *lib		= beresta_library_get_handle(f->t->library);
	brs_editor_t *ed	= NULL;
	g_assert_cmpint(brs_editor_open(lib, id, BRS_UNIT_CODEPOINT, &ed), ==, BRS_OK);
	g_assert_cmpint(brs_editor_replace(ed, 3, 0, " two", 4), ==, BRS_OK);
	brs_editor_close(ed);
	test_spin(50);
	g_assert_true(gtk_list_box_get_row_at_index(list, 2) == rows);
	g_assert_cmpint(f->told, ==, 0);
}


/* ==== folders ==== */

static void test_new_folder_has_a_unique_name(Fixture *f, gconstpointer data) {
	f->sidebar			  = make_sidebar(f);
	g_autoptr(GError) err = NULL;
	g_autofree char *a	  = beresta_sidebar_create_folder(f->sidebar, &err);
	g_assert_no_error(err);
	g_autofree char *b = beresta_sidebar_create_folder(f->sidebar, &err);
	g_assert_no_error(err);
	g_autoptr(BerestaSource) fa = folder_src(a);
	g_autoptr(BerestaSource) fb = folder_src(b);
	g_assert_cmpstr(beresta_sidebar_get_title(f->sidebar, fa), ==, "New Folder");
	g_assert_cmpstr(beresta_sidebar_get_title(f->sidebar, fb), ==, "New Folder 2");
	g_assert_true(beresta_source_equal(beresta_sidebar_get_source(f->sidebar), fb));
	g_assert_cmpint(f->told, ==, 2);
	// header, All Notes, Notes, the two new ones
	GtkListBox *list = beresta_sidebar_get_list(f->sidebar);
	g_assert_true(gtk_list_box_get_selected_row(list) == gtk_list_box_get_row_at_index(list, 4));
	// taken whatever the case
	g_assert_true(beresta_sidebar_rename_folder(f->sidebar, a, "new folder 3", NULL));
	g_autofree char *c			= beresta_sidebar_create_folder(f->sidebar, NULL);
	g_autoptr(BerestaSource) fc = folder_src(c);
	g_assert_cmpstr(beresta_sidebar_get_title(f->sidebar, fc), ==, "New Folder");
	g_autofree char *d			= beresta_sidebar_create_folder(f->sidebar, NULL);
	g_autoptr(BerestaSource) fd = folder_src(d);
	g_assert_cmpstr(beresta_sidebar_get_title(f->sidebar, fd), ==, "New Folder 4");
}

static void test_rename_conflict(Fixture *f, gconstpointer data) {
	g_autofree char *work = folder(f, "Робота");
	g_autofree char *home = folder(f, "Дім");
	f->sidebar			  = make_sidebar(f);
	g_autoptr(GError) err = NULL;
	g_assert_false(beresta_sidebar_rename_folder(f->sidebar, home, "робота", &err));
	g_assert_error(err, BERESTA_ERROR, BRS_ERR_CONFLICT);
	g_autoptr(BerestaSource) fh = folder_src(home);
	g_autoptr(BerestaSource) fw = folder_src(work);
	g_assert_cmpstr(beresta_sidebar_get_title(f->sidebar, fh), ==, "Дім");
	g_assert_true(beresta_sidebar_rename_folder(f->sidebar, work, "Справи", NULL));
	g_assert_cmpstr(beresta_sidebar_get_title(f->sidebar, fw), ==, "Справи");
}

static void test_move_folder(Fixture *f, gconstpointer data) {
	g_autofree char *a = folder(f, "A"), *b = folder(f, "B"), *c = folder(f, "C");
	f->sidebar = make_sidebar(f);
	g_assert_true(beresta_sidebar_move_folder(f->sidebar, c, a, NULL));
	g_autofree char *one	= sources(f->sidebar);
	g_autofree char *expect = g_strdup_printf("all|folder:|folder:%s|folder:%s|folder:%s", c, a, b);
	g_assert_cmpstr(one, ==, expect);
	g_assert_true(beresta_sidebar_move_folder(f->sidebar, c, NULL, NULL));
	g_autofree char *two	 = sources(f->sidebar);
	g_autofree char *expect2 = g_strdup_printf("all|folder:|folder:%s|folder:%s|folder:%s", a, b, c);
	g_assert_cmpstr(two, ==, expect2);
}

static void test_drop_notes(Fixture *f, gconstpointer data) {
	g_autofree char *work		   = folder(f, "Робота");
	g_autofree char *id			   = note(f, "move me", NULL);
	f->sidebar					   = make_sidebar(f);
	const char *ids[]			   = {id, NULL};
	g_autoptr(BerestaSource) fw	   = folder_src(work);
	g_autoptr(BerestaSource) notes = folder_src("");
	g_autoptr(BerestaSource) trash = beresta_source_new(BERESTA_SOURCE_TRASH, NULL);
	g_autoptr(BerestaSource) all   = beresta_source_new(BERESTA_SOURCE_ALL, NULL);
	g_autoptr(GError) err		   = NULL;
	g_assert_true(beresta_sidebar_drop_notes(f->sidebar, ids, fw, &err));
	g_assert_no_error(err);
	g_autoptr(BerestaNote) n = beresta_library_note(f->t->library, id);
	g_assert_cmpstr(n->folder, ==, work);
	g_assert_cmpint(beresta_sidebar_get_count(f->sidebar, fw), ==, 1);

	g_assert_true(beresta_sidebar_drop_notes(f->sidebar, ids, trash, &err));
	g_assert_true(is_trashed(f->t->library, id));
	g_assert_cmpint(beresta_sidebar_get_count(f->sidebar, trash), ==, 1);
	// already there: nothing changes
	g_assert_false(beresta_sidebar_drop_notes(f->sidebar, ids, trash, &err));
	g_assert_no_error(err);

	// out of the trash onto a folder: recovered there
	g_assert_true(beresta_sidebar_drop_notes(f->sidebar, ids, notes, &err));
	g_autoptr(BerestaNote) m = beresta_library_note(f->t->library, id);
	g_assert_false(m->trashed);
	g_assert_cmpstr(m->folder, ==, "");
	g_assert_false(beresta_sidebar_drop_notes(f->sidebar, ids, all, &err));
	g_assert_no_error(err);
}


/* ==== in a window: renaming in place, the dialogs, drops ==== */

static gboolean mapped(gpointer w) { return gtk_widget_get_mapped(w); }

static gboolean no_dialog(gpointer w) { return adw_window_get_visible_dialog(w) == NULL; }

static gboolean renaming(gpointer s) { return beresta_sidebar_get_renaming(s) != NULL; }

static AdwWindow *window_with(BerestaSidebar *s) {
	AdwWindow *w = ADW_WINDOW(adw_window_new());
	gtk_window_set_default_size(GTK_WINDOW(w), 600, 600);
	adw_window_set_content(w, GTK_WIDGET(s));
	gtk_window_present(GTK_WINDOW(w));
	g_assert_true(test_wait_until(mapped, s, 5000));
	test_spin(100);
	return w;
}

static AdwAlertDialog *alert_of(AdwWindow *w) {
	AdwDialog *d = adw_window_get_visible_dialog(w);
	return d && ADW_IS_ALERT_DIALOG(d) ? ADW_ALERT_DIALOG(d) : NULL;
}

// the y in the list of the middle of the row of a source (top: near its top)
static double row_y(BerestaSidebar *s, const BerestaSource *src, gboolean top) {
	GtkListBox *list		 = beresta_sidebar_get_list(s);
	g_autoptr(GPtrArray) all = beresta_sidebar_get_sources(s);
	guint k					 = 0;
	for (int i = 0;; i++) {
		GtkListBoxRow *row = gtk_list_box_get_row_at_index(list, i);
		g_assert_nonnull(row);
		if (!gtk_list_box_row_get_selectable(row))
			continue;
		if (beresta_source_equal(all->pdata[k++], src)) {
			graphene_rect_t b;
			g_assert_true(gtk_widget_compute_bounds(GTK_WIDGET(row), GTK_WIDGET(list), &b));
			return top ? b.origin.y + 3 : b.origin.y + b.size.height / 2;
		}
	}
}

static GtkDropTarget *drop_target(BerestaSidebar *s) {
	g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(GTK_WIDGET(beresta_sidebar_get_list(s)));
	for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
		g_autoptr(GObject) c = g_list_model_get_item(controllers, i);
		if (GTK_IS_DROP_TARGET(c))
			return GTK_DROP_TARGET(c);
	}
	return NULL;
}

static void test_rename_in_place(Fixture *f, gconstpointer data) {
	g_autofree char *home = folder(f, "Дім");
	f->sidebar			  = make_sidebar(f);
	AdwWindow *w		  = window_with(f->sidebar);

	// New Folder: made, selected, renamed in place with its name selected
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(f->sidebar), "sidebar.new-folder", NULL));
	const char *id = beresta_sidebar_get_renaming(f->sidebar);
	g_assert_nonnull(id);
	g_autofree char *made		= g_strdup(id);
	g_autoptr(BerestaSource) fm = folder_src(made);
	g_assert_true(beresta_source_equal(beresta_sidebar_get_source(f->sidebar), fm));
	GtkEditable *entry = beresta_sidebar_get_rename_entry(f->sidebar);
	g_assert_cmpstr(gtk_editable_get_text(entry), ==, "New Folder");
	int start, end;
	g_assert_true(gtk_editable_get_selection_bounds(entry, &start, &end));
	g_assert_cmpint(start, ==, 0);
	g_assert_cmpint(end, ==, 10);
	// Return: trimmed and saved
	gtk_editable_set_text(entry, "  Архів ");
	g_signal_emit_by_name(entry, "activate");
	g_assert_null(beresta_sidebar_get_renaming(f->sidebar));
	g_assert_cmpstr(beresta_sidebar_get_title(f->sidebar, fm), ==, "Архів");

	// a name taken: the alert, then renaming again
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(f->sidebar), "sidebar.rename-folder", "s", made));
	g_assert_true(test_wait_until(renaming, f->sidebar, 2000));
	entry = beresta_sidebar_get_rename_entry(f->sidebar);
	gtk_editable_set_text(entry, "дім");
	g_signal_emit_by_name(entry, "activate");
	AdwAlertDialog *alert = alert_of(w);
	g_assert_nonnull(alert);
	g_assert_cmpstr(adw_alert_dialog_get_heading(alert), ==, "A folder with this name already exists.");
	g_assert_null(beresta_sidebar_get_renaming(f->sidebar));
	adw_dialog_close(ADW_DIALOG(alert));
	g_assert_true(test_wait_until(renaming, f->sidebar, 2000));
	g_assert_cmpstr(beresta_sidebar_get_renaming(f->sidebar), ==, made);
	entry = beresta_sidebar_get_rename_entry(f->sidebar);
	g_assert_cmpstr(gtk_editable_get_text(entry), ==, "Архів");

	// a change of the library waits for the end of the rename
	g_autofree char *other = folder(f, "Інша");
	test_spin(50);
	g_autoptr(BerestaSource) fo = folder_src(other);
	g_assert_null(beresta_sidebar_get_title(f->sidebar, fo));
	g_assert_cmpstr(beresta_sidebar_get_renaming(f->sidebar), ==, made);
	// the old name back (as Escape does): nothing renamed
	gtk_editable_set_text(entry, "");
	g_signal_emit_by_name(entry, "activate");
	test_spin(50);
	g_assert_cmpstr(beresta_sidebar_get_title(f->sidebar, fm), ==, "Архів");
	g_assert_cmpstr(beresta_sidebar_get_title(f->sidebar, fo), ==, "Інша");

	// the default folder is never renamed ("": the selected folder)
	g_autoptr(BerestaSource) notes = folder_src("");
	beresta_sidebar_select(f->sidebar, notes);
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(f->sidebar), "sidebar.rename-folder", "s", ""));
	test_spin(50);
	g_assert_null(beresta_sidebar_get_renaming(f->sidebar));
	// nor All Notes; a folder by its id is, wherever the selection is
	g_autoptr(BerestaSource) all = beresta_source_new(BERESTA_SOURCE_ALL, NULL);
	beresta_sidebar_select(f->sidebar, all);
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(f->sidebar), "sidebar.rename-folder", "s", ""));
	test_spin(50);
	g_assert_null(beresta_sidebar_get_renaming(f->sidebar));
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(f->sidebar), "sidebar.rename-folder", "s", home));
	g_assert_true(test_wait_until(renaming, f->sidebar, 2000));
	g_assert_cmpstr(beresta_sidebar_get_renaming(f->sidebar), ==, home);
	g_autoptr(BerestaSource) fh = folder_src(home);
	g_assert_true(beresta_source_equal(beresta_sidebar_get_source(f->sidebar), fh)); // the one renamed is shown
	gtk_window_destroy(GTK_WINDOW(w));
}

static void test_delete_asks(Fixture *f, gconstpointer data) {
	g_autofree char *work = folder(f, "Робота");
	g_autofree char *id	  = note(f, "in work", work);
	g_autofree char *home = folder(f, "Дім");
	f->sidebar			  = make_sidebar(f);
	AdwWindow *w		  = window_with(f->sidebar);

	// on All Notes and the default folder: nothing
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(f->sidebar), "sidebar.delete-folder", "s", ""));
	g_assert_null(alert_of(w));
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(f->sidebar), "sidebar.delete-folder", "s", "nope"));
	g_assert_null(alert_of(w));

	// a folder with notes: they go to Recently Deleted; Cancel keeps it
	g_autoptr(BerestaSource) fw = folder_src(work);
	beresta_sidebar_select(f->sidebar, fw);
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(f->sidebar), "sidebar.delete-folder", "s", ""));
	AdwAlertDialog *alert = alert_of(w);
	g_assert_nonnull(alert);
	g_assert_cmpstr(adw_alert_dialog_get_heading(alert), ==, "Delete the folder “Робота”?");
	g_assert_cmpstr(adw_alert_dialog_get_body(alert), ==, "Its notes will be moved to Recently Deleted.");
	g_assert_cmpstr(adw_alert_dialog_get_default_response(alert), ==, "cancel");
	g_assert_cmpint(adw_alert_dialog_get_response_appearance(alert, "delete"), ==, ADW_RESPONSE_DESTRUCTIVE);
	g_signal_emit_by_name(alert, "response::cancel", "cancel");
	adw_dialog_force_close(ADW_DIALOG(alert));
	g_assert_true(test_wait_until(no_dialog, w, 2000));
	g_assert_cmpstr(beresta_sidebar_get_title(f->sidebar, fw), ==, "Робота");

	// Delete: gone, its note in the trash, All Notes selected
	f->told = 0;
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(f->sidebar), "sidebar.delete-folder", "s", work));
	alert = alert_of(w);
	g_assert_nonnull(alert);
	g_signal_emit_by_name(alert, "response::delete", "delete");
	adw_dialog_force_close(ADW_DIALOG(alert));
	g_assert_true(test_wait_until(no_dialog, w, 2000));
	g_assert_null(beresta_sidebar_get_title(f->sidebar, fw));
	g_assert_true(is_trashed(f->t->library, id));
	g_autofree char *now = source(f->sidebar);
	g_assert_cmpstr(now, ==, "all");
	g_assert_cmpint(f->told, ==, 1);

	// an empty folder: no explanation
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(f->sidebar), "sidebar.delete-folder", "s", home));
	alert = alert_of(w);
	g_assert_nonnull(alert);
	g_assert_cmpstr(adw_alert_dialog_get_body(alert), ==, "");
	adw_dialog_force_close(ADW_DIALOG(alert));
	g_assert_true(test_wait_until(no_dialog, w, 2000));
	gtk_window_destroy(GTK_WINDOW(w));
}

static void test_drops_on_rows(Fixture *f, gconstpointer data) {
	g_autofree char *a = folder(f, "A"), *b = folder(f, "B"), *c = folder(f, "C");
	g_autofree char *id	  = note(f, "move me", NULL);
	g_autofree char *gone = note(f, "trashed", NULL);
	g_assert_true(beresta_library_trash_note(f->t->library, gone, NULL));
	f->sidebar			= make_sidebar(f);
	AdwWindow *w		= window_with(f->sidebar);
	GtkDropTarget *drop = drop_target(f->sidebar);
	g_assert_nonnull(drop);
	g_autoptr(BerestaSource) fa	   = folder_src(a);
	g_autoptr(BerestaSource) fb	   = folder_src(b);
	g_autoptr(BerestaSource) fc	   = folder_src(c);
	g_autoptr(BerestaSource) notes = folder_src("");
	g_autoptr(BerestaSource) all   = beresta_source_new(BERESTA_SOURCE_ALL, NULL);
	g_autoptr(BerestaSource) trash = beresta_source_new(BERESTA_SOURCE_TRASH, NULL);

	// notes onto a folder, onto Recently Deleted; not onto All Notes
	const char *ids[] = {id, NULL};
	GValue v		  = G_VALUE_INIT;
	gboolean ok		  = FALSE;
	g_value_init(&v, BERESTA_TYPE_NOTE_IDS);
	g_value_set_boxed(&v, ids);
	g_signal_emit_by_name(drop, "drop", &v, 20.0, row_y(f->sidebar, fb, FALSE), &ok);
	g_assert_true(ok);
	g_autoptr(BerestaNote) n = beresta_library_note(f->t->library, id);
	g_assert_cmpstr(n->folder, ==, b);
	g_signal_emit_by_name(drop, "drop", &v, 20.0, row_y(f->sidebar, all, FALSE), &ok);
	g_assert_false(ok);
	g_signal_emit_by_name(drop, "drop", &v, 20.0, row_y(f->sidebar, trash, FALSE), &ok);
	g_assert_true(ok);
	g_assert_true(is_trashed(f->t->library, id));
	g_value_unset(&v);

	// a folder dragged: before the upper half of a folder, after the lower half of the last one
	GType folder_drag = g_type_from_name("BerestaSidebarFolderDrag");
	g_assert_true(folder_drag != 0);
	g_value_init(&v, folder_drag);
	g_value_set_boxed(&v, c);
	g_signal_emit_by_name(drop, "drop", &v, 20.0, row_y(f->sidebar, fa, TRUE), &ok);
	g_assert_true(ok);
	test_spin(50);
	g_autofree char *one	= sources(f->sidebar);
	g_autofree char *expect = g_strdup_printf("all|folder:|folder:%s|folder:%s|folder:%s|trash", c, a, b);
	g_assert_cmpstr(one, ==, expect);
	// onto the default folder: the first of the user's; onto Recently Deleted: the end
	g_value_set_boxed(&v, b);
	g_signal_emit_by_name(drop, "drop", &v, 20.0, row_y(f->sidebar, notes, TRUE), &ok);
	g_assert_true(ok);
	test_spin(50);
	g_value_set_boxed(&v, c);
	g_signal_emit_by_name(drop, "drop", &v, 20.0, row_y(f->sidebar, trash, FALSE), &ok);
	g_assert_true(ok);
	test_spin(50);
	g_autofree char *two	 = sources(f->sidebar);
	g_autofree char *expect2 = g_strdup_printf("all|folder:|folder:%s|folder:%s|folder:%s|trash", b, a, c);
	g_assert_cmpstr(two, ==, expect2);
	g_value_unset(&v);
	gtk_window_destroy(GTK_WINDOW(w));
}

// libadwaita 1.7 warns about the measure of an AdwAlertDialog whose heading wraps ("A folder with
// this name already exists."): its bug, not the test's failure
static void on_focus_list(BerestaSidebar *sidebar, int *told) { (*told)++; }

// Return as the list's capture-phase key controller hears it
static gboolean press_return(BerestaSidebar *sidebar) {
	g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(GTK_WIDGET(beresta_sidebar_get_list(sidebar)));
	for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
		g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);
		if (!GTK_IS_EVENT_CONTROLLER_KEY(c))
			continue;
		gboolean taken = FALSE;
		g_signal_emit_by_name(c, "key-pressed", GDK_KEY_Return, 0, 0, &taken);
		return taken;
	}
	g_assert_not_reached();
}

static void test_return_goes_to_the_list(Fixture *f, gconstpointer data) {
	g_autofree char *home = folder(f, "Дім");
	f->sidebar			  = make_sidebar(f);
	AdwWindow *w		  = window_with(f->sidebar);
	int told			  = 0;
	g_signal_connect(f->sidebar, "focus-list", G_CALLBACK(on_focus_list), &told);
	// on a folder: on to its notes
	beresta_sidebar_focus(f->sidebar);
	test_spin(20);
	g_assert_true(press_return(f->sidebar));
	g_assert_cmpint(told, ==, 1);
	// in the name's field Return is the field's
	g_assert_true(gtk_widget_activate_action(GTK_WIDGET(f->sidebar), "sidebar.new-folder", NULL));
	g_assert_nonnull(beresta_sidebar_get_renaming(f->sidebar));
	g_assert_false(press_return(f->sidebar));
	g_assert_cmpint(told, ==, 1);
	gtk_window_destroy(GTK_WINDOW(w));
	test_spin(20);
}

int main(int argc, char **argv) {
	test_init(&argc, &argv);
#define ADD(name, fn) g_test_add("/sidebar/" name, Fixture, NULL, setup, fn, teardown)
	ADD("rows-and-counts", test_rows_and_counts);
	ADD("selection-is-told-and-restored", test_selection_is_told_and_restored);
	ADD("restore-falls-back", test_restore_falls_back);
	ADD("deleted-folder-falls-back", test_deleted_folder_falls_back);
	ADD("tag-that-leaves-its-last-note", test_tag_that_leaves_its_last_note);
	ADD("read-failure-keeps-the-rows", test_read_failure_keeps_the_rows);
	ADD("empty-trash-stays-while-selected", test_empty_trash_stays_while_selected);
	ADD("typing-keeps-the-rows", test_typing_keeps_the_rows);
	ADD("new-folder-has-a-unique-name", test_new_folder_has_a_unique_name);
	ADD("rename-conflict", test_rename_conflict);
	ADD("move-folder", test_move_folder);
	ADD("drop-notes", test_drop_notes);
	ADD("rename-in-place", test_rename_in_place);
	ADD("return-goes-to-the-list", test_return_goes_to_the_list);
	ADD("delete-asks", test_delete_asks);
	ADD("drops-on-rows", test_drops_on_rows);
	return g_test_run();
}
