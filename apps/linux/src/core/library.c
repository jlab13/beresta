#include "core/library.h"

#include <glib/gstdio.h>
#include <string.h>

#include "core/errors.h"
#include "core/keyring.h"

struct _BerestaLibrary {
	GObject parent_instance;
	brs_lib_t *lib;
	char *path;
	uint8_t key[BRS_KEY_LEN];
	// changes collected until the next turn of the main loop
	BerestaChanges changes;
	guint changes_idle;
	gboolean read_error; // a list could not be read since beresta_library_take_read_error()
	int fail_reads;		 // tests: the lists fail with this error
};

G_DEFINE_FINAL_TYPE(BerestaLibrary, beresta_library, G_TYPE_OBJECT)

enum { SIGNAL_CHANGED, SIGNAL_EDITED, SIGNAL_REMOTE_CHANGES, N_SIGNALS };
static guint signals[N_SIGNALS];


/* ==== change events ==== */

static void changes_clear(BerestaChanges *c) {
	g_hash_table_remove_all(c->notes);
	g_hash_table_remove_all(c->gone);
	g_hash_table_remove_all(c->folders);
	g_hash_table_remove_all(c->attachments);
	c->tags = FALSE;
}

static gboolean post_changes(gpointer data) {
	BerestaLibrary *self = data;
	self->changes_idle	 = 0;
	// the handlers may change the library again: those changes come with the next turn
	BerestaChanges c = {
			.notes		 = g_steal_pointer(&self->changes.notes),
			.gone		 = g_steal_pointer(&self->changes.gone),
			.folders	 = g_steal_pointer(&self->changes.folders),
			.attachments = g_steal_pointer(&self->changes.attachments),
			.tags		 = self->changes.tags,
	};
	self->changes.notes		  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->changes.gone		  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->changes.folders	  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->changes.attachments = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->changes.tags		  = FALSE;
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0, &c);
	g_hash_table_unref(c.notes);
	g_hash_table_unref(c.gone);
	g_hash_table_unref(c.folders);
	g_hash_table_unref(c.attachments);
	return G_SOURCE_REMOVE;
}

static void on_change(void *arg, enum brs_change_t change, const char *id) {
	BerestaLibrary *self = arg;
	switch (change) {
	case BRS_CHANGE_NOTE:
		g_hash_table_add(self->changes.notes, g_strdup(id));
		break;
	case BRS_CHANGE_NOTE_GONE:
		g_hash_table_remove(self->changes.notes, id);
		g_hash_table_add(self->changes.gone, g_strdup(id));
		break;
	case BRS_CHANGE_FOLDER:
		g_hash_table_add(self->changes.folders, g_strdup(id ? id : ""));
		break;
	case BRS_CHANGE_TAGS:
		self->changes.tags = TRUE;
		break;
	case BRS_CHANGE_ATTACHMENT:
		g_hash_table_add(self->changes.attachments, g_strdup(id));
		break;
	}
	// before the frame is drawn (GDK draws at G_PRIORITY_HIGH_IDLE + 20)
	if (!self->changes_idle)
		self->changes_idle = g_idle_add_full(G_PRIORITY_HIGH_IDLE, post_changes, self, NULL);
}


/* ==== the object ==== */

static void beresta_library_dispose(GObject *obj) {
	beresta_library_close(BERESTA_LIBRARY(obj));
	G_OBJECT_CLASS(beresta_library_parent_class)->dispose(obj);
}

static void beresta_library_finalize(GObject *obj) {
	BerestaLibrary *self = BERESTA_LIBRARY(obj);
	g_free(self->path);
	explicit_bzero(self->key, sizeof self->key);
	g_hash_table_unref(self->changes.notes);
	g_hash_table_unref(self->changes.gone);
	g_hash_table_unref(self->changes.folders);
	g_hash_table_unref(self->changes.attachments);
	G_OBJECT_CLASS(beresta_library_parent_class)->finalize(obj);
}

