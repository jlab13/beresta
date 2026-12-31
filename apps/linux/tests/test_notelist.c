/* the note list: what a row says, the paged model, the selection, new notes, copy */

#include "app_test.h"

#include "app/actions.h"
#include "core/settings.h"
#include "notelist/note_files.h"
#include "notelist/note_format.h"
#include "notelist/note_list.h"
#include "notelist/note_pages.h"
#include "notelist/note_row.h"

#define DAY_MS (24ll * 3600 * 1000)


/* ==== helpers ==== */

static char *make_note(TestLib *t, const char *folder, const char *text) {
	g_autoptr(GError) error = NULL;
	char *id				= beresta_library_create_note(t->library, folder, text, &error);
	g_assert_no_error(error);
	g_assert_nonnull(id);
	return id;
}

static char *make_folder(TestLib *t, const char *name) {
	g_autoptr(GError) error = NULL;
	char *id				= beresta_library_create_folder(t->library, name, &error);
	g_assert_no_error(error);
	return id;
}

// replaces the whole text of a note, as the editor would
static void set_text(TestLib *t, const char *id, const char *text) {
	brs_editor_t *ed = NULL;
	g_assert_cmpint(brs_editor_open(beresta_library_get_handle(t->library), id, BRS_UNIT_CODEPOINT, &ed), ==, BRS_OK);
	g_assert_cmpint(brs_editor_replace(ed, 0, brs_editor_length(ed), text, strlen(text)), ==, BRS_OK);
	brs_editor_close(ed);
}

static const char *id_at(GListModel *model, guint position) {
	g_autoptr(BerestaNote) note = g_list_model_get_item(model, position);
	g_assert_nonnull(note);
	// the string lives as long as the model holds the note
	return note->id;
}

static void set_order(const char *order) { g_settings_set_string(beresta_settings(), "sort-order", order); }

typedef struct {
	BerestaNoteList *list;
	guint n;
} CountWait;

static gboolean has_count(gpointer data) {
	CountWait *w = data;
	return g_list_model_get_n_items(beresta_note_list_get_model(w->list)) == w->n;
}

// the library tells its changes on the next turn of the main loop
static void wait_count(BerestaNoteList *list, guint n) {
	CountWait w = {list, n};
	g_assert_true(test_wait_until(has_count, &w, 2000));
}

static void settle(void) { test_spin(30); }


/* ==== what a row says ==== */

static void test_dates(void) {
	g_autoptr(GDateTime) now	 = g_date_time_new_local(2026, 12, 17, 14, 30, 0);
	g_autoptr(GDateTime) morning = g_date_time_new_local(2026, 12, 17, 9, 5, 0);
	g_autofree char *h24		 = beresta_note_list_format_date(morning, now, TRUE);
	g_autofree char *h12		 = beresta_note_list_format_date(morning, now, FALSE);
	g_assert_cmpstr(h24, ==, "09:05");
	g_assert_cmpstr(h12, ==, "9:05 AM");

	g_autoptr(GDateTime) late  = g_date_time_new_local(2026, 12, 16, 23, 59, 0);
	g_autofree char *yesterday = beresta_note_list_format_date(late, now, TRUE);
	g_assert_cmpstr(yesterday, ==, "Yesterday");
	g_autoptr(GDateTime) early	= g_date_time_new_local(2026, 12, 16, 0, 0, 0);
	g_autofree char *yesterday2 = beresta_note_list_format_date(early, now, TRUE);
	g_assert_cmpstr(yesterday2, ==, "Yesterday");

	// from the start of the day 6 days ago: the weekday
	g_autoptr(GDateTime) week = g_date_time_new_local(2026, 12, 11, 0, 0, 0);
	g_autofree char *weekday  = beresta_note_list_format_date(week, now, TRUE);
	g_autofree char *want_day = g_date_time_format(week, "%A");
	g_assert_cmpstr(weekday, ==, want_day);
	g_assert_cmpstr(weekday, ==, "Friday");
	g_autoptr(GDateTime) older	= g_date_time_new_local(2026, 12, 10, 23, 59, 0);
	g_autofree char *short_date = beresta_note_list_format_date(older, now, TRUE);
	g_autofree char *want_date	= g_date_time_format(older, "%x");
	g_assert_cmpstr(short_date, ==, want_date);
	// a clock that was ahead: the date
	g_autoptr(GDateTime) future = g_date_time_new_local(2026, 12, 18, 8, 0, 0);
	g_autofree char *ahead		= beresta_note_list_format_date(future, now, TRUE);
	g_autofree char *want_ahead = g_date_time_format(future, "%x");
	g_assert_cmpstr(ahead, ==, want_ahead);
}

static void test_days_left(void) {
	gint64 now				= 1797000000000;
	g_autofree char *fresh	= beresta_note_list_format_days_left(now, now);
	g_autofree char *one	= beresta_note_list_format_days_left(now - 29 * DAY_MS, now);
	g_autofree char *almost = beresta_note_list_format_days_left(now - 29 * DAY_MS - 1, now);
	g_autofree char *half	= beresta_note_list_format_days_left(now - 28 * DAY_MS - DAY_MS / 2, now);
	g_autofree char *over	= beresta_note_list_format_days_left(now - 31 * DAY_MS, now);
	g_assert_cmpstr(fresh, ==, "30 days left");
	g_assert_cmpstr(one, ==, "1 day left");
	g_assert_cmpstr(almost, ==, "1 day left");
	g_assert_cmpstr(half, ==, "2 days left");
	g_assert_cmpstr(over, ==, "0 days left");
}

static void test_snippet_markup(void) {
	struct {
		const char *snippet, *markup;
	} cases[] = {
			{"  hello\nworld\t ",	  "hello world"			   },
			{"",					"No additional text"	 },
			{NULL,				   "No additional text"	   },
			{" \n ",				 "No additional text"	 },
			{"a \002b<c\003 & d",	  "a <b>b&lt;c</b> &amp; d"},
			{"\002 x\003",		   "<b>x</b>"				 },
			{"one \002two",			"one <b>two</b>"			},
			{"\002a\003 \002b\003", "<b>a</b> <b>b</b>"	   },
	};
	for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree char *markup = beresta_note_list_snippet_markup(cases[i].snippet);
		g_assert_cmpstr(markup, ==, cases[i].markup);
		// Pango takes it
		g_assert_true(pango_parse_markup(markup, -1, 0, NULL, NULL, NULL, NULL));
	}
	g_autofree char *detail = beresta_note_list_detail_markup("14:05", "x");
	g_assert_cmpstr(detail, ==, "14:05  <span alpha=\"55%\">x</span>");
}

