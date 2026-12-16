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

void api_worker_stop(brs_lib_t *lib) { (void)lib; }

void api_sync_free(brs_lib_t *lib) {
	brs_sync_free(lib->sync);
	lib->sync = NULL;
	brs_storage_free(lib->storage);
	lib->storage = NULL;
	free(lib->storage_uri);
	lib->storage_uri = NULL;
}

int brs_lib_sync_begin(brs_lib_t *lib, unsigned flags) {
	BRS_TRY(engine(lib));
	return brs_sync_begin(lib->sync, flags);
}

int brs_lib_sync_next(brs_lib_t *lib, struct brs_req_t *req) {
	if (!lib->sync)
		return BRS_ERR_STATE;
	// waiting is no error for the platform: a positive status (Swift sees it as such)
	const int rc = brs_sync_next(lib->sync, req);
	return rc == BRS_ERR_BUSY ? BRS_WAIT : rc;
}

int brs_lib_sync_complete(brs_lib_t *lib, uint32_t id, const struct brs_resp_t *resp) {
	if (!lib->sync)
		return BRS_ERR_STATE;
	const int rc = brs_sync_complete(lib->sync, id, resp);
	api_docs_settle(lib);
	return rc;
}

int brs_lib_sync_result(brs_lib_t *lib, struct brs_sync_stats_t *stats) {
	if (!lib->sync) {
		if (stats)
			memset(stats, 0, sizeof *stats);
		return BRS_OK;
	}
	struct brs_sync_stats_t ignored;
	return brs_sync_result(lib->sync, stats ? stats : &ignored);
}

void brs_lib_sync_cancel(brs_lib_t *lib) {
	if (lib->sync)
		brs_sync_cancel(lib->sync);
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
	const int rc = brs_transport_sync(lib->storage->t, lib->sync, flags);
	api_docs_settle(lib);
	brs_lib_sync_result(lib, stats);
	return rc;
}
