#ifndef BERESTA_CORE_KEYRING_H
#define BERESTA_CORE_KEYRING_H

/* =========================================================
 * the master key and the storage's credentials
 *
 * In the user's keyring (libsecret, the Secret Service of GNOME Keyring or KWallet): items of
 * the schema "net.jlab13.beresta" with the attribute "account" ("master-key", or the account
 * names sync gives its secrets). The key is kept as 64 hex characters.
 *
 * Development and tests: `--key-file <path>` keeps the key in that file (0600: the recovery key
 * text, as the CLI's `<library>.key`, so a library the CLI made opens in the app) and
 * every other secret in "<path>.secrets" (a key file, 0600), so a test library never touches
 * the real keyring and runs where there is none (Xvfb, a container).
 *
 * The calls block on D-Bus (the keyring may ask the user to unlock it): they are made at start,
 * before a window is shown, and when the user saves the sync settings.
 * ========================================================= */

#include <glib.h>

#include <beresta/beresta.h>

// set once at start (NULL: the keyring)
void beresta_keyring_set_key_file(const char *path);
const char *beresta_keyring_get_key_file(void);

// TRUE and *key if a key is stored; FALSE with *error NULL if none, FALSE with *error on failure
gboolean beresta_keyring_load_key(uint8_t key[BRS_KEY_LEN], GError **error);
gboolean beresta_keyring_save_key(const uint8_t key[BRS_KEY_LEN], GError **error);
gboolean beresta_keyring_delete_key(GError **error);

// a secret by account name; NULL if none (g_free it)
char *beresta_keyring_get_secret(const char *account);
// secret NULL or "": deletes it
gboolean beresta_keyring_set_secret(const char *account, const char *secret, GError **error);

#endif // BERESTA_CORE_KEYRING_H
