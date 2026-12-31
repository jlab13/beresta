/* =========================================================
 * times what the user waits for in the main window: its start, a change of folder, opening a
 * note, a key typed in it, a search. Run by apps/linux/bench.sh (an optimized build, a display
 * of its own, a copy of the library: typing changes it); docs/design.md §14.
 *
 *   beresta-bench                                  a library made for it (300 notes, two long)
 *   beresta-bench --library <db> --key-file <key>  a library of the user's (a copy!)
 *   beresta-bench ... --search <word>              the word typed into the search (default "note")
 *
 * "now" is the time inside the call, "then" the work of the main loop that follows it until it
 * is quiet (layout, drawing, what was put off to an idle). Animations and the blinking of the
 * caret are off: their frames are not work, and would be counted as such. The display draws in
 * software, so the drawing is slower than on a GPU: compare runs with each other, not with a
 * stopwatch.
 * ========================================================= */

#include <adwaita.h>
#include <glib/gstdio.h>
#include <string.h>

#include "core/i18n.h"
#include "core/keyring.h"
#include "core/library.h"
#include "core/settings.h"
#include "editor/editor_view.h"
#include "notelist/note_list.h"
#include "sidebar/sidebar.h"
#include "window/main_window.h"

// the main loop is quiet when it has done nothing for this long
#define QUIET_MS 40
// after typing in a note: its derived data is written a second after the last key (the editor's
// FLUSH_DELAY_MS), which is not the next measurement's work
#define FLUSH_MS 1300
#define KEYS 12
#define FOLDERS 12
#define NOTES 3


/* ==== measuring ==== */

static double now(void) { return (double)g_get_monotonic_time() / 1000.0; }

// runs the main loop until it is quiet; the time it worked
static double settle(void) {
	double last = now(), busy = 0;
	while (now() - last < QUIET_MS) {
		const double start = now();
		if (g_main_context_iteration(NULL, FALSE)) {
			const double took = now() - start;
			if (took > 0.3) {
				busy += took;
				last = now();
			}
		} else
			g_usleep(300);
	}
	return busy;
}

static void wait_ms(int ms) {
	const double end = now() + ms;
	while (now() < end)
		if (!g_main_context_iteration(NULL, FALSE))
			g_usleep(300);
}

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


/* ==== the frames of the start ==== */

typedef struct {
	double start, mark, first_shown, last_end;
	double layout, paint; // of the first frame
	int n;
} Frames;

static void on_before_paint(GdkFrameClock *clock, Frames *f) { f->mark = now(); }

static void on_layout(GdkFrameClock *clock, Frames *f) {
	if (!f->n)
		f->layout += now() - f->mark;
	f->mark = now();
}

static void on_paint(GdkFrameClock *clock, Frames *f) {
	if (!f->n)
		f->paint += now() - f->mark;
	f->mark = now();
}

static void on_after_paint(GdkFrameClock *clock, Frames *f) {
	f->last_end = now() - f->start;
	if (!f->n++)
		f->first_shown = f->last_end;
}


/* ==== a library made for the bench ==== */

static char *long_note(const char *title, gsize chars) {
	GString *s = g_string_new(NULL);
	g_string_append_printf(s, "# %s\n\n", title);
	for (int i = 0; g_utf8_strlen(s->str, -1) < (glong)chars; i++)
		g_string_append_printf(s,
				"## Section %d\n\nSome **bold** text with `code` and a [link](https://example.com/%d), #tag%d.\n\n"
				"- item one\n- [ ] task two\n\n```c\nint x = %d;\n```\n\n| a | b |\n|---|---|\n| %d | 2 |\n\n",
				i, i, i % 7, i, i);
	return g_string_free(s, FALSE);
}

// the directory made for the library, with what is in it
static void remove_all(const char *path) {
	GDir *dir = g_dir_open(path, 0, NULL);
	if (dir) {
		const char *name;
		while ((name = g_dir_read_name(dir))) {
			g_autofree char *child = g_build_filename(path, name, NULL);
			remove_all(child);
		}
		g_dir_close(dir);
	}
	g_remove(path);
}

