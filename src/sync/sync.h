#ifndef BRS_SYNC_SYNC_H
#define BRS_SYNC_SYNC_H

#include "crypto/crypto.h"
#include "sync/req.h"
#include "util/buf.h"
#include "util/id.h"
#include "util/vv.h"


/* =========================================================
 * sync engine: encrypted per-device logs on a "dumb" storage (docs/design.md, docs/format.md)
 *
 * Every device writes only its own objects: immutable segments of its op stream and one
 * manifest that lists them. It reads the manifests and segments of the others and hands their
 * ops to the store in causal order. Nothing on the storage is ever written by two devices, so
 * there are no write conflicts, and any storage with get / put / delete / list works.
 * ========================================================= */

// one op of the stream of a device, encoded by the store; the engine moves it as it is. The ops
// of a device cover the seqs 1, 2, 3, ... without gaps: an op takes [seq, seq + span)
struct brs_op_t {
	uint64_t device;
	uint64_t seq;
	uint64_t span; // >= 1
	const uint8_t *data;
	size_t len;
};

typedef int (*brs_op_emit_cb)(void *arg, const struct brs_op_t *op);

// what the engine needs from the store
struct brs_sync_host_t {
	void *ctx;

	// own ops with seq > after, in seq order, through emit; stop and return its value when it
	// returns non-zero
	int (*own_ops)(void *ctx, uint64_t after, brs_op_emit_cb emit, void *arg);
	// apply the ops of one segment of another device, in order, all or nothing (one
	// transaction). Ops with seq <= what the store applied from that device are skipped. Own ops
	// come too when the store lacks some that are on the storage (its database lost its last
	// commits or came back from a backup): the store takes them like others' and must make no
	// new own op until it has them all (else a seq would be taken twice). With own_sent, own ops
	// come from own_sent + 1 even if the store has them: it compares them with its own (seq,
	// span, bytes), returns BRS_ERR_CONFLICT at the first that differs (the round ends with it
	// and nothing goes up), else takes what it lacks and moves own_sent past them
	int (*apply)(void *ctx, const struct brs_op_t *ops, size_t n);
	// what the store has applied: the greatest seq per device, its own included
	int (*applied)(void *ctx, brs_vv_t *out);
	// optional: the own seq up to which the store's ops are known to be those on the storage:
	// handed out by own_ops, or compared or taken in apply and snapshot_import; it lives in the
	// store's database (a backup brings it back with the ops), read once a round. Without it
	// the engine trusts that own ops the store has are the storage's
	int (*own_sent)(void *ctx, uint64_t *seq);

	// a snapshot of the whole state (all notes, folders, blob metadata) and the version vector
	// it reflects
	int (*snapshot_export)(void *ctx, brs_buf_t *out, brs_vv_t *covers);
	// merge a snapshot of any device into the local state. The own snapshot comes when own ops
	// past own_sent are only in it (their segments were collected): the store compares those it
	// has as in apply (BRS_ERR_CONFLICT if one differs or it cannot tell)
	int (*snapshot_import)(void *ctx, const uint8_t *data, size_t len, const brs_vv_t *covers);

	// blobs: ids of blobs encrypted locally and not uploaded yet (fn per id), the path of the
	// encrypted file of one, and the mark that it is uploaded
	int (*blobs_to_upload)(void *ctx, void (*fn)(void *arg, const brs_id_t *id), void *arg);
	int (*blob_path)(void *ctx, const brs_id_t *id, brs_buf_t *path);
	int (*blob_uploaded)(void *ctx, const brs_id_t *id);
	// blobs wanted here (linked from notes, not downloaded), and the encrypted file of one that
	// arrived: the store checks and keeps it (moves the file)
	int (*blobs_wanted)(void *ctx, void (*fn)(void *arg, const brs_id_t *id), void *arg);
	int (*blob_downloaded)(void *ctx, const brs_id_t *id, const char *path);
	// optional: the plaintext size of a blob from its metadata, BRS_ERR_NOTFOUND if unknown.
	// It bounds the download (brs_req_t.max_len); without it the bound is BRS_SYNC_BLOB_MAX_LEN
	int (*blob_size)(void *ctx, const brs_id_t *id, uint64_t *size);
	// a path for a temporary file the engine can download into
	int (*temp_path)(void *ctx, brs_buf_t *path);