static void test_file_names(void) {
	g_autofree char *plain = beresta_note_list_file_name("a/b:c");
	g_autofree char *none  = beresta_note_list_file_name("");
	g_assert_cmpstr(plain, ==, "a-b-c.md");
	g_assert_cmpstr(none, ==, "New Note.md");

	GString *s = g_string_new(NULL);
	for (int i = 0; i < 150; i++)
		g_string_append(s, "я");
	g_autofree char *long_name = beresta_note_list_file_name(s->str);
	g_assert_cmpint(g_utf8_strlen(long_name, -1), ==, 100 + 3);
	// a cut inside "é" (e + U+0301) moves back to the grapheme's start
	g_string_assign(s, "a");
	for (int i = 0; i < 60; i++)
		g_string_append(s, "e\xcc\x81");
	g_autofree char *accents = beresta_note_list_file_name(s->str);
	g_assert_cmpint(g_utf8_strlen(accents, -1), ==, 99 + 3);
	// 4-byte characters: the bytes run out first
	g_string_truncate(s, 0);
	for (int i = 0; i < 100; i++)
		g_string_append(s, "\xf0\x9f\x98\x80");
	g_autofree char *emoji = beresta_note_list_file_name(s->str);
	g_assert_cmpint(strlen(emoji), ==, 240 + 3);
	g_string_free(s, TRUE);
}

static void test_unique_names(void) {
	g_autofree char *path = g_dir_make_tmp("beresta-test-XXXXXX", NULL);
	g_autoptr(GFile) dir  = g_file_new_for_path(path);
	g_autofree char *busy = g_build_filename(path, "Busy.md", NULL);
	g_assert_true(g_file_set_contents(busy, "x", 1, NULL));
	g_autoptr(GHashTable) used = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autofree char *a		   = beresta_note_list_unique_name(dir, "Note.md", used);
	g_autofree char *b		   = beresta_note_list_unique_name(dir, "note.md", used);
	g_autofree char *c		   = beresta_note_list_unique_name(dir, "NOTE.md", used);
	g_autofree char *d		   = beresta_note_list_unique_name(dir, "Busy.md", used);
	g_assert_cmpstr(a, ==, "Note.md");
	g_assert_cmpstr(b, ==, "note 2.md");
	g_assert_cmpstr(c, ==, "NOTE 3.md");
	g_assert_cmpstr(d, ==, "Busy 2.md");
	test_rm_rf(path);
}

static void test_decode(void) {
	struct {
		const char *data;
		gsize len;
		const char *text;
	} cases[] = {
			{"\xef\xbb\xbf# Привіт",	 17, "# Привіт" },
			{"\xff\xfe"
			 "a\0b\0",		6,  "ab"	   },
			{"\xfe\xff\0a\0b",		   6,  "ab"		  },
			{"\xcf\xf0\xe8\xe2\xb3\xf2", 6,	"Привіт"	},
			{"a\r\nb\rc\r\n",			  9,	 "a\nb\rc\n"},
			{"ok",					   2,  "ok"		  },
	};
	for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree char *text = beresta_note_list_decode_text(cases[i].data, cases[i].len);
		g_assert_cmpstr(text, ==, cases[i].text);
	}
}


/* ==== the paged model ==== */

// a copy of the model kept by its items-changed alone, as a view keeps its rows
typedef struct {
	GListModel *model;
	GPtrArray *rows; // BerestaNote (refs), as the model gave them when told
	guint changes;
} Mirror;

static void unref_maybe(gpointer p) {
	if (p)
		g_object_unref(p);
}

static void on_mirror_changed(GListModel *model, guint position, guint removed, guint added, Mirror *m) {
	m->changes++;
	g_assert_cmpuint(position + removed, <=, m->rows->len);
	g_ptr_array_remove_range(m->rows, position, removed);
	for (guint i = 0; i < added; i++) {
		// rows past the ones read are not asked for (they would be read)
		BerestaNotePages *pages = BERESTA_NOTE_PAGES(model);
		gpointer item			= position + i < beresta_note_pages_get_n_read(pages) ? g_list_model_get_item(model, position + i) : NULL;
		g_ptr_array_insert(m->rows, (gint)(position + i), item);
	}
	g_assert_cmpuint(m->rows->len, ==, g_list_model_get_n_items(model));
}

static void mirror_start(Mirror *m, GListModel *model) {
	m->model = model;
	m->rows	 = g_ptr_array_new_with_free_func(unref_maybe);
	for (guint i = 0; i < g_list_model_get_n_items(model); i++)
		g_ptr_array_add(m->rows, NULL);
	g_signal_connect(model, "items-changed", G_CALLBACK(on_mirror_changed), m);
}

// every row the mirror knows is the model's own object
static void mirror_check(Mirror *m) {
	BerestaNotePages *pages = BERESTA_NOTE_PAGES(m->model);
	g_assert_cmpuint(m->rows->len, ==, g_list_model_get_n_items(m->model));
	for (guint i = 0; i < m->rows->len; i++)
		if (m->rows->pdata[i] && i < beresta_note_pages_get_n_read(pages))
			g_assert_true(m->rows->pdata[i] == beresta_note_pages_peek(pages, i));
}

static void mirror_stop(Mirror *m) {
	g_signal_handlers_disconnect_by_data(m->model, m);
	g_ptr_array_unref(m->rows);
}

static void on_changed_in_place(BerestaNotePages *pages, BerestaNote *note, GPtrArray *heard) { g_ptr_array_add(heard, note); }

