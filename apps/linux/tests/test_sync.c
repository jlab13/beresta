/* sync: the schedule and the words as pure functions, settings and URIs, secrets in the key
 * file, pairing texts and QR codes, and two libraries syncing through a dir: storage */

#include <string.h>

#include "app_test.h"

#include "core/errors.h"
#include "sync/pairing.h"
#include "sync/status.h"
#include "sync/storage.h"
#include "sync/sync.h"

// a short schedule: the tests wait for rounds
static const BerestaSyncSchedule fast = {.edit = 50, .active = 300, .background = 300, .first_retry = 100, .max_retry = 400};

static GSettings *settings_at(const char *name) {
	g_autofree char *path = g_strdup_printf("/net/jlab13/beresta/test-sync/%s/", name);
	return g_settings_new_with_path(BERESTA_SYNC_SCHEMA, path);
}


/* ==== the schedule ==== */

static void test_schedule(void) {
	const BerestaSyncSchedule *s = &beresta_sync_default_schedule;
	g_assert_cmpuint(s->edit, ==, 2000);
	g_assert_cmpuint(beresta_sync_poll_ms(s, TRUE), ==, 45000);
	g_assert_cmpuint(beresta_sync_poll_ms(s, FALSE), ==, 300000);

	// 5 s, doubling, up to 5 min
	guint pause			 = 0;
	const guint expect[] = {5000, 10000, 20000, 40000, 80000, 160000, 300000, 300000};
	for (guint i = 0; i < G_N_ELEMENTS(expect); i++) {
		pause = beresta_sync_next_retry_ms(s, pause);
		g_assert_cmpuint(pause, ==, expect[i]);
	}

	// compaction once a day, with a round that pushes
	const gint64 now = 1800000000000;
	g_assert_cmpuint(beresta_sync_round_flags(BERESTA_SYNC_ROUND_FLAGS, 0, now), ==, BRS_SYNC_ALL);
	g_assert_cmpuint(beresta_sync_round_flags(BERESTA_SYNC_ROUND_FLAGS, now - 3600000, now), ==, BERESTA_SYNC_ROUND_FLAGS);
	g_assert_cmpuint(beresta_sync_round_flags(BERESTA_SYNC_ROUND_FLAGS, now - BERESTA_SYNC_COMPACT_EVERY_MS - 1, now), ==, BRS_SYNC_ALL);
	g_assert_cmpuint(beresta_sync_round_flags(BERESTA_SYNC_PULL_FLAGS, 0, now), ==, BERESTA_SYNC_PULL_FLAGS);
	// the clock went back: compact rather than never
	g_assert_cmpuint(beresta_sync_round_flags(BERESTA_SYNC_ROUND_FLAGS, now + 3600000, now), ==, BRS_SYNC_ALL);

	// a window became active: a round if the last one ended over a third of the active poll ago
	g_assert_true(beresta_sync_catch_up_due(s, 0, 1000));
	g_assert_false(beresta_sync_catch_up_due(s, 100000, 110000));
	g_assert_true(beresta_sync_catch_up_due(s, 100000, 116000));

	g_assert_cmpint(beresta_sync_error_action(BRS_OK), ==, BERESTA_SYNC_ERROR_KEEP);
	g_assert_cmpint(beresta_sync_error_action(BRS_ERR_NET), ==, BERESTA_SYNC_ERROR_RETRY);
	g_assert_cmpint(beresta_sync_error_action(BRS_ERR_CONFLICT), ==, BERESTA_SYNC_ERROR_RETRY);
	g_assert_cmpint(beresta_sync_error_action(BRS_ERR_BUSY), ==, BERESTA_SYNC_ERROR_RETRY);
	g_assert_cmpint(beresta_sync_error_action(BRS_ERR_AUTH), ==, BERESTA_SYNC_ERROR_WAIT_USER);
	g_assert_cmpint(beresta_sync_error_action(BRS_ERR_CRYPTO), ==, BERESTA_SYNC_ERROR_WAIT_USER);
	g_assert_cmpint(beresta_sync_error_action(BRS_ERR_VERSION), ==, BERESTA_SYNC_ERROR_WAIT_USER);
	g_assert_cmpint(beresta_sync_error_action(BRS_ERR_INVALID), ==, BERESTA_SYNC_ERROR_WAIT_USER);
}


