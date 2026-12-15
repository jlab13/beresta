#ifndef BRS_UTIL_COMMON_H
#define BRS_UTIL_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <beresta/errors.h>


#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

#define BRS_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

// propagate a negative return code
#define BRS_TRY(expr)                                                                                                                      \
	do {                                                                                                                                   \
		const int _rc = (expr);                                                                                                            \
		if (_rc < 0)                                                                                                                       \
			return _rc;                                                                                                                    \
	} while (0)

// libsodium's init, idempotent and thread-safe: every entry point that needs randomness or
// crypto calls it (brs_util_init() of util/common.c)
int brs_util_init(void);

#endif // BRS_UTIL_COMMON_H