static void test_pages(void) {
	TestLib *t				 = test_lib_new();
	g_autoptr(GPtrArray) ids = g_ptr_array_new_with_free_func(g_free);
	for (int i = 0; i < 250; i++) {
		g_autofree char *text = g_strdup_printf("# Note %03d\nbody %d", i, i);
		g_ptr_array_add(ids, make_note(t, NULL, text));
	}
	g_autoptr(BerestaNotePages) pages = beresta_note_pages_new(t->library);
	GListModel *model				  = G_LIST_MODEL(pages);
	g_autoptr(BerestaSource) all	  = beresta_source_new(BERESTA_SOURCE_ALL, NULL);
	beresta_note_pages_set_source(pages, all, BRS_ORDER_TITLE);
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 250);
	g_assert_cmpuint(beresta_note_pages_get_n_read(pages), ==, 0);
	// a page at a time, from the top
	g_assert_cmpstr(beresta_note_pages_peek(pages, 0)->title, ==, "Note 000");
	g_assert_cmpuint(beresta_note_pages_get_n_read(pages), ==, 100);
	g_assert_cmpstr(beresta_note_pages_peek(pages, 99)->title, ==, "Note 099");
	g_assert_cmpuint(beresta_note_pages_get_n_read(pages), ==, 100);
	g_assert_cmpint(beresta_note_pages_find(pages, ids->pdata[150], -1), ==, -1);
	g_assert_cmpstr(beresta_note_pages_peek(pages, 150)->title, ==, "Note 150");
	g_assert_cmpuint(beresta_note_pages_get_n_read(pages), ==, 200);
	g_assert_cmpint(beresta_note_pages_find(pages, ids->pdata[150], 1), ==, 150);
	g_assert_null(beresta_note_pages_peek(pages, 250));
	GType type = g_list_model_get_item_type(model);
	g_assert_true(type == BERESTA_TYPE_NOTE);

	// a change: the rows that look the same keep their objects, and so does a note changed where
	// it stands, which is told of
	BerestaNote *kept			  = beresta_note_pages_peek(pages, 10);
	BerestaNote *edited			  = beresta_note_pages_peek(pages, 5);
	g_autoptr(GPtrArray) in_place = g_ptr_array_new();
	g_signal_connect(pages, "changed-in-place", G_CALLBACK(on_changed_in_place), in_place);
	Mirror m = {0};
	mirror_start(&m, model);
	g_autoptr(GError) error = NULL;
	g_assert_true(beresta_library_trash_note(t->library, ids->pdata[3], &error));
	set_text(t, ids->pdata[5], "# Note 005 changed\nnew body");
	g_assert_true(beresta_library_pin_note(t->library, ids->pdata[120], TRUE, &error));
	g_autofree char *fresh = make_note(t, NULL, "# Note 050a");
	beresta_note_pages_reload(pages);
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 250);
	g_assert_cmpuint(beresta_note_pages_get_n_read(pages), ==, 200);
	mirror_check(&m);
	g_assert_true(beresta_note_pages_peek(pages, 10) == kept); // 10 - 1 (trashed) + 1 (pinned first)
	g_assert_cmpstr(beresta_note_pages_peek(pages, 0)->title, ==, "Note 120");
	g_assert_cmpstr(beresta_note_pages_peek(pages, 1)->title, ==, "Note 000");
	g_assert_cmpstr(beresta_note_pages_peek(pages, 5)->title, ==, "Note 005 changed");
	g_assert_true(beresta_note_pages_peek(pages, 5) == edited);
	g_assert_cmpuint(in_place->len, ==, 1);
	g_assert_true(in_place->pdata[0] == edited);
	g_signal_handlers_disconnect_by_data(pages, in_place);
	g_assert_cmpint(beresta_note_pages_find(pages, fresh, -1), ==, 51);
	g_assert_cmpint(beresta_note_pages_find(pages, ids->pdata[3], -1), ==, -1);
	// all of it, against the library
	struct brs_note_query_t q  = beresta_source_query(all, BRS_ORDER_TITLE);
	g_autoptr(GPtrArray) truth = beresta_library_notes(t->library, &q, 1000, 0);
	g_assert_cmpuint(truth->len, ==, 250);
	for (guint i = 0; i < truth->len; i++)
		g_assert_cmpstr(beresta_note_pages_peek(pages, i)->id, ==, ((BerestaNote *)truth->pdata[i])->id);
	mirror_check(&m);

	// nothing changed: nothing told
	guint changes = m.changes;
	beresta_note_pages_reload(pages);
	g_assert_cmpuint(m.changes, ==, changes);

	// a search lists the results, the source comes back after it
	beresta_note_pages_set_search(pages, "body");
	g_assert_cmpstr(beresta_note_pages_get_search(pages), ==, "body");
	guint found = g_list_model_get_n_items(model);
	g_assert_cmpuint(found, ==, BERESTA_SEARCH_LIMIT);
	g_assert_cmpuint(beresta_note_pages_get_n_read(pages), ==, found);
	g_assert_nonnull(strchr(beresta_note_pages_peek(pages, 0)->snippet, '\002'));
	mirror_check(&m);
	beresta_note_pages_set_search(pages, "\"new body\"");
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 1);
	g_assert_cmpstr(beresta_note_pages_peek(pages, 0)->id, ==, ids->pdata[5]);
	mirror_check(&m);
	beresta_note_pages_set_search(pages, "");
	g_assert_null(beresta_note_pages_get_search(pages));
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 250);
	g_assert_cmpuint(beresta_note_pages_get_n_read(pages), ==, 100);
	mirror_check(&m);

	// a row further down than the ones read is found by what the note is
	g_autoptr(BerestaNote) far = beresta_library_note(t->library, ids->pdata[240]);
	g_assert_cmpint(beresta_note_pages_find(pages, far->id, -1), ==, -1);
	g_assert_true(beresta_note_pages_includes(pages, far));
	g_assert_cmpint(beresta_note_pages_locate(pages, far, -1), ==, 240);
	g_autoptr(BerestaNote) gone = beresta_library_note(t->library, ids->pdata[3]);
	g_assert_false(beresta_note_pages_includes(pages, gone));

	// another order: told as everything anew
	beresta_note_pages_set_order(pages, BRS_ORDER_UPDATED);
	g_assert_cmpuint(beresta_note_pages_get_n_read(pages), ==, 0);
	g_assert_cmpstr(beresta_note_pages_peek(pages, 0)->title, ==, "Note 120");
	g_assert_cmpstr(beresta_note_pages_peek(pages, 1)->id, ==, fresh);
	mirror_check(&m);
	mirror_stop(&m);
	test_lib_free(t);
}

static void test_pages_tags_and_trash(void) {
	TestLib *t						  = test_lib_new();
	g_autofree char *tagged			  = make_note(t, NULL, "# A\n#Дім");
	g_autofree char *other			  = make_note(t, NULL, "# B");
	g_autoptr(GError) error			  = NULL;
	g_autoptr(BerestaNotePages) pages = beresta_note_pages_new(t->library);
	g_autoptr(BerestaSource) tag	  = beresta_source_new(BERESTA_SOURCE_TAG, "дім");
	beresta_note_pages_set_source(pages, tag, BRS_ORDER_UPDATED);
	g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(pages)), ==, 1);
	g_autoptr(BerestaNote) a = beresta_library_note(t->library, tagged);
	g_autoptr(BerestaNote) b = beresta_library_note(t->library, other);
	g_assert_true(beresta_note_pages_includes(pages, a));
	g_assert_false(beresta_note_pages_includes(pages, b));

	g_assert_true(beresta_library_trash_note(t->library, other, &error));
	g_autoptr(BerestaSource) trash = beresta_source_new(BERESTA_SOURCE_TRASH, NULL);
	beresta_note_pages_set_source(pages, trash, BRS_ORDER_UPDATED);
	g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(pages)), ==, 1);
	BerestaNote *trashed = beresta_note_pages_peek(pages, 0);
	g_assert_true(trashed->trashed);
	g_assert_cmpint(trashed->trashed_at, >, 0);
	g_assert_true(beresta_note_pages_includes(pages, trashed));
	test_lib_free(t);
}