/* ==== words ==== */

static void check_text(BerestaSyncState state, int error, gint64 last, gint64 now, const char *expect) {
	g_autofree char *text = beresta_sync_status_text(state, error, last, now);
	g_assert_cmpstr(text, ==, expect);
}

static void test_status_text(void) {
	const gint64 now = 1800000000000;
	check_text(BERESTA_SYNC_OFF, 0, 0, now, "Sync Off");
	check_text(BERESTA_SYNC_RUNNING, 0, now, now, "Syncing…");
	check_text(BERESTA_SYNC_IDLE, 0, 0, now, "Synced");
	check_text(BERESTA_SYNC_IDLE, 0, now - 20000, now, "Synced just now");
	check_text(BERESTA_SYNC_IDLE, 0, now - 5 * 60000, now, "Synced 5 min ago");
	check_text(BERESTA_SYNC_IDLE, 0, now - 2 * 3600000, now, "Synced 2 hr ago");
	check_text(BERESTA_SYNC_IDLE, 0, now - 26 * 3600000ll, now, "Synced 1 day ago");
	check_text(BERESTA_SYNC_IDLE, 0, now - 3 * 24 * 3600000ll, now, "Synced 3 days ago");
	check_text(BERESTA_SYNC_FAILED, BRS_ERR_NET, now, now, "Offline");
	check_text(BERESTA_SYNC_FAILED, BRS_ERR_AUTH, now, now, "Credentials Refused");
	check_text(BERESTA_SYNC_FAILED, BRS_ERR_CRYPTO, now, now, "Another Library's Storage");
	check_text(BERESTA_SYNC_FAILED, BRS_ERR_VERSION, now, now, "Update Beresta");
	check_text(BERESTA_SYNC_FAILED, BRS_ERR_IO, now, now, "Sync Failed");

	gboolean warning = TRUE;
	g_assert_cmpstr(beresta_sync_status_icon(BERESTA_SYNC_IDLE, 0, &warning), ==, "beresta-sync-ok-symbolic");
	g_assert_false(warning);
	g_assert_cmpstr(beresta_sync_status_icon(BERESTA_SYNC_FAILED, BRS_ERR_NET, &warning), ==, "network-offline-symbolic");
	g_assert_false(warning);
	g_assert_cmpstr(beresta_sync_status_icon(BERESTA_SYNC_FAILED, BRS_ERR_AUTH, &warning), ==, "dialog-warning-symbolic");
	g_assert_true(warning);

	// the status line of Preferences: the form's problem wins, then the round's error
	const char *icon	 = NULL;
	BerestaSyncTone tone = BERESTA_SYNC_TONE_DIM;
	g_autofree char *off = beresta_sync_detail_text(BERESTA_SYNC_OFF, NULL, NULL, FALSE, "Off", 0, now, &icon, &tone);
	g_assert_cmpstr(off, ==, "Sync is off: the notes are on this computer only.");
	g_autoptr(GError) auth = beresta_sync_error_new(BRS_ERR_AUTH);
	g_assert_cmpstr(auth->message, ==, "The storage refused the credentials. Check them in Preferences.");
	g_autofree char *failed = beresta_sync_detail_text(BERESTA_SYNC_FAILED, auth, NULL, FALSE, "S3 · notes", 0, now, &icon, &tone);
	g_assert_cmpstr(failed, ==, auth->message);
	g_assert_cmpint(tone, ==, BERESTA_SYNC_TONE_WARNING);
	g_autofree char *problem = beresta_sync_detail_text(BERESTA_SYNC_FAILED, auth, "Bad.", FALSE, "S3 · notes", 0, now, &icon, &tone);
	g_assert_cmpstr(problem, ==, "Bad.");
	g_autofree char *running = beresta_sync_detail_text(BERESTA_SYNC_RUNNING, NULL, NULL, TRUE, "S3 · notes", 0, now, &icon, &tone);
	g_assert_cmpstr(running, ==, "Checking S3 · notes…");
	g_assert_null(icon);
	g_autofree char *synced = beresta_sync_detail_text(BERESTA_SYNC_IDLE, NULL, NULL, FALSE, "S3 · notes", now - 1000, now, &icon, &tone);
	g_assert_cmpstr(synced, ==, "S3 · notes. Synced just now.");
	g_assert_cmpint(tone, ==, BERESTA_SYNC_TONE_SUCCESS);
}


