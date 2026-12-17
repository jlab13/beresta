#ifndef BERESTA_APP_APPLICATION_H
#define BERESTA_APP_APPLICATION_H

/* =========================================================
 * BerestaApplication: the app (docs/design.md §14)
 *
 * Opens the library with the key from the keyring (or shows the first run when there is none),
 * owns sync and the windows, sets the keys of the actions (docs/ui.md §6.2) and the app.*
 * actions. Options: --library <path> (another database: development, tests) and --key-file
 * <path> (its key in a file, the secrets beside it: never the user's keyring); either makes the
 * process non-unique, so it does not hand over to a running Beresta.
 * ========================================================= */

#include <adwaita.h>

#include "core/library.h"
#include "sync/sync.h"

G_BEGIN_DECLS

#define BERESTA_TYPE_APPLICATION (beresta_application_get_type())
G_DECLARE_FINAL_TYPE(BerestaApplication, beresta_application, BERESTA, APPLICATION, AdwApplication)

// argv is looked at (not changed) for the options that make it non-unique
BerestaApplication *beresta_application_new(int argc, char **argv);
// NULL until the library is open
BerestaLibrary *beresta_application_get_library(BerestaApplication *self);
BerestaSync *beresta_application_get_sync(BerestaApplication *self);
GtkWindow *beresta_application_get_main_window(BerestaApplication *self);

G_END_DECLS

#endif // BERESTA_APP_APPLICATION_H