/* ==== the list ==== */

typedef struct {
	int selection_changed;
	int created;
	char *created_id;
} Heard;

static void on_selection(BerestaNoteList *list, Heard *h) { h->selection_changed++; }

static void on_created(BerestaNoteList *list, const char *id, Heard *h) {
	h->created++;
	g_free(h->created_id);
	h->created_id = g_strdup(id);
}

static BerestaNoteList *list_new(TestLib *t, Heard *heard) {
	BerestaNoteList *list = BERESTA_NOTE_LIST(g_object_ref_sink(beresta_note_list_new(t->library)));
	g_signal_connect(list, "selection-changed", G_CALLBACK(on_selection), heard);
	g_signal_connect(list, "note-created", G_CALLBACK(on_created), heard);
	return list;
}

static void list_free(BerestaNoteList *list, Heard *heard) {
	g_signal_handlers_disconnect_by_data(list, heard);
	g_object_unref(list);
	g_free(heard->created_id);
}

static void show_source(BerestaNoteList *list, BerestaSourceKind kind, const char *value) {
	g_autoptr(BerestaSource) src = beresta_source_new(kind, value);
	beresta_note_list_set_source(list, src);
}

static gboolean action_enabled(BerestaNoteList *list, const char *group, const char *name) {
	GActionGroup *g = beresta_actions_lookup(GTK_WIDGET(list), group);
	g_assert_nonnull(g);
	return g_action_group_get_action_enabled(g, name);
}

static void activate(BerestaNoteList *list, const char *group, const char *name, GVariant *param) {
	GActionGroup *g = beresta_actions_lookup(GTK_WIDGET(list), group);
	g_action_group_activate_action(g, name, param);
}

static guint n_selected_rows(BerestaNoteList *list) {
	g_autoptr(GtkBitset) rows = gtk_selection_model_get_selection(beresta_note_list_get_selection(list));
	return (guint)gtk_bitset_get_size(rows);
}

static void test_list_sources(void) {
	set_order("title");
	TestLib *t			  = test_lib_new();
	g_autofree char *work = make_folder(t, "Work");
	g_autofree char *a	  = make_note(t, work, "# A");
	g_autofree char *b	  = make_note(t, work, "# B\n#x");
	g_autofree char *c	  = make_note(t, NULL, "# C");
	Heard heard			  = {0};
	BerestaNoteList *list = list_new(t, &heard);
	GListModel *model	  = beresta_note_list_get_model(list);
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 3);
	// a new source: its first note
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, a);
	g_assert_cmpuint(beresta_note_list_get_n_selected(list), ==, 1);
	g_assert_cmpuint(n_selected_rows(list), ==, 1);
	show_source(list, BERESTA_SOURCE_FOLDER, "");
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, c);
	show_source(list, BERESTA_SOURCE_TAG, "X");
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, b);
	show_source(list, BERESTA_SOURCE_TRASH, NULL);
	g_assert_null(beresta_note_list_get_primary(list));
	g_assert_cmpuint(beresta_note_list_get_n_selected(list), ==, 0);
	g_assert_false(action_enabled(list, "list", "new-note"));
	g_assert_false(action_enabled(list, "note", "trash"));
	g_assert_true(action_enabled(list, "list", "sort"));
	list_free(list, &heard);
	test_lib_free(t);
}

static void test_list_new_note(void) {
	set_order("updated");
	TestLib *t			  = test_lib_new();
	g_autofree char *work = make_folder(t, "Work");
	g_autofree char *old  = make_note(t, NULL, "# Old");
	Heard heard			  = {0};
	BerestaNoteList *list = list_new(t, &heard);

	// in a folder: there
	show_source(list, BERESTA_SOURCE_FOLDER, work);
	beresta_note_list_new_note(list);
	g_assert_cmpint(heard.created, ==, 1);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, heard.created_id);
	g_autoptr(BerestaNote) in_folder = beresta_library_note(t->library, heard.created_id);
	g_assert_cmpstr(in_folder->folder, ==, work);
	g_assert_cmpuint(g_list_model_get_n_items(beresta_note_list_get_model(list)), ==, 1);

	// a tag's list: the tag in the text, the note in the list
	show_source(list, BERESTA_SOURCE_TAG, "дім");
	beresta_note_list_new_note(list);
	g_assert_cmpint(heard.created, ==, 2);
	g_autofree char *text = beresta_library_note_text(t->library, heard.created_id, NULL);
	g_assert_cmpstr(text, ==, "\n#дім ");
	g_autoptr(BerestaNote) tagged = beresta_library_note(t->library, heard.created_id);
	g_assert_cmpstr(tagged->folder, ==, "");
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, heard.created_id);
	g_assert_cmpstr(id_at(beresta_note_list_get_model(list), 0), ==, heard.created_id);

	// a search is cleared first
	show_source(list, BERESTA_SOURCE_ALL, NULL);
	beresta_note_list_search(list, "Old");
	g_assert_cmpuint(g_list_model_get_n_items(beresta_note_list_get_model(list)), ==, 1);
	g_assert_false(action_enabled(list, "list", "sort"));
	activate(list, "list", "new-note", NULL);
	g_assert_cmpint(heard.created, ==, 3);
	g_assert_cmpuint(g_list_model_get_n_items(beresta_note_list_get_model(list)), ==, 4);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, heard.created_id);
	g_assert_true(action_enabled(list, "list", "sort"));

	// the trash: only from a search
	show_source(list, BERESTA_SOURCE_TRASH, NULL);
	beresta_note_list_new_note(list);
	g_assert_cmpint(heard.created, ==, 3);
	beresta_note_list_search(list, "Old");
	g_assert_true(action_enabled(list, "list", "new-note"));
	beresta_note_list_new_note(list);
	g_assert_cmpint(heard.created, ==, 4);
	list_free(list, &heard);
	test_lib_free(t);
}