/* ==== settings and URIs ==== */

static BerestaStorageSettings *round_trip(BerestaStorageSettings *s) {
	g_autofree char *uri = beresta_storage_settings_uri(s, FALSE);
	g_assert_nonnull(uri);
	return beresta_storage_settings_from_uri(uri);
}

static void test_uri(void) {
	g_autoptr(BerestaStorageSettings) s = beresta_storage_settings_new();
	g_assert_null(beresta_storage_settings_uri(s, TRUE));

	// a folder: an absolute path, canonical
	s->kind = BERESTA_STORAGE_FOLDER;
	g_free(s->folder_path);
	s->folder_path		 = g_strdup("/srv/sync/./Beresta/");
	g_autofree char *dir = beresta_storage_settings_uri(s, TRUE);
	g_assert_cmpstr(dir, ==, "dir:/srv/sync/Beresta");
	g_autoptr(BerestaStorageSettings) d = beresta_storage_settings_from_uri(dir);
	g_assert_cmpint(d->kind, ==, BERESTA_STORAGE_FOLDER);
	g_assert_cmpstr(d->folder_path, ==, "/srv/sync/Beresta");
	g_free(s->folder_path);
	s->folder_path = g_strdup("");
	g_assert_nonnull(beresta_storage_settings_problem(s));

	// S3: the credentials only when asked, percent-encoded
	s->kind = BERESTA_STORAGE_S3;
	g_free(s->s3_bucket), s->s3_bucket		   = g_strdup("notes");
	g_free(s->s3_prefix), s->s3_prefix		   = g_strdup("me/beresta");
	g_free(s->s3_endpoint), s->s3_endpoint	   = g_strdup("HTTPS://acc.r2.cloudflarestorage.com/");
	g_free(s->s3_region), s->s3_region		   = g_strdup("auto");
	g_free(s->s3_access_key), s->s3_access_key = g_strdup("AK");
	g_free(s->s3_secret_key), s->s3_secret_key = g_strdup("s/e:c@r+t");
	g_assert_null(beresta_storage_settings_problem(s));
	g_autofree char *s3 = beresta_storage_settings_uri(s, TRUE);
	g_assert_cmpstr(s3, ==, "s3://AK:s%2Fe%3Ac%40r%2Bt@notes/me/beresta?endpoint=https%3A%2F%2Facc.r2.cloudflarestorage.com&region=auto");
	g_autofree char *s3_public = beresta_storage_settings_uri(s, FALSE);
	g_assert_null(strstr(s3_public, "AK"));
	g_autoptr(BerestaStorageSettings) b = beresta_storage_settings_from_uri(s3);
	g_assert_cmpint(b->kind, ==, BERESTA_STORAGE_S3);
	g_assert_cmpstr(b->s3_bucket, ==, "notes");
	g_assert_cmpstr(b->s3_prefix, ==, "me/beresta");
	g_assert_cmpstr(b->s3_endpoint, ==, "https://acc.r2.cloudflarestorage.com");
	g_assert_cmpstr(b->s3_region, ==, "auto");
	g_assert_cmpstr(b->s3_access_key, ==, "AK");
	g_assert_cmpstr(b->s3_secret_key, ==, "s/e:c@r+t");
	g_assert_true(beresta_storage_settings_needs_credentials(s));
	g_free(s->s3_bucket), s->s3_bucket = g_strdup("notes/me");
	g_assert_nonnull(beresta_storage_settings_problem(s));

	// WebDAV: https, or http only to loopback or when allowed
	s->kind = BERESTA_STORAGE_WEBDAV;
	g_free(s->webdav_url), s->webdav_url		   = g_strdup("cloud.example.com/remote.php/dav/files/me/Beresta");
	g_free(s->webdav_user), s->webdav_user		   = g_strdup("me");
	g_free(s->webdav_password), s->webdav_password = g_strdup("p w");
	g_autofree char *dav = beresta_storage_settings_uri(s, TRUE);
	g_assert_cmpstr(dav, ==, "webdavs://me:p%20w@cloud.example.com/remote.php/dav/files/me/Beresta");
	g_autoptr(BerestaStorageSettings) w = round_trip(s);
	g_assert_cmpint(w->kind, ==, BERESTA_STORAGE_WEBDAV);
	g_assert_cmpstr(w->webdav_url, ==, "https://cloud.example.com/remote.php/dav/files/me/Beresta");
	g_assert_cmpstr(w->webdav_password, ==, "");
	g_free(s->webdav_url), s->webdav_url = g_strdup("http://127.0.0.1:8080/dav");
	g_autofree char *local = beresta_storage_settings_uri(s, FALSE);
	g_assert_cmpstr(local, ==, "webdav://127.0.0.1:8080/dav");
	g_free(s->webdav_url), s->webdav_url = g_strdup("http://nas.local/dav");
	g_assert_nonnull(beresta_storage_settings_problem(s));
	s->allow_insecure	 = TRUE;
	g_autofree char *nas = beresta_storage_settings_uri(s, FALSE);
	g_assert_cmpstr(nas, ==, "webdav://nas.local/dav?insecure=1");
	g_autoptr(BerestaStorageSettings) n = beresta_storage_settings_from_uri(nas);
	g_assert_true(n->allow_insecure);
	g_assert_cmpstr(n->webdav_url, ==, "http://nas.local/dav");
	s->allow_insecure = FALSE;

	// the relay
	s->kind = BERESTA_STORAGE_RELAY;
	g_free(s->relay_host), s->relay_host = g_strdup("beresta-relay.me.workers.dev");
	g_autofree char *relay = beresta_storage_settings_uri(s, TRUE);
	g_assert_cmpstr(relay, ==, "relays://beresta-relay.me.workers.dev");
	g_autoptr(BerestaStorageSettings) r = round_trip(s);
	g_assert_cmpint(r->kind, ==, BERESTA_STORAGE_RELAY);
	g_assert_cmpstr(r->relay_host, ==, "beresta-relay.me.workers.dev");
	g_autofree char *summary = beresta_storage_settings_summary(s);
	g_assert_cmpstr(summary, ==, "Relay · beresta-relay.me.workers.dev");

	g_assert_null(beresta_storage_settings_from_uri("ftp://example.com"));
}

