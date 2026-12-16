#ifndef BERESTA_SYNC_H
#define BERESTA_SYNC_H

/* =========================================================
 * Beresta: the types of sync that a platform sees (included by beresta.h)
 *
 * On Apple the platform performs the storage requests of the sync engine itself (URLSession):
 * brs_lib_sync_next() hands out a struct brs_req_t, the platform answers with a struct
 * brs_resp_t through brs_lib_sync_complete(). The desktop performs them with libcurl:
 * brs_lib_sync_start() on a worker thread, or brs_lib_sync() blocking.
 * ========================================================= */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <beresta/errors.h>

#ifdef __cplusplus
extern "C" {
#endif

BRS_ASSUME_NONNULL_BEGIN


/* =========================================================
 * requests of the sync engine to a storage, and their responses
 *
 * The engine does no I/O (sans-IO): it hands out requests, the platform performs them (URLSession
 * on Apple, src/transport with libcurl on Linux and in the CLI) and hands back the responses.
 * A storage is a tree of immutable or owner-only objects under one root; paths are relative to
 * it, '/'-separated, from the characters [a-z0-9._-] and '/', never starting with '/'.
 * ========================================================= */

enum BRS_CLOSED_ENUM brs_req_kind_t {
	BRS_REQ_GET = 1, // read an object
	BRS_REQ_PUT,	 // write an object (whole)
	BRS_REQ_DELETE,	 // delete an object; deleting a missing one is a success
	BRS_REQ_LIST,	 // the immediate children of a directory path (ending in '/')
	BRS_REQ_NOTIFY,	 // tell the other devices that new data is there (realtime relay): path is
					 // "", body the JSON {"from":"<tag>"}; a transport without a relay
					 // completes it at once with status 204
};

// filled by brs_lib_sync_next(); its pointers stay valid until the request is completed (or the
// round ends). They are nullable for Swift's sake (a zero brs_req_t()); path is never NULL
struct brs_req_t {
	uint32_t id; // to pass back to brs_lib_sync_complete()
	enum brs_req_kind_t kind;
	const char *BRS_NULLABLE path;

	// PUT: the body is in memory, or in the file body_path (blobs)
	const uint8_t *BRS_NULLABLE body;
	size_t body_len;
	const char *BRS_NULLABLE body_path;
	// PUT: only if the object does not exist yet (If-None-Match: *): status 412 if it does. A
	// transport that cannot do it atomically checks first and then writes
	bool create_only;

	// GET: the ETag the engine has; the transport may answer 304 (or ignore it and send 200)
	const char *BRS_NULLABLE if_none_match;
	// GET: write the body to this file instead of memory (blobs), only on status 200: after any
	// other outcome the file does not exist
	const char *BRS_NULLABLE save_path;
	// GET, LIST: the most bytes the engine accepts for the body (an object's or blob's largest
	// possible size); a transport stops reading beyond it and fails the request with status 0
	// and BRS_ERR_RANGE, so a hostile storage cannot exhaust memory or disk. 0: no limit
	uint64_t max_len;
};

struct brs_list_entry_t {
	const char *name; // a child name, with a trailing '/' if it is a directory
	uint64_t size;
	const char *BRS_NULLABLE etag; // NULL if the storage has none
};

struct brs_resp_t {
	// HTTP-like: 200 ok (GET, PUT, LIST), 204 ok without body (DELETE, NOTIFY), 304 not
	// modified, 404 not found, 412 precondition failed; 0 if the request failed, then err says how.
	// Apple may pass the HTTP status of URLSession as it is: any 2xx is a success (201, 204 of
	// WebDAV), 401 and 403 end the round with BRS_ERR_AUTH, 5xx with BRS_ERR_NET. A LIST is the
	// platform's to make: S3 ListObjectsV2 or WebDAV PROPFIND (207) parsed into entries, status 200
	int status;
	int err; // BRS_ERR_NET, BRS_ERR_AUTH, BRS_ERR_IO, ... when status is 0

	const uint8_t *BRS_NULLABLE body; // GET into memory; only read during brs_lib_sync_complete()
	size_t body_len;
	const char *BRS_NULLABLE etag; // GET, PUT: the ETag of the object, NULL if the storage has none

	const struct brs_list_entry_t *BRS_NULLABLE entries; // LIST
	size_t n_entries;
};


enum BRS_FLAG_ENUM brs_sync_flags_t {
	BRS_SYNC_PULL	 = 1u << 0, // fetch and apply what the others wrote
	BRS_SYNC_PUSH	 = 1u << 1, // upload own ops and blobs
	BRS_SYNC_BLOBS	 = 1u << 2, // download wanted blobs
	BRS_SYNC_COMPACT = 1u << 3, // compact own segments, write a snapshot when due, delete garbage
	BRS_SYNC_ALL	 = 0xf,
};

struct brs_sync_stats_t {
	uint64_t ops_sent;
	uint64_t ops_applied;
	uint64_t bytes_up;
	uint64_t bytes_down;
	uint32_t requests;
	uint32_t devices; // other devices seen on the storage
	uint32_t pending; // segments fetched but waiting for their dependencies
	uint32_t skipped; // objects of other devices that were malformed or did not open: their
					  // device was skipped for the round (also bad blobs and own manifest)
};

// the directory name of a device on the storage: 16 hex digits of a keyed hash of its id
#define BRS_SYNC_TAG_LEN 16


BRS_ASSUME_NONNULL_END

#ifdef __cplusplus
}
#endif

#endif // BERESTA_SYNC_H
