/* the editor: the text view as a mirror of the core's text (docs/api.md §8), its keys and
 * commands (docs/ui.md §5.3, §5.4), paste (§5.8), undo (§5.11), the trash (§2.3), the caret
 * (§5.2) and several views of one note (§5.14) */

#include "app_test.h"

#include <string.h>

#ifdef BERESTA_HAVE_SPELLING
#include <libspelling.h>
#endif

#include "app/actions.h"
#include "editor/editor_view.h"
#include "editor/find_bar.h"
#include "editor/paste.h"
#include "editor/text_view.h"


/* ==== a note in an editor ==== */

typedef struct {
	TestLib *t;
	GtkWindow *window;
	BerestaEditorView *editor;
	GtkTextView *view;
	GtkTextBuffer *buffer;
	char *id;
	brs_editor_t *remote; // another device or window: its edits reach the view as remote edits
	int gone;
	int focus_list;
} Fixture;

static void on_gone(BerestaEditorView *editor, Fixture *f) { f->gone++; }

static void on_focus_list(BerestaEditorView *editor, Fixture *f) { f->focus_list++; }

static Fixture *fixture_new(const char *text) {
	Fixture *f				= g_new0(Fixture, 1);
	f->t					= test_lib_new();
	g_autoptr(GError) error = NULL;
	f->id					= beresta_library_create_note(f->t->library, NULL, text, &error);
	g_assert_no_error(error);
	f->editor = BERESTA_EDITOR_VIEW(beresta_editor_view_new(f->t->library, FALSE));
	f->window = GTK_WINDOW(gtk_window_new());
	gtk_window_set_default_size(f->window, 600, 500);
	gtk_window_set_child(f->window, GTK_WIDGET(f->editor));
	gtk_window_present(f->window);
	g_signal_connect(f->editor, "note-gone", G_CALLBACK(on_gone), f);
	g_signal_connect(f->editor, "focus-list", G_CALLBACK(on_focus_list), f);
	f->view	  = beresta_editor_view_get_text_view(f->editor);
	f->buffer = gtk_text_view_get_buffer(f->view);
	beresta_editor_view_set_note(f->editor, f->id);
	g_assert_cmpstr(beresta_editor_view_get_note(f->editor), ==, f->id);
	g_assert_cmpint(brs_editor_open(beresta_library_get_handle(f->t->library), f->id, BRS_UNIT_CODEPOINT, &f->remote), ==, BRS_OK);
	test_spin(20);
	return f;
}

static void fixture_free(Fixture *f) {
	brs_editor_close(f->remote);
	gtk_window_destroy(f->window);
	test_spin(20);
	test_lib_free(f->t);
	g_free(f->id);
	g_free(f);
}

static char *view_text(Fixture *f) {
	GtkTextIter s, e;
	gtk_text_buffer_get_bounds(f->buffer, &s, &e);
	return gtk_text_buffer_get_text(f->buffer, &s, &e, TRUE);
}

static char *core_text(Fixture *f) {
	const char *p = NULL;
	size_t n	  = 0;
	g_assert_cmpint(brs_editor_text(f->remote, &p, &n), ==, BRS_OK);
	return g_strndup(p, n);
}

static void assert_text(Fixture *f, const char *want) {
	test_spin(10);
	g_autofree char *view = view_text(f);
	g_autofree char *core = core_text(f);
	g_assert_cmpstr(view, ==, core);
	if (want)
		g_assert_cmpstr(view, ==, want);
}

static void select_range(Fixture *f, int a, int b) {
	GtkTextIter s, e;
	gtk_text_buffer_get_iter_at_offset(f->buffer, &s, a);
	gtk_text_buffer_get_iter_at_offset(f->buffer, &e, b);
	gtk_text_buffer_select_range(f->buffer, &s, &e);
}

static void place_caret(Fixture *f, int at) { select_range(f, at, at); }

static void selection_of(Fixture *f, int *a, int *b) {
	GtkTextIter s, e;
	gtk_text_buffer_get_selection_bounds(f->buffer, &s, &e);
	*a = gtk_text_iter_get_offset(&s);
	*b = gtk_text_iter_get_offset(&e);
}

static int caret_of(Fixture *f) {
	int a, b;
	selection_of(f, &a, &b);
	return a;
}

// what typing does: replaces the selection at the caret, as the text view's own commit
static void type(Fixture *f, const char *text) {
	gtk_text_buffer_begin_user_action(f->buffer);
	gtk_text_buffer_delete_selection(f->buffer, TRUE, gtk_text_view_get_editable(f->view));
	gtk_text_buffer_insert_interactive_at_cursor(f->buffer, text, -1, gtk_text_view_get_editable(f->view));
	gtk_text_buffer_end_user_action(f->buffer);
	test_spin(5);
}

