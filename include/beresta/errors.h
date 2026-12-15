#ifndef BERESTA_ERRORS_H
#define BERESTA_ERRORS_H

#ifdef __cplusplus
extern "C" {
#endif


// return codes of every brs_* function that returns int: 0 or a positive status is success,
// a negative value an error
enum brs_err_t {
	BRS_OK	 = 0,
	BRS_DONE = 1, // success, and nothing more to do (an iterator ran out, a sync round is over)

	BRS_ERR_NOMEM	 = -1,	// out of memory
	BRS_ERR_INVALID	 = -2,	// bad argument
	BRS_ERR_CORRUPT	 = -3,	// malformed encoded data
	BRS_ERR_CRYPTO	 = -4,	// authentication failed: wrong key or tampered data
	BRS_ERR_NOTFOUND = -5,	// no such object
	BRS_ERR_IO		 = -6,	// local file error
	BRS_ERR_DB		 = -7,	// SQLite error
	BRS_ERR_MISSING	 = -8,	// causal dependencies not applied yet: retry after more data
	BRS_ERR_VERSION	 = -9,	// unsupported format version
	BRS_ERR_BUSY	 = -10, // waiting for something (e.g. sync requests in flight)
	BRS_ERR_RANGE	 = -11, // position or length out of range
	BRS_ERR_STATE	 = -12, // call not valid in the current state
	BRS_ERR_NET		 = -13, // transport failed (connection, timeout, HTTP 5xx)
	BRS_ERR_AUTH	 = -14, // remote storage rejected the credentials
	BRS_ERR_CONFLICT = -15, // a precondition failed (ETag)
};

// a static English description of a return code
const char *brs_strerror(int err);


#ifdef __cplusplus
}
#endif

#endif // BERESTA_ERRORS_H
