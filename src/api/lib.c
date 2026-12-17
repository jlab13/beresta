#include <stdlib.h>
#include <string.h>

#include "api/api.h"
#include "blob/blob.h"
#include "util/common.h"
#include "util/hlc.h"


/* =========================================================
 * ids
 * ========================================================= */

int api_id_in(const char *hex, brs_id_t *id) {
	if (!hex || !*hex) {
		memset(id, 0, sizeof *id);
		return BRS_OK;
	}
	return brs_id_from_hex(id, hex) < 0 ? BRS_ERR_INVALID : BRS_OK;
}

int api_note_id_in(const char *hex, brs_id_t *id) {
	BRS_TRY(api_id_in(hex, id));
	return brs_id_is_zero(id) ? BRS_ERR_INVALID : BRS_OK;
}

void api_id_out(const brs_id_t *id, char out[BRS_ID_LEN + 1]) {
	if (brs_id_is_zero(id))
		out[0] = 0;
	else
		brs_id_hex(id, out);
}


/* =========================================================
 * keys
 * ========================================================= */

void brs_key_generate(uint8_t key[BRS_KEY_LEN]) {
	// libsodium's init cannot fail on the platforms we build for; randombytes works without it
	brs_crypto_init();
	brs_key_new(key);
}

int brs_key_to_recovery(const uint8_t key[BRS_KEY_LEN], char *out, size_t cap) {
	if (!key || !out)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_crypto_init());
	brs_buf_t text = BRS_BUF_INIT;
	int rc		   = brs_recovery_encode(key, &text);
	if (rc >= 0 && text.len + 1 > cap)
		rc = BRS_ERR_RANGE;
	if (rc >= 0)
		memcpy(out, text.data, text.len + 1);
	brs_wipe(text.data, text.cap);
	brs_buf_free(&text);
	return rc < 0 ? rc : BRS_OK;
}

int brs_key_from_recovery(const char *text, uint8_t key[BRS_KEY_LEN]) {
	if (!text || !key)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_crypto_init());
	return brs_recovery_decode(text, key);
}


/* =========================================================
 * the library
 * ========================================================= */

static uint64_t lib_clock(void *arg) { return ((brs_lib_t *)arg)->clock(); }

static void lib_event(void *arg, const struct brs_store_event_t *ev) {
	brs_lib_t *lib = arg;
	if (!lib->cb)
		return;
	enum brs_change_t change;
	switch (ev->obj) {
	case BRS_OBJ_NOTE:
		change = BRS_CHANGE_NOTE;
		break;
	case BRS_OBJ_NOTE_GONE:
		change = BRS_CHANGE_NOTE_GONE;
		break;
	case BRS_OBJ_FOLDER:
		change = BRS_CHANGE_FOLDER;
		break;
	case BRS_OBJ_TAGS:
		lib->delivering++;
		lib->cb(lib->cb_arg, BRS_CHANGE_TAGS, NULL);
		lib->delivering--;
		return;
	case BRS_OBJ_BLOB:
		change = BRS_CHANGE_ATTACHMENT;
		break;
	default:
		return;
	}
	char id[BRS_ID_LEN + 1];
	api_id_out(&ev->id, id);
	// an edit of an open note from here would reach its other editors before the edit that
	// made this event (a brs_editor_replace() under way)
	lib->delivering++;
	lib->cb(lib->cb_arg, change, id);
	lib->delivering--;
}

int brs_lib_open(const struct brs_lib_cfg_t *cfg, brs_lib_t **out) {
	if (!cfg || !cfg->path || !cfg->key || !out)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_crypto_init());
	brs_lib_t *lib = calloc(1, sizeof *lib);
	if (!lib)
		return BRS_ERR_NOMEM;
	memcpy(lib->key, cfg->key, sizeof lib->key);
	lib->clock						= cfg->clock;
	const struct brs_store_cfg_t sc = {
			.path		= cfg->path,
			.master_key = lib->key,
			.wall_ms	= cfg->clock ? lib_clock : NULL,
			.clock_arg	= lib,
	};
	int rc = brs_store_open(&sc, &lib->store);
	if (rc >= 0 && cfg->device_name && *cfg->device_name)
		rc = brs_store_kv_set(lib->store, "device_name", cfg->device_name, strlen(cfg->device_name));
	if (rc < 0) {
		brs_lib_close(lib);
		return rc;
	}
	brs_store_set_listener(lib->store, lib_event, lib);
	*out = lib;
	return BRS_OK;
}

