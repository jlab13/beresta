#include <locale.h>

#include <glib.h>

#include "core/i18n.h"

#include "core/settings.h"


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
		dir = beresta_run_from_build_tree() ? BERESTA_BUILD_LOCALEDIR : BERESTA_LOCALEDIR;
	}
	bindtextdomain(GETTEXT_PACKAGE, dir);
	bind_textdomain_codeset(GETTEXT_PACKAGE, "UTF-8");
	textdomain(GETTEXT_PACKAGE);
}
