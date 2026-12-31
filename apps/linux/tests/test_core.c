/* the app's core: the library's change events, the router of actions, sources */

#include "app_test.h"

#include "app/actions.h"
#include "core/errors.h"
#include "core/model.h"


/* ==== the library ==== */

typedef struct {
	int calls;
	guint notes;
	guint folders;
} Seen;

static void on_changed(BerestaLibrary *lib, const BerestaChanges *c, Seen *seen) {
	seen->calls++;
	seen->notes += g_hash_table_size(c->notes);
	seen->folders += g_hash_table_size(c->folders);
}

static void test_changes_once_per_turn(void) {
	TestLib *t = test_lib_new();
	Seen seen  = {0};
	g_signal_connect(t->library, "changed", G_CALLBACK(on_changed), &seen);
	g_autoptr(GError) error = NULL;
	g_autofree char *a		= beresta_library_create_note(t->library, NULL, "# A", &error);
	g_autofree char *b		= beresta_library_create_note(t->library, NULL, "# B", &error);
	g_assert_no_error(error);
	g_assert_cmpint(seen.calls, ==, 0);
	test_spin(50);
	g_assert_cmpint(seen.calls, ==, 1);
	g_assert_cmpuint(seen.notes, ==, 2);
	g_assert_cmpuint(seen.folders, ==, 1);
	test_lib_free(t);
}

static void test_errors(void) {
	TestLib *t				= test_lib_new();
	g_autoptr(GError) error = NULL;
	g_autofree char *id		= beresta_library_create_folder(t->library, "Робота", &error);
	g_assert_no_error(error);
	g_autofree char *again = beresta_library_create_folder(t->library, "робота", &error);
	g_assert_null(again);
	g_assert_error(error, BERESTA_ERROR, BRS_ERR_CONFLICT);
	g_assert_cmpstr(error->message, ==, "A folder with this name already exists.");
	test_lib_free(t);
}

static void test_lists(void) {
	TestLib *t				= test_lib_new();
	g_autoptr(GError) error = NULL;
	g_autofree char *folder = beresta_library_create_folder(t->library, "Дім", &error);
	g_autofree char *id		= beresta_library_create_note(t->library, folder, "# Покупки\n- [ ] хліб #дім\n- [x] сир", &error);
	g_assert_no_error(error);
	g_autoptr(BerestaNote) n = beresta_library_note(t->library, id);
	g_assert_cmpstr(n->title, ==, "Покупки");
	g_assert_cmpstr(n->folder, ==, folder);
	g_assert_cmpuint(n->tasks_total, ==, 2);
	g_assert_cmpuint(n->tasks_done, ==, 1);
	g_assert_cmpstr(n->tags[0], ==, "дім");
	g_assert_null(n->tags[1]);

	g_autoptr(BerestaSource) src = beresta_source_new(BERESTA_SOURCE_FOLDER, folder);
	struct brs_note_query_t q	 = beresta_source_query(src, BRS_ORDER_UPDATED);
	g_assert_cmpuint(beresta_library_note_count(t->library, &q), ==, 1);
	g_autoptr(GPtrArray) tags = beresta_library_tags(t->library);
	g_assert_cmpuint(tags->len, ==, 1);
	g_autoptr(GPtrArray) found = beresta_library_search(t->library, "хлі", 10);
	g_assert_cmpuint(found->len, ==, 1);
	g_assert_true(beresta_library_trash_note(t->library, id, &error));
	g_assert_null(beresta_library_note(t->library, "00000000000000000000000000000000"));
	test_lib_free(t);
}

static void test_sources(void) {
	g_autoptr(BerestaSource) a = beresta_source_parse("tag:Дім");
	g_autoptr(BerestaSource) b = beresta_source_new(BERESTA_SOURCE_TAG, "дім");
	g_assert_true(beresta_source_equal(a, b));
	g_autofree char *s = beresta_source_to_string(a);
	g_assert_cmpstr(s, ==, "tag:Дім");
	g_autoptr(BerestaSource) junk = beresta_source_parse("nonsense");
	g_assert_cmpint(junk->kind, ==, BERESTA_SOURCE_ALL);
	g_autoptr(BerestaSource) f = beresta_source_parse("folder:");
	g_assert_cmpint(f->kind, ==, BERESTA_SOURCE_FOLDER);
	g_assert_cmpstr(beresta_source_folder_for_new_note(f), ==, "");
}


/* ==== the router ==== */

static int activated;

static void on_activate(GSimpleAction *a, GVariant *p, gpointer data) { activated = GPOINTER_TO_INT(data); }

