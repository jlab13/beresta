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
 * Signals: changed: the state, the error, the date of the last round or the settings changed
 * ========================================================= */

#include <adwaita.h>

#include "core/library.h"
#include "sync/storage.h"

G_BEGIN_DECLS

typedef enum {
	BERESTA_SYNC_OFF,	  // no storage set up
	BERESTA_SYNC_IDLE,	  // the last round went well (or none ran yet)
	BERESTA_SYNC_RUNNING, // a round is running
	BERESTA_SYNC_FAILED,  // the last round failed: beresta_sync_get_error()
} BerestaSyncState;

#define BERESTA_TYPE_SYNC_STATE (beresta_sync_state_get_type())
GType beresta_sync_state_get_type(void);

// the pauses of the schedule, in ms (tests make them short)
typedef struct {
	guint edit;		   // a round this long after the last edit (2 s)
	guint active;	   // polling while a window of the app is active (45 s)
	guint background;  // polling otherwise (5 min)
	guint first_retry; // the first retry after a passing failure (5 s), doubling
	guint max_retry;   // up to this (5 min)
} BerestaSyncSchedule;

#define BERESTA_TYPE_SYNC (beresta_sync_get_type())
G_DECLARE_FINAL_TYPE(BerestaSync, beresta_sync, BERESTA, SYNC, GObject)

// starts at once with the settings of the library (beresta_storage_gsettings): a round if a
// storage is set up
BerestaSync *beresta_sync_new(BerestaLibrary *library);
// tests: settings of their own (two libraries in one process), schedule NULL for the default
BerestaSync *beresta_sync_new_full(BerestaLibrary *library, GSettings *settings, const BerestaSyncSchedule *schedule);
// stops the round and the listener (before the library closes)
void beresta_sync_shutdown(BerestaSync *self);
// "Sync Now" (Ctrl+R); also after an error that waits for the user
void beresta_sync_now(BerestaSync *self);
// tests: as the relay's poke of another device's write (a round that only pulls)
void beresta_sync_poked(BerestaSync *self);
gboolean beresta_sync_get_can_sync_now(BerestaSync *self);
BerestaSyncState beresta_sync_get_status(BerestaSync *self);
// the error of the last round (domain BERESTA_ERROR, code a brs_err_t, a message about sync for
// the user); NULL unless the status is BERESTA_SYNC_FAILED
const GError *beresta_sync_get_error(BerestaSync *self);
// when a round last went well (ms since 1970), 0 if never
gint64 beresta_sync_get_last_sync(BerestaSync *self);
// the sidebar's text as of now (docs/ui.md §2.7)
char *beresta_sync_get_message(BerestaSync *self);
// the settings in use (a copy, the secrets with it)
BerestaStorageSettings *beresta_sync_get_settings(BerestaSync *self);
// saves new settings and starts over with them: a round at once. FALSE if they do not make a
// storage (the message of the form's problem, or of BRS_ERR_INVALID) or the keyring refused
gboolean beresta_sync_apply_settings(BerestaSync *self, BerestaStorageSettings *settings, GError **error);
// rounds finished since start (tests wait for them)
guint beresta_sync_get_round_count(BerestaSync *self);
BerestaLibrary *beresta_sync_get_library(BerestaSync *self);

// the sidebar's status button (docs/ui.md §2.7): opens Preferences
GtkWidget *beresta_sync_status_new(BerestaSync *self);
// the windows (each opening replaces the previous one of its kind)
void beresta_sync_present_preferences(BerestaSync *self, GtkWidget *parent);
void beresta_sync_present_recovery_key(BerestaSync *self, GtkWidget *parent);
void beresta_sync_present_add_device(BerestaSync *self, GtkWidget *parent);


/* ==== the first run (docs/ui.md §2.5) ==== */

// the user made a new library or joined one (the sync settings are saved): the app opens the
// library with the key, keeps the key and, when joining, runs a first round with BRS_SYNC_ALL.
// FALSE with an error if it cannot: the window says so and stays for another try. Cancelled (the
// window closed): key NULL, the app quits
typedef gboolean (*BerestaOnboardingDone)(const uint8_t *key, gboolean joined, GError **error, gpointer data);
void beresta_onboarding_present(GtkApplication *app, BerestaOnboardingDone done, gpointer data);

G_END_DECLS

#endif // BERESTA_SYNC_SYNC_H