static void action(Fixture *f, const char *name) {
	GActionGroup *g = beresta_actions_lookup(GTK_WIDGET(f->view), "editor");
	g_assert_nonnull(g);
	g_action_group_activate_action(g, name, NULL);
	test_spin(10);
}

static gboolean enabled(Fixture *f, const char *prefix, const char *name) {
	GActionGroup *g = beresta_actions_lookup(GTK_WIDGET(f->view), prefix);
	g_assert_nonnull(g);
	return g_action_group_get_action_enabled(g, name);
}

static gboolean key(Fixture *f, guint keyval, GdkModifierType state) {
	const gboolean taken = beresta_editor_view_key(f->editor, keyval, state);
	test_spin(10);
	return taken;
}

static gboolean has_style(Fixture *f, int offset, const char *name) {
	g_autofree char *full = g_strconcat("beresta-style-", name, NULL);
	GtkTextTag *tag		  = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(f->buffer), full);
	g_assert_nonnull(tag);
	GtkTextIter i;
	gtk_text_buffer_get_iter_at_offset(f->buffer, &i, offset);
	return gtk_text_iter_has_tag(&i, tag);
}


/* ==== the mirror ==== */

static const char *const pieces[] = {"a", "б", "ї", "😀", "👍🏽", "\n", " ", "- [ ] ", "1. ", "> ", "| a | b |\n", "**", "#", "`", "\t",
		"Ще"};

static guint32 seed_of(void) {
	const char *env = g_getenv("BRS_TEST_SEED");
	return env ? (guint32)g_ascii_strtoull(env, NULL, 10) : g_random_int();
}

// typing, deleting, pasting and keys in the view, edits of another device, undo and redo, in
// random order: the view and the core always have the same text
static void test_mirror_random(void) {
	Fixture *f		   = fixture_new("# Start\nsome text\n- [ ] item\n");
	const guint32 seed = seed_of();
	GRand *rand		   = g_rand_new_with_seed(seed);
	for (int step = 0; step < 600; step++) {
		const int len = gtk_text_buffer_get_char_count(f->buffer);
		const int a = g_rand_int_range(rand, 0, len + 1), b = g_rand_int_range(rand, a, MIN(len, a + 6) + 1);
		switch (g_rand_int_range(rand, 0, 10)) {
		case 0:
		case 1:
		case 2: // typing (over a selection sometimes)
			select_range(f, a, g_rand_boolean(rand) ? a : b);
			type(f, pieces[g_rand_int_range(rand, 0, G_N_ELEMENTS(pieces))]);
			break;
		case 3: { // deleting
			GtkTextIter s, e;
			gtk_text_buffer_get_iter_at_offset(f->buffer, &s, a);
			gtk_text_buffer_get_iter_at_offset(f->buffer, &e, b);
			gtk_text_buffer_delete_interactive(f->buffer, &s, &e, TRUE);
			break;
		}
		case 4: { // pasting several pieces at once
			GString *s = g_string_new(NULL);
			for (int i = g_rand_int_range(rand, 1, 5); i > 0; i--)
				g_string_append(s, pieces[g_rand_int_range(rand, 0, G_N_ELEMENTS(pieces))]);
			select_range(f, a, b);
			type(f, s->str);
			g_string_free(s, TRUE);
			break;
		}
		case 5: { // another device
			const char *ins = pieces[g_rand_int_range(rand, 0, G_N_ELEMENTS(pieces))];
			const int rc	= brs_editor_replace(f->remote, (size_t)a, (size_t)(b - a), ins, strlen(ins));
			if (rc != BRS_OK)
				g_printerr("seed %u: remote replace %d\n", seed, rc);
			g_assert_cmpint(rc, ==, BRS_OK);
			break;
		}
		case 6: { // keys of the text
			static const struct {
				guint keyval;
				GdkModifierType state;
			} keys[] = {
					{GDK_KEY_Return,		 0				  },
					{GDK_KEY_Return,		 GDK_SHIFT_MASK  },
					{GDK_KEY_Return,		 GDK_ALT_MASK	 },
					{GDK_KEY_Tab,		  0			   },
					{GDK_KEY_ISO_Left_Tab, GDK_SHIFT_MASK	 },
					{GDK_KEY_Tab,		  GDK_CONTROL_MASK},
			};
			const int k = g_rand_int_range(rand, 0, G_N_ELEMENTS(keys));
			select_range(f, a, g_rand_int_range(rand, 0, 3) ? a : b);
			key(f, keys[k].keyval, keys[k].state);
			break;
		}
		case 7: // undo and redo
			action(f, g_rand_boolean(rand) ? "undo" : "redo");
			break;
		case 8: { // a command
			static const char *const commands[] = {"bold", "checklist", "bulleted-list", "dashed-list", "quote", "format-title", "indent",
					"insert-table", "add-link", "move-item-down", "mark-checked"};
			select_range(f, a, b);
			action(f, commands[g_rand_int_range(rand, 0, G_N_ELEMENTS(commands))]);
			break;
		}
		default: // a turn of the main loop: the batch ends
			test_spin(g_rand_int_range(rand, 0, 3));
			break;
		}
		test_spin(2);
		g_autofree char *view = view_text(f);
		g_autofree char *core = core_text(f);
		if (strcmp(view, core))
			g_printerr("seed %u, step %d:\nview %s\ncore %s\n", seed, step, view, core);
		g_assert_cmpstr(view, ==, core);
	}
	g_rand_free(rand);
	fixture_free(f);
}