static BerestaLibrary *make_library(const char *dir, GError **error) {
	g_autofree char *key_file = g_build_filename(dir, "key", NULL);
	g_autofree char *path	  = g_build_filename(dir, "library.db", NULL);
	beresta_keyring_set_key_file(key_file);
	uint8_t key[BRS_KEY_LEN];
	brs_key_generate(key);
	BerestaLibrary *lib = beresta_library_open_and_keep_key(path, key, error);
	if (!lib)
		return NULL;
	char *folders[6] = {NULL};
	for (int i = 1; i < 6; i++) {
		g_autofree char *name = g_strdup_printf("Folder %d", i);
		folders[i]			  = beresta_library_create_folder(lib, name, NULL);
	}
	for (int i = 0; i < 300; i++) {
		g_autofree char *text =
				g_strdup_printf("# Note %03d about things\n\nThe note %d says a few words of its own, enough for a snippet in the "
								"list: %d times %d.\n\n- [%c] a task\n- [ ] another\n\n#tag%d\n",
						i, i, i, i + 1, i % 3 ? ' ' : 'x', i % 9);
		g_autofree char *id = beresta_library_create_note(lib, folders[i % 6], text, NULL);
		if (id && i % 40 == 0)
			beresta_library_pin_note(lib, id, TRUE, NULL);
	}
	g_autofree char *mid  = long_note("A long note", 13000);
	g_autofree char *big  = long_note("A very long note", 60000);
	g_autofree char *id13 = beresta_library_create_note(lib, NULL, mid, NULL);
	g_autofree char *id60 = beresta_library_create_note(lib, NULL, big, NULL);
	for (int i = 1; i < 6; i++)
		g_free(folders[i]);
	return lib;
}


/* ==== what is timed ==== */

static void type_keys(BerestaEditorView *editor, int offset, double *key, double *worst) {
	GtkTextBuffer *buffer = gtk_text_view_get_buffer(beresta_editor_view_get_text_view(editor));
	GtkTextIter it;
	if (offset < 0)
		gtk_text_buffer_get_end_iter(buffer, &it);
	else
		gtk_text_buffer_get_iter_at_offset(buffer, &it, offset);
	gtk_text_buffer_place_cursor(buffer, &it);
	settle();
	double sum = 0;
	*worst	   = 0;
	for (int i = 0; i < KEYS; i++) {
		const double start = now();
		gtk_text_buffer_begin_user_action(buffer);
		gtk_text_buffer_insert_interactive_at_cursor(buffer, "x", 1, TRUE);
		gtk_text_buffer_end_user_action(buffer);
		const double took = now() - start + settle();
		sum += took;
		*worst = MAX(*worst, took);
	}
	*key = sum / KEYS;
}

typedef struct {
	BerestaNote *note;
	glong chars;
} Long;

static int by_length(gconstpointer a, gconstpointer b) { return (int)(((const Long *)b)->chars - ((const Long *)a)->chars); }

int main(int argc, char **argv) {
	const char *library = NULL, *key_file = NULL, *word = "note";
	for (int i = 1; i + 1 < argc; i += 2) {
		if (!strcmp(argv[i], "--library"))
			library = argv[i + 1];
		else if (!strcmp(argv[i], "--key-file"))
			key_file = argv[i + 1];
		else if (!strcmp(argv[i], "--search"))
			word = argv[i + 1];
	}
	if (!library != !key_file) {
		g_printerr("usage: beresta-bench [--library <db> --key-file <key>] [--search <word>]\n");
		return 2;
	}
	beresta_i18n_init();
	gtk_init();
	adw_init();
	g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, "gtk-cursor-blink", FALSE, NULL);
	GtkApplication *app = GTK_APPLICATION(adw_application_new("net.jlab13.beresta.bench", G_APPLICATION_NON_UNIQUE));
	g_application_register(G_APPLICATION(app), NULL, NULL);
	g_settings_set_boolean(beresta_settings(), "show-sidebar", TRUE);

	g_autoptr(GError) error = NULL;
	g_autofree char *made	= NULL;
	BerestaLibrary *lib		= NULL;
	if (library) {
		uint8_t key[BRS_KEY_LEN];
		beresta_keyring_set_key_file(key_file);
		if (beresta_keyring_load_key(key, &error))
			lib = beresta_library_open(library, key, &error);
	} else {
		made = g_dir_make_tmp("beresta-bench-XXXXXX", &error);
		if (made)
			lib = make_library(made, &error);
	}
	if (!lib) {
		g_printerr("beresta-bench: %s\n", error ? error->message : "no library");
		return 1;
	}

	g_print("Beresta bench: %u notes, GTK %u.%u.%u, %s\n", beresta_library_note_count(lib, NULL), gtk_get_major_version(),
			gtk_get_minor_version(), gtk_get_micro_version(), library ? "the library given" : "a library made for it");
#if !defined(__OPTIMIZE__) || defined(__SANITIZE_ADDRESS__)
	g_print("NOT an optimized build (or one with sanitizers): several times slower than the app is. Use apps/linux/bench.sh\n");
