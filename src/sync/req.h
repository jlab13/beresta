#ifndef BRS_SYNC_REQ_H
#define BRS_SYNC_REQ_H

#include "util/common.h"


/* =========================================================
 * requests of the sync engine to a storage, and their responses
 *
 * The engine does no I/O (sans-IO): it hands out requests, the platform performs them (URLSession
 * on Apple, src/transport with libcurl on Linux and in the CLI) and hands back the responses.
 * A storage is a tree of immutable or owner-only objects under one root; paths are relative to
 * it, '/'-separated, from the characters [a-z0-9._-] and '/', never starting with '/'.
 * ========================================================= */

enum brs_req_kind_t {
	BRS_REQ_GET = 1, // read an object
	BRS_REQ_PUT,	 // write an object (whole)
	BRS_REQ_DELETE,	 // delete an object; deleting a missing one is a success
	BRS_REQ_LIST,	 // the immediate children of a directory path (ending in '/')
	BRS_REQ_NOTIFY,	 // tell the other devices that new data is there (realtime relay): path is
					 // "", body the JSON {"from":"<tag>"}; a transport without a relay
					 // completes it at once with status 204
};

struct brs_req_t {
	uint32_t id; // to pass back to brs_sync_complete()
	enum brs_req_kind_t kind;
	const char *path;

	// PUT: the body is in memory, or in the file body_path (blobs)
	const uint8_t *body;
	size_t body_len;
	const char *body_path;
	// PUT: only if the object does not exist yet (If-None-Match: *): status 412 if it does. A
	// transport that cannot do it atomically checks first and then writes
	bool create_only;

	// GET: the ETag the engine has; the transport may answer 304 (or ignore it and send 200)
	const char *if_none_match;
	// GET: write the body to this file instead of memory (blobs), only on status 200: after any
	// other outcome the file does not exist
	const char *save_path;
};

struct brs_list_entry_t {
	const char *name; // a child name, with a trailing '/' if it is a directory
	uint64_t size;
	const char *etag; // NULL if the storage has none
};

struct brs_resp_t {
	// HTTP-like: 200 ok (GET, PUT, LIST), 204 ok without body (DELETE, NOTIFY), 304 not
	// modified, 404 not found, 412 precondition failed; 0 if the request failed, then err says how
	int status;
	int err; // BRS_ERR_NET, BRS_ERR_AUTH, BRS_ERR_IO, ... when status is 0

	const uint8_t *body; // GET into memory; valid until brs_sync_complete() returns
	size_t body_len;
	const char *etag; // GET, PUT: the ETag of the object, NULL if the storage has none

	const struct brs_list_entry_t *entries; // LIST
	size_t n_entries;
};

#endif // BRS_SYNC_REQ_H