	// the engine's own persistent state (uploaded seqs, segment numbers, ETags), opaque to the
	// host; state_load returns BRS_ERR_NOTFOUND the first time
	int (*state_load)(void *ctx, brs_buf_t *out);
	int (*state_save)(void *ctx, const uint8_t *data, size_t len);

	// optional: the wall clock in ms since the Unix epoch (tests move it); NULL = brs_wall_ms()
	uint64_t (*now_ms)(void *ctx);
};
// own_ops, apply, applied, state_load and state_save are required. Without snapshot_export and
// snapshot_import the engine neither writes nor imports snapshots; without blobs_to_upload (or
// blob_path, blob_uploaded) it uploads no blobs; without blobs_wanted (or temp_path,
// blob_downloaded) it downloads none.
// apply and snapshot_import return BRS_ERR_CORRUPT (or BRS_ERR_VERSION) for data they cannot
// take: the engine then skips that device for the round; any other error ends the round.

struct brs_sync_cfg_t {
	const uint8_t *master_key; // BRS_KEY_BYTES
	uint64_t device;
	const char *device_name; // shown to the other devices (encrypted), may be NULL
	const struct brs_sync_host_t *host;
	unsigned max_inflight; // requests handed out at once, 0 = 4
};

// the most bytes a blob download may take when the host does not know the blob's size
#define BRS_SYNC_BLOB_MAX_LEN ((uint64_t)16 << 30)
// and a listing
#define BRS_SYNC_LIST_MAX_LEN ((uint64_t)16 << 20)

typedef struct brs_sync_t brs_sync_t;


int brs_sync_new(brs_sync_t **s, const struct brs_sync_cfg_t *cfg);
// also frees the requests still out: the platform must neither read nor complete them after it
void brs_sync_free(brs_sync_t *s);
// the tag of this device: v1/d/<tag>/, and "from" of its realtime pokes (docs/relay.md), so the
// platform can ignore its own
void brs_sync_tag(const brs_sync_t *s, char tag[BRS_SYNC_TAG_LEN + 1]);
// begin a round (flags of brs_sync_flags_t); BRS_ERR_STATE if one is running
int brs_sync_begin(brs_sync_t *s, unsigned flags);
// the next request: BRS_OK and *req filled; everything it points to stays valid until its
// brs_sync_complete() (or brs_sync_free()), even after its round ended. BRS_ERR_BUSY if the
// engine waits for responses first; BRS_DONE when the round is over (see brs_sync_result());
// a negative error ends the round: the requests still out no longer count, their late
// completions are taken (BRS_OK) and dropped
int brs_sync_next(brs_sync_t *s, struct brs_req_t *req);
// hand back the response to a request, in any order, from the thread that drives the engine.
// BRS_OK, or the negative error that ends the round (a transport error: status 0 with
// resp->err; a host error; BRS_ERR_CRYPTO when the storage belongs to another key), which the
// next brs_sync_next() returns as well. A body over req.max_len (status 0, BRS_ERR_RANGE) of an
// object of another device skips that device for the round, of a blob that blob; of the
// keycheck it is a foreign key (BRS_ERR_CRYPTO). BRS_ERR_INVALID for an unknown id
int brs_sync_complete(brs_sync_t *s, uint32_t id, const struct brs_resp_t *resp);
// the outcome of the last finished round: BRS_OK, or why it failed (BRS_ERR_CRYPTO: the
// storage belongs to another key)
int brs_sync_result(const brs_sync_t *s, struct brs_sync_stats_t *stats);
// cancel the running round: the round ends with BRS_ERR_STATE (or the error it already had);
// requests still out stay valid until they are completed, which only frees them; what was
// applied and saved stays
void brs_sync_cancel(brs_sync_t *s);

#endif // BRS_SYNC_SYNC_H