#endif

	// the start: the window built and presented, its first frame, the frames after it
	Frames frames = {.start = now()};
	GtkWidget *w  = beresta_main_window_new(app, lib, NULL);
	gtk_widget_realize(w);
	GdkFrameClock *clock = gtk_widget_get_frame_clock(w);
	g_signal_connect(clock, "before-paint", G_CALLBACK(on_before_paint), &frames);
	g_signal_connect(clock, "layout", G_CALLBACK(on_layout), &frames);
	g_signal_connect(clock, "paint", G_CALLBACK(on_paint), &frames);
	g_signal_connect(clock, "after-paint", G_CALLBACK(on_after_paint), &frames);
	gtk_window_present(GTK_WINDOW(w));
	const double built = now() - frames.start;
	settle();
	g_print("\nstart\n");
	g_print("  %-44s %7.0f ms\n", "window built and presented", built);
	g_print("  %-44s %7.0f ms  (layout %.0f, drawing %.0f)\n", "first frame on screen at", frames.first_shown, frames.layout, frames.paint);
	g_print("  %-44s %7.0f ms\n", "quiet (the last frame of the start) at", frames.last_end);

	BerestaSidebar *sidebar	  = BERESTA_SIDEBAR(find_type(w, BERESTA_TYPE_SIDEBAR));
	BerestaNoteList *list	  = BERESTA_NOTE_LIST(find_type(w, BERESTA_TYPE_NOTE_LIST));
	BerestaEditorView *editor = BERESTA_EDITOR_VIEW(find_type(w, BERESTA_TYPE_EDITOR_VIEW));

	// folders: each twice, the second visit told (the first one reads the thumbnails)
	g_autoptr(GPtrArray) sources = beresta_sidebar_get_sources(sidebar);
	g_print("\nfolders %-28s %7s %9s %9s\n", "", "notes", "now, ms", "then, ms");
	for (int round = 0; round < 2; round++)
		for (guint i = 0; i < MIN(sources->len, FOLDERS); i++) {
			const BerestaSource *src = sources->pdata[i];
			const double start		 = now();
			beresta_sidebar_select(sidebar, src);
			const double took = now() - start, then = settle();
			if (round)
				g_print("  %-34.34s %7d %9.1f %9.1f\n", beresta_sidebar_get_title(sidebar, src), beresta_sidebar_get_count(sidebar, src),
						took, then);
		}
	beresta_sidebar_select(sidebar, sources->pdata[0]);
	settle();

	// notes: the longest ones, opened from the list and typed in
	g_autoptr(GPtrArray) notes = beresta_library_notes(lib, NULL, 0, 0);
	g_autoptr(GArray) longest  = g_array_new(FALSE, FALSE, sizeof(Long));
	for (guint i = 0; i < notes->len; i++) {
		BerestaNote *n		  = notes->pdata[i];
		g_autofree char *text = beresta_library_note_text(lib, n->id, NULL);
		Long l				  = {n, text ? g_utf8_strlen(text, -1) : 0};
		g_array_append_val(longest, l);
	}
	g_array_sort(longest, by_length);
	g_print("\nnotes %-30s %7s %9s %9s %14s %14s\n", "", "chars", "open, ms", "then, ms", "key at start", "key at end");
	for (guint i = 0; i < MIN(longest->len, NOTES); i++) {
		const Long *l	   = &g_array_index(longest, Long, i);
		const double start = now();
		beresta_note_list_select(list, l->note->id);
		const double took = now() - start, then = settle();
		beresta_editor_view_focus_text(editor, BERESTA_FOCUS_FROM_LIST);
		settle();
		double at_start, worst_start, at_end, worst_end;
		type_keys(editor, MIN(30, (int)l->chars), &at_start, &worst_start);
		type_keys(editor, -1, &at_end, &worst_end);
		wait_ms(FLUSH_MS);
		g_print("  %-34.34s %7ld %9.1f %9.1f %7.1f (%4.0f) %7.1f (%4.0f)\n", *l->note->title ? l->note->title : "(no title)", l->chars,
				took, then, at_start, worst_start, at_end, worst_end);
	}
	g_print("  a key: the mean of %d, ms, with what follows it; in brackets the slowest\n", KEYS);

	// a search, letter by letter (asked at once: the field itself waits for a pause in the keys)
	g_print("\nsearch %-29s %7s %9s %9s\n", "", "found", "now, ms", "then, ms");
	GListModel *model = beresta_note_list_get_model(list);
	for (gsize len = 1; len <= strlen(word); len++) {
		if ((word[len] & 0xC0) == 0x80)
			continue; // inside a character
		g_autofree char *query = g_strndup(word, len);
		const double start	   = now();
		beresta_note_list_search(list, query);
		const double took = now() - start, then = settle();
		g_print("  %-34.34s %7u %9.1f %9.1f\n", query, g_list_model_get_n_items(model), took, then);
	}
	const double start = now();
	beresta_note_list_search(list, "");
	const double took = now() - start, then = settle();
	g_print("  %-34.34s %7u %9.1f %9.1f\n", "(cleared)", g_list_model_get_n_items(model), took, then);

	gtk_window_destroy(GTK_WINDOW(w));
	settle();
	beresta_library_close(lib);
	g_object_unref(lib);
	if (made)
		remove_all(made);
	return 0;
}
