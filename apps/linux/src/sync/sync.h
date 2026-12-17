#ifndef BERESTA_SYNC_SYNC_H
#define BERESTA_SYNC_SYNC_H

/* =========================================================
 * BerestaSync: sync of the library with its storage (docs/api.md §10, §11; docs/ui.md §2.6, §2.7)
 *
 * Rounds on a worker thread (brs_lib_sync_start), their schedule (2 s after an edit, 45 s while a
 * window is active, 5 min otherwise, retries 5 s ... 5 min), the relay listener, the settings in
 * GSettings (net.jlab13.beresta.sync under the library's namespace) and the secrets in the
 * keyring. The windows: Preferences, the recovery key, Add Another Device.
 *
 * Properties: can-sync-now (sync is on and no round runs), status (enum BerestaSyncState),
 * message (the status text of the sidebar).
 * ========================================================= */

#include <adwaita.h>

#include "core/library.h"

G_BEGIN_DECLS

#define BERESTA_TYPE_SYNC (beresta_sync_get_type())
G_DECLARE_FINAL_TYPE(BerestaSync, beresta_sync, BERESTA, SYNC, GObject)

BerestaSync *beresta_sync_new(BerestaLibrary *library);
// stops the round and the listener (before the library closes)
void beresta_sync_shutdown(BerestaSync *self);
// "Sync Now" (Ctrl+R)
void beresta_sync_now(BerestaSync *self);
gboolean beresta_sync_get_can_sync_now(BerestaSync *self);
// the sidebar's status button (docs/ui.md §2.7): opens Preferences
GtkWidget *beresta_sync_status_new(BerestaSync *self);
// the windows (each opening replaces the previous one of its kind)
void beresta_sync_present_preferences(BerestaSync *self, GtkWidget *parent);
void beresta_sync_present_recovery_key(BerestaSync *self, GtkWidget *parent);
void beresta_sync_present_add_device(BerestaSync *self, GtkWidget *parent);


/* ==== the first run (docs/ui.md §2.5) ==== */

// the user made a new library or joined one: the key is saved (and the sync settings); the app
// opens the library and, when joining, runs a first round with BRS_SYNC_ALL. Cancelled
// (the window closed): key NULL, the app quits
typedef void (*BerestaOnboardingDone)(const uint8_t *key, gboolean joined, gpointer data);
void beresta_onboarding_present(GtkApplication *app, BerestaOnboardingDone done, gpointer data);

G_END_DECLS

#endif // BERESTA_SYNC_SYNC_H