void brs_lib_close(brs_lib_t *lib) {
	if (!lib)
		return;
	api_worker_stop(lib);
	// editors still open stay, detached: their owners free them later (Swift deinit order)
	api_docs_close(lib);
	api_sync_free(lib);
	if (lib->store)
		brs_store_close(lib->store);
	brs_wipe(lib->key, sizeof lib->key);
	free(lib);
}

int brs_lib_maintain(brs_lib_t *lib) {
	const int rc = brs_store_maintain(lib->store, NULL);
	api_docs_settle(lib); // a purge clears the undo history of an open note
	return rc;
}

int brs_lib_flush(brs_lib_t *lib) { return brs_store_flush(lib->store); }

void brs_lib_on_change(brs_lib_t *lib, brs_change_cb cb, void *arg) {
	lib->cb		= cb;
	lib->cb_arg = arg;
}


/* =========================================================
 * folders
 * ========================================================= */

struct folder_ctx {
	brs_folder_cb cb;
	void *arg;
};

static int folder_thunk(void *arg, const struct brs_folder_info_t *f) {
	const struct folder_ctx *c = arg;
	char id[BRS_ID_LEN + 1];
	api_id_out(&f->id, id);
	const struct brs_folder_t pub = {.id = id, .name = f->name, .notes = f->notes};
	return c->cb(c->arg, &pub);
}

int brs_folders(brs_lib_t *lib, brs_folder_cb cb, void *arg) {
	struct folder_ctx c = {cb, arg};
	return brs_store_folders(lib->store, folder_thunk, &c);
}

int brs_folder_create(brs_lib_t *lib, const char *name, char id[BRS_ID_LEN + 1]) {
	if (!name)
		return BRS_ERR_INVALID;
	brs_id_t fid;
	BRS_TRY(brs_store_folder_create(lib->store, name, &fid));
	api_id_out(&fid, id);
	return BRS_OK;
}

static int folder_id_in(const char *hex, brs_id_t *id) {
	// the default folder cannot be renamed, moved or deleted
	BRS_TRY(api_id_in(hex, id));
	return brs_id_is_zero(id) ? BRS_ERR_INVALID : BRS_OK;
}

int brs_folder_rename(brs_lib_t *lib, const char *id, const char *name) {
	brs_id_t fid;
	BRS_TRY(folder_id_in(id, &fid));
	return name ? brs_store_folder_rename(lib->store, &fid, name) : BRS_ERR_INVALID;
}

int brs_folder_move(brs_lib_t *lib, const char *id, const char *before) {
	brs_id_t fid, bid;
	BRS_TRY(folder_id_in(id, &fid));
	if (!before)
		return brs_store_folder_move(lib->store, &fid, NULL);
	BRS_TRY(folder_id_in(before, &bid));
	return brs_store_folder_move(lib->store, &fid, &bid);
}

int brs_folder_delete(brs_lib_t *lib, const char *id) {
	brs_id_t fid;
	BRS_TRY(folder_id_in(id, &fid));
	return brs_store_folder_delete(lib->store, &fid);
}


/* =========================================================
 * notes
 * ========================================================= */

struct note_ctx {
	brs_note_cb cb;
	void *arg;
	const char *snippet; // replaces the note's own (search hits)
};

_Static_assert(BRS_TRASH_DAYS == BRS_STORE_TRASH_DAYS, "the trash days of the API and the store");

static int note_thunk(void *arg, const struct brs_note_info_t *n) {
	const struct note_ctx *c = arg;
	char id[BRS_ID_LEN + 1], folder[BRS_ID_LEN + 1], image[BRS_ID_LEN + 1];
	api_id_out(&n->id, id);
	api_id_out(&n->folder, folder);
	if (n->first_image)
		api_id_out(n->first_image, image);
	// the store gives the tags one after another, each with its NUL
	const char *few[16], **tags = few;
	if (n->n_tags > sizeof few / sizeof *few && !(tags = malloc(n->n_tags * sizeof *tags)))
		return BRS_ERR_NOMEM;
	const char *t = n->tags;
	for (size_t i = 0; i < n->n_tags; i++, t += strlen(t) + 1)
		tags[i] = t;
	const struct brs_note_t pub = {
			.id			 = id,
			.folder		 = folder,
			.title		 = n->title,
			.snippet	 = c->snippet ? c->snippet : n->snippet,
			.created	 = (int64_t)brs_hlc_ms(n->created),
			.updated	 = (int64_t)brs_hlc_ms(n->updated),
			.changed	 = (int64_t)brs_hlc_ms(n->changed),
			.pinned		 = n->pinned,
			.trashed	 = n->trashed,
			.trashed_at	 = (int64_t)n->trashed_ms,
			.tasks_total = n->tasks_total,
			.tasks_done	 = n->tasks_done,
			.attachments = (uint32_t)n->n_blobs,
			.tags		 = n->n_tags ? tags : NULL,
			.n_tags		 = (uint32_t)n->n_tags,
			.first_image = n->first_image ? image : NULL,
	};
	const int rc = c->cb(c->arg, &pub);
	if (tags != few)
		free(tags);
	return rc;
}

