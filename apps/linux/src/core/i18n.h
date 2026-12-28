#ifndef BERESTA_CORE_I18N_H
#define BERESTA_CORE_I18N_H

/* =========================================================
 * translations: gettext, domain "beresta" (docs/ui.md §8.1)
 *
 * Every string a user sees is C_("<Table>", "English text"): the table is the part of the app
 * (Sidebar, NoteList, Editor, Attachments, Sync, Window, Menu, Core, App), the same as the
 * macOS app's NSLocalizedStringFromTable, so po/strings2po.py takes the Ukrainian text from
 * apps/macos/Beresta/Resources/uk.lproj/<Table>.strings (Core: from apps/apple/Resources). A
 * plural is NPC_("<Table>", "%lu note", "%lu notes", n) with the English forms of
 * <Table>.stringsdict. Strings only Linux has go to apps/linux/po/uk/<Table>.strings. No bare
 * _(): every string has a table.
 * ========================================================= */

#include <glib/gi18n.h>

// the plural of a string with a context (gettext has no such call in glibc)
#define NPC_(ctx, one, other, n) beresta_npgettext(ctx "\004" one, one, other, (unsigned long)(n))

const char *beresta_npgettext(const char *ctx_one, const char *one, const char *other, unsigned long n);

// binds the domain: BERESTA_LOCALEDIR from the environment, the build tree when run from it,
// else the installed one
void beresta_i18n_init(void);

#endif // BERESTA_CORE_I18N_H