// another device's edits keep the caret on its text, before what is inserted at it
static void test_remote_keeps_caret(void) {
	Fixture *f = fixture_new("hello world");
	place_caret(f, 6);
	test_spin(10);
	g_assert_cmpint(brs_editor_replace(f->remote, 0, 0, "XYZ ", 4), ==, BRS_OK);
	test_spin(20);
	assert_text(f, "XYZ hello world");
	g_assert_cmpint(caret_of(f), ==, 10);
	g_assert_cmpint(brs_editor_replace(f->remote, 10, 0, "big ", 4), ==, BRS_OK);
	test_spin(20);
	assert_text(f, "XYZ hello big world");
	g_assert_cmpint(caret_of(f), ==, 10);
	// a selection keeps its text
	select_range(f, 10, 13);
	test_spin(10);
	g_assert_cmpint(brs_editor_replace(f->remote, 0, 4, "", 0), ==, BRS_OK);
	test_spin(20);
	int a, b;
	selection_of(f, &a, &b);
	g_assert_cmpint(a, ==, 6);
	g_assert_cmpint(b, ==, 9);
	fixture_free(f);
}


/* ==== keys and commands ==== */

static void test_list_keys(void) {
	Fixture *f = fixture_new("- [ ] milk");
	place_caret(f, 10);
	g_assert_true(key(f, GDK_KEY_Return, 0));
	assert_text(f, "- [ ] milk\n- [ ] ");
	g_assert_cmpint(caret_of(f), ==, 17);
	type(f, "bread");
	g_assert_true(key(f, GDK_KEY_Tab, 0));
	assert_text(f, "- [ ] milk\n  - [ ] bread");
	g_assert_true(key(f, GDK_KEY_ISO_Left_Tab, GDK_SHIFT_MASK));
	assert_text(f, "- [ ] milk\n- [ ] bread");
	// Shift+Return: a line break inside the item
	g_assert_true(key(f, GDK_KEY_Return, GDK_SHIFT_MASK));
	type(f, "rye");
	assert_text(f, "- [ ] milk\n- [ ] bread\n  rye");
	// an empty item ends the list
	g_assert_true(key(f, GDK_KEY_Return, 0));
	g_assert_true(key(f, GDK_KEY_Return, 0));
	g_autofree char *text = view_text(f);
	g_assert_false(g_str_has_suffix(text, "- [ ] "));
	// Ctrl+Tab: a tab character; Shift+Tab outside a list: nothing, but taken
	type(f, "x");
	g_assert_true(key(f, GDK_KEY_Tab, GDK_CONTROL_MASK));
	g_autofree char *tabbed = view_text(f);
	g_assert_true(g_str_has_suffix(tabbed, "x\t"));
	g_assert_true(key(f, GDK_KEY_ISO_Left_Tab, GDK_SHIFT_MASK));
	g_autofree char *same = view_text(f);
	g_assert_cmpstr(same, ==, tabbed);
	// Ctrl+Return is the accelerator of focus-list, not a key of the text
	g_assert_false(key(f, GDK_KEY_Return, GDK_CONTROL_MASK));
	action(f, "focus-list");
	g_assert_cmpint(f->focus_list, ==, 1);
	assert_text(f, NULL);
	fixture_free(f);
}

