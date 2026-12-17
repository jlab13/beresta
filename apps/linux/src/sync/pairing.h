#ifndef BERESTA_SYNC_PAIRING_H
#define BERESTA_SYNC_PAIRING_H

/* =========================================================
 * the key for people: the recovery key text, the pairing text (key + storage URI) and its QR
 * code, both ways (docs/api.md §4–§5). QR codes are made with libqrencode and read from pictures
 * with zbar (BERESTA_HAVE_ZBAR: optional, docs/ui.md §11 item 12)
 * ========================================================= */

#include <gtk/gtk.h>

#include <beresta/beresta.h>

G_BEGIN_DECLS

// "XXXXX-XXXXX-...": BRS_RECOVERY_LEN characters
char *beresta_pairing_recovery_key(const uint8_t key[BRS_KEY_LEN]);
// the same in two lines of groups (the first half ends with its dash)
char *beresta_pairing_recovery_key_lines(const char *recovery_key);
// "beresta:1:<key>:<uri>"; the URI's credentials are left out by the core anyway (uri NULL: none)
char *beresta_pairing_text(const uint8_t key[BRS_KEY_LEN], const char *uri);
// the key of a pairing text or of a recovery key typed by hand (whichever the text is), and the
// storage URI of a pairing text ("" if it has none; NULL for a recovery key). The error's message
// tells the user what is wrong: a typo, not a Beresta code, a newer app needed
gboolean beresta_pairing_parse(const char *text, uint8_t key[BRS_KEY_LEN], char **uri, GError **error);

// a QR code of text: one pixel a module, black on white, no quiet zone; NULL if too long
GdkTexture *beresta_qr_texture(const char *text);
// the text of the first QR code in a picture (a screenshot, a photo), or NULL (also without zbar)
char *beresta_qr_decode(GdkTexture *picture);
gboolean beresta_qr_can_decode(void);

// shows a QR code sharp at about size pixels: a whole number of device pixels a module, scaled
// without smoothing
#define BERESTA_TYPE_QR_VIEW (beresta_qr_view_get_type())
G_DECLARE_FINAL_TYPE(BerestaQrView, beresta_qr_view, BERESTA, QR_VIEW, GtkWidget)
GtkWidget *beresta_qr_view_new(GdkTexture *code, int size);

G_END_DECLS

#endif // BERESTA_SYNC_PAIRING_H
