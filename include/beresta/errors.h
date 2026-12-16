#ifndef BERESTA_ERRORS_H
#define BERESTA_ERRORS_H

/* =========================================================
 * Beresta: return codes, and the annotations of the public headers
 * ========================================================= */

// Swift (clang) reads nullability and closed enums from these; other compilers see nothing.
// Inside BRS_ASSUME_NONNULL_BEGIN ... END every pointer is non-null unless marked BRS_NULLABLE
#if defined(__clang__)
#define BRS_NULLABLE _Nullable
#define BRS_NONNULL _Nonnull
// (-Wpedantic calls _Nullable an extension: quiet inside the annotated part)
#define BRS_ASSUME_NONNULL_BEGIN                                                                                                           \
	_Pragma("clang diagnostic push") _Pragma("clang diagnostic ignored \"-Wnullability-extension\"") _Pragma("clang assume_nonnull begin")
#define BRS_ASSUME_NONNULL_END _Pragma("clang assume_nonnull end") _Pragma("clang diagnostic pop")
#else
#define BRS_NULLABLE
#define BRS_NONNULL
#define BRS_ASSUME_NONNULL_BEGIN
#define BRS_ASSUME_NONNULL_END
#endif

// enum BRS_CLOSED_ENUM x {...}: Swift imports it as an exhaustive enum; BRS_FLAG_ENUM as an
// OptionSet
#if defined(__has_attribute)
#if __has_attribute(enum_extensibility)
#define BRS_CLOSED_ENUM __attribute__((enum_extensibility(closed)))
#if __has_attribute(flag_enum)
#define BRS_FLAG_ENUM __attribute__((flag_enum, enum_extensibility(open)))
#endif
#endif
#endif
#ifndef BRS_CLOSED_ENUM
#define BRS_CLOSED_ENUM
#endif
#ifndef BRS_FLAG_ENUM
#define BRS_FLAG_ENUM
#endif

#ifdef __cplusplus
extern "C" {
#endif

BRS_ASSUME_NONNULL_BEGIN


// return codes of every brs_* function that returns int: 0 or a positive status is success,
// a negative value an error. In Swift: brs_err_t(rawValue: rc)
enum BRS_CLOSED_ENUM brs_err_t {
	BRS_OK	 = 0,
	BRS_DONE = 1, // success, and nothing more to do (an iterator ran out, a sync round is over)
	BRS_WAIT = 2, // success, not finished: call again after an event (a sync response arrived)

	BRS_ERR_NOMEM	 = -1,	// out of memory
	BRS_ERR_INVALID	 = -2,	// bad argument
	BRS_ERR_CORRUPT	 = -3,	// malformed encoded data
	BRS_ERR_CRYPTO	 = -4,	// authentication failed: wrong key or tampered data
	BRS_ERR_NOTFOUND = -5,	// no such object
	BRS_ERR_IO		 = -6,	// local file error (also: the disk is full)
	BRS_ERR_DB		 = -7,	// SQLite error
	BRS_ERR_MISSING	 = -8,	// causal dependencies not applied yet: retry after more data
	BRS_ERR_VERSION	 = -9,	// unsupported format version
	BRS_ERR_BUSY	 = -10, // the database is locked by another process (for over 5 s): retry later
	BRS_ERR_RANGE	 = -11, // position or length out of range
	BRS_ERR_STATE	 = -12, // call not valid in the current state
	BRS_ERR_NET		 = -13, // transport failed (connection, timeout, HTTP 5xx)
	BRS_ERR_AUTH	 = -14, // remote storage rejected the credentials
	BRS_ERR_CONFLICT = -15, // the name is taken (a folder of that name exists); a failed precondition
};

// a static English description of a return code
const char *brs_strerror(int err);


BRS_ASSUME_NONNULL_END

#ifdef __cplusplus
}
#endif

#endif // BERESTA_ERRORS_H
