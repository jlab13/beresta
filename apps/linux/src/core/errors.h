#ifndef BERESTA_CORE_ERRORS_H
#define BERESTA_CORE_ERRORS_H

/* =========================================================
 * errors of the core as GError: domain BERESTA_ERROR, code = the core's return code
 * (enum brs_err_t), message for the user from the Core table
 * ========================================================= */

#include <glib.h>

#include <beresta/beresta.h>

#define BERESTA_ERROR (beresta_error_quark())
GQuark beresta_error_quark(void);

// the message a user reads for a return code of the core
const char *beresta_error_message(int rc);
GError *beresta_error_new(int rc);
// sets *error (if error) and returns FALSE when rc is negative
gboolean beresta_check(int rc, GError **error);
// the core's code of an error of BERESTA_ERROR, else 0
int beresta_error_code(const GError *error);

#endif // BERESTA_CORE_ERRORS_H