static void test_format_commands(void) {
	Fixture *f = fixture_new("word and more");
	select_range(f, 0, 4);
	action(f, "bold");
	assert_text(f, "**word** and more");
	int a, b;
	selection_of(f, &a, &b);
	g_assert_cmpint(a, ==, 2);
	g_assert_cmpint(b, ==, 6);
	g_assert_true(has_style(f, 2, "strong"));
	g_assert_true(has_style(f, 0, "marker"));
	action(f, "format-title");
	assert_text(f, "# **word** and more");
	g_assert_true(has_style(f, 4, "h1"));
	// Monostyle: a part of a line is inline code, the whole line a block
	select_range(f, 11, 14);
	action(f, "format-monostyle");
	assert_text(f, "# **word** `and` more");
	place_caret(f, 0);
	action(f, "checklist");
	g_autofree char *task = view_text(f);
	g_assert_true(g_str_has_prefix(task, "- [ ] "));
	action(f, "mark-checked");
	g_autofree char *checked = view_text(f);
	g_assert_true(g_str_has_prefix(checked, "- [x] "));
	g_assert_true(has_style(f, 3, "task-checked"));
	assert_text(f, NULL);
	fixture_free(f);
	// Notes' two lists: the same command takes the list off, the other one changes the marker
	f = fixture_new("milk");
	place_caret(f, 2);
	action(f, "bulleted-list");
	assert_text(f, "* milk");
	action(f, "dashed-list");
	assert_text(f, "- milk");
	action(f, "bulleted-list");
	assert_text(f, "* milk");
	action(f, "bulleted-list");
	assert_text(f, "milk");
	action(f, "dashed-list");
	assert_text(f, "- milk");
	action(f, "dashed-list");
	assert_text(f, "milk");
	fixture_free(f);
}

static void test_table_keys(void) {
	Fixture *f = fixture_new("Text");
	place_caret(f, 4);
	action(f, "insert-table");
	g_autofree char *table = view_text(f);
	g_assert_true(strstr(table, "| ") != NULL);
	g_assert_true(enabled(f, "editor", "table-add-row-below"));
	const int first = caret_of(f);
	type(f, "a");
	g_assert_true(key(f, GDK_KEY_Tab, 0));
	g_assert_cmpint(caret_of(f), >, first);
	type(f, "b");
	g_assert_true(key(f, GDK_KEY_Return, 0));
	type(f, "c");
	assert_text(f, NULL);
	// Ctrl+A: the cell, then the table, then everything
	action(f, "select-all");
	g_autofree char *cell = NULL;
	{
		GtkTextIter s, e;
		gtk_text_buffer_get_selection_bounds(f->buffer, &s, &e);
		cell = gtk_text_iter_get_text(&s, &e);
	}
	g_assert_cmpstr(cell, ==, "c");
	action(f, "select-all");
	action(f, "select-all");
	int a, b;
	selection_of(f, &a, &b);
	g_assert_cmpint(a, ==, 0);
	g_assert_cmpint(b, ==, gtk_text_buffer_get_char_count(f->buffer));
	// outside the table its commands are off (their keys go to the text)
	place_caret(f, 2);
	test_spin(10);
	g_assert_false(enabled(f, "editor", "table-add-row-below"));
	fixture_free(f);
}

static void test_undo_redo(void) {
	Fixture *f = fixture_new("");
	place_caret(f, 0);
	type(f, "abc");
	brs_editor_break_undo(f->remote);
	test_spin(10);
	type(f, "def");
	test_spin(10);
	g_assert_true(enabled(f, "editor", "undo"));
	action(f, "undo");
	assert_text(f, "abc");
	g_assert_true(enabled(f, "editor", "redo"));
	action(f, "redo");
	assert_text(f, "abcdef");
	int a, b;
	selection_of(f, &a, &b);
	g_assert_cmpint(a, ==, 3);
	g_assert_cmpint(b, ==, 6);
	action(f, "undo");
	action(f, "undo");
	assert_text(f, "");
	g_assert_false(enabled(f, "editor", "undo"));
	fixture_free(f);
}


/* ==== the trash, the caret, the note ==== */

static void test_read_only_in_trash(void) {
	Fixture *f				= fixture_new("# Old\ntext");
	g_autoptr(GError) error = NULL;
	g_assert_true(beresta_library_trash_note(f->t->library, f->id, &error));
	test_spin(30);
	g_assert_false(gtk_text_view_get_editable(f->view));
	g_assert_false(enabled(f, "editor", "bold"));
	g_assert_false(enabled(f, "note", "trash"));
	g_assert_true(enabled(f, "note", "restore"));
	g_assert_true(enabled(f, "editor", "select-all"));
	place_caret(f, 3);
	type(f, "x");
	g_assert_false(key(f, GDK_KEY_Return, 0));
	assert_text(f, "# Old\ntext");
	g_assert_true(beresta_library_restore_note(f->t->library, f->id, &error));
	test_spin(30);
	g_assert_true(gtk_text_view_get_editable(f->view));
	g_assert_true(enabled(f, "editor", "bold"));
	fixture_free(f);
}

