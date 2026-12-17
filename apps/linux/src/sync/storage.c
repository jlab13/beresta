#include "sync/storage.h"

#include <string.h>

#include "core/i18n.h"
#include "core/keyring.h"
#include "core/settings.h"

// the keyring accounts of the secrets (as the macOS app's Keychain items)
#define S3_SECRET_ACCOUNT "sync-s3-secret-key"
#define WEBDAV_PASSWORD_ACCOUNT "sync-webdav-password"


/* ==== the struct ==== */

BerestaStorageSettings *beresta_storage_settings_new(void) {
	BerestaStorageSettings *s = g_new0(BerestaStorageSettings, 1);
	s->folder_path			  = g_strdup("");
	s->s3_bucket			  = g_strdup("");
	s->s3_prefix			  = g_strdup("");
	s->s3_endpoint			  = g_strdup("");
	s->s3_region			  = g_strdup("");
	s->s3_access_key		  = g_strdup("");
	s->s3_secret_key		  = g_strdup("");
	s->webdav_url			  = g_strdup("");
	s->webdav_user			  = g_strdup("");
	s->webdav_password		  = g_strdup("");
	s->relay_host			  = g_strdup("");
	return s;
}

static void wipe_free(char *secret) {
	if (secret)
		explicit_bzero(secret, strlen(secret));
	g_free(secret);
}

void beresta_storage_settings_free(BerestaStorageSettings *s) {
	if (!s)
		return;
	g_free(s->folder_path);
	g_free(s->s3_bucket);
	g_free(s->s3_prefix);
	g_free(s->s3_endpoint);
	g_free(s->s3_region);
	g_free(s->s3_access_key);
	wipe_free(s->s3_secret_key);
	g_free(s->webdav_url);
	g_free(s->webdav_user);
	wipe_free(s->webdav_password);
	g_free(s->relay_host);
	wipe_free(s->saved_s3_secret);
	wipe_free(s->saved_webdav_password);
	g_free(s);
}

BerestaStorageSettings *beresta_storage_settings_copy(const BerestaStorageSettings *s) {
	BerestaStorageSettings *c = g_new0(BerestaStorageSettings, 1);
	c->kind					  = s->kind;
	c->folder_path			  = g_strdup(s->folder_path);
	c->s3_bucket			  = g_strdup(s->s3_bucket);
	c->s3_prefix			  = g_strdup(s->s3_prefix);
	c->s3_endpoint			  = g_strdup(s->s3_endpoint);
	c->s3_region			  = g_strdup(s->s3_region);
	c->s3_access_key		  = g_strdup(s->s3_access_key);
	c->s3_secret_key		  = g_strdup(s->s3_secret_key);
	c->webdav_url			  = g_strdup(s->webdav_url);
	c->webdav_user			  = g_strdup(s->webdav_user);
	c->webdav_password		  = g_strdup(s->webdav_password);
	c->relay_host			  = g_strdup(s->relay_host);
	c->allow_insecure		  = s->allow_insecure;
	c->saved_s3_secret		  = g_strdup(s->saved_s3_secret);
	c->saved_webdav_password  = g_strdup(s->saved_webdav_password);
	c->secrets_loaded		  = s->secrets_loaded;
	return c;
}

gboolean beresta_storage_settings_equal(const BerestaStorageSettings *a, const BerestaStorageSettings *b) {
	return a->kind == b->kind && a->allow_insecure == b->allow_insecure && g_str_equal(a->folder_path, b->folder_path) &&
		   g_str_equal(a->s3_bucket, b->s3_bucket) && g_str_equal(a->s3_prefix, b->s3_prefix) &&
		   g_str_equal(a->s3_endpoint, b->s3_endpoint) && g_str_equal(a->s3_region, b->s3_region) &&
		   g_str_equal(a->s3_access_key, b->s3_access_key) && g_str_equal(a->s3_secret_key, b->s3_secret_key) &&
		   g_str_equal(a->webdav_url, b->webdav_url) && g_str_equal(a->webdav_user, b->webdav_user) &&
		   g_str_equal(a->webdav_password, b->webdav_password) && g_str_equal(a->relay_host, b->relay_host);
}