static void test_list_selection_rules(void) {
	set_order("title");
	TestLib *t				= test_lib_new();
	g_autofree char *work	= make_folder(t, "Work");
	g_autofree char *home	= make_folder(t, "Home");
	g_autofree char *a		= make_note(t, work, "# A");
	g_autofree char *b		= make_note(t, work, "# B");
	g_autofree char *c		= make_note(t, work, "# C");
	g_autofree char *d		= make_note(t, work, "# D");
	g_autoptr(GError) error = NULL;
	Heard heard				= {0};
	BerestaNoteList *list	= list_new(t, &heard);
	show_source(list, BERESTA_SOURCE_FOLDER, work);

	// pinned: moves up, stays selected
	beresta_note_list_select(list, c);
	g_assert_true(beresta_library_pin_note(t->library, c, TRUE, &error));
	settle();
	g_assert_cmpstr(id_at(beresta_note_list_get_model(list), 0), ==, c);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, c);
	g_assert_cmpuint(n_selected_rows(list), ==, 1);
	g_assert_true(gtk_selection_model_is_selected(beresta_note_list_get_selection(list), 0));

	// trashed: the note that took its row (C, A, B, D: B takes A's)
	beresta_note_list_select(list, a);
	g_assert_true(beresta_library_trash_note(t->library, a, &error));
	wait_count(list, 3);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, b);
	g_assert_true(gtk_selection_model_is_selected(beresta_note_list_get_selection(list), 1));
	// the last one moved away: the one before
	beresta_note_list_select(list, d);
	g_assert_true(beresta_library_move_note(t->library, d, home, &error));
	wait_count(list, 2);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, b);

	// out of the list only by its text: stays in the editor, no row selected
	show_source(list, BERESTA_SOURCE_TAG, "x");
	g_assert_null(beresta_note_list_get_primary(list));
	set_text(t, b, "# B\n#x");
	wait_count(list, 1);
	g_assert_null(beresta_note_list_get_primary(list));
	beresta_note_list_select(list, b);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, b);
	set_text(t, b, "# B");
	wait_count(list, 0);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, b);
	g_assert_cmpuint(beresta_note_list_get_n_selected(list), ==, 1);
	g_assert_cmpuint(n_selected_rows(list), ==, 0);
	// purged elsewhere: nothing
	g_assert_true(beresta_library_trash_note(t->library, b, &error));
	g_assert_true(beresta_library_purge_note(t->library, b, &error));
	settle();
	g_assert_null(beresta_note_list_get_primary(list));
	list_free(list, &heard);
	test_lib_free(t);
}

static void test_list_several(void) {
	set_order("title");
	TestLib *t				= test_lib_new();
	g_autofree char *a		= make_note(t, NULL, "# A");
	g_autofree char *b		= make_note(t, NULL, "# B");
	g_autofree char *c		= make_note(t, NULL, "# C");
	g_autoptr(GError) error = NULL;
	Heard heard				= {0};
	BerestaNoteList *list	= list_new(t, &heard);
	GtkSelectionModel *sel	= beresta_note_list_get_selection(list);
	int told				= heard.selection_changed;
	// the user selects all: the last one is the primary one (no row has the focus)
	gtk_selection_model_select_all(sel);
	g_assert_cmpuint(beresta_note_list_get_n_selected(list), ==, 3);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, a); // A was, and still is, selected
	g_assert_cmpint(heard.selection_changed, ==, told + 1);
	g_auto(GStrv) ids = beresta_note_list_get_selected(list);
	g_assert_cmpuint(g_strv_length(ids), ==, 3);
	g_assert_cmpstr(ids[2], ==, a);
	gtk_selection_model_unselect_item(sel, 0);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, c);
	g_assert_cmpuint(beresta_note_list_get_n_selected(list), ==, 2);

	// pin: all of them; then unpin: all were pinned
	activate(list, "note", "pin", NULL);
	settle();
	g_autoptr(BerestaNote) pb = beresta_library_note(t->library, b);
	g_assert_true(pb->pinned);
	g_assert_cmpuint(beresta_note_list_get_n_selected(list), ==, 2);
	activate(list, "note", "pin", NULL);
	settle();
	g_autoptr(BerestaNote) ub = beresta_library_note(t->library, b);
	g_assert_false(ub->pinned);

	// one of them leaves: the rest stays selected
	g_assert_true(beresta_library_trash_note(t->library, b, &error));
	wait_count(list, 2);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, c);
	g_assert_cmpuint(beresta_note_list_get_n_selected(list), ==, 1);

	// Delete: all selected to the trash
	gtk_selection_model_select_all(sel);
	activate(list, "note", "trash", NULL);
	wait_count(list, 0);
	g_assert_null(beresta_note_list_get_primary(list));
	g_assert_false(action_enabled(list, "note", "trash"));

	// in the trash: restore enabled, pin not
	show_source(list, BERESTA_SOURCE_TRASH, NULL);
	g_assert_cmpuint(g_list_model_get_n_items(beresta_note_list_get_model(list)), ==, 3);
	g_assert_true(action_enabled(list, "note", "restore"));
	g_assert_true(action_enabled(list, "note", "purge"));
	g_assert_false(action_enabled(list, "note", "pin"));
	gtk_selection_model_select_all(sel);
	activate(list, "note", "restore", NULL);
	wait_count(list, 0);
	g_autoptr(BerestaNote) back = beresta_library_note(t->library, a);
	g_assert_false(back->trashed);
	list_free(list, &heard);
	test_lib_free(t);
}

static void test_list_search(void) {
	set_order("title");
	TestLib *t				= test_lib_new();
	g_autofree char *apple	= make_note(t, NULL, "# Apple\nfruit red");
	g_autofree char *banana = make_note(t, NULL, "# Banana\nfruit yellow");
	g_autofree char *cherry = make_note(t, NULL, "# Cherry\nberry red");
	Heard heard				= {0};
	BerestaNoteList *list	= list_new(t, &heard);
	GListModel *model		= beresta_note_list_get_model(list);
	beresta_note_list_select(list, banana);
	// the note in the editor stays if found
	beresta_note_list_search(list, "fruit");
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 2);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, banana);
	// else the best match
	beresta_note_list_search(list, "red");
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 2);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, id_at(model, 0));
	const char *best = beresta_note_list_get_primary(list);
	g_assert_true(g_strcmp0(best, apple) == 0 || g_strcmp0(best, cherry) == 0);
	// nothing found: nothing selected
	beresta_note_list_search(list, "zzzz");
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 0);
	g_assert_null(beresta_note_list_get_primary(list));
	// the source again: its first note
	beresta_note_list_search(list, "");
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 3);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, apple);
	// the trash is not searched
	g_autoptr(GError) error = NULL;
	g_assert_true(beresta_library_trash_note(t->library, cherry, &error));
	settle();
	beresta_note_list_search(list, "berry");
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 0);
	// another source clears the search
	beresta_note_list_search(list, "fruit");
	show_source(list, BERESTA_SOURCE_ALL, NULL);
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 2);
	list_free(list, &heard);
	test_lib_free(t);
}

