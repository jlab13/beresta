#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "api/api.h"
#include "sync/sync.h"
#include "transport/transport.h"
#include "util/common.h"


/* =========================================================
 * the engine of a library
 * ========================================================= */

static int engine(brs_lib_t *lib) {
	if (lib->sync)
		return BRS_OK;
	brs_store_host(lib->store, &lib->host);
	brs_buf_t name = BRS_BUF_INIT;
	int rc		   = brs_store_kv_get(lib->store, "device_name", &name);
	if (rc == BRS_ERR_NOTFOUND)
		rc = BRS_OK;
	if (rc >= 0)
		rc = brs_buf_cstr(&name);
	if (rc >= 0) {
		const struct brs_sync_cfg_t cfg = {
				.master_key	 = lib->key,
				.device		 = brs_store_device(lib->store),
				.device_name = name.len ? (const char *)name.data : NULL,
				.host		 = &lib->host,
		};
		rc = brs_sync_new(&lib->sync, &cfg);
	}
	brs_buf_free(&name);
	return rc < 0 ? rc : BRS_OK;
}

void api_sync_free(brs_lib_t *lib) {
	brs_sync_free(lib->sync);
	lib->sync = NULL;
	free(lib->out);
	lib->out   = NULL;
	lib->n_out = lib->cap_out = 0;
	brs_storage_free(lib->storage);
	lib->storage = NULL;
	free(lib->storage_uri);
	lib->storage_uri = NULL;
}

/* =========================================================
 * a restored backup
 *
 * A database that comes back from a backup and writes before it syncs reuses the sequence
 * numbers of ops the storage has from its lost future: the store refuses to sync then
 * (BRS_ERR_CONFLICT) and records the fork. Within the round the library moves the store to a
 * new device id (brs_store_rehome: the local ops are made again under it, the lost ones come in
 * as another device's), drops the engine, whose state was the old device's, and runs the round
 * again with a new one. The requests of the old engine must all be back first: the new one
 * numbers its requests from 1 again. Once per round: a second fork ends it.
 * ========================================================= */

static void round_begin(brs_lib_t *lib, unsigned flags) {
	lib->round_flags = flags;
	lib->rehome_due	 = false;
	lib->rehomed	 = false;
	lib->round_err	 = 0;
}

// the round ended with rc: is it a fork this round can leave?
static bool forked(brs_lib_t *lib, int rc) {
	bool diverged = false;
	return rc == BRS_ERR_CONFLICT && !lib->rehomed && brs_store_diverged(lib->store, &diverged) >= 0 && diverged;
}

// a new device id and a new engine; begin its round unless the caller does (brs_transport_sync)
static int rehome(brs_lib_t *lib, bool begin) {
	lib->rehome_due = false;
	lib->rehomed	= true;
	uint64_t device;
	int rc = brs_store_rehome(lib->store, &device);
	if (rc >= 0) {
		brs_sync_free(lib->sync);
		lib->sync = NULL;
		rc		  = engine(lib);
	}
	// the store loaded the touched notes again: each view gets the whole text, the Edit menu
	// loses its undo
	api_docs_settle(lib);
	if (rc >= 0 && begin)
		rc = brs_sync_begin(lib->sync, lib->round_flags);
	if (rc < 0)
		lib->round_err = rc;
	return rc;
}

static void out_remove(brs_lib_t *lib, uint32_t id) {
	for (size_t i = 0; i < lib->n_out; i++)
		if (lib->out[i] == id) {
			lib->out[i] = lib->out[--lib->n_out];
			return;
		}
}


/* =========================================================
 * the round of the platform (Apple)
 * ========================================================= */

int brs_lib_sync_begin(brs_lib_t *lib, unsigned flags) {
	if (lib->worker)
		return BRS_ERR_STATE;
	BRS_TRY(engine(lib));
	BRS_TRY(brs_sync_begin(lib->sync, flags));
	round_begin(lib, flags);
	return BRS_OK;
}