static void test_secrets(void) {
	g_autoptr(GError) error = NULL;
	g_autofree char *dir	= g_dir_make_tmp("beresta-test-XXXXXX", &error);
	g_autofree char *key	= g_build_filename(dir, "key", NULL);
	beresta_keyring_set_key_file(key);
	g_autoptr(GSettings) gs = settings_at("secrets");

	g_autoptr(BerestaStorageSettings) s = beresta_storage_settings_new();
	s->kind								= BERESTA_STORAGE_S3;
	g_free(s->s3_bucket), s->s3_bucket			   = g_strdup("notes");
	g_free(s->s3_access_key), s->s3_access_key	   = g_strdup("AK");
	g_free(s->s3_secret_key), s->s3_secret_key	   = g_strdup("s3-secret");
	g_free(s->webdav_password), s->webdav_password = g_strdup("dav-secret");
	g_assert_true(beresta_storage_settings_save(s, gs, &error));
	g_assert_no_error(error);

	// the secrets are in the key file's neighbour, not in GSettings
	g_autofree char *secrets = g_strconcat(key, ".secrets", NULL);
	g_assert_true(g_file_test(secrets, G_FILE_TEST_EXISTS));
	g_autofree char *stored = beresta_keyring_get_secret("sync-s3-secret-key");
	g_assert_cmpstr(stored, ==, "s3-secret");
	g_autoptr(GSettingsSchema) schema = NULL;
	g_object_get(gs, "settings-schema", &schema, NULL);
	g_auto(GStrv) names = g_settings_schema_list_keys(schema);
	for (char **k = names; *k; k++) {
		g_autoptr(GVariant) v = g_settings_get_value(gs, *k);
		if (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING)) {
			g_assert_null(strstr(g_variant_get_string(v, NULL), "secret"));
		}
	}

	g_autoptr(BerestaStorageSettings) back = beresta_storage_settings_load(gs);
	g_assert_true(beresta_storage_settings_equal(s, back));
	g_assert_cmpstr(back->s3_secret_key, ==, "s3-secret");
	g_assert_cmpstr(back->webdav_password, ==, "dav-secret");

	// turned off: the fields and secrets of the storage stay for next time
	back->kind = BERESTA_STORAGE_NONE;
	g_assert_true(beresta_storage_settings_save(back, gs, &error));
	g_autoptr(BerestaStorageSettings) off = beresta_storage_settings_load(gs);
	g_assert_cmpint(off->kind, ==, BERESTA_STORAGE_NONE);
	g_assert_cmpstr(off->s3_bucket, ==, "notes");
	g_assert_cmpstr(off->s3_secret_key, ==, "s3-secret");

	// a secret emptied is deleted
	g_free(off->s3_secret_key), off->s3_secret_key = g_strdup("");
	g_assert_true(beresta_storage_settings_save(off, gs, &error));
	g_autofree char *gone = beresta_keyring_get_secret("sync-s3-secret-key");
	g_assert_null(gone);

	beresta_keyring_set_key_file(NULL);
	test_rm_rf(dir);
}