/* ==== persistence ==== */

GSettings *beresta_storage_gsettings(void) {
	g_autofree char *path = g_strconcat("/net/jlab13/beresta/sync/", beresta_settings_library_namespace(), NULL);
	return beresta_settings_new(BERESTA_SYNC_SCHEMA, path);
}

static void set_str(char **field, char *value) {
	g_free(*field);
	*field = value ? value : g_strdup("");
}

BerestaStorageSettings *beresta_storage_settings_load(GSettings *gs) {
	BerestaStorageSettings *s = beresta_storage_settings_new();
	s->kind					  = (BerestaStorageKind)g_settings_get_enum(gs, "kind");
	set_str(&s->folder_path, g_settings_get_string(gs, "folder-path"));
	set_str(&s->s3_bucket, g_settings_get_string(gs, "s3-bucket"));
	set_str(&s->s3_prefix, g_settings_get_string(gs, "s3-prefix"));
	set_str(&s->s3_endpoint, g_settings_get_string(gs, "s3-endpoint"));
	set_str(&s->s3_region, g_settings_get_string(gs, "s3-region"));
	set_str(&s->s3_access_key, g_settings_get_string(gs, "s3-access-key"));
	set_str(&s->webdav_url, g_settings_get_string(gs, "webdav-url"));
	set_str(&s->webdav_user, g_settings_get_string(gs, "webdav-user"));
	set_str(&s->relay_host, g_settings_get_string(gs, "relay-host"));
	s->allow_insecure = g_settings_get_boolean(gs, "allow-insecure");
	// the keyring was asked for the key at start anyway: it is open
	s->saved_s3_secret		 = beresta_keyring_get_secret(S3_SECRET_ACCOUNT);
	s->saved_webdav_password = beresta_keyring_get_secret(WEBDAV_PASSWORD_ACCOUNT);
	s->secrets_loaded		 = TRUE;
	set_str(&s->s3_secret_key, g_strdup(s->saved_s3_secret));
	set_str(&s->webdav_password, g_strdup(s->saved_webdav_password));
	return s;
}

// a secret to the keyring unless it is the one loaded (or none, when nothing was loaded: settings
// made from a pairing text do not wipe what the keyring has)
static gboolean save_secret(const char *account, const char *value, char **saved, gboolean loaded, GError **error) {
	if (loaded ? g_strcmp0(value, *saved ? *saved : "") == 0 : !*value)
		return TRUE;
	if (!beresta_keyring_set_secret(account, *value ? value : NULL, error))
		return FALSE;
	wipe_free(*saved);
	*saved = g_strdup(value);
	return TRUE;
}

gboolean beresta_storage_settings_save(BerestaStorageSettings *s, GSettings *gs, GError **error) {
	// the fields of the other kinds stay too (as on macOS): turning sync off and on again keeps them
	if (!save_secret(S3_SECRET_ACCOUNT, s->s3_secret_key, &s->saved_s3_secret, s->secrets_loaded, error) ||
			!save_secret(WEBDAV_PASSWORD_ACCOUNT, s->webdav_password, &s->saved_webdav_password, s->secrets_loaded, error))
		return FALSE;
	s->secrets_loaded = TRUE;
	g_settings_delay(gs);
	g_settings_set_enum(gs, "kind", (int)s->kind);
	g_settings_set_string(gs, "folder-path", s->folder_path);
	g_settings_set_string(gs, "s3-bucket", s->s3_bucket);
	g_settings_set_string(gs, "s3-prefix", s->s3_prefix);
	g_settings_set_string(gs, "s3-endpoint", s->s3_endpoint);
	g_settings_set_string(gs, "s3-region", s->s3_region);
	g_settings_set_string(gs, "s3-access-key", s->s3_access_key);
	g_settings_set_string(gs, "webdav-url", s->webdav_url);
	g_settings_set_string(gs, "webdav-user", s->webdav_user);
	g_settings_set_string(gs, "relay-host", s->relay_host);
	g_settings_set_boolean(gs, "allow-insecure", s->allow_insecure);
	g_settings_apply(gs);
	return TRUE;
}