static GSimpleActionGroup *group_with(const char *name, int tag) {
	GSimpleActionGroup *g = g_simple_action_group_new();
	GSimpleAction *a	  = g_simple_action_new(name, NULL);
	g_signal_connect(a, "activate", G_CALLBACK(on_activate), GINT_TO_POINTER(tag));
	g_action_map_add_action(G_ACTION_MAP(g), G_ACTION(a));
	g_object_unref(a);
	return g;
}

// the first run keeps a key only once it has opened the library
static void test_key_kept_once_it_opens(void) {
	TestLib *t					= test_lib_new(); // a library and its key, in the key file
	g_autoptr(GError) error		= NULL;
	g_autofree char *path		= g_strdup(beresta_library_get_path(t->library));
	g_autofree char *other_path = g_build_filename(t->dir, "other.db", NULL);
	uint8_t own[BRS_KEY_LEN], other[BRS_KEY_LEN], kept[BRS_KEY_LEN];
	memcpy(own, beresta_library_get_key(t->library), sizeof own);
	beresta_library_close(t->library);
	// the keyring lost the key (a new machine's, a copied home), the library is still there
	g_assert_true(beresta_keyring_delete_key(&error));
	g_assert_false(beresta_keyring_load_key(kept, &error));
	g_assert_no_error(error);

	// "Create a New Library" makes another key: it does not open the library, and is not kept
	brs_key_generate(other);
	g_assert_null(beresta_library_open_and_keep_key(path, other, &error));
	g_assert_error(error, BERESTA_ERROR, BRS_ERR_CRYPTO);
	g_clear_error(&error);
	g_assert_false(beresta_keyring_load_key(kept, &error));
	g_assert_no_error(error);

	// the library's own key (its recovery key, typed in) opens it and is kept
	BerestaLibrary *again = beresta_library_open_and_keep_key(path, own, &error);
	g_assert_no_error(error);
	g_assert_nonnull(again);
	g_assert_true(beresta_keyring_load_key(kept, &error));
	g_assert_cmpmem(kept, sizeof kept, own, sizeof own);
	beresta_library_close(again);
	g_object_unref(again);

	// no library yet: any key makes one and is kept
	BerestaLibrary *fresh = beresta_library_open_and_keep_key(other_path, other, &error);
	g_assert_no_error(error);
	g_assert_nonnull(fresh);
	g_assert_true(beresta_keyring_load_key(kept, &error));
	g_assert_cmpmem(kept, sizeof kept, other, sizeof other);
	beresta_library_close(fresh);
	g_object_unref(fresh);
	test_lib_free(t);
}

static void test_router(void) {
	GtkWidget *window = gtk_window_new();
	GtkWidget *box	  = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	// the editor's part registers before it gets children
	GtkWidget *editor					   = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_autoptr(GSimpleActionGroup) mine	   = group_with("pin", 1);
	g_autoptr(GSimpleActionGroup) fallback = group_with("pin", 2);
	beresta_actions_register(editor, "note", G_ACTION_GROUP(mine));
	GtkWidget *text	 = gtk_text_view_new();
	GtkWidget *entry = gtk_entry_new();
	gtk_box_append(GTK_BOX(editor), text);
	g_autoptr(BerestaActionRouter) router = beresta_action_router_new(GTK_WINDOW(window), "note", G_ACTION_GROUP(fallback));
	gtk_box_append(GTK_BOX(box), editor);
	gtk_box_append(GTK_BOX(box), entry);
	gtk_window_set_child(GTK_WINDOW(window), box);
	gtk_window_present(GTK_WINDOW(window));
	test_spin(100);

	// the focus in the editor: its own group
	gtk_widget_grab_focus(text);
	activated = 0;
	g_assert_true(gtk_widget_activate_action(window, "note.pin", NULL));
	g_assert_cmpint(activated, ==, 1);
	// elsewhere: the fallback
	gtk_widget_grab_focus(entry);
	g_assert_true(gtk_widget_activate_action(window, "note.pin", NULL));
	g_assert_cmpint(activated, ==, 2);
	// a disabled action is disabled through the router too (so a key falls through)
	g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(fallback), "pin")), FALSE);
	g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(router), "pin"));
	gtk_widget_grab_focus(text);
	g_assert_true(g_action_group_get_action_enabled(G_ACTION_GROUP(router), "pin"));
	gtk_window_destroy(GTK_WINDOW(window));
}

int main(int argc, char **argv) {
	test_init(&argc, &argv);
	g_test_add_func("/core/changes-once-per-turn", test_changes_once_per_turn);
	g_test_add_func("/core/errors", test_errors);
	g_test_add_func("/core/lists", test_lists);
	g_test_add_func("/core/sources", test_sources);
	g_test_add_func("/core/key-kept-once-it-opens", test_key_kept_once_it_opens);
	g_test_add_func("/actions/router", test_router);
	return g_test_run();
}
