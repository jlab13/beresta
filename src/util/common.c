#include <sodium.h>

#include "util/common.h"


int brs_util_init(void) { return sodium_init() < 0 ? BRS_ERR_CRYPTO : BRS_OK; }

const char *brs_strerror(int err) {
	switch (err) {
	case BRS_OK:
		return "ok";
	case BRS_DONE:
		return "done";
	case BRS_WAIT:
		return "in progress: call again after the next event";
	case BRS_ERR_NOMEM:
		return "out of memory";
	case BRS_ERR_INVALID:
		return "invalid argument";
	case BRS_ERR_CORRUPT:
		return "malformed data";
	case BRS_ERR_CRYPTO:
		return "authentication failed (wrong key or tampered data)";
	case BRS_ERR_NOTFOUND:
		return "not found";
	case BRS_ERR_IO:
		return "file error";
	case BRS_ERR_DB:
		return "database error";
	case BRS_ERR_MISSING:
		return "causal dependencies missing";
	case BRS_ERR_VERSION:
		return "unsupported format version";
	case BRS_ERR_BUSY:
		return "in use (the database or the note is busy); try again";
	case BRS_ERR_RANGE:
		return "out of range";
	case BRS_ERR_STATE:
		return "invalid state";
	case BRS_ERR_NET:
		return "network error";
	case BRS_ERR_AUTH:
		return "access denied";
	case BRS_ERR_CONFLICT:
		return "conflict (it already exists or was changed meanwhile)";
	default:
		return err >= 0 ? "ok" : "unknown error";
	}
}