/* ==== helpers ==== */

static char *trim(const char *s) { return g_strstrip(g_strdup(s ? s : "")); }

char *beresta_percent_encode(const char *s) { return g_uri_escape_string(s ? s : "", NULL, FALSE); }

// a path keeps its slashes; every segment is encoded like the rest
static char *encode_path(const char *path) {
	g_auto(GStrv) parts = g_strsplit(path, "/", -1);
	for (char **p = parts; *p; p++) {
		char *e = beresta_percent_encode(*p);
		g_free(*p);
		*p = e;
	}
	return g_strjoinv("/", parts);
}

// the core sends secrets over plain http only to these (src/transport/http.c)
static gboolean is_loopback(const char *host) {
	g_autofree char *h = g_ascii_strdown(host ? host : "", -1);
	size_t n		   = strlen(h);
	if (n >= 2 && h[0] == '[' && h[n - 1] == ']') {
		memmove(h, h + 1, n - 2);
		h[n - 2] = 0;
	}
	if (g_str_equal(h, "localhost") || g_str_equal(h, "::1"))
		return TRUE;
	g_auto(GStrv) quad = g_strsplit(h, ".", -1);
	if (g_strv_length(quad) != 4 || !g_str_equal(quad[0], "127"))
		return FALSE;
	for (char **q = quad; *q; q++) {
		size_t len = strlen(*q);
		if (!len || len > 3)
			return FALSE;
		for (const char *c = *q; *c; c++)
			if (!g_ascii_isdigit(*c))
				return FALSE;
		if (atoi(*q) > 255)
			return FALSE;
	}
	return TRUE;
}

// an http(s) URL that the user typed, maybe without its scheme, maybe with spaces or letters
// that need escaping; components stay percent-encoded
static GUri *parse_url(const char *typed) {
	g_autofree char *s = trim(typed);
	if (!*s)
		return NULL;
	if (!strstr(s, "://")) {
		char *t = g_strconcat("https://", s, NULL);
		g_free(s);
		s = t;
	}
	GUri *u = g_uri_parse(s, G_URI_FLAGS_ENCODED, NULL);
	if (!u) {
		g_autofree char *escaped = g_uri_escape_string(s, "!#$&'()*+,/:;=?@[]%", FALSE);
		u						 = g_uri_parse(escaped, G_URI_FLAGS_ENCODED, NULL);
	}
	const char *scheme = u ? g_uri_get_scheme(u) : NULL;
	const char *host   = u ? g_uri_get_host(u) : NULL;
	if (!u || !host || !*host || !scheme || (g_ascii_strcasecmp(scheme, "https") != 0 && g_ascii_strcasecmp(scheme, "http") != 0)) {
		g_clear_pointer(&u, g_uri_unref);
		return NULL;
	}
	return u;
}

static gboolean is_https(GUri *u) { return g_ascii_strcasecmp(g_uri_get_scheme(u), "https") == 0; }

// host[:port] as it goes into a URI, IPv6 in brackets
static char *authority(GUri *u) {
	const char *host   = g_uri_get_host(u);
	g_autofree char *h = strchr(host, ':') && host[0] != '[' ? g_strdup_printf("[%s]", host) : g_strdup(host);
	const int port	   = g_uri_get_port(u);
	return port > 0 ? g_strdup_printf("%s:%d", h, port) : g_steal_pointer(&h);
}

static gboolean s3_safe(const char *s) {
	for (const char *c = s; *c; c++)
		if (!g_ascii_isalnum(*c) && !strchr("-._~", *c))
			return FALSE;
	return TRUE;
}

// ~ and ~/... are the home folder
static char *expand_tilde(const char *path) {
	if (g_str_equal(path, "~"))
		return g_strdup(g_get_home_dir());
	if (g_str_has_prefix(path, "~/"))
		return g_build_filename(g_get_home_dir(), path + 2, NULL);
	return g_strdup(path);
}


/* ==== checks ==== */