static void test_caret_placement(void) {
	Fixture *f = fixture_new("# Title\nbody");
	// a note just opened: the caret at the start; the first focus from the list: the end
	g_assert_cmpint(caret_of(f), ==, 0);
	beresta_editor_view_focus_text(f->editor, BERESTA_FOCUS_FROM_LIST);
	g_assert_cmpint(caret_of(f), ==, 12);
	// then where the user left it
	place_caret(f, 3);
	beresta_editor_view_focus_text(f->editor, BERESTA_FOCUS_FROM_LIST);
	g_assert_cmpint(caret_of(f), ==, 3);
	// opened again: the start, and the end the first time again
	beresta_editor_view_set_note(f->editor, NULL);
	beresta_editor_view_set_note(f->editor, f->id);
	g_assert_cmpint(caret_of(f), ==, 0);
	beresta_editor_view_focus_text(f->editor, BERESTA_FOCUS_FROM_LIST);
	g_assert_cmpint(caret_of(f), ==, 12);
	// a new note made in a tag's list waits for its title on the first line
	g_autoptr(GError) error = NULL;
	g_autofree char *tagged = beresta_library_create_note(f->t->library, NULL, "\n#tag ", &error);
	beresta_editor_view_set_note(f->editor, tagged);
	beresta_editor_view_focus_text(f->editor, BERESTA_FOCUS_FROM_LIST);
	g_assert_cmpint(caret_of(f), ==, 0);
	beresta_editor_view_focus_text(f->editor, BERESTA_FOCUS_START);
	g_assert_cmpint(caret_of(f), ==, 0);
	fixture_free(f);
}

static void test_typed_between_links(void) {
	Fixture *f = fixture_new("[a](u)[b](v)");
	// both neighbours have the markup's tag: GTK gives it to the text typed between them, which
	// is no link's
	g_assert_true(has_style(f, 5, "marker") && has_style(f, 6, "marker"));
	place_caret(f, 6);
	type(f, "W");
	test_spin(50);
	assert_text(f, "[a](u)W[b](v)");
	g_assert_false(has_style(f, 6, "marker"));
	g_assert_true(has_style(f, 5, "marker") && has_style(f, 7, "marker"));
	fixture_free(f);
}

static int insert_of(Fixture *f) {
	GtkTextIter i;
	gtk_text_buffer_get_iter_at_mark(f->buffer, &i, gtk_text_buffer_get_insert(f->buffer));
	return gtk_text_iter_get_offset(&i);
}

// what an arrow key does, with Shift or without
static void arrow(Fixture *f, int count, gboolean extend) {
	g_signal_emit_by_name(f->view, "move-cursor", GTK_MOVEMENT_VISUAL_POSITIONS, count, extend);
	test_spin(20);
}

static void test_arrows_over_attachment(void) {
	Fixture *f	= fixture_new("x ![a.png](blob:00112233445566778899aabbccddeeff) y");
	const int s = 2, e = (int)strlen("x ![a.png](blob:00112233445566778899aabbccddeeff)");
	test_spin(100);
	// the caret passes the link as one thing, both ways
	place_caret(f, s);
	test_spin(20);
	arrow(f, 1, FALSE);
	g_assert_cmpint(caret_of(f), ==, e);
	arrow(f, -1, FALSE);
	g_assert_cmpint(caret_of(f), ==, s);
	// Shift+Right takes it in, Shift+Left gives it up again
	place_caret(f, s - 1);
	test_spin(20);
	arrow(f, 1, TRUE);
	arrow(f, 1, TRUE);
	int a, b;
	selection_of(f, &a, &b);
	g_assert_cmpint(a, ==, s - 1);
	g_assert_cmpint(b, ==, e);
	g_assert_cmpint(insert_of(f), ==, e);
	arrow(f, -1, TRUE);
	selection_of(f, &a, &b);
	g_assert_cmpint(a, ==, s - 1);
	g_assert_cmpint(b, ==, s);
	// and from the other side
	place_caret(f, e + 1);
	test_spin(20);
	arrow(f, -1, TRUE);
	arrow(f, -1, TRUE);
	selection_of(f, &a, &b);
	g_assert_cmpint(a, ==, s);
	g_assert_cmpint(b, ==, e + 1);
	g_assert_cmpint(insert_of(f), ==, s);
	arrow(f, 1, TRUE);
	selection_of(f, &a, &b);
	g_assert_cmpint(a, ==, e);
	g_assert_cmpint(b, ==, e + 1);
	fixture_free(f);
}

static void test_note_gone_and_count(void) {
	Fixture *f = fixture_new("# Gone\nbody");
	g_assert_cmpstr(beresta_editor_view_get_title(f->editor), ==, "Gone");
	g_autoptr(GError) error = NULL;
	g_assert_true(beresta_library_trash_note(f->t->library, f->id, &error));
	g_assert_true(beresta_library_purge_note(f->t->library, f->id, &error));
	test_spin(50);
	g_assert_cmpint(f->gone, ==, 1);
	g_assert_null(beresta_editor_view_get_note(f->editor));
	g_assert_cmpstr(beresta_editor_view_get_title(f->editor), ==, "");
	g_assert_false(enabled(f, "editor", "find"));
	beresta_editor_view_show_selection_count(f->editor, 3);
	g_assert_null(beresta_editor_view_get_note(f->editor));
	fixture_free(f);
}