int brs_lib_sync_next(brs_lib_t *lib, struct brs_req_t *req) {
	// the requests of a worker's round are the worker's
	if (!lib->sync || lib->worker)
		return BRS_ERR_STATE;
	for (;;) {
		if (lib->rehome_due) {
			if (lib->n_out)
				return BRS_WAIT;
			BRS_TRY(rehome(lib, true));
		}
		// room for the id first: a request handed out is always tracked
		if (lib->n_out == lib->cap_out) {
			const size_t cap = lib->cap_out ? lib->cap_out * 2 : 8;
			uint32_t *out	 = realloc(lib->out, cap * sizeof *out);
			if (!out)
				return BRS_ERR_NOMEM;
			lib->out	 = out;
			lib->cap_out = cap;
		}
		const int rc = brs_sync_next(lib->sync, req);
		if (rc == BRS_OK)
			lib->out[lib->n_out++] = req->id;
		if (forked(lib, rc)) {
			lib->rehome_due = true;
			continue;
		}
		// waiting is no error for the platform: a positive status (Swift sees it as such)
		return rc == BRS_ERR_BUSY ? BRS_WAIT : rc;
	}
}

int brs_lib_sync_complete(brs_lib_t *lib, uint32_t id, const struct brs_resp_t *resp) {
	if (!lib->sync || lib->worker)
		return BRS_ERR_STATE;
	if (!resp)
		return BRS_ERR_INVALID;
	out_remove(lib, id);
	int rc = brs_sync_complete(lib->sync, id, resp);
	api_docs_settle(lib);
	// the round goes on under a new device id (brs_lib_sync_next() sees to it)
	if (forked(lib, rc))
		rc = BRS_OK;
	return rc;
}

int brs_lib_sync_result(brs_lib_t *lib, struct brs_sync_stats_t *stats) {
	struct brs_sync_stats_t ignored;
	if (!stats)
		stats = &ignored;
	memset(stats, 0, sizeof *stats);
	const int rc = lib->sync ? brs_sync_result(lib->sync, stats) : BRS_OK;
	return lib->round_err < 0 ? lib->round_err : rc;
}

void brs_lib_sync_cancel(brs_lib_t *lib) {
	if (lib->sync)
		brs_sync_cancel(lib->sync);
	lib->rehome_due = false;
	api_worker_stop(lib);
}

void brs_lib_sync_tag(brs_lib_t *lib, char tag[BRS_SYNC_TAG_LEN + 1]) {
	if (engine(lib) < 0) {
		tag[0] = 0;
		return;
	}
	brs_sync_tag(lib->sync, tag);
}

void brs_lib_relay_secret(brs_lib_t *lib, char secret[BRS_RELAY_SECRET_LEN + 1]) {
	uint8_t sub[BRS_KEY_BYTES];
	_Static_assert(BRS_RELAY_SECRET_LEN == 2 * BRS_KEY_BYTES, "the secret is the hex of a subkey");
	if (brs_subkey(lib->key, BRS_SUBKEY_RELAY, sub) < 0) {
		secret[0] = 0;
		return;
	}
	brs_hex(sub, sizeof sub, secret);
	secret[BRS_RELAY_SECRET_LEN] = 0;
	brs_wipe(sub, sizeof sub);
}


/* =========================================================
 * storages of the desktop
 * ========================================================= */

struct brs_storage_t {
	brs_transport_t *t;
};

// a relay URI without credentials gets the secret as its user part: relays://<secret>@host
static int with_secret(const char *uri, const char *secret, brs_buf_t *out) {
	const char *rest = NULL;
	if (!strncmp(uri, "relay://", 8))
		rest = uri + 8;
	else if (!strncmp(uri, "relays://", 9))
		rest = uri + 9;
	const char *slash	= rest ? strchr(rest, '/') : NULL;
	const char *at		= rest ? strchr(rest, '@') : NULL;
	const bool has_user = at && (!slash || at < slash);
	if (!rest || has_user || !secret || !*secret || getenv("BERESTA_RELAY_SECRET"))
		return brs_buf_append(out, uri, strlen(uri) + 1);
	return brs_buf_printf(out, "%.*s%s@%s", (int)(rest - uri), uri, secret, rest) < 0 ? BRS_ERR_NOMEM : brs_buf_put_u8(out, 0);
}

int brs_storage_open(const char *uri, const char *relay_secret, brs_storage_t **out) {
	if (!uri || !out)
		return BRS_ERR_INVALID;
	brs_storage_t *st = calloc(1, sizeof *st);
	if (!st)
		return BRS_ERR_NOMEM;
	brs_buf_t full = BRS_BUF_INIT;
	int rc		   = with_secret(uri, relay_secret, &full);
	if (rc >= 0)
		rc = brs_transport_open(&st->t, (const char *)full.data);
	brs_wipe(full.data, full.cap);
	brs_buf_free(&full);
	if (rc < 0) {
		free(st);
		return rc;
	}
	*out = st;
	return BRS_OK;
}

