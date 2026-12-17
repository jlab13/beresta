#include <locale.h>

#include <glib.h>

#include "core/i18n.h"


const char *beresta_npgettext(const char *ctx_one, const char *one, const char *other, unsigned long n) {
	const char *tr = ngettext(ctx_one, other, n);
	// untranslated: gettext hands back the key with its context
	if (tr == ctx_one)
		return n == 1 ? one : other;
	return tr;
}

void beresta_i18n_init(void) {
	setlocale(LC_ALL, "");
	const char *dir = g_getenv("BERESTA_LOCALEDIR");
	if (!dir || !*dir) {
		// a run from the build tree: its own catalogue, not an older installed one
		g_autofree char *exe   = g_file_read_link("/proc/self/exe", NULL);
		g_autofree char *build = g_path_get_dirname(BERESTA_BUILD_DATADIR);
		dir					   = exe && g_str_has_prefix(exe, build) ? BERESTA_BUILD_LOCALEDIR : BERESTA_LOCALEDIR;
	}
	bindtextdomain(GETTEXT_PACKAGE, dir);
	bind_textdomain_codeset(GETTEXT_PACKAGE, "UTF-8");
	textdomain(GETTEXT_PACKAGE);
}