// two views of one note (two windows): each sees the other's typing, undo is the note's
static void test_two_views(void) {
	Fixture *f				  = fixture_new("shared");
	BerestaEditorView *second = BERESTA_EDITOR_VIEW(beresta_editor_view_new(f->t->library, TRUE));
	GtkWindow *window		  = GTK_WINDOW(gtk_window_new());
	gtk_window_set_child(window, GTK_WIDGET(second));
	gtk_window_present(window);
	beresta_editor_view_set_note(second, f->id);
	GtkTextBuffer *other = gtk_text_view_get_buffer(beresta_editor_view_get_text_view(second));
	place_caret(f, 6);
	type(f, " text");
	test_spin(20);
	GtkTextIter s, e;
	gtk_text_buffer_get_bounds(other, &s, &e);
	g_autofree char *seen = gtk_text_buffer_get_text(other, &s, &e, TRUE);
	g_assert_cmpstr(seen, ==, "shared text");
	g_action_group_activate_action(beresta_actions_lookup(GTK_WIDGET(beresta_editor_view_get_text_view(second)), "editor"), "undo", NULL);
	test_spin(20);
	assert_text(f, "shared");
	gtk_window_destroy(window);
	test_spin(10);
	fixture_free(f);
}


/* ==== links ==== */

static char *link_at(Fixture *f, const char *in) {
	g_autofree char *text = view_text(f);
	const char *at		  = strstr(text, in);
	g_assert_nonnull(at);
	GtkTextIter i;
	gtk_text_buffer_get_iter_at_offset(f->buffer, &i, (int)g_utf8_pointer_to_offset(text, at) + 1);
	return beresta_text_view_link_at_iter(BERESTA_TEXT_VIEW(f->view), &i);
}

// what Ctrl+click opens (the launcher itself is not run here: it would open the browser)
static void test_link_targets(void) {
	Fixture *f = fixture_new("Links\nsee [the site](https://example.com/a) and <https://b.org/x> or https://c.net/y "
							 "and [mail](mailto:me@d.org) but [local](file:///etc/passwd), plain");
	test_spin(50);
	g_autofree char *named = link_at(f, "the site");
	g_assert_cmpstr(named, ==, "https://example.com/a");
	g_autofree char *url = link_at(f, "example.com");
	g_assert_cmpstr(url, ==, "https://example.com/a");
	g_autofree char *angle = link_at(f, "b.org");
	g_assert_cmpstr(angle, ==, "https://b.org/x");
	g_autofree char *bare = link_at(f, "c.net");
	g_assert_cmpstr(bare, ==, "https://c.net/y");
	g_autofree char *mail = link_at(f, "mail]");
	g_assert_cmpstr(mail, ==, "mailto:me@d.org");
	g_autofree char *file = link_at(f, "local");
	g_assert_null(file);
	g_autofree char *plain = link_at(f, "plain");
	g_assert_null(plain);
	fixture_free(f);
}


/* ==== find ==== */

static GtkWidget *find_bar_in(GtkWidget *w) {
	if (BERESTA_IS_FIND_BAR(w))
		return w;
	for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
		GtkWidget *found = find_bar_in(c);
		if (found)
			return found;
	}
	return NULL;
}

static void test_find_and_replace(void) {
	Fixture *f			 = fixture_new("one two one three one");
	BerestaFindBar *find = BERESTA_FIND_BAR(find_bar_in(GTK_WIDGET(f->editor)));
	g_assert_nonnull(find);
	select_range(f, 0, 3);
	action(f, "find-selection");
	g_assert_cmpstr(beresta_find_bar_get_text(find), ==, "one");
	action(f, "find-next");
	int a, b;
	selection_of(f, &a, &b);
	g_assert_cmpint(a, ==, 8);
	g_assert_cmpint(b, ==, 11);
	action(f, "find-previous");
	selection_of(f, &a, &b);
	g_assert_cmpint(a, ==, 0);
	beresta_find_bar_open(find, TRUE);
	g_assert_true(beresta_find_bar_is_open(find));
	beresta_find_bar_close(find);
	g_assert_false(beresta_find_bar_is_open(find));
	assert_text(f, NULL);
	fixture_free(f);
}


/* ==== paste ==== */

