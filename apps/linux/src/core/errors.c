#include "core/errors.h"

#include "core/i18n.h"


GQuark beresta_error_quark(void) { return g_quark_from_static_string("beresta-error"); }


const char *beresta_error_message(int rc) {
	switch (rc) {
	case BRS_ERR_NOMEM:
		return C_("Core", "Out of memory.");
	case BRS_ERR_CORRUPT:
		return C_("Core", "The data is damaged.");
	case BRS_ERR_CRYPTO:
		return C_("Core", "The database or the storage belongs to another library.");
	case BRS_ERR_NOTFOUND:
		return C_("Core", "It no longer exists.");
	case BRS_ERR_IO:
		return C_("Core", "The file could not be read or written. The disk may be full.");
	case BRS_ERR_DB:
		return C_("Core", "The database failed.");
	case BRS_ERR_MISSING:
		return C_("Core", "It has not been downloaded yet.");
	case BRS_ERR_VERSION:
		return C_("Core", "A newer version of Beresta is needed.");
	case BRS_ERR_BUSY:
		return C_("Core", "Another copy of Beresta holds the database. Try again.");
	case BRS_ERR_NET:
		return C_("Core", "The storage cannot be reached.");
	case BRS_ERR_AUTH:
		return C_("Core", "The storage refused the credentials.");
	case BRS_ERR_CONFLICT:
		return C_("Core", "A folder with this name already exists.");
	default:
		return NULL;
	}
}

GError *beresta_error_new(int rc) {
	const char *msg = beresta_error_message(rc);
	if (msg)
		return g_error_new_literal(BERESTA_ERROR, rc, msg);
	return g_error_new(BERESTA_ERROR, rc, C_("Core", "Something went wrong (%s)."), brs_strerror(rc));
}

gboolean beresta_check(int rc, GError **error) {
	if (rc >= 0)
		return TRUE;
	if (error)
		*error = beresta_error_new(rc);
	return FALSE;
}

int beresta_error_code(const GError *error) { return error && error->domain == BERESTA_ERROR ? error->code : 0; }
