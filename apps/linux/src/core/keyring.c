#include "core/keyring.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <libsecret/secret.h>
#include <string.h>

static char *key_file;

static const SecretSchema *schema(void) {
	static const SecretSchema s = {
			.name		= "net.jlab13.beresta",
			.flags		= SECRET_SCHEMA_NONE,
			.attributes = {{"account", SECRET_SCHEMA_ATTRIBUTE_STRING}, {NULL, 0}},
	};
	return &s;
}

void beresta_keyring_set_key_file(const char *path) {
	g_free(key_file);
	key_file = path ? g_canonicalize_filename(path, NULL) : NULL;
}

const char *beresta_keyring_get_key_file(void) { return key_file; }


/* ==== the key file and its secrets file ==== */

static gboolean write_private(const char *path, const void *data, gsize len, GError **error) {
	if (!g_file_set_contents_full(path, data, (gssize)len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, error))
		return FALSE;
	return TRUE;
}

static char *secrets_path(void) { return g_strconcat(key_file, ".secrets", NULL); }

static GKeyFile *secrets_load(void) {
	GKeyFile *kf		  = g_key_file_new();
	g_autofree char *path = secrets_path();
	g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL);
	return kf;
}


/* ==== the key ==== */

gboolean beresta_keyring_load_key(uint8_t key[BRS_KEY_LEN], GError **error) {
	if (key_file) {
		g_autofree char *data = NULL;
		gsize len			  = 0;
		g_autoptr(GError) err = NULL;
		if (!g_file_get_contents(key_file, &data, &len, &err)) {
			if (g_error_matches(err, G_FILE_ERROR, G_FILE_ERROR_NOENT))
				return FALSE;
			g_propagate_error(error, g_steal_pointer(&err));
			return FALSE;
		}
		// the recovery key text (as the CLI's <library>.key), or the 32 bytes the macOS app writes
		gboolean ok = len == BRS_KEY_LEN ? (memcpy(key, data, BRS_KEY_LEN), TRUE) : brs_key_from_recovery(data, key) == BRS_OK;
		explicit_bzero(data, len);
		if (!ok)
			g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "%s: not a Beresta key", key_file);
		return ok;
	}
	g_autoptr(GError) err = NULL;
	char *hex			  = secret_password_lookup_sync(schema(), NULL, &err, "account", "master-key", NULL);
	if (err) {
		g_propagate_error(error, g_steal_pointer(&err));
		return FALSE;
	}
	if (!hex)
		return FALSE;
	gboolean ok = strlen(hex) == 2 * BRS_KEY_LEN;
	for (int i = 0; ok && i < BRS_KEY_LEN; i++) {
		int hi = g_ascii_xdigit_value(hex[2 * i]), lo = g_ascii_xdigit_value(hex[2 * i + 1]);
		ok	   = hi >= 0 && lo >= 0;
		key[i] = (uint8_t)(hi << 4 | lo);
	}
	secret_password_free(hex);
	if (!ok)
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "the keyring's Beresta key is damaged");
	return ok;
}

gboolean beresta_keyring_save_key(const uint8_t key[BRS_KEY_LEN], GError **error) {
	if (key_file) {
		char text[BRS_RECOVERY_LEN + 2];
		brs_key_to_recovery(key, text, sizeof text);
		strcat(text, "\n");
		gboolean ok = write_private(key_file, text, strlen(text), error);
		explicit_bzero(text, sizeof text);
		return ok;
	}
	char hex[2 * BRS_KEY_LEN + 1];
	for (int i = 0; i < BRS_KEY_LEN; i++)
		g_snprintf(hex + 2 * i, 3, "%02x", key[i]);
	gboolean ok = secret_password_store_sync(schema(), SECRET_COLLECTION_DEFAULT, "Beresta master-key", hex, NULL, error, "account",
			"master-key", NULL);
	explicit_bzero(hex, sizeof hex);
	return ok;
}

gboolean beresta_keyring_delete_key(GError **error) {
	if (key_file) {
		if (g_unlink(key_file) != 0 && errno != ENOENT) {
			g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "%s: %s", key_file, g_strerror(errno));
			return FALSE;
		}
		return TRUE;
	}
	g_autoptr(GError) err = NULL;
	secret_password_clear_sync(schema(), NULL, &err, "account", "master-key", NULL);
	if (err) {
		g_propagate_error(error, g_steal_pointer(&err));
		return FALSE;
	}
	return TRUE;
}


/* ==== other secrets ==== */

char *beresta_keyring_get_secret(const char *account) {
	if (key_file) {
		g_autoptr(GKeyFile) kf = secrets_load();
		return g_key_file_get_string(kf, "secrets", account, NULL);
	}
	char *s	  = secret_password_lookup_sync(schema(), NULL, NULL, "account", account, NULL);
	char *out = g_strdup(s);
	secret_password_free(s);
	return out;
}

gboolean beresta_keyring_set_secret(const char *account, const char *secret, GError **error) {
	if (key_file) {
		g_autoptr(GKeyFile) kf = secrets_load();
		if (secret && *secret)
			g_key_file_set_string(kf, "secrets", account, secret);
		else
			g_key_file_remove_key(kf, "secrets", account, NULL);
		gsize len			  = 0;
		g_autofree char *data = g_key_file_to_data(kf, &len, NULL);
		g_autofree char *path = secrets_path();
		return write_private(path, data, len, error);
	}
	if (!secret || !*secret) {
		g_autoptr(GError) err = NULL;
		secret_password_clear_sync(schema(), NULL, &err, "account", account, NULL);
		if (err) {
			g_propagate_error(error, g_steal_pointer(&err));
			return FALSE;
		}
		return TRUE;
	}
	g_autofree char *label = g_strconcat("Beresta ", account, NULL);
	return secret_password_store_sync(schema(), SECRET_COLLECTION_DEFAULT, label, secret, NULL, error, "account", account, NULL);
}