static void test_separated_table(void) {
	const char *table = "| a | b |\n| - | - |\n| 1 | 2 |\n";
	struct {
		const char *note;
		int start, end;
		const char *want;
	} cases[] = {
			// text before the caret on its line, the pasted table ends with a line break
			{"Text",			 4, 4, "\n\n| a | b |\n| - | - |\n| 1 | 2 |\n"  },
			// at the start of a line under text
			{"Text\n",		   5, 5, "\n| a | b |\n| - | - |\n| 1 | 2 |\n"	  },
			// on an empty note: nothing to keep apart
			{"",				 0, 0, "| a | b |\n| - | - |\n| 1 | 2 |\n"	  },
			// text after the caret on its line
			{"after",		  0, 0, "| a | b |\n| - | - |\n| 1 | 2 |\n\n"	 },
			// at the end of a line above text: the table's own line break is enough
			{"\nnext",		   0, 0, "| a | b |\n| - | - |\n| 1 | 2 |\n"		},
			// a selection replaced: what is around it counts
			{"before X after", 7, 8, "\n\n| a | b |\n| - | - |\n| 1 | 2 |\n\n"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree char *got = beresta_paste_separated_table(table, cases[i].note, cases[i].start, cases[i].end);
		g_assert_cmpstr(got, ==, cases[i].want);
	}
	// without its last line break: the line after the table gets one
	g_autofree char *bare = beresta_paste_separated_table("| a |\n| - |", "\nnext", 0, 0);
	g_assert_cmpstr(bare, ==, "| a |\n| - |\n");
	g_autofree char *mid = beresta_paste_separated_table("| a |\n| - |", "x y", 1, 1);
	g_assert_cmpstr(mid, ==, "\n\n| a |\n| - |\n\n");
	// not a table: as it is
	g_autofree char *plain = beresta_paste_separated_table("text", "a b", 1, 1);
	g_assert_cmpstr(plain, ==, "text");
}

static void test_paste_text(void) {
	// the HTML's Markdown, without the line break the plain text does not have
	g_autofree char *md = beresta_paste_text("bold text", "<p><b>bold</b> text</p>", FALSE);
	g_assert_cmpstr(md, ==, "**bold** text");
	g_autofree char *nl = beresta_paste_text("bold text\n", "<p><b>bold</b> text</p>", FALSE);
	g_assert_cmpstr(nl, ==, "**bold** text\n");
	// nothing Markdown would show: the plain text, its line breaks as \n
	g_autofree char *plain = beresta_paste_text("a\r\nb\rc", "<p>a b c</p>", FALSE);
	g_assert_cmpstr(plain, ==, "a\nb\nc");
	// Paste and Match Style: the plain text, or the HTML's text if there is none
	g_autofree char *match = beresta_paste_text("bold text", "<p><b>bold</b> text</p>", TRUE);
	g_assert_cmpstr(match, ==, "bold text");
	g_autofree char *only = beresta_paste_text(NULL, "<p>plain <span>text</span></p>", TRUE);
	g_assert_cmpstr(only, ==, "plain text\n");
	g_autofree char *lines = beresta_paste_text(NULL, "<p>one</p><p>two</p>", FALSE);
	g_assert_cmpstr(lines, ==, "one\ntwo\n");
	g_assert_null(beresta_paste_text(NULL, NULL, FALSE));
	g_assert_null(beresta_paste_text("", NULL, FALSE));
	// the bytes of HTML: UTF-16 with or without a BOM, Windows-1252, a BOM dropped
	static const guint8 utf16[] = {0xFF, 0xFE, '<', 0, 'b', 0, '>', 0, 0x16, 0x04, '<', 0, '/', 0, 'b', 0, '>', 0};
	g_autofree char *u16		= beresta_paste_html_utf8(utf16, sizeof utf16);
	g_assert_cmpstr(u16, ==, "<b>Ж</b>");
	g_autofree char *nobom = beresta_paste_html_utf8(utf16 + 2, sizeof utf16 - 2);
	g_assert_cmpstr(nobom, ==, "<b>Ж</b>");
	static const guint8 cp1252[] = {'c', 'a', 'f', 0xE9};
	g_autofree char *latin		 = beresta_paste_html_utf8(cp1252, sizeof cp1252);
	g_assert_cmpstr(latin, ==, "café");
	static const guint8 bom[] = {0xEF, 0xBB, 0xBF, 'h', 'i'};
	g_autofree char *nobom8	  = beresta_paste_html_utf8(bom, sizeof bom);
	g_assert_cmpstr(nobom8, ==, "hi");
}

static gboolean text_is(gpointer data) {
	gpointer *d			  = data;
	g_autofree char *text = view_text(d[0]);
	return !strcmp(text, d[1]);
}

// Ctrl+V: through the clipboard, the HTML as Markdown, typed into the note as one step of undo
static void test_paste_flow(void) {
	Fixture *f = fixture_new("Start ");
	place_caret(f, 6);
	GdkClipboard *clipboard				 = gtk_widget_get_clipboard(GTK_WIDGET(f->view));
	static const char html[]			 = "<p>an <i>idea</i></p>";
	g_autoptr(GBytes) html_bytes		 = g_bytes_new_static(html, sizeof html - 1);
	static const char plain[]			 = "an idea";
	g_autoptr(GBytes) plain_bytes		 = g_bytes_new_static(plain, sizeof plain - 1);
	GdkContentProvider *providers[]		 = {gdk_content_provider_new_for_bytes("text/html", html_bytes),
				 gdk_content_provider_new_for_bytes("text/plain;charset=utf-8", plain_bytes)};
	g_autoptr(GdkContentProvider) union_ = gdk_content_provider_new_union(providers, 2);
	g_assert_true(gdk_clipboard_set_content(clipboard, union_));
	test_spin(10);
	g_assert_true(enabled(f, "editor", "paste-plain"));
	g_signal_emit_by_name(f->view, "paste-clipboard");
	gpointer want[] = {f, "Start an *idea*"};
	g_assert_true(test_wait_until(text_is, want, 2000));
	assert_text(f, "Start an *idea*");
	g_assert_cmpint(caret_of(f), ==, 15);
	action(f, "paste-plain");
	gpointer again[] = {f, "Start an *idea*an idea"};
	g_assert_true(test_wait_until(text_is, again, 2000));
	action(f, "undo");
	assert_text(f, "Start an *idea*");
	fixture_free(f);
}


#ifdef BERESTA_HAVE_SPELLING
// whether the character at offset has libspelling's underline
static gboolean misspelled_at(Fixture *f, int offset) {
	GtkTextIter it;
	gtk_text_buffer_get_iter_at_offset(gtk_text_view_get_buffer(f->view), &it, offset);
	GSList *tags		= gtk_text_iter_get_tags(&it);
	gboolean misspelled = FALSE;
	for (GSList *l = tags; l; l = l->next) {
		PangoUnderline underline;
		gboolean set;
		g_object_get(l->data, "underline", &underline, "underline-set", &set, NULL);
		misspelled |= set && (underline == PANGO_UNDERLINE_ERROR || underline == PANGO_UNDERLINE_ERROR_LINE);
	}
	g_slist_free(tags);
	return misspelled;
}

typedef struct {
	Fixture *f;
	int at;
} SpellAt;

static gboolean is_misspelled(gpointer data) {
	SpellAt *s = data;
	return misspelled_at(s->f, s->at);
}
#endif

// code, tags and addresses are not words of a language: the spell checker skips them
static void test_spelling_skips_markup(void) {
#ifdef BERESTA_HAVE_SPELLING
	spelling_init();
	SpellingChecker *checker = spelling_checker_get_default();
	if (!spelling_provider_supports_language(spelling_provider_get_default(), "en_US")) {
		g_test_skip("no en_US dictionary");
		return;
	}
	g_autofree char *was = g_strdup(spelling_checker_get_language(checker));
	spelling_checker_set_language(checker, "en_US");
	//                       0         1         2         3         4
	//                       01234567890123456789012345678901234567890123456789
	Fixture *f = fixture_new("Text `wrongg` #wrongg https://x.com/wrongg wrongg end");
	// the plain word is checked (the checker runs at a low priority, in a while; never the word
	// at the caret, which a new text leaves at its end)
	SpellAt last = {f, 44};
	g_assert_true(test_wait_until(is_misspelled, &last, 3000));
	g_assert_false(misspelled_at(f, 7));
	g_assert_false(misspelled_at(f, 16));
	g_assert_false(misspelled_at(f, 37));
	fixture_free(f);
	if (was)
		spelling_checker_set_language(checker, was);
#else
	g_test_skip("built without libspelling");
#endif
}

int main(int argc, char **argv) {
	test_init(&argc, &argv);
	g_test_add_func("/editor/mirror-random", test_mirror_random);
	g_test_add_func("/editor/remote-keeps-caret", test_remote_keeps_caret);
	g_test_add_func("/editor/list-keys", test_list_keys);
	g_test_add_func("/editor/format-commands", test_format_commands);
	g_test_add_func("/editor/table-keys", test_table_keys);
	g_test_add_func("/editor/undo-redo", test_undo_redo);
	g_test_add_func("/editor/read-only-in-trash", test_read_only_in_trash);
	g_test_add_func("/editor/caret-placement", test_caret_placement);
	g_test_add_func("/editor/typed-between-links", test_typed_between_links);
	g_test_add_func("/editor/arrows-over-attachment", test_arrows_over_attachment);
	g_test_add_func("/editor/note-gone-and-count", test_note_gone_and_count);
	g_test_add_func("/editor/two-views", test_two_views);
	g_test_add_func("/editor/link-targets", test_link_targets);
	g_test_add_func("/editor/find-and-replace", test_find_and_replace);
	g_test_add_func("/editor/separated-table", test_separated_table);
	g_test_add_func("/editor/paste-text", test_paste_text);
	g_test_add_func("/editor/paste-flow", test_paste_flow);
	g_test_add_func("/editor/spelling-skips-markup", test_spelling_skips_markup);
	return g_test_run();
}
