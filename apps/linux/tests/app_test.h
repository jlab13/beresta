#ifndef BERESTA_TESTS_APP_TEST_H
#define BERESTA_TESTS_APP_TEST_H

/* =========================================================
 * helpers of the app's tests (GTest, run by ctest on a display of their own (tests/headless.sh) with GSETTINGS_BACKEND=memory):
 * a fresh library in a temporary directory, the main loop spun until something holds
 * ========================================================= */

#include <adwaita.h>
#include <glib/gstdio.h>
#include <string.h>
#ifdef BERESTA_HAVE_SPELLING
#include <libspelling.h>
#endif

#include "core/i18n.h"
#include "core/keyring.h"
#include "core/library.h"

typedef struct {
	char *dir;
	BerestaLibrary *library;
} TestLib;

// a warning a test provokes on purpose (a state GTK is pushed into to see the app recover):
// counted instead of fatal (g_test_expect_message misses GTK's structured log)
static const char *test_expected_warning;
static int test_expected_warnings;

// libadwaita 1.7 measures a wrapping AdwAlertDialog heading too narrow and warns ("Trying to
// measure GtkLabel ... for width of 324, but it needs at least 358"); GTest makes warnings fatal
static inline GLogWriterOutput test_log_writer(GLogLevelFlags level, const GLogField *fields, gsize n, gpointer data) {
	for (gsize i = 0; i < n; i++) {
		if (strcmp(fields[i].key, "MESSAGE") != 0 || fields[i].length >= 0)
			continue;
		if (strstr(fields[i].value, "Trying to measure GtkLabel"))
			return G_LOG_WRITER_HANDLED;
		if (test_expected_warning && strstr(fields[i].value, test_expected_warning)) {
			test_expected_warnings++;
			return G_LOG_WRITER_HANDLED;
		}
	}
	return g_log_writer_default(level, fields, n, data);
}

// GTest and GTK; call first in main()
static inline void test_init(int *argc, char ***argv) {
	g_log_set_writer_func(test_log_writer, NULL, NULL);
#ifdef BERESTA_HAVE_SPELLING
	// the spelling checker looks for its dictionaries once, when first asked: asked here, before
	// GTest makes warnings fatal. A backend installed without its library (libenchant's aspell
	// plugin on Arch) warns of that, which is the machine's business, not a test's
	spelling_init();
	g_object_unref(spelling_provider_list_languages(spelling_provider_get_default()));
#endif
	g_test_init(argc, argv, NULL);
	beresta_i18n_init();
	gtk_init();
	adw_init();
	// no animations: on a display that draws frames (a compositor; Xvfb alone does not) a toast
	// or a page would still be on its way out when the test looks at what replaced it
	g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
}

static inline TestLib *test_lib_new(void) {
	TestLib *t				= g_new0(TestLib, 1);
	g_autoptr(GError) error = NULL;
	t->dir					= g_dir_make_tmp("beresta-test-XXXXXX", &error);
	g_assert_no_error(error);
	g_autofree char *key_file = g_build_filename(t->dir, "key", NULL);
	beresta_keyring_set_key_file(key_file);
	uint8_t key[BRS_KEY_LEN];
	brs_key_generate(key);
	g_assert_true(beresta_keyring_save_key(key, &error));
	g_autofree char *path = g_build_filename(t->dir, "library.db", NULL);
	t->library			  = beresta_library_open(path, key, &error);
	g_assert_no_error(error);
	return t;
}

static inline void test_rm_rf(const char *path) {
	GDir *dir = g_dir_open(path, 0, NULL);
	if (dir) {
		const char *name;
		while ((name = g_dir_read_name(dir))) {
			g_autofree char *child = g_build_filename(path, name, NULL);
			test_rm_rf(child);
		}
		g_dir_close(dir);
	}
	g_remove(path);
}

static inline void test_lib_free(TestLib *t) {
	beresta_library_close(t->library);
	g_object_unref(t->library);
	test_rm_rf(t->dir);
	g_free(t->dir);
	g_free(t);
}

// runs the main loop for about ms milliseconds
static inline void test_spin(int ms) {
	gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
	while (g_get_monotonic_time() < end)
		g_main_context_iteration(NULL, FALSE);
}

// runs the main loop until cond(data) holds (TRUE) or timeout_ms passes (FALSE)
static inline gboolean test_wait_until(gboolean (*cond)(gpointer), gpointer data, int timeout_ms) {
	gint64 end = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
	while (!cond(data)) {
		if (g_get_monotonic_time() > end)
			return FALSE;
		g_main_context_iteration(NULL, FALSE);
	}
	return TRUE;
}

#endif // BERESTA_TESTS_APP_TEST_H