void brs_storage_free(brs_storage_t *st) {
	if (!st)
		return;
	brs_transport_free(st->t);
	free(st);
}

int brs_storage_exec(brs_storage_t *st, const struct brs_req_t *req, struct brs_resp_t *resp) {
	return brs_transport_exec(st->t, req, resp);
}

int brs_storage_listen(brs_storage_t *st, int (*on_poke)(void *arg, const char *from), void *arg, volatile int *stop) {
	return brs_transport_listen(st->t, on_poke, arg, stop);
}

int brs_lib_sync(brs_lib_t *lib, const char *uri, unsigned flags, struct brs_sync_stats_t *stats) {
	if (!uri)
		return BRS_ERR_INVALID;
	if (lib->worker)
		return BRS_ERR_STATE;
	BRS_TRY(engine(lib));
	// the storage is kept between rounds: its connections stay open
	if (!lib->storage || strcmp(lib->storage_uri, uri)) {
		brs_storage_free(lib->storage);
		lib->storage = NULL;
		free(lib->storage_uri);
		lib->storage_uri = strdup(uri);
		if (!lib->storage_uri)
			return BRS_ERR_NOMEM;
		char secret[BRS_RELAY_SECRET_LEN + 1];
		brs_lib_relay_secret(lib, secret);
		const int rc = brs_storage_open(uri, secret, &lib->storage);
		brs_wipe(secret, sizeof secret);
		if (rc < 0)
			return rc;
	}
	round_begin(lib, flags);
	int rc = brs_transport_sync(lib->storage->t, lib->sync, flags);
	// a fork: once more under the new device id (the transport completed what it was given)
	if (forked(lib, rc) && (rc = rehome(lib, false)) >= 0)
		rc = brs_transport_sync(lib->storage->t, lib->sync, flags);
	api_docs_settle(lib);
	const int result = brs_lib_sync_result(lib, stats);
	return rc < 0 ? rc : result;
}


/* =========================================================
 * a round on a worker thread (the desktop)
 *
 * The library stays on its own thread (the UI's); one worker performs the requests with the
 * storage, in the order they were handed out. A request is copied for the worker, as the engine
 * forgets it when the round ends early, and its response is copied back, as the storage's lasts
 * only until its next request. The worker calls wake after each response; brs_lib_sync_pump() on
 * the library's thread completes them and hands out what comes next.
 * ========================================================= */

struct job_t {
	struct job_t *next;
	struct brs_req_t req;	// pointing into req_mem
	struct brs_resp_t resp; // pointing into resp_mem
	char *req_mem, *resp_mem;
};

struct api_worker_t {
	brs_storage_t *st;
	void (*wake)(void *arg);
	void *arg;
	pthread_t thread;
	pthread_mutex_t mu;
	pthread_cond_t cv;
	// under mu
	struct job_t *todo, **todo_end; // for the worker
	struct job_t *done, **done_end; // for the library's thread
	bool busy;						// the worker is performing a request
	bool stop;						// the worker is to end
	// the same for the request it may be performing (the transport reads it without mu)
	volatile int abort;
	// the library's thread only: the engine's round is over, nothing more is handed out
	bool over;
};

static size_t str_size(const char *s) { return s ? strlen(s) + 1 : 0; }

static void *put(char **at, const void *src, size_t len) {
	char *d = *at;
	if (len)
		memcpy(d, src, len);
	*at += len;
	return d;
}

static const char *put_str(char **at, const char *s) { return s ? put(at, s, strlen(s) + 1) : NULL; }

static int req_copy(struct job_t *j, const struct brs_req_t *src) {
	const size_t size = str_size(src->path) + (src->body ? src->body_len : 0) + str_size(src->body_path) + str_size(src->if_none_match) +
						str_size(src->save_path);
	char *at = j->req_mem = malloc(size ? size : 1);
	if (!at)
		return BRS_ERR_NOMEM;
	j->req				 = *src;
	j->req.path			 = put_str(&at, src->path);
	j->req.body			 = src->body ? put(&at, src->body, src->body_len) : NULL;
	j->req.body_path	 = put_str(&at, src->body_path);
	j->req.if_none_match = put_str(&at, src->if_none_match);
	j->req.save_path	 = put_str(&at, src->save_path);
	return BRS_OK;
}