const char *beresta_storage_settings_problem(const BerestaStorageSettings *s) {
	switch (s->kind) {
	case BERESTA_STORAGE_NONE:
		return NULL;
	case BERESTA_STORAGE_FOLDER: {
		g_autofree char *t	  = trim(s->folder_path);
		g_autofree char *path = expand_tilde(t);
		if (!*path)
			return C_("Sync", "Choose a folder.");
		if (!g_path_is_absolute(path))
			return C_("Sync", "The folder must be a full path, starting with /.");
		return NULL;
	}
	case BERESTA_STORAGE_S3: {
		g_autofree char *bucket = trim(s->s3_bucket), *prefix = trim(s->s3_prefix), *endpoint = trim(s->s3_endpoint),
						*access = trim(s->s3_access_key);
		if (!*bucket)
			return C_("Sync", "Enter the bucket.");
		if (strchr(bucket, '/'))
			return C_("Sync", "The bucket is a name without slashes: put the folder inside it into Prefix.");
		// the core signs the path as it is, so it takes no characters that need escaping
		g_autofree char *flat = g_strdup(prefix);
		g_strdelimit(flat, "/", 'a');
		if (!s3_safe(bucket) || !s3_safe(flat))
			return C_("Sync", "The bucket and the prefix may hold only Latin letters, digits and - _ . ~ (and / in the prefix).");
		if (strstr(prefix, "//"))
			return C_("Sync", "The prefix cannot have two slashes in a row.");
		if (*endpoint) {
			GUri *u = parse_url(endpoint);
			if (!u)
				return C_("Sync", "The endpoint must be an address such as https://<account>.r2.cloudflarestorage.com.");
			g_uri_unref(u);
		}
		if (!*access || !*s->s3_secret_key)
			return C_("Sync", "Enter the access key and the secret key.");
		return NULL;
	}
	case BERESTA_STORAGE_WEBDAV: {
		g_autoptr(GUri) u = parse_url(s->webdav_url);
		if (!u)
			return C_("Sync", "Enter the server's address, such as https://cloud.example.com/remote.php/dav/files/me/Beresta.");
		if (g_uri_get_query(u) || g_uri_get_fragment(u))
			return C_("Sync", "The WebDAV address cannot have a ? or # part.");
		if (!is_https(u) && !is_loopback(g_uri_get_host(u)) && !s->allow_insecure)
			return C_("Sync", "Use https://, or allow an unencrypted connection on a trusted network.");
		return NULL;
	}
	case BERESTA_STORAGE_RELAY: {
		g_autoptr(GUri) u = parse_url(s->relay_host);
		if (!u)
			return C_("Sync", "Enter the address of your relay, such as beresta-relay.me.workers.dev.");
		if (!is_https(u) && !is_loopback(g_uri_get_host(u)) && !s->allow_insecure)
			return C_("Sync", "Use https://, or allow an unencrypted connection on a trusted network.");
		return NULL;
	}
	}
	return NULL;
}

gboolean beresta_storage_settings_needs_credentials(const BerestaStorageSettings *s) {
	return s->kind == BERESTA_STORAGE_S3 || s->kind == BERESTA_STORAGE_WEBDAV;
}

char *beresta_storage_settings_summary(const BerestaStorageSettings *s) {
	switch (s->kind) {
	case BERESTA_STORAGE_NONE:
		break;
	case BERESTA_STORAGE_FOLDER: {
		g_autofree char *t = trim(s->folder_path), *path = expand_tilde(t);
		const char *home = g_get_home_dir();
		const size_t hl	 = strlen(home);
		g_autofree char *shown =
				hl > 1 && g_str_has_prefix(path, home) && path[hl] == '/' ? g_strconcat("~", path + hl, NULL) : g_strdup(path);
		return g_strdup_printf(C_("Sync", "Folder · %s"), shown);
	}
	case BERESTA_STORAGE_S3: {
		g_autofree char *bucket = trim(s->s3_bucket), *prefix = trim(s->s3_prefix);
		g_autofree char *where = *prefix ? g_strdup_printf("%s/%s", bucket, prefix) : g_strdup(bucket);
		return g_strdup_printf(C_("Sync", "S3 · %s"), where);
	}
	case BERESTA_STORAGE_WEBDAV:
	case BERESTA_STORAGE_RELAY: {
		const char *typed  = s->kind == BERESTA_STORAGE_WEBDAV ? s->webdav_url : s->relay_host;
		g_autoptr(GUri) u  = parse_url(typed);
		g_autofree char *t = trim(typed);
		const char *host   = u ? g_uri_get_host(u) : t;
		return g_strdup_printf(s->kind == BERESTA_STORAGE_WEBDAV ? C_("Sync", "WebDAV · %s") : C_("Sync", "Relay · %s"), host);
	}
	}
	return g_strdup(C_("Sync", "Off"));
}