static GtkWidget *find_widget(GtkWidget *w, GType type) {
	if (G_TYPE_CHECK_INSTANCE_TYPE(w, type))
		return w;
	for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
		GtkWidget *found = find_widget(c, type);
		if (found)
			return found;
	}
	return NULL;
}

static gboolean two_listed(gpointer model) { return g_list_model_get_n_items(model) == 2; }

// typing in the field: the query waits for a pause in the keys
static void test_list_search_typed(void) {
	TestLib *t				= test_lib_new();
	g_autofree char *apple	= make_note(t, NULL, "# Apple\nfruit red");
	g_autofree char *banana = make_note(t, NULL, "# Banana\nfruit yellow");
	g_autofree char *cherry = make_note(t, NULL, "# Cherry\nberry red");
	Heard heard				= {0};
	BerestaNoteList *list	= list_new(t, &heard);
	GListModel *model		= beresta_note_list_get_model(list);
	GtkEditable *field		= GTK_EDITABLE(find_widget(GTK_WIDGET(list), GTK_TYPE_SEARCH_ENTRY));
	g_assert_nonnull(field);

	// letters one after another ask nothing; the pause asks once, for the whole word
	gtk_editable_set_text(field, "f");
	gtk_editable_set_text(field, "fr");
	gtk_editable_set_text(field, "fruit");
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 3);
	g_assert_true(test_wait_until(two_listed, model, 2000));
	// an emptied field gives the source's list back at once
	gtk_editable_set_text(field, "");
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 3);
	// Return does not wait for the pause
	gtk_editable_set_text(field, "berry");
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 3);
	g_signal_emit_by_name(field, "activate");
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 1);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, cherry);
	// a new note made before the pause is over: the search is cleared first, as always, and the
	// pause that was running does not bring it back over the new note
	gtk_editable_set_text(field, "");
	gtk_editable_set_text(field, "yellow");
	activate(list, "list", "new-note", NULL);
	g_assert_cmpstr(gtk_editable_get_text(field), ==, "");
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 4);
	test_spin(300);
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 4);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, heard.created_id);
	list_free(list, &heard);
	test_lib_free(t);
}

static gboolean four_listed(gpointer model) { return g_list_model_get_n_items(model) == 4; }

static gboolean one_listed(gpointer model) { return g_list_model_get_n_items(model) == 1; }

// the library cannot be read for a while (held by another program, a disk error): the list does
// not look empty, the note selected stays, and it is read again
static void test_list_read_failure(void) {
	TestLib *t				= test_lib_new();
	g_autofree char *apple	= make_note(t, NULL, "# Apple\nfruit red");
	g_autofree char *banana = make_note(t, NULL, "# Banana\nfruit yellow");
	g_autofree char *cherry = make_note(t, NULL, "# Cherry\nberry red");
	Heard heard				= {0};
	BerestaNoteList *list	= list_new(t, &heard);
	GListModel *model		= beresta_note_list_get_model(list);
	beresta_note_list_select(list, banana);
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 3);

	beresta_library_fail_reads(t->library, BRS_ERR_BUSY);
	g_autofree char *date = make_note(t, NULL, "# Date\nfruit brown");
	settle();
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 3);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, banana);
	g_assert_cmpstr(id_at(model, 0), !=, date);
	// a search that cannot be read leaves the list as it was for now
	beresta_note_list_search(list, "berry");
	g_assert_cmpuint(g_list_model_get_n_items(model), ==, 3);

	// readable again: read by itself after a moment, the search first
	beresta_library_fail_reads(t->library, 0);
	g_assert_true(test_wait_until(one_listed, model, 6000));
	g_assert_cmpstr(id_at(model, 0), ==, cherry);
	beresta_note_list_search(list, "");
	g_assert_true(test_wait_until(four_listed, model, 6000));
	g_assert_cmpint(beresta_note_pages_find(BERESTA_NOTE_PAGES(model), date, -1), >=, 0);
	list_free(list, &heard);
	test_lib_free(t);
}

static void test_list_order(void) {
	set_order("title");
	TestLib *t		   = test_lib_new();
	g_autofree char *b = make_note(t, NULL, "# B");
	test_spin(5);
	g_autofree char *a	  = make_note(t, NULL, "# A");
	Heard heard			  = {0};
	BerestaNoteList *list = list_new(t, &heard);
	GListModel *model	  = beresta_note_list_get_model(list);
	g_assert_cmpstr(id_at(model, 0), ==, a);
	beresta_note_list_select(list, b);
	GActionGroup *g			= beresta_actions_lookup(GTK_WIDGET(list), "list");
	g_autoptr(GVariant) now = g_action_group_get_action_state(g, "sort");
	g_assert_cmpstr(g_variant_get_string(now, NULL), ==, "title");
	activate(list, "list", "sort", g_variant_new_string("created"));
	g_autoptr(GVariant) then = g_action_group_get_action_state(g, "sort");
	g_assert_cmpstr(g_variant_get_string(then, NULL), ==, "created");
	// newest first; the selection stays
	g_assert_cmpstr(id_at(model, 0), ==, a);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, b);
	g_assert_true(gtk_selection_model_is_selected(beresta_note_list_get_selection(list), 1));
	set_order("title");
	list_free(list, &heard);
	test_lib_free(t);
}