static int resp_copy(struct job_t *j, const struct brs_resp_t *src) {
	const size_t n_entries = src->entries ? src->n_entries : 0;
	if (n_entries > SIZE_MAX / 2 / sizeof *src->entries)
		return BRS_ERR_NOMEM;
	size_t size = n_entries * sizeof *src->entries + (src->body ? src->body_len : 0) + str_size(src->etag);
	for (size_t i = 0; i < n_entries; i++)
		size += str_size(src->entries[i].name) + str_size(src->entries[i].etag);
	char *at = j->resp_mem = malloc(size ? size : 1);
	if (!at)
		return BRS_ERR_NOMEM;
	// the entries first: malloc's alignment is theirs
	struct brs_list_entry_t *entries = n_entries ? put(&at, src->entries, n_entries * sizeof *entries) : NULL;
	for (size_t i = 0; i < n_entries; i++) {
		entries[i].name = put_str(&at, src->entries[i].name);
		entries[i].etag = put_str(&at, src->entries[i].etag);
	}
	j->resp			  = *src;
	j->resp.entries	  = entries;
	j->resp.n_entries = n_entries;
	j->resp.body	  = src->body ? put(&at, src->body, src->body_len) : NULL;
	j->resp.etag	  = put_str(&at, src->etag);
	return BRS_OK;
}

static void jobs_free(struct job_t *j) {
	while (j) {
		struct job_t *next = j->next;
		free(j->req_mem);
		free(j->resp_mem);
		free(j);
		j = next;
	}
}

static void *worker_main(void *arg) {
	struct api_worker_t *w = arg;
	pthread_mutex_lock(&w->mu);
	for (;;) {
		while (!w->todo && !w->stop)
			pthread_cond_wait(&w->cv, &w->mu);
		if (w->stop)
			break;
		struct job_t *j = w->todo;
		if (!(w->todo = j->next))
			w->todo_end = &w->todo;
		j->next = NULL;
		w->busy = true;
		pthread_mutex_unlock(&w->mu);

		struct brs_resp_t resp;
		const int rc = brs_storage_exec(w->st, &j->req, &resp);
		if (rc < 0 && resp.status)
			resp = (struct brs_resp_t){.err = rc};
		if (resp_copy(j, &resp) < 0) {
			free(j->resp_mem);
			j->resp_mem = NULL;
			j->resp		= (struct brs_resp_t){.err = BRS_ERR_NOMEM};
		}

		pthread_mutex_lock(&w->mu);
		*w->done_end	   = j;
		w->done_end		   = &j->next;
		w->busy			   = false;
		const bool stopped = w->stop;
		pthread_mutex_unlock(&w->mu);
		// outside the lock: wake may well take locks of its own (g_idle_add)
		if (!stopped)
			w->wake(w->arg);
		pthread_mutex_lock(&w->mu);
	}
	pthread_mutex_unlock(&w->mu);
	return NULL;
}

void api_worker_stop(brs_lib_t *lib) {
	struct api_worker_t *w = lib->worker;
	if (!w)
		return;
	pthread_mutex_lock(&w->mu);
	w->stop	 = true;
	w->abort = 1;
	pthread_cond_signal(&w->cv);
	pthread_mutex_unlock(&w->mu);
	// a request in flight is given up within a second (it would hold this thread, the UI's,
	// until its timeouts: half a minute without a network)
	pthread_join(w->thread, NULL);
	brs_transport_set_stop(w->st->t, NULL);
	jobs_free(w->todo);
	jobs_free(w->done);
	pthread_cond_destroy(&w->cv);
	pthread_mutex_destroy(&w->mu);
	free(w);
	lib->worker = NULL;
}

// a request for the worker; one that cannot be copied fails at once
static int hand_out(brs_lib_t *lib, struct api_worker_t *w, const struct brs_req_t *req) {
	struct job_t *j = calloc(1, sizeof *j);
	if (!j || req_copy(j, req) < 0) {
		jobs_free(j);
		const struct brs_resp_t fail = {.err = BRS_ERR_NOMEM};
		return brs_sync_complete(lib->sync, req->id, &fail);
	}
	pthread_mutex_lock(&w->mu);
	*w->todo_end = j;
	w->todo_end	 = &j->next;
	pthread_cond_signal(&w->cv);
	pthread_mutex_unlock(&w->mu);
	return BRS_OK;
}