/* ==== URIs ==== */

char *beresta_storage_settings_uri(const BerestaStorageSettings *s, gboolean credentials) {
	if (s->kind == BERESTA_STORAGE_NONE || beresta_storage_settings_problem(s))
		return NULL;
	switch (s->kind) {
	case BERESTA_STORAGE_NONE:
		return NULL;
	case BERESTA_STORAGE_FOLDER: {
		// dir: takes the path as it is (no escapes)
		g_autofree char *t = trim(s->folder_path), *path = expand_tilde(t);
		g_autofree char *canon = g_canonicalize_filename(path, "/");
		return g_strconcat("dir:", canon, NULL);
	}
	case BERESTA_STORAGE_S3: {
		GString *u = g_string_new("s3://");
		if (credentials) {
			g_autofree char *access = trim(s->s3_access_key);
			g_autofree char *a = beresta_percent_encode(access), *k = beresta_percent_encode(s->s3_secret_key);
			g_string_append_printf(u, "%s:%s@", a, k);
			explicit_bzero(k, strlen(k));
		}
		g_autofree char *bucket = trim(s->s3_bucket), *b = beresta_percent_encode(bucket);
		g_string_append(u, b);
		g_autofree char *prefix = trim(s->s3_prefix);
		const char *p			= prefix;
		while (*p == '/')
			p++;
		g_autofree char *pt = g_strdup(p);
		for (size_t n = strlen(pt); n && pt[n - 1] == '/'; n--)
			pt[n - 1] = 0;
		if (*pt) {
			g_autofree char *e = encode_path(pt);
			g_string_append_printf(u, "/%s", e);
		}
		const char *sep			  = "?";
		g_autofree char *endpoint = trim(s->s3_endpoint);
		if (*endpoint) {
			g_autoptr(GUri) c	   = parse_url(endpoint);
			g_autofree char *auth  = authority(c);
			g_autofree char *lower = g_ascii_strdown(g_uri_get_scheme(c), -1);
			g_autofree char *ep	   = g_strconcat(lower, "://", auth, g_uri_get_path(c), NULL);
			for (size_t n = strlen(ep); n && ep[n - 1] == '/'; n--)
				ep[n - 1] = 0;
			g_autofree char *e = beresta_percent_encode(ep);
			g_string_append_printf(u, "%sendpoint=%s", sep, e);
			sep = "&";
		}
		g_autofree char *region = trim(s->s3_region);
		if (*region) {
			g_autofree char *e = beresta_percent_encode(region);
			g_string_append_printf(u, "%sregion=%s", sep, e);
		}
		return g_string_free(u, FALSE);
	}
	case BERESTA_STORAGE_WEBDAV: {
		g_autoptr(GUri) c	  = parse_url(s->webdav_url);
		GString *u			  = g_string_new(is_https(c) ? "webdavs://" : "webdav://");
		g_autofree char *user = trim(s->webdav_user);
		if (credentials && *user) {
			g_autofree char *a = beresta_percent_encode(user), *p = beresta_percent_encode(s->webdav_password);
			g_string_append_printf(u, "%s:%s@", a, p);
			explicit_bzero(p, strlen(p));
		}
		g_autofree char *auth = authority(c);
		g_string_append(u, auth);
		g_string_append(u, g_uri_get_path(c));
		if (!is_https(c) && !is_loopback(g_uri_get_host(c)))
			g_string_append(u, "?insecure=1");
		return g_string_free(u, FALSE);
	}
	case BERESTA_STORAGE_RELAY: {
		// the secret goes to brs_storage_open() apart (brs_lib_relay_secret)
		g_autoptr(GUri) c	  = parse_url(s->relay_host);
		g_autofree char *auth = authority(c);
		return g_strconcat(is_https(c) ? "relays://" : "relay://", auth,
				!is_https(c) && !is_loopback(g_uri_get_host(c)) ? "?insecure=1" : "", NULL);
	}
	}
	return NULL;
}