/* ==== pairing ==== */

static void test_pairing(void) {
	uint8_t key[BRS_KEY_LEN], back[BRS_KEY_LEN];
	brs_key_generate(key);
	g_autoptr(GError) error = NULL;
	g_autofree char *uri	= NULL;

	// the recovery key typed by hand, in lower case and with spaces
	g_autofree char *rk = beresta_pairing_recovery_key(key);
	g_assert_cmpuint(strlen(rk), ==, BRS_RECOVERY_LEN);
	g_autofree char *typed = g_ascii_strdown(rk, -1);
	g_assert_true(beresta_pairing_parse(typed, back, &uri, &error));
	g_assert_no_error(error);
	g_assert_null(uri);
	g_assert_cmpmem(key, sizeof key, back, sizeof back);
	g_autofree char *lines = beresta_pairing_recovery_key_lines(rk);
	g_assert_nonnull(strchr(lines, '\n'));

	// one character wrong: a typo
	typed[0] = typed[0] == 'a' ? 'b' : 'a';
	g_assert_false(beresta_pairing_parse(typed, back, &uri, &error));
	g_assert_cmpstr(error->message, ==, "The recovery key has a typo. Check it and try again.");
	g_clear_error(&error);
	g_assert_false(beresta_pairing_parse("beresta:1:hello", back, &uri, &error));
	g_assert_cmpstr(error->message, ==, "This is not a Beresta code, or it is damaged or cut short.");
	g_clear_error(&error);

	// a pairing text: the key and the storage, without credentials
	g_autofree char *text = beresta_pairing_text(key, "webdavs://cloud.example.com/dav");
	g_assert_true(g_str_has_prefix(text, "beresta:"));
	g_assert_true(beresta_pairing_parse(text, back, &uri, &error));
	g_assert_cmpmem(key, sizeof key, back, sizeof back);
	g_assert_cmpstr(uri, ==, "webdavs://cloud.example.com/dav");
	g_clear_pointer(&uri, g_free);
	g_autofree char *bare = beresta_pairing_text(key, NULL);
	g_assert_true(beresta_pairing_parse(bare, back, &uri, &error));
	g_assert_cmpstr(uri, ==, "");

	// the QR code reads back (zbar), on a light background with a margin as on screen
	g_autoptr(GdkTexture) qr = beresta_qr_texture(text);
	g_assert_nonnull(qr);
	g_assert_cmpint(gdk_texture_get_width(qr), ==, gdk_texture_get_height(qr));
	if (beresta_qr_can_decode()) {
		g_autofree char *read = beresta_qr_decode(qr);
		g_assert_cmpstr(read, ==, text);
		// every key, and a long URI
		for (int i = 0; i < 20; i++) {
			brs_key_generate(key);
			g_autofree char *t =
					beresta_pairing_text(key, "s3://notes/me/beresta?endpoint=https%3A%2F%2Facc.r2.cloudflarestorage.com&region=auto");
			g_autoptr(GdkTexture) code = beresta_qr_texture(t);
			g_autofree char *r		   = beresta_qr_decode(code);
			g_assert_cmpstr(r, ==, t);
		}
	}
}