static void beresta_library_class_init(BerestaLibraryClass *klass) {
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	object_class->dispose	   = beresta_library_dispose;
	object_class->finalize	   = beresta_library_finalize;

	signals[SIGNAL_CHANGED] =
			g_signal_new("changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_POINTER);
	signals[SIGNAL_EDITED] = g_signal_new("edited", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_REMOTE_CHANGES] =
			g_signal_new("remote-changes", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void beresta_library_init(BerestaLibrary *self) {
	self->changes.notes		  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->changes.gone		  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->changes.folders	  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->changes.attachments = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
}

char *beresta_library_default_path(void) { return g_build_filename(g_get_user_data_dir(), "beresta", "library.db", NULL); }

char *beresta_library_device_name(void) { return g_strdup(g_get_host_name()); }

BerestaLibrary *beresta_library_open(const char *path, const uint8_t key[BRS_KEY_LEN], GError **error) {
	g_autofree char *dir = g_path_get_dirname(path);
	if (g_mkdir_with_parents(dir, 0700) != 0) {
		g_set_error_literal(error, BERESTA_ERROR, BRS_ERR_IO, beresta_error_message(BRS_ERR_IO));
		return NULL;
	}
	g_autofree char *device	 = beresta_library_device_name();
	struct brs_lib_cfg_t cfg = {.path = path, .key = key, .device_name = device};
	brs_lib_t *lib			 = NULL;
	if (!beresta_check(brs_lib_open(&cfg, &lib), error))
		return NULL;
	BerestaLibrary *self = g_object_new(BERESTA_TYPE_LIBRARY, NULL);
	self->lib			 = lib;
	self->path			 = g_strdup(path);
	memcpy(self->key, key, BRS_KEY_LEN);
	brs_lib_on_change(lib, on_change, self);
	return self;
}

BerestaLibrary *beresta_library_open_and_keep_key(const char *path, const uint8_t key[BRS_KEY_LEN], GError **error) {
	BerestaLibrary *self = beresta_library_open(path, key, error);
	if (self && !beresta_keyring_save_key(key, error)) {
		beresta_library_close(self);
		g_clear_object(&self);
	}
	return self;
}

void beresta_library_close(BerestaLibrary *self) {
	if (!self->lib)
		return;
	brs_lib_on_change(self->lib, NULL, NULL);
	brs_lib_close(self->lib);
	self->lib = NULL;
	g_clear_handle_id(&self->changes_idle, g_source_remove);
	changes_clear(&self->changes);
}

brs_lib_t *beresta_library_get_handle(BerestaLibrary *self) { return self->lib; }

const char *beresta_library_get_path(BerestaLibrary *self) { return self->path; }

const uint8_t *beresta_library_get_key(BerestaLibrary *self) { return self->key; }


/* ==== lists ==== */

static int folder_cb(void *arg, const struct brs_folder_t *f) {
	g_ptr_array_add(arg, beresta_folder_new(f));
	return 0;
}

static int note_cb(void *arg, const struct brs_note_t *n) {
	g_ptr_array_add(arg, beresta_note_new(n));
	return 0;
}

static int tag_cb(void *arg, const struct brs_tag_t *t) {
	g_ptr_array_add(arg, beresta_tag_new(t));
	return 0;
}

static int note_one_cb(void *arg, const struct brs_note_t *n) {
	*(BerestaNote **)arg = beresta_note_new(n);
	return 0;
}

static void text_cb(void *arg, const char *text, size_t len) { g_string_append_len(arg, text, (gssize)len); }

static void attachment_cb(void *arg, const struct brs_attachment_t *a) { *(BerestaAttachment **)arg = beresta_attachment_new(a); }

static void path_cb(void *arg, const char *path) { *(char **)arg = g_strdup(path); }

static brs_lib_t *lib_of(BerestaLibrary *self) { return self->lib; }

// the result of reading a list: a failure is remembered for who reads (an empty list is all the
// reader gets, and must not take it for an empty library)
static gboolean read_ok(BerestaLibrary *self, int rc) {
	if (rc < 0)
		self->read_error = TRUE;
	return rc >= 0;
}

// what stands in for the core's call while the tests make the lists fail
#define READ(self, call) read_ok(self, (self)->fail_reads ? (self)->fail_reads : (call))

gboolean beresta_library_take_read_error(BerestaLibrary *self) {
	const gboolean failed = self->read_error;
	self->read_error	  = FALSE;
	return failed;
}

void beresta_library_fail_reads(BerestaLibrary *self, int rc) { self->fail_reads = rc; }

GPtrArray *beresta_library_folders(BerestaLibrary *self) {
	GPtrArray *out = g_ptr_array_new_with_free_func(g_object_unref);
	if (self->lib)
		READ(self, brs_folders(self->lib, folder_cb, out));
	return out;
}

char *beresta_library_create_folder(BerestaLibrary *self, const char *name, GError **error) {
	char id[BRS_ID_LEN + 1];
	if (!beresta_check(self->lib ? brs_folder_create(self->lib, name, id) : BRS_ERR_STATE, error))
		return NULL;
	return g_strdup(id);
}

gboolean beresta_library_rename_folder(BerestaLibrary *self, const char *id, const char *name, GError **error) {
	return beresta_check(lib_of(self) ? brs_folder_rename(self->lib, id, name) : BRS_ERR_STATE, error);
}

gboolean beresta_library_move_folder(BerestaLibrary *self, const char *id, const char *before, GError **error) {
	return beresta_check(lib_of(self) ? brs_folder_move(self->lib, id, before) : BRS_ERR_STATE, error);
}

gboolean beresta_library_delete_folder(BerestaLibrary *self, const char *id, GError **error) {
	return beresta_check(lib_of(self) ? brs_folder_delete(self->lib, id) : BRS_ERR_STATE, error);
}

GPtrArray *beresta_library_notes(BerestaLibrary *self, const struct brs_note_query_t *query, guint limit, guint offset) {
	GPtrArray *out = g_ptr_array_new_with_free_func(g_object_unref);
	if (!self->lib)
		return out;
	struct brs_note_query_t q = query ? *query : (struct brs_note_query_t){0};
	q.limit					  = limit;
	q.offset				  = offset;
	READ(self, brs_notes(self->lib, &q, note_cb, out));
	return out;
}

guint beresta_library_note_count(BerestaLibrary *self, const struct brs_note_query_t *query) {
	uint32_t n = 0;
	if (self->lib && !READ(self, brs_note_count(self->lib, query, &n)))
		n = 0;
	return n;
}

BerestaNote *beresta_library_note(BerestaLibrary *self, const char *id) {
	BerestaNote *note = NULL;
	if (self->lib && id)
		brs_note_get(self->lib, id, note_one_cb, &note);
	return note;
}

char *beresta_library_create_note(BerestaLibrary *self, const char *folder, const char *text, GError **error) {
	char id[BRS_ID_LEN + 1];
	if (!beresta_check(self->lib ? brs_note_create(self->lib, folder, text, id) : BRS_ERR_STATE, error))
		return NULL;
	return g_strdup(id);
}

gboolean beresta_library_move_note(BerestaLibrary *self, const char *id, const char *folder, GError **error) {
	return beresta_check(lib_of(self) ? brs_note_move(self->lib, id, folder) : BRS_ERR_STATE, error);
}

gboolean beresta_library_pin_note(BerestaLibrary *self, const char *id, gboolean pinned, GError **error) {
	return beresta_check(lib_of(self) ? brs_note_pin(self->lib, id, pinned) : BRS_ERR_STATE, error);
}

gboolean beresta_library_trash_note(BerestaLibrary *self, const char *id, GError **error) {
	return beresta_check(lib_of(self) ? brs_note_trash(self->lib, id) : BRS_ERR_STATE, error);
}

gboolean beresta_library_restore_note(BerestaLibrary *self, const char *id, GError **error) {
	return beresta_check(lib_of(self) ? brs_note_restore(self->lib, id) : BRS_ERR_STATE, error);
}

gboolean beresta_library_purge_note(BerestaLibrary *self, const char *id, GError **error) {
	return beresta_check(lib_of(self) ? brs_note_purge(self->lib, id) : BRS_ERR_STATE, error);
}

char *beresta_library_note_text(BerestaLibrary *self, const char *id, GError **error) {
	GString *s = g_string_new(NULL);
	if (!beresta_check(self->lib ? brs_note_text(self->lib, id, text_cb, s) : BRS_ERR_STATE, error)) {
		g_string_free(s, TRUE);
		return NULL;
	}
	return g_string_free(s, FALSE);
}

GPtrArray *beresta_library_tags(BerestaLibrary *self) {
	GPtrArray *out = g_ptr_array_new_with_free_func(g_object_unref);
	if (self->lib)
		READ(self, brs_tags(self->lib, tag_cb, out));
	return out;
}

GPtrArray *beresta_library_search(BerestaLibrary *self, const char *query, guint limit) {
	GPtrArray *out = g_ptr_array_new_with_free_func(g_object_unref);
	if (self->lib)
		READ(self, brs_search(self->lib, query, limit, note_cb, out));
	return out;
}

BerestaAttachment *beresta_library_attachment(BerestaLibrary *self, const char *id, GError **error) {
	BerestaAttachment *a = NULL;
	if (!beresta_check(self->lib ? brs_attachment_get(self->lib, id, attachment_cb, &a) : BRS_ERR_STATE, error))
		return NULL;
	return a;
}

char *beresta_library_open_attachment(BerestaLibrary *self, const char *id, GError **error) {
	char *path = NULL;
	if (!beresta_check(self->lib ? brs_attachment_open(self->lib, id, path_cb, &path) : BRS_ERR_STATE, error))
		return NULL;
	return path;
}


/* ==== housekeeping ==== */

void beresta_library_flush(BerestaLibrary *self) {
	if (self->lib)
		brs_lib_flush(self->lib);
}

gboolean beresta_library_maintain(BerestaLibrary *self) { return self->lib && brs_lib_maintain(self->lib) >= 0; }

void beresta_library_trim_cache(BerestaLibrary *self, guint64 max_bytes) {
	if (self->lib)
		brs_lib_cache_trim(self->lib, max_bytes);
}


/* ==== hooks ==== */

void beresta_library_note_edited(BerestaLibrary *self) { g_signal_emit(self, signals[SIGNAL_EDITED], 0); }

void beresta_library_remote_changes_applied(BerestaLibrary *self) { g_signal_emit(self, signals[SIGNAL_REMOTE_CHANGES], 0); }