static char *decoded(const char *s) {
	if (!s)
		return g_strdup("");
	char *d = g_uri_unescape_string(s, NULL);
	return d ? d : g_strdup(s);
}

BerestaStorageSettings *beresta_storage_settings_from_uri(const char *uri) {
	g_autofree char *t					= trim(uri);
	g_autoptr(BerestaStorageSettings) s = beresta_storage_settings_new();
	if (g_str_has_prefix(t, "dir:")) {
		const char *path = t + 4;
		if (g_str_has_prefix(path, "//"))
			path += 2;
		if (!*path)
			return NULL;
		s->kind = BERESTA_STORAGE_FOLDER;
		set_str(&s->folder_path, g_strdup(path));
		return g_steal_pointer(&s);
	}
	g_autoptr(GUri) c = g_uri_parse(t, G_URI_FLAGS_ENCODED | G_URI_FLAGS_HAS_PASSWORD, NULL);
	const char *host  = c ? g_uri_get_host(c) : NULL;
	if (!c || !host || !*host)
		return NULL;
	g_autofree char *scheme		 = g_ascii_strdown(g_uri_get_scheme(c), -1);
	g_autoptr(GHashTable) params = g_uri_get_query(c) ? g_uri_parse_params(g_uri_get_query(c), -1, "&", G_URI_PARAMS_NONE, NULL) : NULL;
	const char *insecure		 = params ? g_hash_table_lookup(params, "insecure") : NULL;
	g_autofree char *auth		 = authority(c);
	if (g_str_equal(scheme, "s3")) {
		s->kind = BERESTA_STORAGE_S3;
		set_str(&s->s3_bucket, decoded(host));
		g_autofree char *prefix = decoded(g_uri_get_path(c));
		set_str(&s->s3_prefix, g_strdup(prefix + strspn(prefix, "/")));
		for (size_t n = strlen(s->s3_prefix); n && s->s3_prefix[n - 1] == '/'; n--)
			s->s3_prefix[n - 1] = 0;
		const char *ep	   = params ? g_hash_table_lookup(params, "endpoint") : NULL,
				   *region = params ? g_hash_table_lookup(params, "region") : NULL;
		set_str(&s->s3_endpoint, g_strdup(ep));
		set_str(&s->s3_region, g_strdup(region));
		set_str(&s->s3_access_key, decoded(g_uri_get_user(c)));
		set_str(&s->s3_secret_key, decoded(g_uri_get_password(c)));
		return g_steal_pointer(&s);
	}
	if (g_str_equal(scheme, "webdav") || g_str_equal(scheme, "webdavs")) {
		s->kind = BERESTA_STORAGE_WEBDAV;
		set_str(&s->webdav_url, g_strconcat(g_str_equal(scheme, "webdavs") ? "https" : "http", "://", auth, g_uri_get_path(c), NULL));
		set_str(&s->webdav_user, decoded(g_uri_get_user(c)));
		set_str(&s->webdav_password, decoded(g_uri_get_password(c)));
		s->allow_insecure = g_strcmp0(insecure, "1") == 0;
		return g_steal_pointer(&s);
	}
	if (g_str_equal(scheme, "relay") || g_str_equal(scheme, "relays")) {
		s->kind = BERESTA_STORAGE_RELAY;
		set_str(&s->relay_host, g_str_equal(scheme, "relays") ? g_strdup(auth) : g_strconcat("http://", auth, NULL));
		s->allow_insecure = g_strcmp0(insecure, "1") == 0;
		return g_steal_pointer(&s);
	}
	return NULL;
}