/* ==== two libraries through a folder ==== */

typedef struct {
	BerestaLibrary *library;
	BerestaSync *sync;
	const char *id;
	guint rounds;
	int remote;
} Side;

static BerestaLibrary *open_with(const char *dir, const char *name, const uint8_t key[BRS_KEY_LEN]) {
	g_autoptr(GError) error = NULL;
	g_autofree char *path	= g_build_filename(dir, name, NULL);
	BerestaLibrary *lib		= beresta_library_open(path, key, &error);
	g_assert_no_error(error);
	return lib;
}

static gboolean has_note(gpointer data) {
	Side *s					 = data;
	g_autoptr(BerestaNote) n = beresta_library_note(s->library, s->id);
	return n != NULL;
}

static gboolean rounds_done(gpointer data) {
	Side *s = data;
	return beresta_sync_get_round_count(s->sync) >= s->rounds && beresta_sync_get_status(s->sync) != BERESTA_SYNC_RUNNING;
}

static void on_remote(BerestaLibrary *lib, Side *s) { s->remote++; }

static BerestaStorageSettings *folder(const char *path) {
	BerestaStorageSettings *s = beresta_storage_settings_new();
	s->kind					  = BERESTA_STORAGE_FOLDER;
	g_free(s->folder_path);
	s->folder_path = g_strdup(path);
	return s;
}