static void test_list_copy(void) {
	TestLib *t							  = test_lib_new();
	g_autofree char *a					  = make_note(t, NULL, "# A\ntext a");
	g_autofree char *b					  = make_note(t, NULL, "# B\ntext b\n");
	Heard heard							  = {0};
	BerestaNoteList *list				  = list_new(t, &heard);
	const char *ids[]					  = {a, b, NULL};
	g_autoptr(GdkContentProvider) content = beresta_note_list_content(list, ids);
	g_autoptr(GdkContentFormats) formats  = gdk_content_provider_ref_formats(content);
	g_assert_true(gdk_content_formats_contain_gtype(formats, BERESTA_TYPE_NOTE_IDS));
	g_assert_true(gdk_content_formats_contain_gtype(formats, G_TYPE_STRING));

	GValue value = G_VALUE_INIT;
	g_value_init(&value, BERESTA_TYPE_NOTE_IDS);
	g_assert_true(gdk_content_provider_get_value(content, &value, NULL));
	char **got = g_value_get_boxed(&value);
	g_assert_cmpuint(g_strv_length(got), ==, 2);
	g_assert_cmpstr(got[0], ==, a);
	g_assert_cmpstr(got[1], ==, b);
	g_value_unset(&value);

	g_value_init(&value, G_TYPE_STRING);
	g_assert_true(gdk_content_provider_get_value(content, &value, NULL));
	g_assert_cmpstr(g_value_get_string(&value), ==, "# A\ntext a\n\n# B\ntext b\n");
	g_value_unset(&value);

	// Copy puts the same on the clipboard
	gtk_selection_model_select_all(beresta_note_list_get_selection(list));
	activate(list, "list", "copy", NULL);
	GdkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(list));
	GdkContentProvider *on	= gdk_clipboard_get_content(clipboard);
	g_assert_nonnull(on);
	g_value_init(&value, BERESTA_TYPE_NOTE_IDS);
	g_assert_true(gdk_content_provider_get_value(on, &value, NULL));
	g_assert_cmpuint(g_strv_length(g_value_get_boxed(&value)), ==, 2);
	g_value_unset(&value);
	list_free(list, &heard);
	test_lib_free(t);
}

static void test_list_import_export(void) {
	TestLib *t				= test_lib_new();
	g_autofree char *work	= make_folder(t, "Work");
	g_autofree char *a		= make_note(t, NULL, "# Same\none");
	g_autofree char *b		= make_note(t, NULL, "# same\ntwo");
	g_autofree char *path	= g_dir_make_tmp("beresta-test-XXXXXX", NULL);
	g_autoptr(GFile) dir	= g_file_new_for_path(path);
	g_autoptr(GError) error = NULL;
	const char *ids[]		= {a, b, NULL};
	g_assert_true(beresta_note_list_export_notes(t->library, ids, dir, &error));
	g_assert_no_error(error);
	g_autofree char *first	= g_build_filename(path, "Same.md", NULL);
	g_autofree char *second = g_build_filename(path, "same 2.md", NULL);
	g_autofree char *one	= NULL;
	g_autofree char *two	= NULL;
	g_assert_true(g_file_get_contents(first, &one, NULL, NULL));
	g_assert_true(g_file_get_contents(second, &two, NULL, NULL));
	g_assert_cmpstr(one, ==, "# Same\none");
	g_assert_cmpstr(two, ==, "# same\ntwo");

	// a file of Windows: a note each, in order
	g_autofree char *cp1251 = g_build_filename(path, "old.txt", NULL);
	g_assert_true(g_file_set_contents(cp1251, "\xcf\xf0\xe8\xe2\xb3\xf2\r\n", -1, NULL));
	g_autoptr(GListStore) files = g_list_store_new(G_TYPE_FILE);
	g_autoptr(GFile) f1			= g_file_new_for_path(first);
	g_autoptr(GFile) f2			= g_file_new_for_path(cp1251);
	g_autofree char *missing	= g_build_filename(path, "missing.md", NULL);
	g_autoptr(GFile) f3			= g_file_new_for_path(missing);
	g_list_store_append(files, f1);
	g_list_store_append(files, f3);
	g_list_store_append(files, f2);
	g_autoptr(GPtrArray) made = beresta_note_list_import_files(t->library, G_LIST_MODEL(files), work, &error);
	g_assert_nonnull(error); // the missing one, the rest made
	g_assert_cmpuint(made->len, ==, 2);
	g_autofree char *text = beresta_library_note_text(t->library, made->pdata[1], NULL);
	g_assert_cmpstr(text, ==, "Привіт\n");
	g_autoptr(BerestaNote) note = beresta_library_note(t->library, made->pdata[0]);
	g_assert_cmpstr(note->folder, ==, work);
	g_assert_cmpstr(note->title, ==, "Same");
	test_rm_rf(path);
	test_lib_free(t);
}


/* ==== the rows, in a window ==== */

static void collect_rows(GtkWidget *w, GPtrArray *rows) {
	if (BERESTA_IS_NOTE_ROW(w) && gtk_widget_get_mapped(w))
		g_ptr_array_add(rows, w);
	for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
		collect_rows(c, rows);
}

static GtkWidget *row_at(GtkWidget *root, guint position) {
	g_autoptr(GPtrArray) rows = g_ptr_array_new();
	collect_rows(root, rows);
	for (guint i = 0; i < rows->len; i++)
		if (gtk_list_item_get_position(beresta_note_row_get_item(rows->pdata[i])) == position)
			return rows->pdata[i];
	return NULL;
}

static char *describe_row(GtkWidget *root, guint position) {
	GtkWidget *row = row_at(root, position);
	return row ? beresta_note_row_describe(BERESTA_NOTE_ROW(row)) : NULL;
}

