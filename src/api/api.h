#ifndef BRS_API_API_H
#define BRS_API_API_H

#include <beresta/beresta.h>

#include "crypto/crypto.h"
#include "store/store.h"
#include "sync/sync.h"
#include "util/buf.h"
#include "util/id.h"


/* =========================================================
 * internals of libberesta shared by its files
 * ========================================================= */

_Static_assert(BRS_KEY_LEN == BRS_KEY_BYTES, "the public key length is the crypto one");
_Static_assert(BRS_ID_LEN == BRS_ID_HEX_LEN, "public ids are the hex of brs_id_t");

struct api_doc_t;
struct api_worker_t;

struct brs_lib_t {
	brs_store_t *store;
	uint8_t key[BRS_KEY_BYTES];
	uint64_t (*clock)(void);
	brs_change_cb cb;
	void *cb_arg;
	// the notes open in editors, one store document each (editor.c)
	struct api_doc_t *docs;
	// > 0 while a remote-edit callback runs: the mirrors of the editors are in the middle of a
	// batch of deltas, so calls that need them in step with the store are refused
	unsigned delivering;
	// sync: made on first use
	struct brs_sync_host_t host;
	brs_sync_t *sync;
	brs_storage_t *storage; // of brs_lib_sync(), kept for the next round to the same URI
	char *storage_uri;
	struct api_worker_t *worker; // the round of brs_lib_sync_start(), NULL if none
	// a round that finds this device's stream forked (a restored backup that wrote before it
	// synced) moves the store to a new device id and runs again with a new engine (sync.c)
	unsigned round_flags;
	bool rehome_due; // forked: rehome once the requests of brs_lib_sync_next() are back
	bool rehomed;	 // this round did already: a second fork ends it
	int round_err;	 // the error that ended the round in the library (a failed rehome), or 0
	uint32_t *out;	 // ids of the requests brs_lib_sync_next() handed out, not completed yet
	size_t n_out, cap_out;
};

// a public id: NULL or "" is the zero id (the default folder); else exactly 32 hex characters
int api_id_in(const char *hex, brs_id_t *id);
// a note id: never zero
int api_note_id_in(const char *hex, brs_id_t *id);
// the zero id becomes ""
void api_id_out(const brs_id_t *id, char out[BRS_ID_LEN + 1]);
// frees the engine and the storage of the library (the worker must be stopped)
void api_sync_free(brs_lib_t *lib);
// stops the worker of brs_lib_sync_start() and waits for it
void api_worker_stop(brs_lib_t *lib);

// after a call that may have changed open notes (sync, purge, maintain): editors whose mirror
// missed a change get the whole text, those whose undo state changed are told
void api_docs_settle(brs_lib_t *lib);
// brs_lib_close(): close the documents; their editors stay, detached (BRS_ERR_STATE)
void api_docs_close(brs_lib_t *lib);

#endif // BRS_API_API_H