static void test_two_libraries(void) {
	TestLib *t							  = test_lib_new();
	g_autofree char *store				  = g_build_filename(t->dir, "store", NULL);
	g_autoptr(GSettings) gs_a			  = settings_at("a");
	g_autoptr(GSettings) gs_b			  = settings_at("b");
	g_autoptr(BerestaStorageSettings) dir = folder(store);
	g_autoptr(GError) error				  = NULL;
	g_assert_true(beresta_storage_settings_save(dir, gs_a, &error));
	g_assert_true(beresta_storage_settings_save(dir, gs_b, &error));
	g_settings_set_int64(gs_a, "last-sync", 0);
	g_settings_set_int64(gs_b, "last-sync", 0);

	g_autofree char *from_a = beresta_library_create_note(t->library, NULL, "# From A", &error);
	g_assert_no_error(error);
	Side a = {.library = t->library};
	Side b = {.library = open_with(t->dir, "other.db", beresta_library_get_key(t->library))};
	g_signal_connect(b.library, "remote-changes", G_CALLBACK(on_remote), &b);

	// A pushes at start, B pulls at start or when it polls
	a.sync	 = beresta_sync_new_full(a.library, gs_a, &fast);
	a.rounds = 1;
	g_assert_true(test_wait_until(rounds_done, &a, 10000));
	g_assert_cmpint(beresta_sync_get_status(a.sync), ==, BERESTA_SYNC_IDLE);
	g_assert_true(beresta_sync_get_can_sync_now(a.sync));
	g_assert_cmpint(beresta_sync_get_last_sync(a.sync), >, 0);
	g_assert_cmpint(g_settings_get_int64(gs_a, "last-sync"), ==, beresta_sync_get_last_sync(a.sync));
	g_assert_cmpint(g_settings_get_int64(gs_a, "last-compact"), >, 0);
	g_autofree char *message = beresta_sync_get_message(a.sync);
	g_assert_cmpstr(message, ==, "Synced just now");

	b.sync = beresta_sync_new_full(b.library, gs_b, &fast);
	b.id   = from_a;
	g_assert_true(test_wait_until(has_note, &b, 10000));
	g_assert_cmpint(b.remote, >, 0);

	// an edit in B reaches A: a round 50 ms after it, A polls
	g_autofree char *from_b = beresta_library_create_note(b.library, NULL, "# From B", &error);
	beresta_library_note_edited(b.library);
	a.id = from_b;
	g_assert_true(test_wait_until(has_note, &a, 10000));

	// turned off: no rounds, Sync Now off
	g_autoptr(BerestaStorageSettings) none = beresta_storage_settings_new();
	g_assert_true(beresta_sync_apply_settings(b.sync, none, &error));
	g_assert_cmpint(beresta_sync_get_status(b.sync), ==, BERESTA_SYNC_OFF);
	g_assert_false(beresta_sync_get_can_sync_now(b.sync));
	g_autofree char *off = beresta_sync_get_message(b.sync);
	g_assert_cmpstr(off, ==, "Sync Off");
	// settings that make no storage are refused with the form's words
	g_autoptr(BerestaStorageSettings) empty = folder("");
	g_assert_false(beresta_sync_apply_settings(b.sync, empty, &error));
	g_assert_error(error, BERESTA_ERROR, BRS_ERR_INVALID);
	g_clear_error(&error);

	beresta_sync_shutdown(b.sync);
	beresta_sync_shutdown(a.sync);
	g_object_unref(b.sync);
	g_object_unref(a.sync);
	beresta_library_close(b.library);
	g_object_unref(b.library);
	test_lib_free(t);
}

// a poke of another device's write starts a round that only pulls: the round of an edit made just
// before still comes (it used to be dropped, and the edit waited for the next poll)
static void test_poke_keeps_the_push(void) {
	static const BerestaSyncSchedule rare = {.edit = 300, .active = 600000, .background = 600000, .first_retry = 100, .max_retry = 400};
	TestLib *t							  = test_lib_new();
	g_autofree char *store				  = g_build_filename(t->dir, "store", NULL);
	g_autoptr(GSettings) gs_a			  = settings_at("poke-a");
	g_autoptr(GSettings) gs_b			  = settings_at("poke-b");
	g_autoptr(BerestaStorageSettings) dir = folder(store);
	g_autoptr(GError) error				  = NULL;
	g_assert_true(beresta_storage_settings_save(dir, gs_a, &error));
	g_assert_true(beresta_storage_settings_save(dir, gs_b, &error));
	Side a	 = {.library = t->library};
	Side b	 = {.library = open_with(t->dir, "other.db", beresta_library_get_key(t->library))};
	a.sync	 = beresta_sync_new_full(a.library, gs_a, &rare);
	a.rounds = 1;
	g_assert_true(test_wait_until(rounds_done, &a, 10000));
	b.sync	 = beresta_sync_new_full(b.library, gs_b, &rare);
	b.rounds = 1;
	g_assert_true(test_wait_until(rounds_done, &b, 10000));

	g_autofree char *from_b = beresta_library_create_note(b.library, NULL, "# From B", &error);
	g_assert_no_error(error);
	beresta_library_note_edited(b.library);
	beresta_sync_poked(b.sync);
	g_assert_cmpint(beresta_sync_get_status(b.sync), ==, BERESTA_SYNC_RUNNING);
	// the poke's round, then the edit's
	b.rounds = 3;
	g_assert_true(test_wait_until(rounds_done, &b, 10000));
	beresta_sync_now(a.sync);
	a.id = from_b;
	g_assert_true(test_wait_until(has_note, &a, 10000));

	beresta_sync_shutdown(b.sync);
	beresta_sync_shutdown(a.sync);
	g_object_unref(b.sync);
	g_object_unref(a.sync);
	beresta_library_close(b.library);
	g_object_unref(b.library);
	test_lib_free(t);
}

