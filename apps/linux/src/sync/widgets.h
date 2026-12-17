#ifndef BERESTA_SYNC_WIDGETS_H
#define BERESTA_SYNC_WIDGETS_H

/* =========================================================
 * the pieces that the windows of sync/ share: labels, notes with an icon, the recovery key with
 * its buttons, the form of a storage (docs/ui.md §2.5, §2.6)
 * ========================================================= */

#include <adwaita.h>

#include "sync/storage.h"

G_BEGIN_DECLS

// the width of the text in the sync windows (docs/ui.md §2.6)
#define BERESTA_SYNC_TEXT_WIDTH 440

// our styles (once per display)
void beresta_sync_style_init(void);


/* ==== labels ==== */

// wraps; dim: the grey of explanations (and smaller)
GtkWidget *beresta_sync_label(const char *text, gboolean dim);
// an icon and a wrapping text beside it (warnings, notes); warning: the icon in the warning colour
GtkWidget *beresta_sync_note(const char *icon, gboolean warning, const char *text);
// a button that copies text (the button keeps a copy, wiped when it goes) and says "Copied" for a while
GtkWidget *beresta_sync_copy_button(const char *text);
// a pill button of the given width
GtkWidget *beresta_sync_pill(const char *label, gboolean suggested, int width);


/* ==== the recovery key ==== */

// the key in a monospaced, selectable box, with Copy and Save to File…
GtkWidget *beresta_recovery_key_view_new(const char *recovery_key);


/* ==== the form of a storage ==== */

#define BERESTA_TYPE_STORAGE_FORM (beresta_storage_form_get_type())
G_DECLARE_FINAL_TYPE(BerestaStorageForm, beresta_storage_form, BERESTA, STORAGE_FORM, AdwPreferencesGroup)

// none_title: the item for no storage ("Off", "Not Now: This Computer Only"). Signals: changed (a
// field or the kind), activate (Return in a field)
GtkWidget *beresta_storage_form_new(const char *none_title);
// fills the fields
void beresta_storage_form_set_settings(BerestaStorageForm *self, const BerestaStorageSettings *settings);
// the fields as settings (the secrets as loaded kept for saving)
BerestaStorageSettings *beresta_storage_form_get_settings(BerestaStorageForm *self);
// the kind can not be changed (it came with a pairing text)
void beresta_storage_form_set_kind_locked(BerestaStorageForm *self, gboolean locked);
// the first empty field of the kind, or the credentials (after BRS_ERR_AUTH)
void beresta_storage_form_focus_first_empty(BerestaStorageForm *self);
void beresta_storage_form_focus_credentials(BerestaStorageForm *self);

G_END_DECLS

#endif // BERESTA_SYNC_WIDGETS_H
