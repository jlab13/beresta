#ifndef BRS_API_API_H
#define BRS_API_API_H

#include <beresta/beresta.h>

#include "crypto/crypto.h"
#include "store/store.h"
#include "util/buf.h"
#include "util/id.h"


/* =========================================================
 * internals of libberesta shared by its files
 * ========================================================= */

_Static_assert(BRS_KEY_LEN == BRS_KEY_BYTES, "the public key length is the crypto one");
_Static_assert(BRS_ID_LEN == BRS_ID_HEX_LEN, "public ids are the hex of brs_id_t");

struct brs_lib_t {
	brs_store_t *store;
	uint8_t key[BRS_KEY_BYTES];
	uint64_t (*clock)(void);
	brs_change_cb cb;
	void *cb_arg;
};

// a public id: NULL or "" is the zero id (the default folder); else exactly 32 hex characters
int api_id_in(const char *hex, brs_id_t *id);
// a note id: never zero
int api_note_id_in(const char *hex, brs_id_t *id);
// the zero id becomes ""
void api_id_out(const brs_id_t *id, char out[BRS_ID_LEN + 1]);

#endif // BRS_API_API_H