static void test_list_rows(void) {
	set_order("title");
	TestLib *t				= test_lib_new();
	g_autofree char *work	= make_folder(t, "Work");
	g_autofree char *plan	= make_note(t, work, "# Plan\n- [x] a\n- [ ] b");
	g_autofree char *empty	= make_note(t, NULL, "");
	g_autoptr(GError) error = NULL;
	g_assert_true(beresta_library_pin_note(t->library, plan, TRUE, &error));
	for (int i = 0; i < 450; i++) {
		g_autofree char *text = g_strdup_printf("# Z %03d\nbody", i);
		g_free(make_note(t, NULL, text));
	}
	Heard heard			  = {0};
	BerestaNoteList *list = list_new(t, &heard);
	GtkWidget *window	  = gtk_window_new();
	gtk_window_set_default_size(GTK_WINDOW(window), 400, 700);
	gtk_window_set_child(GTK_WINDOW(window), GTK_WIDGET(list));
	gtk_window_present(GTK_WINDOW(window));
	test_spin(300);

	// only the pages of the rows the view keeps (GtkListView binds up to 200 around the visible ones)
	BerestaNotePages *pages = BERESTA_NOTE_PAGES(beresta_note_list_get_model(list));
	g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(pages)), ==, 452);
	g_assert_cmpuint(beresta_note_pages_get_n_read(pages), ==, 300);
	g_autofree char *first = describe_row(window, 0);
	g_assert_nonnull(first);
	g_assert_true(g_str_has_prefix(first, "📌Plan|1/2|"));
	g_assert_true(g_str_has_suffix(first, "<span alpha=\"55%\">a b</span>|Work"));
	gint at = beresta_note_pages_locate(pages, beresta_note_pages_peek(pages, 1), -1);
	g_assert_cmpint(at, ==, 1);
	g_autoptr(BerestaNote) untitled = beresta_library_note(t->library, empty);
	at								= beresta_note_pages_locate(pages, untitled, -1);
	g_assert_cmpint(at, >, 0);
	beresta_note_list_select(list, empty);
	test_spin(100);
	g_autofree char *second = describe_row(window, (guint)at);
	g_assert_true(g_str_has_prefix(second, "New Note||"));
	g_assert_true(g_str_has_suffix(second, "<span alpha=\"55%\">No additional text</span>|Notes"));

	// a folder's own list: no third line
	show_source(list, BERESTA_SOURCE_FOLDER, work);
	test_spin(100);
	g_autofree char *in_folder = describe_row(window, 0);
	g_assert_true(g_str_has_suffix(in_folder, "a b</span>|"));

	// a search: the matches bold
	beresta_note_list_search(list, "body");
	test_spin(100);
	g_autofree char *found = describe_row(window, 0);
	g_assert_nonnull(strstr(found, "<b>body</b>"));

	// the trash: the days left
	g_assert_true(beresta_library_trash_note(t->library, empty, &error));
	show_source(list, BERESTA_SOURCE_TRASH, NULL);
	test_spin(100);
	g_autofree char *trashed = describe_row(window, 0);
	g_assert_true(g_str_has_suffix(trashed, "|30 days left"));

	// a change keeps the row and the selection
	show_source(list, BERESTA_SOURCE_ALL, NULL);
	test_spin(100);
	beresta_note_list_select(list, plan);
	beresta_note_list_focus(list);
	GtkWidget *plan_row	 = row_at(window, 0);
	GtkWidget *plan_item = gtk_widget_get_parent(plan_row);
	set_text(t, plan, "# Plan\n- [x] a\n- [x] b");
	test_spin(200);
	g_autofree char *done = describe_row(window, 0);
	g_assert_true(g_str_has_prefix(done, "📌Plan|2/2|"));
	// the very row: the view was told of no change of its items (typing must not rebuild rows)
	g_assert_true(row_at(window, 0) == plan_row);
	g_assert_true(gtk_widget_get_parent(plan_row) == plan_item);
	g_assert_cmpstr(beresta_note_list_get_primary(list), ==, plan);
	g_assert_true(gtk_selection_model_is_selected(beresta_note_list_get_selection(list), 0));
	g_assert_cmpuint(beresta_note_pages_get_n_read(pages), ==, 300);

	gtk_window_destroy(GTK_WINDOW(window));
	list_free(list, &heard);
	test_lib_free(t);
}

static gboolean has_thumbnail(gpointer window) {
	g_autofree char *row = describe_row(window, 0);
	return row && g_str_has_suffix(row, "|thumb");
}

static void test_list_thumbnail(void) {
	TestLib *t			= test_lib_new();
	g_autofree char *id = make_note(t, NULL, "# Photo\n");
	// attached without a thumbnail of its own: the list reads the image itself, off the main loop
	g_autoptr(GdkPixbuf) pixbuf = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, 64, 48);
	gdk_pixbuf_fill(pixbuf, 0xff0000ff);
	g_autofree char *file = g_build_filename(t->dir, "photo.png", NULL);
	g_assert_true(gdk_pixbuf_save(pixbuf, file, "png", NULL, NULL));
	brs_editor_t *ed = NULL;
	g_assert_cmpint(brs_editor_open(beresta_library_get_handle(t->library), id, BRS_UNIT_CODEPOINT, &ed), ==, BRS_OK);
	g_assert_cmpint(brs_editor_attach(ed, brs_editor_length(ed), file, "photo.png", "image/png", NULL, 0, 64, 48), ==, BRS_OK);
	brs_editor_close(ed);

	Heard heard			  = {0};
	BerestaNoteList *list = list_new(t, &heard);
	GtkWidget *window	  = gtk_window_new();
	gtk_window_set_default_size(GTK_WINDOW(window), 400, 700);
	gtk_window_set_child(GTK_WINDOW(window), GTK_WIDGET(list));
	gtk_window_present(GTK_WINDOW(window));
	g_assert_true(test_wait_until(has_thumbnail, window, 5000));

	// a list that goes while a thumbnail is being read is left alone by it
	g_autofree char *other = make_note(t, NULL, "# Second\n");
	g_assert_cmpint(brs_editor_open(beresta_library_get_handle(t->library), other, BRS_UNIT_CODEPOINT, &ed), ==, BRS_OK);
	g_assert_cmpint(brs_editor_attach(ed, brs_editor_length(ed), file, "photo.png", "image/png", NULL, 0, 64, 48), ==, BRS_OK);
	brs_editor_close(ed);
	test_spin(5); // the list hears of the note and asks for its thumbnail
	gtk_window_destroy(GTK_WINDOW(window));
	list_free(list, &heard);
	test_spin(300);
	test_lib_free(t);
}


int main(int argc, char **argv) {
	test_init(&argc, &argv);
	g_test_add_func("/notelist/dates", test_dates);
	g_test_add_func("/notelist/days-left", test_days_left);
	g_test_add_func("/notelist/snippet-markup", test_snippet_markup);
	g_test_add_func("/notelist/file-names", test_file_names);
	g_test_add_func("/notelist/unique-names", test_unique_names);
	g_test_add_func("/notelist/decode", test_decode);
	g_test_add_func("/notelist/pages", test_pages);
	g_test_add_func("/notelist/pages-tags-trash", test_pages_tags_and_trash);
	g_test_add_func("/notelist/sources", test_list_sources);
	g_test_add_func("/notelist/new-note", test_list_new_note);
	g_test_add_func("/notelist/selection-rules", test_list_selection_rules);
	g_test_add_func("/notelist/several", test_list_several);
	g_test_add_func("/notelist/search", test_list_search);
	g_test_add_func("/notelist/search-typed", test_list_search_typed);
	g_test_add_func("/notelist/read-failure", test_list_read_failure);
	g_test_add_func("/notelist/order", test_list_order);
	g_test_add_func("/notelist/copy", test_list_copy);
	g_test_add_func("/notelist/import-export", test_list_import_export);
	g_test_add_func("/notelist/rows", test_list_rows);
	g_test_add_func("/notelist/thumbnail", test_list_thumbnail);
	return g_test_run();
}