static int filter_in(const struct brs_note_query_t *query, struct brs_note_filter_t *f) {
	*f = (struct brs_note_filter_t){.pinned_first = true};
	if (!query)
		return BRS_OK;
	if (query->folder) {
		f->by_folder = true;
		BRS_TRY(api_id_in(query->folder, &f->folder));
	}
	f->tag	  = query->tag;
	f->trash  = query->trash;
	f->limit  = query->limit;
	f->offset = query->offset;
	// the trash is one list by the time things went there
	f->pinned_first = !query->trash;
	switch (query->order) {
	case BRS_ORDER_UPDATED:
		f->sort = BRS_SORT_UPDATED;
		return BRS_OK;
	case BRS_ORDER_CREATED:
		f->sort = BRS_SORT_CREATED;
		return BRS_OK;
	case BRS_ORDER_TITLE:
		f->sort = BRS_SORT_TITLE;
		return BRS_OK;
	}
	return BRS_ERR_INVALID;
}

int brs_notes(brs_lib_t *lib, const struct brs_note_query_t *query, brs_note_cb cb, void *arg) {
	struct brs_note_filter_t f;
	BRS_TRY(filter_in(query, &f));
	struct note_ctx c = {cb, arg, NULL};
	return brs_store_notes(lib->store, &f, note_thunk, &c);
}

int brs_note_count(brs_lib_t *lib, const struct brs_note_query_t *query, uint32_t *count) {
	struct brs_note_filter_t f;
	BRS_TRY(filter_in(query, &f));
	f.limit = f.offset = 0;
	size_t n;
	BRS_TRY(brs_store_note_count(lib->store, &f, &n));
	*count = n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
	return BRS_OK;
}

int brs_note_get(brs_lib_t *lib, const char *id, brs_note_cb cb, void *arg) {
	brs_id_t nid;
	BRS_TRY(api_note_id_in(id, &nid));
	struct note_ctx c = {cb, arg, NULL};
	return brs_store_note_get(lib->store, &nid, note_thunk, &c);
}

int brs_note_create(brs_lib_t *lib, const char *folder, const char *text, char id[BRS_ID_LEN + 1]) {
	brs_id_t fid, nid;
	BRS_TRY(api_id_in(folder, &fid));
	BRS_TRY(brs_store_note_create(lib->store, &fid, text ? text : "", text ? strlen(text) : 0, &nid));
	api_id_out(&nid, id);
	return BRS_OK;
}

int brs_note_move(brs_lib_t *lib, const char *id, const char *folder) {
	brs_id_t nid, fid;
	BRS_TRY(api_note_id_in(id, &nid));
	BRS_TRY(api_id_in(folder, &fid));
	return brs_store_note_move(lib->store, &nid, &fid);
}

int brs_note_pin(brs_lib_t *lib, const char *id, bool pinned) {
	brs_id_t nid;
	BRS_TRY(api_note_id_in(id, &nid));
	return brs_store_note_pin(lib->store, &nid, pinned);
}

int brs_note_trash(brs_lib_t *lib, const char *id) {
	brs_id_t nid;
	BRS_TRY(api_note_id_in(id, &nid));
	return brs_store_note_trash(lib->store, &nid);
}

int brs_note_restore(brs_lib_t *lib, const char *id) {
	brs_id_t nid;
	BRS_TRY(api_note_id_in(id, &nid));
	return brs_store_note_restore(lib->store, &nid);
}

int brs_note_purge(brs_lib_t *lib, const char *id) {
	brs_id_t nid;
	BRS_TRY(api_note_id_in(id, &nid));
	const int rc = brs_store_note_purge(lib->store, &nid);
	api_docs_settle(lib);
	return rc;
}

int brs_note_set_dates(brs_lib_t *lib, const char *id, int64_t created, int64_t updated) {
	brs_id_t nid;
	BRS_TRY(api_note_id_in(id, &nid));
	if (created <= 0 || updated < created)
		return BRS_ERR_INVALID;
	return brs_store_note_set_dates(lib->store, &nid, (uint64_t)created, (uint64_t)updated);
}

