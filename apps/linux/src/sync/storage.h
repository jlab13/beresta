#ifndef BERESTA_SYNC_STORAGE_H
#define BERESTA_SYNC_STORAGE_H

/* =========================================================
 * the storage that sync uses (docs/ui.md §2.6): its kind and fields, kept in GSettings
 * (net.jlab13.beresta.sync) with the secrets (the S3 secret key, the WebDAV password) in the
 * keyring; turned into the URI of brs_storage_open() and back from the URI of a pairing text
 * ========================================================= */

#include <gio/gio.h>

G_BEGIN_DECLS

#define BERESTA_SYNC_SCHEMA "net.jlab13.beresta.sync"

// the nicks of the schema's enum, in this order
typedef enum {
	BERESTA_STORAGE_NONE,	// sync is off
	BERESTA_STORAGE_FOLDER, // dir:/path (Syncthing, Dropbox, a network drive)
	BERESTA_STORAGE_S3,		// s3://bucket/prefix?endpoint=...&region=...
	BERESTA_STORAGE_WEBDAV, // webdav(s)://host/path
	BERESTA_STORAGE_RELAY,	// relay(s)://host: the Worker, realtime pokes
} BerestaStorageKind;

typedef struct {
	BerestaStorageKind kind;
	char *folder_path;
	// endpoint empty: AWS itself; region empty: the default (us-east-1)
	char *s3_bucket, *s3_prefix, *s3_endpoint, *s3_region, *s3_access_key;
	char *s3_secret_key; // a secret
	// the server's URL as the user knows it (https://...)
	char *webdav_url, *webdav_user;
	char *webdav_password; // a secret
	// the Worker's host ("beresta.me.workers.dev", "http://localhost:8787"); its secret derives
	// from the key
	char *relay_host;
	// WebDAV and the relay over http:// to a host that is not loopback (a trusted network)
	gboolean allow_insecure;
	// the secrets as loaded: unchanged ones are not written again (the keyring may ask)
	char *saved_s3_secret, *saved_webdav_password;
	gboolean secrets_loaded;
} BerestaStorageSettings;

// every string "" (never NULL)
BerestaStorageSettings *beresta_storage_settings_new(void);
BerestaStorageSettings *beresta_storage_settings_copy(const BerestaStorageSettings *s);
void beresta_storage_settings_free(BerestaStorageSettings *s);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(BerestaStorageSettings, beresta_storage_settings_free)
// the same storage and credentials
gboolean beresta_storage_settings_equal(const BerestaStorageSettings *a, const BerestaStorageSettings *b);

// the settings of a library (schema net.jlab13.beresta.sync) at its namespace's path
GSettings *beresta_storage_gsettings(void);
// from GSettings, the secrets from the keyring
BerestaStorageSettings *beresta_storage_settings_load(GSettings *gs);
// the secrets that changed to the keyring first (FALSE and *error if it refused), then the rest
gboolean beresta_storage_settings_save(BerestaStorageSettings *s, GSettings *gs, GError **error);

// what is wrong with the fields, for the user; NULL if they make a storage
const char *beresta_storage_settings_problem(const BerestaStorageSettings *s);
// the URI for brs_storage_open(), credentials percent-encoded in the user part when asked (never
// for the pairing text); NULL if off or the fields are wrong
char *beresta_storage_settings_uri(const BerestaStorageSettings *s, gboolean credentials);
// the fields of a storage URI (a pairing text's); NULL if not one
BerestaStorageSettings *beresta_storage_settings_from_uri(const char *uri);
// S3 and WebDAV: credentials the user types (they never travel in a pairing text)
gboolean beresta_storage_settings_needs_credentials(const BerestaStorageSettings *s);
// "S3 · bucket/prefix": the status line's description of the storage
char *beresta_storage_settings_summary(const BerestaStorageSettings *s);

// everything but the unreserved characters of RFC 3986 percent-encoded
char *beresta_percent_encode(const char *s);

G_END_DECLS

#endif // BERESTA_SYNC_STORAGE_H
