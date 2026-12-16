#ifndef BRS_SYNC_OBJ_H
#define BRS_SYNC_OBJ_H

#include "crypto/crypto.h"
#include "sync/sync.h"
#include "util/buf.h"
#include "util/vv.h"


/* =========================================================
 * objects of the sync storage (docs/format.md §3), internal to src/sync
 *
 * Every object but blobs is a 5-byte clear header {'B', 'R', version, kind, flags} and the
 * brs_seal() of its payload, with header || path as additional data: an object cannot be
 * moved to another path or kind. The payload is compressed with zstd before sealing when that
 * makes it smaller.
 * ========================================================= */

#define BRS_OBJ_VERSION 1
#define BRS_OBJ_HEADER_LEN 5
#define BRS_OBJ_FLAG_ZSTD 0x01
// the largest payload written or read: bounds the memory a decompression may take
#define BRS_OBJ_MAX_PAYLOAD ((size_t)64 << 20)
// the largest object that can open: header, nonce, tag and the largest payload
#define BRS_OBJ_MAX_LEN ((uint64_t)BRS_OBJ_HEADER_LEN + BRS_SEAL_OVERHEAD + BRS_OBJ_MAX_PAYLOAD)
// the greatest number of a segment or snapshot (exact in a double, as in JavaScript); a name
// with a greater one is not an object of the engine
#define BRS_OBJ_MAX_NUM ((uint64_t)1 << 53)
// the plaintext of v1/keycheck
#define BRS_KEYCHECK_TEXT "beresta keycheck v1"

enum brs_obj_kind_t {
	BRS_OBJ_KEYCHECK = 1,
	BRS_OBJ_MANIFEST = 2,
	BRS_OBJ_SEGMENT	 = 3,
	BRS_OBJ_SNAPSHOT = 4,
};

// append the object of payload at path to out; BRS_ERR_RANGE if the payload is too large
int brs_sync_seal(const uint8_t key[BRS_KEY_BYTES], enum brs_obj_kind_t kind, const char *path, const void *payload, size_t len,
		brs_buf_t *out);
// append the payload of the object data (read from path) to out: BRS_ERR_CORRUPT if it is not
// an object of kind, BRS_ERR_VERSION if it is of a newer format, BRS_ERR_CRYPTO if it does not
// open (another key, tampered, or moved from another path)
int brs_sync_open(const uint8_t key[BRS_KEY_BYTES], enum brs_obj_kind_t kind, const char *path, const void *data, size_t len,
		brs_buf_t *out);


/* =========================================================
 * manifest: what one device has on the storage
 * ========================================================= */

// one segment of the device: v1/d/<tag>/s/<n> holds the ops first..last
struct brs_sync_seg_t {
	uint64_t n;
	uint64_t first;
	uint64_t last;
	uint64_t size; // of the object in bytes
	brs_vv_t deps; // the device's applied vector when it was made, itself excluded
};

// the latest snapshot of the device: v1/d/<tag>/p/<n>, n == 0 if none
struct brs_sync_snap_t {
	uint64_t n;
	uint64_t size;
	uint64_t time; // wall clock ms when it was made
	brs_vv_t covers;
};

struct brs_sync_manifest_t {
	uint64_t device;
	uint64_t gen;  // grows with every write of the manifest
	uint64_t time; // wall clock ms of the write
	brs_buf_t name;
	brs_vv_t applied;			 // what the device has applied, its own ops included
	struct brs_sync_seg_t *segs; // ordered by seq, contiguous
	size_t n_segs;
	size_t cap_segs;
	struct brs_sync_snap_t snap;
};

void brs_sync_manifest_init(struct brs_sync_manifest_t *m);
void brs_sync_manifest_free(struct brs_sync_manifest_t *m);
int brs_sync_manifest_copy(struct brs_sync_manifest_t *dst, const struct brs_sync_manifest_t *src);
// insert a segment before index at (n_segs appends); deps is copied
int brs_sync_manifest_insert(struct brs_sync_manifest_t *m, size_t at, uint64_t n, uint64_t first, uint64_t last, uint64_t size,
		const brs_vv_t *deps);
// remove count segments from index at
void brs_sync_manifest_remove(struct brs_sync_manifest_t *m, size_t at, size_t count);
int brs_sync_manifest_encode(const struct brs_sync_manifest_t *m, brs_buf_t *out);
// replaces the content of m; BRS_ERR_CORRUPT if malformed
int brs_sync_manifest_decode(struct brs_sync_manifest_t *m, const void *data, size_t len);


/* =========================================================
 * segment: a run of ops of one device
 * ========================================================= */

struct brs_sync_segment_t {
	uint64_t device;
	uint64_t first;
	uint64_t last;
	brs_vv_t deps;
	struct brs_op_t *ops; // their data points into the decoded payload
	size_t n_ops;
};

// append one op to ops, the op part of a segment being built
int brs_sync_segment_put_op(brs_buf_t *ops, uint64_t span, const void *data, size_t len);
// a segment payload from the op part
int brs_sync_segment_encode(uint64_t device, uint64_t first, uint64_t last, const brs_vv_t *deps, size_t n_ops, const brs_buf_t *ops,
		brs_buf_t *out);
// decode a payload; seg->ops point into data, which must outlive them
int brs_sync_segment_decode(struct brs_sync_segment_t *seg, const void *data, size_t len);
void brs_sync_segment_free(struct brs_sync_segment_t *seg);


/* =========================================================
 * snapshot: the whole state of a device
 * ========================================================= */

int brs_sync_snapshot_encode(uint64_t device, const brs_vv_t *covers, const void *data, size_t len, brs_buf_t *out);
// *state points into payload
int brs_sync_snapshot_decode(const void *payload, size_t len, uint64_t *device, brs_vv_t *covers, const uint8_t **state, size_t *state_len);

#endif // BRS_SYNC_OBJ_H