// a library with another key on the same storage: the user must act, no rounds by themselves
static void test_wrong_key(void) {
	TestLib *t							  = test_lib_new();
	g_autofree char *store				  = g_build_filename(t->dir, "store", NULL);
	g_autoptr(GSettings) gs_a			  = settings_at("wrong-a");
	g_autoptr(GSettings) gs_c			  = settings_at("wrong-c");
	g_autoptr(BerestaStorageSettings) dir = folder(store);
	g_autoptr(GError) error				  = NULL;
	g_assert_true(beresta_storage_settings_save(dir, gs_a, &error));
	g_assert_true(beresta_storage_settings_save(dir, gs_c, &error));
	g_autofree char *note = beresta_library_create_note(t->library, NULL, "# A", &error);

	Side a = {.library = t->library, .rounds = 1};
	a.sync = beresta_sync_new_full(a.library, gs_a, &fast);
	g_assert_true(test_wait_until(rounds_done, &a, 10000));
	g_assert_cmpint(beresta_sync_get_status(a.sync), ==, BERESTA_SYNC_IDLE);

	uint8_t other[BRS_KEY_LEN];
	brs_key_generate(other);
	Side c = {.library = open_with(t->dir, "other.db", other), .rounds = 1};
	c.sync = beresta_sync_new_full(c.library, gs_c, &fast);
	g_assert_true(test_wait_until(rounds_done, &c, 10000));
	g_assert_cmpint(beresta_sync_get_status(c.sync), ==, BERESTA_SYNC_FAILED);
	const GError *failed = beresta_sync_get_error(c.sync);
	g_assert_nonnull(failed);
	g_assert_cmpint(failed->domain, ==, BERESTA_ERROR);
	g_assert_cmpint(failed->code, ==, BRS_ERR_CRYPTO);
	g_assert_true(beresta_sync_get_can_sync_now(c.sync));
	// no retries while it waits for the user
	const guint rounds = beresta_sync_get_round_count(c.sync);
	test_spin(800);
	g_assert_cmpuint(beresta_sync_get_round_count(c.sync), ==, rounds);
	// Sync Now tries once more
	beresta_sync_now(c.sync);
	c.rounds = rounds + 1;
	g_assert_true(test_wait_until(rounds_done, &c, 10000));
	g_assert_cmpint(beresta_sync_get_status(c.sync), ==, BERESTA_SYNC_FAILED);

	// let go without shutdown: dispose stops it
	g_object_unref(c.sync);
	beresta_library_close(c.library);
	g_object_unref(c.library);
	beresta_sync_shutdown(a.sync);
	g_object_unref(a.sync);
	test_lib_free(t);
}

int main(int argc, char **argv) {
	test_init(&argc, &argv);
	g_test_add_func("/sync/schedule", test_schedule);
	g_test_add_func("/sync/status-text", test_status_text);
	g_test_add_func("/sync/uri", test_uri);
	g_test_add_func("/sync/secrets", test_secrets);
	g_test_add_func("/sync/pairing", test_pairing);
	g_test_add_func("/sync/two-libraries", test_two_libraries);
	g_test_add_func("/sync/poke-keeps-the-push", test_poke_keeps_the_push);
	g_test_add_func("/sync/wrong-key", test_wrong_key);
	return g_test_run();
}