int brs_note_text(brs_lib_t *lib, const char *id, void (*cb)(void *arg, const char *text, size_t len), void *arg) {
	brs_id_t nid;
	BRS_TRY(api_note_id_in(id, &nid));
	brs_buf_t text = BRS_BUF_INIT;
	int rc		   = brs_store_note_text(lib->store, &nid, &text);
	if (rc >= 0) {
		cb(arg, text.len ? (const char *)text.data : "", text.len);
		rc = BRS_OK;
	}
	brs_buf_free(&text);
	return rc;
}


/* =========================================================
 * tags and search
 * ========================================================= */

struct tag_ctx {
	brs_tag_cb cb;
	void *arg;
};

static int tag_thunk(void *arg, const char *tag, uint32_t notes) {
	const struct tag_ctx *c	   = arg;
	const struct brs_tag_t pub = {.name = tag, .notes = notes};
	return c->cb(c->arg, &pub);
}

int brs_tags(brs_lib_t *lib, brs_tag_cb cb, void *arg) {
	struct tag_ctx c = {cb, arg};
	return brs_store_tags(lib->store, tag_thunk, &c);
}

struct search_ctx {
	brs_lib_t *lib;
	struct note_ctx note;
};

static int search_thunk(void *arg, const struct brs_search_hit_t *hit) {
	struct search_ctx *c = arg;
	c->note.snippet		 = hit->snippet;
	const int rc		 = brs_store_note_get(c->lib->store, &hit->note, note_thunk, &c->note);
	// a hit whose note went away meanwhile is skipped
	return rc == BRS_ERR_NOTFOUND ? 0 : rc;
}

int brs_search(brs_lib_t *lib, const char *query, uint32_t limit, brs_note_cb cb, void *arg) {
	if (!query)
		return BRS_ERR_INVALID;
	struct search_ctx c = {
			lib, {cb, arg, NULL}
	};
	const int rc = brs_store_search(lib->store, query, strlen(query), limit, false, search_thunk, &c);
	// nothing to search for is no error for the UI: no hits
	return rc == BRS_DONE ? BRS_OK : rc;
}


/* =========================================================
 * attachments
 * ========================================================= */

struct blob_ctx {
	brs_lib_t *lib;
	void (*cb)(void *arg, const struct brs_attachment_t *a);
	void *arg;
};

static int blob_thunk(void *arg, const struct brs_blob_info_t *b) {
	const struct blob_ctx *c = arg;
	char id[BRS_ID_LEN + 1];
	api_id_out(&b->id, id);
	brs_buf_t path = BRS_BUF_INIT, thumb = BRS_BUF_INIT;
	// the file only if it is decrypted already (then this returns at once); the thumbnail is
	// small. Not downloaded yet (BRS_ERR_MISSING) is a NULL path; other errors too, the UI
	// shows a placeholder either way
	const bool have = b->cached && brs_store_blob_open(c->lib->store, &b->id, &path) >= 0 && brs_buf_cstr(&path) >= 0;
	const bool have_thumb =
			!brs_id_is_zero(&b->thumb) && brs_store_blob_open(c->lib->store, &b->thumb, &thumb) >= 0 && brs_buf_cstr(&thumb) >= 0;
	const struct brs_attachment_t pub = {
			.id		= id,
			.name	= b->name,
			.mime	= b->mime,
			.size	= b->size,
			.width	= b->width,
			.height = b->height,
			.thumb	= have_thumb ? (const char *)thumb.data : NULL,
			.path	= have ? (const char *)path.data : NULL,
			.local	= b->local,
			.cached = have,
	};
	c->cb(c->arg, &pub);
	brs_buf_free(&path);
	brs_buf_free(&thumb);
	return 0;
}

int brs_attachment_get(brs_lib_t *lib, const char *id, void (*cb)(void *arg, const struct brs_attachment_t *a), void *arg) {
	brs_id_t bid;
	BRS_TRY(api_note_id_in(id, &bid));
	struct blob_ctx c = {lib, cb, arg};
	return brs_store_blob_get(lib->store, &bid, blob_thunk, &c);
}

static int known(void *arg, const struct brs_blob_info_t *b) { return 0; }

int brs_attachment_open(brs_lib_t *lib, const char *id, void (*cb)(void *arg, const char *path), void *arg) {
	brs_id_t bid;
	BRS_TRY(api_note_id_in(id, &bid));
	BRS_TRY(brs_store_blob_get(lib->store, &bid, known, NULL));
	brs_buf_t path = BRS_BUF_INIT;
	const int rc   = brs_store_blob_open(lib->store, &bid, &path);
	if (rc >= 0)
		cb(arg, (const char *)path.data);
	brs_buf_free(&path);
	return rc < 0 ? rc : BRS_OK;
}

int brs_lib_cache_trim(brs_lib_t *lib, uint64_t max_bytes) { return brs_store_blob_cache_trim(lib->store, max_bytes); }