// the engine took an error that ends the round: its next request call finishes the round (the
// result, the requests still out become late ones)
static void round_failed(brs_lib_t *lib, struct api_worker_t *w) {
	struct brs_req_t req;
	if (brs_sync_next(lib->sync, &req) == BRS_OK)
		brs_sync_cancel(lib->sync); // never: an engine with an error hands nothing out
	w->over = true;
}

// responses for the engine; those of an ended round only free their requests
static void complete_jobs(brs_lib_t *lib, struct api_worker_t *w, struct job_t *done) {
	for (struct job_t *j = done; j; j = j->next)
		if (brs_sync_complete(lib->sync, j->req.id, &j->resp) < 0 && !w->over)
			round_failed(lib, w);
	jobs_free(done);
}

int brs_lib_sync_pump(brs_lib_t *lib) {
	struct api_worker_t *w = lib->worker;
	if (!w)
		return BRS_DONE;
	if (lib->delivering)
		return BRS_ERR_STATE;
	// the responses that arrived
	pthread_mutex_lock(&w->mu);
	struct job_t *done = w->done;
	w->done			   = NULL;
	w->done_end		   = &w->done;
	pthread_mutex_unlock(&w->mu);
	complete_jobs(lib, w, done);
	// what comes next
	while (!w->over) {
		struct brs_req_t req;
		const int rc = brs_sync_next(lib->sync, &req);
		if (rc == BRS_ERR_BUSY)
			break;
		if (rc != BRS_OK)
			w->over = true; // over (BRS_DONE) or failed: brs_lib_sync_result() says which
		else if (hand_out(lib, w, &req) < 0)
			round_failed(lib, w);
	}
	api_docs_settle(lib);
	if (!w->over)
		return BRS_WAIT;
	// the round is over: what was not started is dropped, a request in flight is waited for;
	// the engine has them as late requests, which their completion frees
	pthread_mutex_lock(&w->mu);
	struct job_t *todo = w->todo;
	w->todo			   = NULL;
	w->todo_end		   = &w->todo;
	done			   = w->done;
	w->done			   = NULL;
	w->done_end		   = &w->done;
	const bool busy	   = w->busy;
	pthread_mutex_unlock(&w->mu);
	for (struct job_t *j = todo; j; j = j->next)
		j->resp = (struct brs_resp_t){.err = BRS_ERR_STATE};
	complete_jobs(lib, w, todo);
	complete_jobs(lib, w, done);
	if (busy)
		return BRS_WAIT;
	// the worker is idle and holds nothing of the old engine: a fork can start over
	if (forked(lib, brs_sync_result(lib->sync, NULL)) && rehome(lib, true) >= 0) {
		w->over = false;
		return brs_lib_sync_pump(lib);
	}
	api_worker_stop(lib);
	return BRS_DONE;
}

int brs_lib_sync_start(brs_lib_t *lib, brs_storage_t *st, unsigned flags, void (*wake)(void *arg), void *arg) {
	if (!st || !wake)
		return BRS_ERR_INVALID;
	if (lib->worker || lib->delivering)
		return BRS_ERR_STATE;
	BRS_TRY(engine(lib));
	struct api_worker_t *w = calloc(1, sizeof *w);
	if (!w)
		return BRS_ERR_NOMEM;
	w->st		= st;
	w->wake		= wake;
	w->arg		= arg;
	w->todo_end = &w->todo;
	w->done_end = &w->done;
	if (pthread_mutex_init(&w->mu, NULL)) {
		free(w);
		return BRS_ERR_NOMEM;
	}
	if (pthread_cond_init(&w->cv, NULL)) {
		pthread_mutex_destroy(&w->mu);
		free(w);
		return BRS_ERR_NOMEM;
	}
	int rc = brs_sync_begin(lib->sync, flags);
	if (rc >= 0)
		round_begin(lib, flags);
	if (rc >= 0)
		brs_transport_set_stop(st->t, &w->abort);
	if (rc >= 0 && pthread_create(&w->thread, NULL, worker_main, w)) {
		brs_sync_cancel(lib->sync);
		rc = BRS_ERR_NOMEM;
	}
	if (rc < 0) {
		brs_transport_set_stop(st->t, NULL);
		pthread_cond_destroy(&w->cv);
		pthread_mutex_destroy(&w->mu);
		free(w);
		return rc;
	}
	lib->worker = w;
	return brs_lib_sync_pump(lib);
}
