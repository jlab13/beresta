#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "blob/blob.h"
#include "sync/obj.h"
#include "sync/sync.h"
#include "util/hlc.h"


/* =========================================================
 * limits and timings (docs/design.md §8)
 * ========================================================= */

// op bytes of one new segment
#define SEG_OPS_BYTES ((size_t)1 << 20)
// compaction: more own segments than this get merged, in runs of at most MERGE_BYTES
#define COMPACT_SEGS 64
#define MERGE_BYTES ((uint64_t)1 << 20)
#define MAX_MERGES 8
// a snapshot is due when the own segments it would cover exceed SNAP_BYTES, or SNAP_EVERY_MS
// after the last one if anything changed since
#define SNAP_BYTES ((uint64_t)4 << 20)
#define DAY_MS ((uint64_t)24 * 3600 * 1000)
#define SNAP_EVERY_MS (7 * DAY_MS)
// an own segment is deleted only when every device that wrote its manifest within this applied it
#define ACTIVE_MS (90 * DAY_MS)
// the own manifest carries the applied vector for garbage collection: rewritten for it at most
// this often, and at least every HEARTBEAT_MS, so that the device counts as active
#define APPLIED_EVERY_MS ((uint64_t)3600 * 1000)
#define HEARTBEAT_MS (7 * DAY_MS)
// fetched segments waiting for their dependencies, over rounds
#define QUEUE_BYTES ((size_t)32 << 20)
#define QUEUE_SEGS 256
// 412 answers to own create-only PUTs taken in one round
#define MAX_CONFLICTS 4
// own object numbers in a listing beyond the next own number by this much were not written here
#define NUM_WINDOW ((uint64_t)1 << 24)
// requests in one round: far more than any real round, so a bug ends it rather than spins
#define MAX_ROUND_REQUESTS ((uint32_t)1 << 20)
// rounds in a row that must find the own manifest missing before it is written again
#define OWN_MISSING_ROUNDS 3
// 2: the highest manifest generation of every device. A state of another version is a lost one
// (the storage has the truth)
#define STATE_VERSION 2

#define KEYCHECK_PATH "v1/keycheck"
#define DEVICES_PATH "v1/d/"


/* =========================================================
 * types
 * ========================================================= */

enum phase_t {
	PH_KEYCHECK,
	PH_OWN,		  // recover the own state from the storage when it was lost
	PH_LIST,	  // the device directories
	PH_MANIFESTS, // the manifests of the other devices
	PH_PULL,	  // snapshots and segments of the others, applied in causal order
	PH_PUSH,	  // own segments, manifest, notify; blob uploads
	PH_BLOBS,	  // blob downloads
	PH_COMPACT,	  // merges, snapshot, garbage
	PH_END,
};

enum rq_t {
	RQ_KEYCHECK_GET = 1,
	RQ_KEYCHECK_PUT,
	RQ_OWN_GET,	 // the own manifest
	RQ_OWN_LIST, // the own s/ or p/
	RQ_LIST,
	RQ_MANIFEST_GET,
	RQ_SNAPSHOT_GET,
	RQ_SEGMENT_GET,
	RQ_SEGMENT_PUT,
	RQ_MERGE_PUT,
	RQ_SNAPSHOT_PUT,
	RQ_MANIFEST_PUT,
	RQ_NOTIFY,
	RQ_BLOB_PUT,
	RQ_BLOB_GET,
	RQ_DELETE,
};

// what the issue functions return besides errors
enum { ST_ISSUED = 10, ST_WAIT, ST_DONE };

enum push_step_t { PS_SEGS, PS_MANIFEST, PS_MANIFEST_WAIT, PS_NOTIFY, PS_DONE };
enum compact_step_t { CS_MERGE, CS_SNAP, CS_MANIFEST, CS_MANIFEST_WAIT, CS_ORPHANS, CS_DELETE, CS_DONE };

// one request handed out, with everything its brs_req_t points to: alive until it is
// completed, also after its round ended (the platform may still be performing it)
struct slot_t {
	struct slot_t *next_late; // in brs_sync_t.late, once its round ended
	bool used;
	uint32_t id;
	enum rq_t type;
	size_t peer;
	size_t idx; // in s->blobs or s->deletes
	uint64_t device, n, first, last, count;
	uint8_t kind; // 's' segments, 'p' snapshots
	brs_id_t blob;
	brs_vv_t vv; // deps of a segment, covers of a snapshot
	brs_buf_t path, body, aux;
	struct brs_req_t req;
};

// another device, by its directory
struct peer_t {
	char tag[BRS_SYNC_TAG_LEN + 1];
	// the highest manifest generation read: an older one is refused even when the manifest or
	// the directory went away in between (a storage replaying old objects)
	uint64_t gen;
	bool have; // m holds its manifest
	bool has_etag;
	brs_buf_t etag;
	struct brs_sync_manifest_t m;
	// this round
	bool listed;
	bool skip;		// something of it was malformed: left alone until the next round
	bool want;		// a manifest GET to hand out
	bool busy;		// a manifest GET out
	bool refetched; // re-read once already after a 404
	bool snap_bad;
};

// an own object: 's' segment or 'p' snapshot number n
struct ref_t {
	uint8_t kind;
	uint8_t state; // deletes: 0 to send, 1 out, 2 done
	uint64_t n;
};

struct refs_t {
	struct ref_t *e;
	size_t n, cap;
};

// a fetched segment waiting to be applied
struct qseg_t {
	struct brs_sync_segment_t seg;
	uint64_t n;
	brs_buf_t payload; // seg.ops point into it
};

// a segment not to fetch again this round: evicted from the queue, or missing
struct skipseg_t {
	uint64_t device, n;
	bool missing;
};

struct merge_t {
	uint64_t first, last;
	brs_vv_t deps;
};

struct brs_sync_t {
	struct brs_sync_host_t host;
	uint64_t device;
	char *name;
	unsigned max_inflight;
	uint8_t seg_key[BRS_KEY_BYTES];
	uint8_t path_key[BRS_KEY_BYTES];
	uint8_t kc_key[BRS_KEY_BYTES];
	char tag[BRS_SYNC_TAG_LEN + 1];

	// persistent (state_save)
	bool loaded;
	bool dirty;			 // differs from what was saved
	bool own_known;		 // own reflects the storage (false after the state was lost)
	bool orphans;		 // own objects may exist that no manifest lists
	bool manifest_dirty; // own differs from the own manifest confirmed on the storage
	bool unannounced;	 // new segments not yet announced with a NOTIFY
	struct brs_sync_manifest_t own;
	brs_buf_t own_etag;	   // of the own manifest on the storage, "" if unknown
	uint64_t uploaded;	   // the last own seq in a confirmed segment
	uint64_t next_seg;	   // number of the next own segment
	uint64_t next_snap;	   // and snapshot
	uint64_t snap_from;	   // when the last snapshot was made (or the state began)
	uint64_t manifest_ms;  // time of the own manifest last confirmed, 0 = never
	struct refs_t garbage; // unlisted by the next own manifest, then deleted
	struct refs_t deletes; // unlisted by the confirmed own manifest: to delete
	struct peer_t *peers;
	size_t n_peers, cap_peers;

	// for the life of the engine
	bool key_ok;
	struct qseg_t **queue;
	size_t n_queue, cap_queue;
	size_t queue_bytes;

	// the round
	bool running;
	unsigned flags;
	enum phase_t phase;
	bool active; // the phase has work this round
	int step;
	int err;
	uint64_t now;
	struct slot_t **slots; // max_inflight, NULL until needed
	unsigned inflight;
	struct slot_t *late; // out when their round ended: freed when completed
	uint32_t next_id;
	struct brs_sync_stats_t stats;
	brs_vv_t applied; // the host's, refreshed after every change
	bool list_ok, manifests_ok;
	unsigned conflicts;
	// own recovery
	int own_next;
	bool own_objects; // own segments or snapshots exist
	bool own_found;	  // and the own manifest
	bool own_absent;  // a round already found objects without a manifest
	// the own manifest on the storage was read (or written) this round: only then may it be
	// written, else a state behind it (a restored backup) would overwrite a newer one
	bool own_checked;
	unsigned own_missing; // rounds in a row whose read of it was a 404
	// pull
	bool own_bad;	   // an own segment was malformed: no catching up this round
	bool own_snap_bad; // the own snapshot was tried this round
	// with host.own_sent: the own seq up to which the host's ops are those on the storage (handed
	// to the engine, or compared this round); the own chain is pulled from there
	uint64_t own_pos;
	struct skipseg_t *skipsegs;
	size_t n_skipsegs, cap_skipsegs;
	uint64_t seg_bytes; // of the segment GETs out
	unsigned seg_busy;
	bool snap_busy;
	// push and blobs
	brs_id_t *blobs;
	size_t n_blobs, cap_blobs, blob_next;
	unsigned blob_busy;
	int blob_err;
	bool seg_put;
	int reread;			 // after a 412, to read again: 1 the own manifest (then 2), 2 s/
	unsigned reread_out; // of those requests
	// compact
	struct merge_t *merges;
	size_t n_merges, merge_next;
	bool merge_busy;
	int snap_state; // 0 maybe, 1 out, 2 settled
	int orph_next;

	// the last finished round
	int result;
	struct brs_sync_stats_t result_stats;
};


/* =========================================================
 * helpers
 * ========================================================= */

static bool is_2xx(int status) { return status >= 200 && status < 300; }

// the bound of a GET of an object whose size a manifest gives
static uint64_t object_bound(uint64_t size) { return size && size < BRS_OBJ_MAX_LEN ? size : BRS_OBJ_MAX_LEN; }

// a status the request does not expect: the round ends
static int unexpected(const struct brs_resp_t *resp) {
	if (resp->status == 401 || resp->status == 403)
		return BRS_ERR_AUTH;
	return BRS_ERR_NET;
}

static bool vv_eq(const brs_vv_t *a, const brs_vv_t *b) {
	if (a->n != b->n)
		return false;
	for (size_t i = 0; i < a->n; i++)
		if (a->e[i].device != b->e[i].device || a->e[i].seq != b->e[i].seq)
			return false;
	return true;
}

static uint64_t vv_sum(const brs_vv_t *v) {
	uint64_t sum = 0;
	for (size_t i = 0; i < v->n; i++)
		sum += v->e[i].seq;
	return sum;
}

static void tag_of(const brs_sync_t *s, uint64_t device, char out[BRS_SYNC_TAG_LEN + 1]) {
	uint8_t le[8], h[16] = {0};
	for (int i = 0; i < 8; i++)
		le[i] = (uint8_t)(device >> (8 * i));
	// only fails if libsodium cannot start, which brs_sync_new() already checked
	(void)brs_keyed_hash(s->path_key, le, sizeof le, h, sizeof h);
	brs_hex(h, BRS_SYNC_TAG_LEN / 2, out);
}

static bool is_tag(const char *name, size_t len) {
	if (len != BRS_SYNC_TAG_LEN)
		return false;
	for (size_t i = 0; i < len; i++)
		if (!((name[i] >= '0' && name[i] <= '9') || (name[i] >= 'a' && name[i] <= 'f')))
			return false;
	return true;
}

// a decimal object number: no sign, no leading zero, at most BRS_OBJ_MAX_NUM
static bool parse_n(const char *name, uint64_t *n) {
	if (!name || name[0] < '1' || name[0] > '9')
		return false;
	uint64_t v = 0;
	for (const char *p = name; *p; p++) {
		if (*p < '0' || *p > '9')
			return false;
		v = v * 10 + (unsigned)(*p - '0');
		if (v > BRS_OBJ_MAX_NUM)
			return false;
	}
	*n = v;
	return true;
}

// v1/d/<tag>/manifest (kind 'm'), v1/d/<tag>/s/<n>, v1/d/<tag>/p/<n>
static int dev_path(brs_buf_t *p, const char *tag, uint8_t kind, uint64_t n) {
	// (2^53 own objects: never in practice; planted names cannot push the numbers there, see
	// done_own_list)
	if (kind != 'm' && (n == 0 || n > BRS_OBJ_MAX_NUM))
		return BRS_ERR_RANGE;
	brs_buf_reset(p);
	if (kind == 'm')
		BRS_TRY(brs_buf_printf(p, DEVICES_PATH "%s/manifest", tag));
	else
		BRS_TRY(brs_buf_printf(p, DEVICES_PATH "%s/%c/%" PRIu64, tag, kind, n));
	return brs_buf_cstr(p);
}

static int set_path(brs_buf_t *p, const char *path) {
	brs_buf_reset(p);
	BRS_TRY(brs_buf_append(p, path, strlen(path)));
	return brs_buf_cstr(p);
}

// a NUL-terminated copy of len bytes
static int set_bytes(brs_buf_t *p, const void *data, size_t len) {
	brs_buf_reset(p);
	BRS_TRY(brs_buf_append(p, data, len));
	return brs_buf_cstr(p);
}

static int blob_req_path(brs_buf_t *p, const brs_id_t *id) {
	char hex[BRS_ID_HEX_LEN + 1];
	brs_id_hex(id, hex);
	brs_buf_reset(p);
	BRS_TRY(brs_buf_printf(p, "v1/b/%s", hex));
	return brs_buf_cstr(p);
}

static int refs_add(struct refs_t *r, uint8_t kind, uint64_t n) {
	if (r->n == r->cap) {
		const size_t cap = r->cap ? r->cap * 2 : 8;
		struct ref_t *e	 = realloc(r->e, cap * sizeof *e);
		if (!e)
			return BRS_ERR_NOMEM;
		r->e   = e;
		r->cap = cap;
	}
	r->e[r->n++] = (struct ref_t){kind, 0, n};
	return BRS_OK;
}

static bool refs_has(const struct refs_t *r, uint8_t kind, uint64_t n) {
	for (size_t i = 0; i < r->n; i++)
		if (r->e[i].kind == kind && r->e[i].n == n)
			return true;
	return false;
}

static void refs_free(struct refs_t *r) {
	free(r->e);
	*r = (struct refs_t){0};
}

static uint64_t clock_now(const brs_sync_t *s) { return s->host.now_ms ? s->host.now_ms(s->host.ctx) : brs_wall_ms(); }

static int refresh_applied(brs_sync_t *s) { return s->host.applied(s->host.ctx, &s->applied); }

// where the chain of a device's segments stands: what the host applied of it; for the own chain
// what the host has the same as the storage (with own_sent: those past it are compared)
static uint64_t chain_pos(const brs_sync_t *s, uint64_t device) {
	if (device == s->device && s->host.own_sent)
		return s->own_pos;
	return brs_vv_get(&s->applied, device);
}

// own_pos from the store's own_sent (moved by what it compared), never past what it applied
static int refresh_own_pos(brs_sync_t *s) {
	if (!s->host.own_sent)
		return BRS_OK;
	uint64_t sent = 0;
	BRS_TRY(s->host.own_sent(s->host.ctx, &sent));
	s->own_pos = MAX(s->own_pos, MIN(sent, brs_vv_get(&s->applied, s->device)));
	return BRS_OK;
}

static bool own_put(enum rq_t type) { return type == RQ_SEGMENT_PUT || type == RQ_MERGE_PUT || type == RQ_SNAPSHOT_PUT; }

// an own create-only PUT without an answer may have landed: its number is never taken again
// (a pending delete of it as an orphan would remove the next object under that number), and
// the object is an orphan to collect
static void own_put_lost(brs_sync_t *s, const struct slot_t *sl) {
	if (sl->type == RQ_SNAPSHOT_PUT)
		s->next_snap = MAX(s->next_snap, sl->n + 1);
	else
		s->next_seg = MAX(s->next_seg, sl->n + 1);
	s->orphans = true;
	s->dirty   = true;
}


/* =========================================================
 * peers
 * ========================================================= */

static void peer_free(struct peer_t *p) {
	brs_buf_free(&p->etag);
	brs_sync_manifest_free(&p->m);
}

static int peer_add(brs_sync_t *s, const char *tag, size_t *out) {
	if (s->n_peers == s->cap_peers) {
		const size_t cap	= s->cap_peers ? s->cap_peers * 2 : 4;
		struct peer_t *list = realloc(s->peers, cap * sizeof *list);
		if (!list)
			return BRS_ERR_NOMEM;
		s->peers	 = list;
		s->cap_peers = cap;
	}
	struct peer_t *p = &s->peers[s->n_peers];
	memset(p, 0, sizeof *p);
	memcpy(p->tag, tag, BRS_SYNC_TAG_LEN);
	brs_sync_manifest_init(&p->m);
	*out = s->n_peers++;
	return BRS_OK;
}

static struct peer_t *peer_of_device(brs_sync_t *s, uint64_t device) {
	for (size_t i = 0; i < s->n_peers; i++)
		if (s->peers[i].have && s->peers[i].m.device == device)
			return &s->peers[i];
	return NULL;
}

// a malformed object of a device: leave the device alone for the round
static void peer_bad(brs_sync_t *s, struct peer_t *p) {
	p->skip = true;
	s->stats.skipped++;
}


/* =========================================================
 * persistent state of the engine (opaque to the host)
 *
 * u8 version, u64le device, varint flags, varint uploaded, next_seg, next_snap, snap_from,
 * manifest_ms, bytes own manifest, bytes its ETag, refs garbage, refs deletes, varint peers, per peer: bytes
 * tag, varint gen, u8 has_etag, bytes etag, u8 have, bytes manifest if have
 * ========================================================= */

enum { SF_OWN_KNOWN = 1, SF_ORPHANS = 2, SF_MANIFEST_DIRTY = 4, SF_UNANNOUNCED = 8 };

static int refs_encode(const struct refs_t *r, brs_buf_t *out) {
	BRS_TRY(brs_buf_put_varint(out, r->n));
	for (size_t i = 0; i < r->n; i++) {
		BRS_TRY(brs_buf_put_u8(out, r->e[i].kind));
		BRS_TRY(brs_buf_put_varint(out, r->e[i].n));
	}
	return BRS_OK;
}

static int refs_decode(struct refs_t *r, brs_reader_t *rd) {
	const uint64_t n = brs_get_varint(rd);
	if (!brs_reader_ok(rd) || n > brs_reader_left(rd) / 2)
		return BRS_ERR_CORRUPT;
	for (uint64_t i = 0; i < n; i++) {
		const uint8_t kind = brs_get_u8(rd);
		const uint64_t num = brs_get_varint(rd);
		if (!brs_reader_ok(rd) || (kind != 's' && kind != 'p'))
			return BRS_ERR_CORRUPT;
		BRS_TRY(refs_add(r, kind, num));
	}
	return BRS_OK;
}

static int manifest_bytes(const struct brs_sync_manifest_t *m, brs_buf_t *tmp, brs_buf_t *out) {
	brs_buf_reset(tmp);
	BRS_TRY(brs_sync_manifest_encode(m, tmp));
	return brs_buf_put_bytes(out, tmp->data, tmp->len);
}

static int state_encode(const brs_sync_t *s, brs_buf_t *out) {
	const unsigned flags = (s->own_known ? SF_OWN_KNOWN : 0) | (s->orphans ? SF_ORPHANS : 0) | (s->manifest_dirty ? SF_MANIFEST_DIRTY : 0) |
						   (s->unannounced ? SF_UNANNOUNCED : 0);
	brs_buf_t tmp		 = BRS_BUF_INIT;
	int rc				 = brs_buf_put_u8(out, STATE_VERSION);
	if (rc == BRS_OK)
		rc = brs_buf_put_u64le(out, s->device);
	const uint64_t nums[] = {flags, s->uploaded, s->next_seg, s->next_snap, s->snap_from, s->manifest_ms};
	for (size_t i = 0; rc == BRS_OK && i < BRS_ARRAY_SIZE(nums); i++)
		rc = brs_buf_put_varint(out, nums[i]);
	if (rc == BRS_OK)
		rc = manifest_bytes(&s->own, &tmp, out);
	if (rc == BRS_OK)
		rc = brs_buf_put_bytes(out, s->own_etag.data, s->own_etag.len);
	if (rc == BRS_OK)
		rc = refs_encode(&s->garbage, out);
	if (rc == BRS_OK)
		rc = refs_encode(&s->deletes, out);
	if (rc == BRS_OK)
		rc = brs_buf_put_varint(out, s->n_peers);
	for (size_t i = 0; rc == BRS_OK && i < s->n_peers; i++) {
		const struct peer_t *p = &s->peers[i];
		rc					   = brs_buf_put_bytes(out, p->tag, BRS_SYNC_TAG_LEN);
		if (rc == BRS_OK)
			rc = brs_buf_put_varint(out, p->gen);
		if (rc == BRS_OK)
			rc = brs_buf_put_u8(out, p->has_etag);
		if (rc == BRS_OK)
			rc = brs_buf_put_bytes(out, p->etag.data, p->etag.len);
		if (rc == BRS_OK)
			rc = brs_buf_put_u8(out, p->have);
		if (rc == BRS_OK && p->have)
			rc = manifest_bytes(&p->m, &tmp, out);
	}
	brs_buf_free(&tmp);
	return rc;
}

static int state_decode(brs_sync_t *s, const uint8_t *data, size_t len) {
	brs_reader_t r;
	brs_reader_init(&r, data, len);
	const uint8_t version = brs_get_u8(&r);
	const uint64_t device = brs_get_u64le(&r);
	const uint64_t flags  = brs_get_varint(&r);
	s->uploaded			  = brs_get_varint(&r);
	s->next_seg			  = brs_get_varint(&r);
	s->next_snap		  = brs_get_varint(&r);
	s->snap_from		  = brs_get_varint(&r);
	s->manifest_ms		  = brs_get_varint(&r);
	size_t mlen;
	const uint8_t *m = brs_get_bytes(&r, &mlen);
	if (!brs_reader_ok(&r) || version != STATE_VERSION || device != s->device || s->next_seg == 0 || s->next_snap == 0 ||
			s->next_seg > BRS_OBJ_MAX_NUM + 1 || s->next_snap > BRS_OBJ_MAX_NUM + 1)
		return BRS_ERR_CORRUPT;
	s->own_known	  = flags & SF_OWN_KNOWN;
	s->orphans		  = flags & SF_ORPHANS;
	s->manifest_dirty = flags & SF_MANIFEST_DIRTY;
	s->unannounced	  = flags & SF_UNANNOUNCED;
	BRS_TRY(brs_sync_manifest_decode(&s->own, m, mlen));
	if (s->own.device != s->device)
		return BRS_ERR_CORRUPT;
	size_t own_elen;
	const uint8_t *own_etag = brs_get_bytes(&r, &own_elen);
	if (!brs_reader_ok(&r))
		return BRS_ERR_CORRUPT;
	BRS_TRY(set_bytes(&s->own_etag, own_etag, own_elen));
	BRS_TRY(refs_decode(&s->garbage, &r));
	BRS_TRY(refs_decode(&s->deletes, &r));
	const uint64_t n = brs_get_varint(&r);
	if (!brs_reader_ok(&r) || n > brs_reader_left(&r) / BRS_SYNC_TAG_LEN)
		return BRS_ERR_CORRUPT;
	for (uint64_t i = 0; i < n; i++) {
		size_t tlen, elen;
		const uint8_t *tag	   = brs_get_bytes(&r, &tlen);
		const uint64_t gen	   = brs_get_varint(&r);
		const uint8_t has_etag = brs_get_u8(&r);
		const uint8_t *etag	   = brs_get_bytes(&r, &elen);
		const uint8_t have	   = brs_get_u8(&r);
		if (!brs_reader_ok(&r) || !is_tag((const char *)tag, tlen) || has_etag > 1 || have > 1)
			return BRS_ERR_CORRUPT;
		char t[BRS_SYNC_TAG_LEN + 1] = {0};
		memcpy(t, tag, BRS_SYNC_TAG_LEN);
		size_t at;
		BRS_TRY(peer_add(s, t, &at));
		struct peer_t *p = &s->peers[at];
		p->gen			 = gen;
		p->has_etag		 = has_etag;
		BRS_TRY(brs_buf_append(&p->etag, etag, elen));
		BRS_TRY(brs_buf_cstr(&p->etag));
		if (have) {
			m = brs_get_bytes(&r, &mlen);
			if (!brs_reader_ok(&r))
				return BRS_ERR_CORRUPT;
			BRS_TRY(brs_sync_manifest_decode(&p->m, m, mlen));
			p->have = true;
			p->gen	= MAX(p->gen, p->m.gen);
		}
	}
	return brs_reader_finish(&r);
}

static void persistent_reset(brs_sync_t *s) {
	for (size_t i = 0; i < s->n_peers; i++)
		peer_free(&s->peers[i]);
	s->n_peers = 0;
	brs_sync_manifest_free(&s->own);
	s->own.device = s->device;
	brs_buf_reset(&s->own_etag);
	refs_free(&s->garbage);
	refs_free(&s->deletes);
	s->own_known	  = false;
	s->orphans		  = false;
	s->manifest_dirty = false;
	s->unannounced	  = false;
	s->uploaded		  = 0;
	s->next_seg		  = 1;
	s->next_snap	  = 1;
	s->snap_from	  = 0;
	s->manifest_ms	  = 0;
}

static int state_load(brs_sync_t *s) {
	brs_buf_t b = BRS_BUF_INIT;
	int rc		= s->host.state_load(s->host.ctx, &b);
	if (rc >= 0) {
		rc = state_decode(s, b.data, b.len);
		// an unreadable state is a lost one: the storage has the truth
		if (rc == BRS_ERR_CORRUPT)
			rc = BRS_ERR_NOTFOUND;
	}
	brs_buf_free(&b);
	if (rc == BRS_ERR_NOTFOUND) {
		persistent_reset(s);
		s->dirty = true;
		return BRS_OK;
	}
	if (rc < 0)
		persistent_reset(s);
	return rc;
}

static int state_save(brs_sync_t *s) {
	brs_buf_t b = BRS_BUF_INIT;
	int rc		= state_encode(s, &b);
	if (rc == BRS_OK)
		rc = s->host.state_save(s->host.ctx, b.data, b.len);
	brs_buf_free(&b);
	if (rc == BRS_OK)
		s->dirty = false;
	return rc;
}


/* =========================================================
 * the queue of fetched segments, applied in causal order
 * ========================================================= */

static void qseg_free(struct qseg_t *q) {
	if (!q)
		return;
	brs_sync_segment_free(&q->seg);
	brs_buf_free(&q->payload);
	free(q);
}

static int queue_add(brs_sync_t *s, struct qseg_t *q) {
	if (s->n_queue == s->cap_queue) {
		const size_t cap	 = s->cap_queue ? s->cap_queue * 2 : 16;
		struct qseg_t **list = realloc(s->queue, cap * sizeof *list);
		if (!list)
			return BRS_ERR_NOMEM;
		s->queue	 = list;
		s->cap_queue = cap;
	}
	s->queue[s->n_queue++] = q;
	s->queue_bytes += q->payload.len;
	return BRS_OK;
}

static void queue_remove(brs_sync_t *s, size_t i) {
	struct qseg_t *q = s->queue[i];
	s->queue_bytes -= q->payload.len;
	s->queue[i] = s->queue[--s->n_queue];
	qseg_free(q);
}

static bool queued(const brs_sync_t *s, uint64_t device, uint64_t n) {
	for (size_t i = 0; i < s->n_queue; i++)
		if (s->queue[i]->seg.device == device && s->queue[i]->n == n)
			return true;
	return false;
}

// the greatest seq of device that is applied or waits in the queue without a gap before it
static uint64_t covered_upto(const brs_sync_t *s, uint64_t device) {
	uint64_t c = chain_pos(s, device);
	for (bool more = true; more;) {
		more = false;
		for (size_t i = 0; i < s->n_queue; i++) {
			const struct brs_sync_segment_t *g = &s->queue[i]->seg;
			if (g->device == device && g->first <= c + 1 && g->last > c) {
				c	 = g->last;
				more = true;
			}
		}
	}
	return c;
}

// apply every queued segment whose turn has come, until none is left that can go
static int apply_ready(brs_sync_t *s) {
	for (bool progress = true; progress;) {
		progress = false;
		for (size_t i = 0; i < s->n_queue;) {
			const struct brs_sync_segment_t *g = &s->queue[i]->seg;
			const uint64_t a				   = chain_pos(s, g->device);
			if (g->last <= a) {
				queue_remove(s, i);
				continue;
			}
			if (g->first > a + 1 || !brs_vv_covers(&s->applied, &g->deps)) {
				i++;
				continue;
			}
			size_t k = 0;
			while (k < g->n_ops && g->ops[k].seq <= a)
				k++;
			const int rc = s->host.apply(s->host.ctx, g->ops + k, g->n_ops - k);
			if (rc == BRS_ERR_MISSING) {
				i++;
				continue;
			}
			if (rc == BRS_ERR_CORRUPT || rc == BRS_ERR_VERSION) {
				struct peer_t *p = peer_of_device(s, g->device);
				if (g->device == s->device) {
					// no more catching up this round (it would fetch the same again)
					s->stats.skipped += !s->own_bad;
					s->own_bad = true;
				} else if (p && !p->skip)
					peer_bad(s, p);
				else if (!p)
					s->stats.skipped++;
				queue_remove(s, i);
				continue;
			}
			// BRS_ERR_CONFLICT: an own op differs from the storage's; the round ends, nothing goes up
			BRS_TRY(rc);
			s->stats.ops_applied += g->n_ops - k;
			if (g->device == s->device)
				s->own_pos = MAX(s->own_pos, g->last);
			queue_remove(s, i);
			BRS_TRY(refresh_applied(s));
			progress = true;
		}
	}
	return BRS_OK;
}

static int skipseg_add(brs_sync_t *s, uint64_t device, uint64_t n, bool missing) {
	if (s->n_skipsegs == s->cap_skipsegs) {
		const size_t cap	   = s->cap_skipsegs ? s->cap_skipsegs * 2 : 16;
		struct skipseg_t *list = realloc(s->skipsegs, cap * sizeof *list);
		if (!list)
			return BRS_ERR_NOMEM;
		s->skipsegs		= list;
		s->cap_skipsegs = cap;
	}
	s->skipsegs[s->n_skipsegs++] = (struct skipseg_t){device, n, missing};
	return BRS_OK;
}

static const struct skipseg_t *skipseg_find(const brs_sync_t *s, uint64_t device, uint64_t n) {
	for (size_t i = 0; i < s->n_skipsegs; i++)
		if (s->skipsegs[i].device == device && s->skipsegs[i].n == n)
			return &s->skipsegs[i];
	return NULL;
}

// bounded memory: past the limits drop the segments farthest ahead of what is applied from
// their device (they are fetched again later); never one that is next in line, so the
// queue always makes progress
static int queue_evict(brs_sync_t *s) {
	while (s->queue_bytes > QUEUE_BYTES || s->n_queue > QUEUE_SEGS) {
		size_t best		   = SIZE_MAX;
		uint64_t best_dist = 1;
		for (size_t i = 0; i < s->n_queue; i++) {
			const struct brs_sync_segment_t *g = &s->queue[i]->seg;
			const uint64_t a				   = brs_vv_get(&s->applied, g->device);
			if (g->first <= a + 1)
				continue;
			const uint64_t dist = g->first - a;
			if (dist > best_dist) {
				best_dist = dist;
				best	  = i;
			}
		}
		if (best == SIZE_MAX)
			break;
		BRS_TRY(skipseg_add(s, s->queue[best]->seg.device, s->queue[best]->n, false));
		queue_remove(s, best);
	}
	return BRS_OK;
}


/* =========================================================
 * building own segments
 * ========================================================= */

struct collect_t {
	uint64_t next; // the seq the next op must have
	uint64_t stop; // the last seq to take
	size_t max;	   // op bytes to stop at
	brs_buf_t *ops;
	size_t n_ops;
	int err;
};

static int collect_op(void *arg, const struct brs_op_t *op) {
	struct collect_t *c = arg;
	if (op->seq != c->next || op->span == 0 || op->span - 1 > c->stop - op->seq || (op->len && !op->data)) {
		c->err = BRS_ERR_CORRUPT;
		return 1;
	}
	// a full segment ends before an op that would overflow it, unless it would be empty
	if (c->n_ops && c->ops->len + op->len > c->max)
		return 1;
	c->err = brs_sync_segment_put_op(c->ops, op->span, op->data, op->len);
	if (c->err < 0)
		return 1;
	c->n_ops++;
	c->next = op->seq + op->span;
	return c->next - 1 >= c->stop || c->ops->len >= c->max;
}

// own ops first..stop (at most max bytes) into a sealed segment n in sl->body; ST_DONE if the
// host has none, BRS_ERR_CORRUPT if they are not contiguous
static int build_segment(brs_sync_t *s, struct slot_t *sl, uint64_t n, uint64_t first, uint64_t stop, size_t max, const brs_vv_t *deps) {
	struct collect_t c = {first, stop, max, &sl->aux, 0, BRS_OK};
	brs_buf_reset(&sl->aux);
	const int rc = s->host.own_ops(s->host.ctx, first - 1, collect_op, &c);
	if (rc < 0)
		return rc;
	if (c.err < 0)
		return c.err;
	if (!c.n_ops)
		return ST_DONE;
	brs_buf_t payload = BRS_BUF_INIT;
	int r			  = brs_sync_segment_encode(s->device, first, c.next - 1, deps, c.n_ops, &sl->aux, &payload);
	if (r == BRS_OK)
		r = dev_path(&sl->path, s->tag, 's', n);
	if (r == BRS_OK)
		r = brs_sync_seal(s->seg_key, BRS_OBJ_SEGMENT, (const char *)sl->path.data, payload.data, payload.len, &sl->body);
	if (r == BRS_OK)
		r = brs_vv_copy(&sl->vv, deps);
	brs_buf_free(&payload);
	BRS_TRY(r);
	sl->n				= n;
	sl->first			= first;
	sl->last			= c.next - 1;
	sl->count			= c.n_ops;
	sl->req.kind		= BRS_REQ_PUT;
	sl->req.create_only = true;
	return ST_ISSUED;
}


/* =========================================================
 * the own manifest
 * ========================================================= */

// take what the storage says about the own objects: all of it if the state was lost or is
// behind it, else only the numbers already taken
static int adopt_own(brs_sync_t *s, const struct brs_sync_manifest_t *m) {
	if (!s->own_known || m->gen > s->own.gen) {
		BRS_TRY(brs_sync_manifest_copy(&s->own, m));
		s->uploaded		  = m->n_segs ? m->segs[m->n_segs - 1].last : 0;
		s->manifest_ms	  = m->time;
		s->manifest_dirty = false;
		if (!s->own_known)
			s->snap_from = m->snap.n ? m->snap.time : s->now;
	}
	for (size_t i = 0; i < m->n_segs; i++)
		s->next_seg = MAX(s->next_seg, m->segs[i].n + 1);
	if (m->snap.n)
		s->next_snap = MAX(s->next_snap, m->snap.n + 1);
	s->dirty = true;
	return BRS_OK;
}

static int done_own_get(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	if (s->phase == PH_PUSH && s->reread_out)
		s->reread_out--;
	if (resp->status == 404) {
		// gone, though this state wrote or read it: a read too early, or a storage that lost
		// it; believed after a few rounds (a storage emptied whole is seen in the listing)
		if (s->phase == PH_OWN && s->own_known && s->own.gen)
			s->own_checked = ++s->own_missing >= OWN_MISSING_ROUNDS;
		else
			s->own_checked = true;
		return BRS_OK;
	}
	if (resp->status == 304 || resp->status == 200) {
		s->own_checked = true;
		s->own_missing = 0;
	}
	if (resp->status == 304)
		return BRS_OK;
	if (resp->status != 200)
		return unexpected(resp);
	s->own_found = true;
	BRS_TRY(set_path(&s->own_etag, resp->etag ? resp->etag : ""));
	s->dirty = true;
	struct brs_sync_manifest_t m;
	brs_sync_manifest_init(&m);
	brs_buf_t pt = BRS_BUF_INIT;
	int rc		 = brs_sync_open(s->seg_key, BRS_OBJ_MANIFEST, (const char *)sl->path.data, resp->body, resp->body_len, &pt);
	if (rc == BRS_OK)
		rc = brs_sync_manifest_decode(&m, pt.data, pt.len);
	if (rc == BRS_OK && m.device != s->device)
		rc = BRS_ERR_CORRUPT;
	if (rc == BRS_OK)
		rc = adopt_own(s, &m);
	else if (rc != BRS_ERR_NOMEM) {
		// unreadable: numbering goes on past whatever exists (412 and the listing)
		s->stats.skipped++;
		rc = BRS_OK;
	}
	brs_buf_free(&pt);
	brs_sync_manifest_free(&m);
	return rc;
}

// the own manifest as it is now, for the storage; its generation is saved as spent first,
// so that it only grows even if this PUT never lands
static int issue_manifest_put(brs_sync_t *s, struct slot_t *sl) {
	BRS_TRY(refresh_applied(s));
	s->own.device = s->device;
	// at least the wall clock: after a lost state the generation still grows past what the
	// others hold
	s->own.gen	= MAX(s->own.gen + 1, s->now);
	s->own.time = s->now;
	BRS_TRY(brs_vv_copy(&s->own.applied, &s->applied));
	brs_buf_reset(&s->own.name);
	if (s->name)
		BRS_TRY(brs_buf_append(&s->own.name, s->name, strlen(s->name)));
	s->manifest_dirty = true;
	BRS_TRY(state_save(s));
	brs_buf_t payload = BRS_BUF_INIT;
	int rc			  = brs_sync_manifest_encode(&s->own, &payload);
	if (rc == BRS_OK)
		rc = dev_path(&sl->path, s->tag, 'm', 0);
	if (rc == BRS_OK)
		rc = brs_sync_seal(s->seg_key, BRS_OBJ_MANIFEST, (const char *)sl->path.data, payload.data, payload.len, &sl->body);
	brs_buf_free(&payload);
	BRS_TRY(rc);
	sl->type	 = RQ_MANIFEST_PUT;
	sl->req.kind = BRS_REQ_PUT;
	// the garbage known now is unlisted by this manifest
	sl->count = s->garbage.n;
	return ST_ISSUED;
}

static int done_manifest_put(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	if (!is_2xx(resp->status))
		return unexpected(resp);
	s->stats.bytes_up += sl->body.len;
	s->manifest_dirty = false;
	s->manifest_ms	  = s->own.time;
	s->own_checked	  = true;
	BRS_TRY(set_path(&s->own_etag, resp->etag ? resp->etag : ""));
	const size_t moved = MIN((size_t)sl->count, s->garbage.n);
	for (size_t i = 0; i < moved; i++)
		BRS_TRY(refs_add(&s->deletes, s->garbage.e[i].kind, s->garbage.e[i].n));
	if (s->garbage.n > moved) // memmove's pointers are nonnull in glibc, even for no bytes
		memmove(s->garbage.e, s->garbage.e + moved, (s->garbage.n - moved) * sizeof *s->garbage.e);
	s->garbage.n -= moved;
	s->step = s->phase == PH_COMPACT ? CS_ORPHANS : PS_NOTIFY;
	return state_save(s);
}

static bool manifest_due(const brs_sync_t *s) {
	if (s->manifest_dirty || s->garbage.n)
		return true;
	if (!s->manifest_ms)
		return s->applied.n > 0;
	if (s->now >= s->manifest_ms + HEARTBEAT_MS)
		return true;
	return s->now >= s->manifest_ms + APPLIED_EVERY_MS && !vv_eq(&s->applied, &s->own.applied);
}

// the storage was emptied (or moved) under us: everything of ours goes up again
static void storage_reset(brs_sync_t *s) {
	brs_sync_manifest_remove(&s->own, 0, s->own.n_segs);
	brs_vv_free(&s->own.snap.covers);
	s->own.snap = (struct brs_sync_snap_t){0};
	brs_buf_reset(&s->own_etag);
	s->own_checked	  = true;
	s->uploaded		  = 0;
	s->manifest_ms	  = 0;
	s->manifest_dirty = true;
	s->orphans		  = false;
	s->garbage.n	  = 0;
	s->deletes.n	  = 0;
	s->key_ok		  = false;
	// the ops go up again with today's deps, which may tie readers that are behind in a knot:
	// a snapshot (due at once) unties it
	s->snap_from = 0;
	s->dirty	 = true;
}


/* =========================================================
 * keycheck
 *
 * step: 0 GET to send, 1 out, 2 PUT to send, 3 done
 * ========================================================= */

static int issue_keycheck(brs_sync_t *s, struct slot_t *sl) {
	switch (s->step) {
	case 0:
		BRS_TRY(set_path(&sl->path, KEYCHECK_PATH));
		sl->type	 = RQ_KEYCHECK_GET;
		sl->req.kind = BRS_REQ_GET;
		s->step		 = 1;
		return ST_ISSUED;
	case 2:
		BRS_TRY(set_path(&sl->path, KEYCHECK_PATH));
		BRS_TRY(brs_sync_seal(s->kc_key, BRS_OBJ_KEYCHECK, KEYCHECK_PATH, BRS_KEYCHECK_TEXT, strlen(BRS_KEYCHECK_TEXT), &sl->body));
		sl->type			= RQ_KEYCHECK_PUT;
		sl->req.kind		= BRS_REQ_PUT;
		sl->req.create_only = true;
		s->step				= 1;
		return ST_ISSUED;
	case 3:
		return ST_DONE;
	default:
		return ST_WAIT;
	}
}

static int done_keycheck_get(brs_sync_t *s, const struct brs_resp_t *resp) {
	if (resp->status == 404) {
		s->step = 2;
		return BRS_OK;
	}
	if (resp->status != 200)
		return unexpected(resp);
	brs_buf_t pt = BRS_BUF_INIT;
	int rc		 = brs_sync_open(s->kc_key, BRS_OBJ_KEYCHECK, KEYCHECK_PATH, resp->body, resp->body_len, &pt);
	if (rc == BRS_OK && (pt.len != strlen(BRS_KEYCHECK_TEXT) || memcmp(pt.data, BRS_KEYCHECK_TEXT, pt.len) != 0))
		rc = BRS_ERR_CRYPTO;
	brs_buf_free(&pt);
	if (rc == BRS_ERR_NOMEM || rc == BRS_ERR_VERSION)
		return rc;
	// anything but our constant under our key: the storage belongs to another key
	if (rc < 0)
		return BRS_ERR_CRYPTO;
	s->key_ok = true;
	s->step	  = 3;
	return BRS_OK;
}

static int done_keycheck_put(brs_sync_t *s, const struct brs_resp_t *resp) {
	if (resp->status == 412) {
		// another device wrote it first: read that one
		if (++s->conflicts > MAX_CONFLICTS)
			return BRS_ERR_CONFLICT;
		s->step = 0;
		return BRS_OK;
	}
	if (!is_2xx(resp->status))
		return unexpected(resp);
	s->key_ok = true;
	s->step	  = 3;
	return BRS_OK;
}


/* =========================================================
 * own state recovery: the own manifest and directories, when the state was lost
 * ========================================================= */

static int issue_own(brs_sync_t *s, struct slot_t *sl) {
	// with a known state only the manifest: is the storage ahead of this state (a database
	// restored from a backup, or one that lost its last commits)?
	if (s->own_next < (s->own_known ? 1 : 3)) {
		const int which = s->own_next++;
		if (which == 0) {
			BRS_TRY(dev_path(&sl->path, s->tag, 'm', 0));
			sl->type	 = RQ_OWN_GET;
			sl->req.kind = BRS_REQ_GET;
			if (s->own_known && s->own_etag.len) {
				BRS_TRY(set_path(&sl->aux, (const char *)s->own_etag.data));
				sl->req.if_none_match = (const char *)sl->aux.data;
			}
		} else {
			sl->kind = which == 1 ? 's' : 'p';
			brs_buf_reset(&sl->path);
			BRS_TRY(brs_buf_printf(&sl->path, DEVICES_PATH "%s/%c/", s->tag, sl->kind));
			BRS_TRY(brs_buf_cstr(&sl->path));
			sl->type	 = RQ_OWN_LIST;
			sl->req.kind = BRS_REQ_LIST;
		}
		return ST_ISSUED;
	}
	if (s->inflight)
		return ST_WAIT;
	if (s->own_known)
		return ST_DONE;
	// own objects but no manifest: rather a read that came too early than a manifest never
	// written; this round leaves the own objects alone, the next one believes it
	if (s->own_objects && !s->own_found && !s->own_absent) {
		s->own_absent = true;
		return ST_DONE;
	}
	// whatever was found, the state now stands on the storage; unlisted leftovers of the lost
	// state may exist
	s->own_known = true;
	s->orphans	 = true;
	// objects but no manifest: the ops go up again (with today's deps), a snapshot is due at
	// once (see storage_reset)
	if (!s->own_objects || s->own.gen)
		s->snap_from = s->snap_from ? s->snap_from : s->now;
	s->dirty = true;
	return ST_DONE;
}

static int done_own_list(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	if (s->phase == PH_PUSH && s->reread_out)
		s->reread_out--;
	if (resp->status == 404)
		return BRS_OK;
	if (resp->status != 200)
		return unexpected(resp);
	uint64_t *next = sl->kind == 's' ? &s->next_seg : &s->next_snap;
	for (size_t i = 0; i < resp->n_entries; i++) {
		uint64_t n;
		if (!parse_n(resp->entries[i].name, &n))
			continue;
		// numbers in use, listed or not, are never taken again. The own ones grow one by one
		// from what this device knows (a lost state knows less, but never millions less): a
		// number far past them was planted, and must not use the numbers up
		const bool ours = n < *next + NUM_WINDOW;
		if (ours && n >= *next) {
			*next	 = n + 1;
			s->dirty = true;
		}
		if (s->phase != PH_COMPACT) {
			s->own_objects = s->own_objects || ours;
			continue;
		}
		// compaction: delete what no manifest lists
		bool listed = refs_has(&s->garbage, sl->kind, n) || refs_has(&s->deletes, sl->kind, n);
		if (sl->kind == 's')
			for (size_t j = 0; !listed && j < s->own.n_segs; j++)
				listed = s->own.segs[j].n == n;
		else
			listed = listed || s->own.snap.n == n;
		if (!listed) {
			BRS_TRY(refs_add(&s->deletes, sl->kind, n));
			s->dirty = true;
		}
	}
	return BRS_OK;
}


/* =========================================================
 * the device directories and their manifests
 * ========================================================= */

static int issue_list(brs_sync_t *s, struct slot_t *sl) {
	if (s->step == 0) {
		BRS_TRY(set_path(&sl->path, DEVICES_PATH));
		sl->type	 = RQ_LIST;
		sl->req.kind = BRS_REQ_LIST;
		s->step		 = 1;
		return ST_ISSUED;
	}
	return s->step == 1 ? ST_WAIT : ST_DONE;
}

static int done_list(brs_sync_t *s, const struct brs_resp_t *resp) {
	const size_t n = resp->status == 404 ? 0 : resp->n_entries;
	if (resp->status != 404 && resp->status != 200)
		return unexpected(resp);
	bool own_listed = false;
	for (size_t i = 0; i < s->n_peers; i++)
		s->peers[i].listed = false;
	for (size_t i = 0; i < n; i++) {
		const char *name = resp->entries[i].name;
		const size_t len = name ? strlen(name) : 0;
		if (len != BRS_SYNC_TAG_LEN + 1 || name[BRS_SYNC_TAG_LEN] != '/' || !is_tag(name, BRS_SYNC_TAG_LEN))
			continue;
		if (memcmp(name, s->tag, BRS_SYNC_TAG_LEN) == 0) {
			own_listed = true;
			continue;
		}
		size_t at = SIZE_MAX;
		for (size_t j = 0; j < s->n_peers; j++)
			if (memcmp(s->peers[j].tag, name, BRS_SYNC_TAG_LEN) == 0)
				at = j;
		if (at == SIZE_MAX) {
			char tag[BRS_SYNC_TAG_LEN + 1] = {0};
			memcpy(tag, name, BRS_SYNC_TAG_LEN);
			BRS_TRY(peer_add(s, tag, &at));
			s->dirty = true;
		}
		s->peers[at].listed = true;
	}
	// devices whose directory is gone: nothing to fetch; those whose manifest was read stay
	// known by their generation (bounded by the devices that had the key)
	s->stats.devices = 0;
	for (size_t i = 0; i < s->n_peers;) {
		struct peer_t *p = &s->peers[i];
		if (p->listed) {
			s->stats.devices++;
			i++;
			continue;
		}
		s->dirty = s->dirty || p->have || p->has_etag || !p->gen;
		if (p->gen) {
			brs_sync_manifest_free(&p->m);
			p->have		= false;
			p->has_etag = false;
			brs_buf_reset(&p->etag);
			i++;
			continue;
		}
		peer_free(p);
		s->peers[i] = s->peers[--s->n_peers];
	}
	if (!own_listed && s->own_known && (s->manifest_ms || s->own.n_segs || s->own.snap.n))
		storage_reset(s);
	s->list_ok = true;
	s->step	   = 2;
	return BRS_OK;
}

static int issue_manifest_get(brs_sync_t *s, struct slot_t *sl, size_t i, bool use_etag) {
	struct peer_t *p = &s->peers[i];
	p->want			 = false;
	p->busy			 = true;
	BRS_TRY(dev_path(&sl->path, p->tag, 'm', 0));
	sl->type	 = RQ_MANIFEST_GET;
	sl->req.kind = BRS_REQ_GET;
	sl->peer	 = i;
	if (use_etag && p->have && p->has_etag) {
		BRS_TRY(set_path(&sl->aux, (const char *)p->etag.data));
		sl->req.if_none_match = (const char *)sl->aux.data;
	}
	return ST_ISSUED;
}

static int issue_manifests(brs_sync_t *s, struct slot_t *sl) {
	for (size_t i = 0; i < s->n_peers; i++)
		if (s->peers[i].want)
			return issue_manifest_get(s, sl, i, true);
	return s->inflight ? ST_WAIT : ST_DONE;
}

static int done_manifest_get(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	struct peer_t *p = &s->peers[sl->peer];
	p->busy			 = false;
	if (resp->status == 304)
		return BRS_OK;
	if (resp->status == 404) {
		// a device without a manifest yet (or any more): nothing to fetch from it
		if (p->have) {
			brs_sync_manifest_free(&p->m);
			p->have		= false;
			p->has_etag = false;
			s->dirty	= true;
		}
		return BRS_OK;
	}
	if (resp->status != 200)
		return unexpected(resp);
	struct brs_sync_manifest_t m;
	brs_sync_manifest_init(&m);
	brs_buf_t pt = BRS_BUF_INIT;
	int rc		 = brs_sync_open(s->seg_key, BRS_OBJ_MANIFEST, (const char *)sl->path.data, resp->body, resp->body_len, &pt);
	if (rc == BRS_OK)
		rc = brs_sync_manifest_decode(&m, pt.data, pt.len);
	if (rc == BRS_OK) {
		char tag[BRS_SYNC_TAG_LEN + 1];
		tag_of(s, m.device, tag);
		// the path is authenticated, so this only fails for a device writing someone else's
		if (m.device == s->device || memcmp(tag, p->tag, BRS_SYNC_TAG_LEN) != 0)
			rc = BRS_ERR_CORRUPT;
	}
	// an older generation is a stale read of an eventually consistent storage or a replay: kept
	// out, also when the manifest went away in between
	if (rc == BRS_OK && m.gen >= p->gen) {
		brs_sync_manifest_free(&p->m);
		p->gen	= m.gen;
		p->m	= m;
		p->have = true;
		brs_sync_manifest_init(&m);
		brs_buf_reset(&p->etag);
		p->has_etag = resp->etag != NULL;
		if (resp->etag)
			rc = set_path(&p->etag, resp->etag);
		s->dirty = true;
	}
	brs_buf_free(&pt);
	brs_sync_manifest_free(&m);
	if (rc < 0 && rc != BRS_ERR_NOMEM) {
		peer_bad(s, p);
		s->manifests_ok = false;
		rc				= BRS_OK;
	}
	return rc;
}


/* =========================================================
 * pull: snapshots, segments, apply
 * ========================================================= */

// the host lacks own ops that are in own segments on the storage (its database lost its last
// commits or came back from a backup): they are pulled like another device's, before anything
// new goes up
static bool own_behind(const brs_sync_t *s) { return s->own_known && chain_pos(s, s->device) < s->uploaded; }

// the chains of segments to pull: peer i, or SELF for the own one
#define SELF (SIZE_MAX - 1)

static const struct brs_sync_manifest_t *chain_m(const brs_sync_t *s, size_t i) { return i == SELF ? &s->own : &s->peers[i].m; }

static const char *chain_tag(const brs_sync_t *s, size_t i) { return i == SELF ? s->tag : s->peers[i].tag; }

// its segments may be fetched now
static bool chain_open(const brs_sync_t *s, size_t i) {
	if (i == SELF)
		return own_behind(s) && !s->own_bad;
	const struct peer_t *p = &s->peers[i];
	return p->have && !p->skip && !p->busy && !p->want;
}

// a snapshot to import before the segments: when segments the host needs are gone, or
// fetching them would cost more than the snapshot, or (stuck) nothing fetched can be applied
// and nothing more can be fetched. The one that covers most wins
static bool pick_bootstrap(brs_sync_t *s, bool stuck, size_t *out) {
	if (!s->host.snapshot_import)
		return false;
	uint64_t need = 0;
	for (size_t k = 0; k <= s->n_peers; k++) {
		const size_t i = k < s->n_peers ? k : SELF;
		if (!chain_open(s, i))
			continue;
		const struct brs_sync_manifest_t *m = chain_m(s, i);
		const uint64_t c					= covered_upto(s, m->device);
		for (size_t j = 0; j < m->n_segs; j++)
			if (m->segs[j].last > c)
				need += m->segs[j].size;
	}
	bool found		  = false;
	uint64_t best_sum = 0;
	for (size_t k = 0; k <= s->n_peers; k++) {
		const size_t i = k < s->n_peers ? k : SELF;
		if (i == SELF ? !own_behind(s) || s->own_snap_bad : !chain_open(s, i) || s->peers[i].snap_bad)
			continue;
		const struct brs_sync_snap_t *snap = &chain_m(s, i)->snap;
		const brs_vv_t *covers			   = &snap->covers;
		bool adds						   = false;
		for (size_t e = 0; !adds && e < covers->n; e++)
			adds = covers->e[e].seq > chain_pos(s, covers->e[e].device);
		if (!snap->n || !adds)
			continue;
		bool useful = stuck || need > snap->size;
		for (size_t e = 0; !useful && e < covers->n; e++) {
			const uint64_t d = covers->e[e].device;
			if (covers->e[e].seq <= chain_pos(s, d))
				continue;
			size_t ci = SELF;
			if (d != s->device) {
				const struct peer_t *p = peer_of_device(s, d);
				if (!p) {
					// a device whose ops only snapshots still have
					useful = true;
					continue;
				}
				ci = (size_t)(p - s->peers);
			}
			if (!chain_open(s, ci))
				continue;
			// its segments start past what the host has: they were collected
			const struct brs_sync_manifest_t *m = chain_m(s, ci);
			const uint64_t c					= covered_upto(s, d);
			for (size_t j = 0; j < m->n_segs; j++)
				if (m->segs[j].last > c) {
					useful = m->segs[j].first > c + 1 && covers->e[e].seq > c;
					break;
				}
		}
		const uint64_t sum = vv_sum(covers);
		if (useful && (!found || sum > best_sum)) {
			found	 = true;
			*out	 = i;
			best_sum = sum;
		}
	}
	return found;
}

static bool fetching(const brs_sync_t *s, uint64_t device, uint64_t n) {
	for (unsigned i = 0; i < s->max_inflight; i++) {
		const struct slot_t *sl = s->slots[i];
		if (sl && sl->used && sl->type == RQ_SEGMENT_GET && sl->device == device && sl->n == n)
			return true;
	}
	return false;
}

// the next segment to fetch: each device's chain from what is covered, level by level across
// the devices. The head of a chain (the segment with the next seq to apply) is always fetched,
// the rest only while the queue has room and not again after an eviction: so the queue is
// bounded and still always holds what can go next
static bool pick_segment(const brs_sync_t *s, size_t *pp, size_t *ps) {
	const bool room = s->queue_bytes + s->seg_bytes < QUEUE_BYTES / 2 && s->n_queue + s->seg_busy < QUEUE_SEGS / 2;
	size_t best		= SIZE_MAX;
	for (size_t c_i = 0; c_i <= s->n_peers; c_i++) {
		const size_t i = c_i < s->n_peers ? c_i : SELF;
		if (!chain_open(s, i))
			continue;
		const struct brs_sync_manifest_t *m = chain_m(s, i);
		const uint64_t dev					= m->device;
		const uint64_t c					= covered_upto(s, dev);
		// a queued head counts as the first level
		size_t level = c > chain_pos(s, dev);
		bool first	 = true;
		for (size_t j = 0; j < m->n_segs; j++) {
			const struct brs_sync_seg_t *g = &m->segs[j];
			if (g->last <= c)
				continue;
			// a gap: those segments were collected, only a snapshot helps
			if (first && g->first > c + 1)
				break;
			first					  = false;
			const struct skipseg_t *k = skipseg_find(s, dev, g->n);
			if (k && k->missing)
				break;
			if (queued(s, dev, g->n) || fetching(s, dev, g->n)) {
				level++;
				continue;
			}
			if (level > 0 && (!room || k))
				break;
			if (level < best) {
				best = level;
				*pp	 = i;
				*ps	 = j;
			}
			break;
		}
	}
	return best != SIZE_MAX;
}

static int issue_segment_get(brs_sync_t *s, struct slot_t *sl, size_t pi, size_t si) {
	const struct brs_sync_manifest_t *m = chain_m(s, pi);
	const struct brs_sync_seg_t *g		= &m->segs[si];
	BRS_TRY(dev_path(&sl->path, chain_tag(s, pi), 's', g->n));
	sl->type	 = RQ_SEGMENT_GET;
	sl->req.kind = BRS_REQ_GET;
	// the manifest says how long it is: the queue counts on that
	sl->req.max_len = object_bound(g->size);
	sl->peer		= pi;
	sl->device		= m->device;
	sl->n			= g->n;
	sl->first		= g->first;
	sl->last		= g->last;
	sl->count		= g->size;
	s->seg_bytes += g->size;
	s->seg_busy++;
	return ST_ISSUED;
}

static int issue_snapshot_get(brs_sync_t *s, struct slot_t *sl, size_t pi) {
	const struct brs_sync_manifest_t *m = chain_m(s, pi);
	BRS_TRY(dev_path(&sl->path, chain_tag(s, pi), 'p', m->snap.n));
	sl->type		= RQ_SNAPSHOT_GET;
	sl->req.kind	= BRS_REQ_GET;
	sl->req.max_len = object_bound(m->snap.size);
	sl->peer		= pi;
	sl->device		= m->device;
	sl->n			= m->snap.n;
	s->snap_busy	= true;
	return ST_ISSUED;
}

static int issue_pull(brs_sync_t *s, struct slot_t *sl) {
	// manifests to read again after a 404, without the ETag
	for (size_t i = 0; i < s->n_peers; i++)
		if (s->peers[i].want && !s->peers[i].busy)
			return issue_manifest_get(s, sl, i, false);
	if (s->snap_busy)
		return ST_WAIT;
	size_t pi, si;
	if (!pick_bootstrap(s, false, &pi)) {
		if (pick_segment(s, &pi, &si))
			return issue_segment_get(s, sl, pi, si);
		if (s->inflight)
			return ST_WAIT;
		// what waits in the queue cannot go and nothing more can be fetched: a snapshot that
		// covers more unties the knot (left by ops uploaded again after a storage reset, or by
		// a device skipped for bad data)
		if (!s->n_queue || !pick_bootstrap(s, true, &pi))
			return ST_DONE;
	}
	return issue_snapshot_get(s, sl, pi);
}

static int done_segment_get(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	s->seg_bytes -= MIN(s->seg_bytes, sl->count);
	s->seg_busy--;
	struct peer_t *p = sl->peer == SELF ? NULL : &s->peers[sl->peer];
	if (resp->status == 404) {
		// compacted away: the manifest says where the ops went (once per round)
		if (p && !p->refetched) {
			p->refetched = true;
			p->want		 = true;
		}
		return skipseg_add(s, sl->device, sl->n, true);
	}
	if (resp->status != 200)
		return unexpected(resp);
	struct qseg_t *q = calloc(1, sizeof *q);
	if (!q)
		return BRS_ERR_NOMEM;
	q->n   = sl->n;
	int rc = brs_sync_open(s->seg_key, BRS_OBJ_SEGMENT, (const char *)sl->path.data, resp->body, resp->body_len, &q->payload);
	if (rc == BRS_OK)
		rc = brs_sync_segment_decode(&q->seg, q->payload.data, q->payload.len);
	if (rc == BRS_OK && (q->seg.device != sl->device || q->seg.first != sl->first || q->seg.last != sl->last))
		rc = BRS_ERR_CORRUPT;
	if (rc < 0) {
		qseg_free(q);
		if (rc == BRS_ERR_NOMEM)
			return rc;
		if (p && !p->skip)
			peer_bad(s, p);
		else if (!p && !s->own_bad) {
			s->own_bad = true;
			s->stats.skipped++;
		}
		return BRS_OK;
	}
	if (q->seg.last <= chain_pos(s, q->seg.device)) {
		qseg_free(q);
		return BRS_OK;
	}
	rc = queue_add(s, q);
	if (rc < 0) {
		qseg_free(q);
		return rc;
	}
	BRS_TRY(apply_ready(s));
	return queue_evict(s);
}

static int done_snapshot_get(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	s->snap_busy	 = false;
	struct peer_t *p = sl->peer == SELF ? NULL : &s->peers[sl->peer];
	if (resp->status == 404 && !p) {
		s->own_snap_bad = true;
		return BRS_OK;
	}
	if (resp->status == 404) {
		// superseded: the manifest names the new one
		if (!p->refetched) {
			p->refetched = true;
			p->want		 = true;
		} else
			p->snap_bad = true;
		return BRS_OK;
	}
	if (resp->status != 200)
		return unexpected(resp);
	brs_buf_t pt	  = BRS_BUF_INIT;
	brs_vv_t covers	  = BRS_VV_INIT;
	uint64_t device	  = 0;
	const uint8_t *st = NULL;
	size_t st_len	  = 0;
	int rc			  = brs_sync_open(s->seg_key, BRS_OBJ_SNAPSHOT, (const char *)sl->path.data, resp->body, resp->body_len, &pt);
	if (rc == BRS_OK)
		rc = brs_sync_snapshot_decode(pt.data, pt.len, &device, &covers, &st, &st_len);
	if (rc == BRS_OK && device != sl->device)
		rc = BRS_ERR_CORRUPT;
	if (rc == BRS_OK)
		rc = s->host.snapshot_import(s->host.ctx, st, st_len, &covers);
	// the own one: its own ops past own_pos were compared (or taken)
	if (rc == BRS_OK && !p)
		s->own_pos = MAX(s->own_pos, brs_vv_get(&covers, s->device));
	brs_buf_free(&pt);
	brs_vv_free(&covers);
	// one import of it per round, whatever the host made of it: never a loop
	if (p)
		p->snap_bad = true;
	else
		s->own_snap_bad = true;
	if (rc == BRS_ERR_CORRUPT || rc == BRS_ERR_CRYPTO || rc == BRS_ERR_VERSION) {
		if (p)
			peer_bad(s, p);
		else
			s->stats.skipped++;
		return BRS_OK;
	}
	BRS_TRY(rc);
	BRS_TRY(refresh_applied(s));
	BRS_TRY(refresh_own_pos(s));
	return apply_ready(s);
}


/* =========================================================
 * push: own segments, the manifest, notify; blob uploads alongside
 * ========================================================= */

static void collect_id(void *arg, const brs_id_t *id) {
	brs_sync_t *s = arg;
	if (s->blob_err)
		return;
	if (s->n_blobs == s->cap_blobs) {
		const size_t cap = s->cap_blobs ? s->cap_blobs * 2 : 16;
		brs_id_t *list	 = realloc(s->blobs, cap * sizeof *list);
		if (!list) {
			s->blob_err = BRS_ERR_NOMEM;
			return;
		}
		s->blobs	 = list;
		s->cap_blobs = cap;
	}
	s->blobs[s->n_blobs++] = *id;
}

static int issue_blob_put(brs_sync_t *s, struct slot_t *sl) {
	while (s->blob_next < s->n_blobs) {
		sl->blob = s->blobs[s->blob_next++];
		brs_buf_reset(&sl->aux);
		const int rc = s->host.blob_path(s->host.ctx, &sl->blob, &sl->aux);
		// a blob whose file went away cannot be uploaded: it must not stop the rest
		if (rc == BRS_ERR_NOTFOUND || rc == BRS_ERR_IO)
			continue;
		BRS_TRY(rc);
		BRS_TRY(brs_buf_cstr(&sl->aux));
		BRS_TRY(blob_req_path(&sl->path, &sl->blob));
		sl->type			= RQ_BLOB_PUT;
		sl->req.kind		= BRS_REQ_PUT;
		sl->req.body_path	= (const char *)sl->aux.data;
		sl->req.create_only = true;
		s->blob_busy++;
		return ST_ISSUED;
	}
	return ST_DONE;
}

static int issue_push(brs_sync_t *s, struct slot_t *sl) {
	int rc;
	switch (s->step) {
	case PS_SEGS: {
		// own segments go one at a time, so that the numbers and seqs stay in step
		if (s->seg_put || (s->reread_out && !s->reread))
			break;
		if (s->reread) {
			// the manifest says what the storage has; s/ which numbers are taken, all at once
			// rather than one 412 at a time
			if (s->reread == 1) {
				BRS_TRY(dev_path(&sl->path, s->tag, 'm', 0));
				sl->type	 = RQ_OWN_GET;
				sl->req.kind = BRS_REQ_GET;
				s->reread	 = 2;
			} else {
				sl->kind = 's';
				brs_buf_reset(&sl->path);
				BRS_TRY(brs_buf_printf(&sl->path, DEVICES_PATH "%s/s/", s->tag));
				BRS_TRY(brs_buf_cstr(&sl->path));
				sl->type	 = RQ_OWN_LIST;
				sl->req.kind = BRS_REQ_LIST;
				s->reread	 = 0;
			}
			s->reread_out++;
			return ST_ISSUED;
		}
		// nothing new while the host lacks own ops of the storage or has not compared them: its
		// new ops would take their seqs, or follow ops that differ
		if (!own_behind(s)) {
			// deps: what the host applied when the segment is made, which covers what every op in
			// it depended on when it was made
			BRS_TRY(refresh_applied(s));
			brs_vv_t deps = BRS_VV_INIT;
			rc			  = brs_vv_copy(&deps, &s->applied);
			if (rc == BRS_OK)
				rc = brs_vv_set(&deps, s->device, 0);
			if (rc == BRS_OK)
				rc = build_segment(s, sl, s->next_seg, s->uploaded + 1, UINT64_MAX, SEG_OPS_BYTES, &deps);
			brs_vv_free(&deps);
			BRS_TRY(rc);
			if (rc == ST_ISSUED) {
				sl->type   = RQ_SEGMENT_PUT;
				s->seg_put = true;
				return ST_ISSUED;
			}
		}
		s->step = PS_MANIFEST;
	}
		// fall through
	case PS_MANIFEST:
		if (manifest_due(s) && s->own_checked) {
			s->step = PS_MANIFEST_WAIT;
			return issue_manifest_put(s, sl);
		}
		s->step = PS_NOTIFY;
		// fall through
	case PS_NOTIFY:
		// after the blobs, so that a poked device finds everything the new ops link to
		if (s->blob_next < s->n_blobs || s->blob_busy)
			break;
		s->step = PS_DONE;
		if (s->unannounced && !s->manifest_dirty) {
			BRS_TRY(set_path(&sl->path, ""));
			brs_buf_reset(&sl->body);
			BRS_TRY(brs_buf_printf(&sl->body, "{\"from\":\"%s\"}", s->tag));
			sl->type	 = RQ_NOTIFY;
			sl->req.kind = BRS_REQ_NOTIFY;
			return ST_ISSUED;
		}
		break;
	default:
		break;
	}
	// blobs take the slots the log leaves free
	rc = issue_blob_put(s, sl);
	if (rc != ST_DONE)
		return rc;
	if (s->step == PS_DONE && !s->inflight)
		return ST_DONE;
	return ST_WAIT;
}

static int done_segment_put(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	s->seg_put	= false;
	s->next_seg = MAX(s->next_seg, sl->n + 1);
	s->dirty	= true;
	if (resp->status == 412) {
		// the number is taken: the state is behind the storage (or a lost PUT landed)
		s->orphans = true;
		if (++s->conflicts > MAX_CONFLICTS)
			return BRS_ERR_CONFLICT;
		s->reread = 1;
		return BRS_OK;
	}
	if (!is_2xx(resp->status))
		return unexpected(resp);
	BRS_TRY(brs_sync_manifest_insert(&s->own, s->own.n_segs, sl->n, sl->first, sl->last, sl->body.len, &sl->vv));
	s->uploaded		  = sl->last;
	s->own_pos		  = MAX(s->own_pos, sl->last);
	s->manifest_dirty = true;
	s->unannounced	  = true;
	s->stats.ops_sent += sl->count;
	s->stats.bytes_up += sl->body.len;
	return state_save(s);
}

static int done_blob_put(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	s->blob_busy--;
	// 412: the same blob (same plaintext, same id) is there already
	if (!is_2xx(resp->status) && resp->status != 412)
		return unexpected(resp);
	return s->host.blob_uploaded(s->host.ctx, &sl->blob);
}

static int done_notify(brs_sync_t *s, const struct brs_resp_t *resp) {
	// best effort: a storage without realtime may refuse it
	if (is_2xx(resp->status)) {
		s->unannounced = false;
		s->dirty	   = true;
	}
	return BRS_OK;
}


/* =========================================================
 * blob downloads
 * ========================================================= */

static int issue_blob_get(brs_sync_t *s, struct slot_t *sl) {
	if (s->blob_next < s->n_blobs) {
		sl->blob = s->blobs[s->blob_next++];
		brs_buf_reset(&sl->aux);
		BRS_TRY(s->host.temp_path(s->host.ctx, &sl->aux));
		BRS_TRY(brs_buf_cstr(&sl->aux));
		BRS_TRY(blob_req_path(&sl->path, &sl->blob));
		sl->type		  = RQ_BLOB_GET;
		sl->req.kind	  = BRS_REQ_GET;
		sl->req.save_path = (const char *)sl->aux.data;
		sl->req.max_len	  = BRS_SYNC_BLOB_MAX_LEN;
		if (s->host.blob_size) {
			// the metadata came from a device with the key: its size is the size
			uint64_t size;
			const int rc = s->host.blob_size(s->host.ctx, &sl->blob, &size);
			if (rc == BRS_OK && brs_blob_encrypted_size(size) != UINT64_MAX)
				sl->req.max_len = brs_blob_encrypted_size(size);
			else if (rc < 0 && rc != BRS_ERR_NOTFOUND)
				return rc;
		}
		return ST_ISSUED;
	}
	return s->inflight ? ST_WAIT : ST_DONE;
}

static int done_blob_get(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	// 404: not uploaded yet, a later round gets it
	if (resp->status == 404)
		return BRS_OK;
	if (resp->status != 200)
		return unexpected(resp);
	const int rc = s->host.blob_downloaded(s->host.ctx, &sl->blob, (const char *)sl->aux.data);
	if (rc == BRS_ERR_CORRUPT || rc == BRS_ERR_CRYPTO || rc == BRS_ERR_VERSION) {
		s->stats.skipped++;
		return BRS_OK;
	}
	return rc;
}


/* =========================================================
 * compaction: merges, snapshot, garbage
 * ========================================================= */

static void merges_free(brs_sync_t *s) {
	for (size_t i = 0; i < s->n_merges; i++)
		brs_vv_free(&s->merges[i].deps);
	free(s->merges);
	s->merges	= NULL;
	s->n_merges = 0;
}

// runs of consecutive own segments to merge, oldest first, while there are too many. Only
// segments with equal deps: a merged segment waits for the deps of its last part, and with
// different ones that could wait for ops that themselves wait for its first part
static int plan_merges(brs_sync_t *s) {
	merges_free(s);
	const struct brs_sync_manifest_t *m = &s->own;
	// they are built from the host's ops: not before those are known to be the storage's
	if (m->n_segs <= COMPACT_SEGS || own_behind(s))
		return BRS_OK;
	s->merges = calloc(MAX_MERGES, sizeof *s->merges);
	if (!s->merges)
		return BRS_ERR_NOMEM;
	size_t count = m->n_segs;
	for (size_t i = 0; i < m->n_segs && count > COMPACT_SEGS && s->n_merges < MAX_MERGES;) {
		size_t j	   = i;
		uint64_t bytes = m->segs[i].size;
		while (j + 1 < m->n_segs && vv_eq(&m->segs[j + 1].deps, &m->segs[i].deps) && bytes + m->segs[j + 1].size <= MERGE_BYTES)
			bytes += m->segs[++j].size;
		if (j > i) {
			struct merge_t *mg = &s->merges[s->n_merges++];
			mg->first		   = m->segs[i].first;
			mg->last		   = m->segs[j].last;
			BRS_TRY(brs_vv_copy(&mg->deps, &m->segs[i].deps));
			count -= j - i;
		}
		i = j + 1;
	}
	return BRS_OK;
}

static int done_merge_put(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	s->merge_busy = false;
	s->next_seg	  = MAX(s->next_seg, sl->n + 1);
	s->dirty	  = true;
	if (resp->status == 412) {
		// the number is taken: the same merge goes again under the next one
		s->orphans = true;
		if (++s->conflicts > MAX_CONFLICTS)
			s->merge_next = s->n_merges;
		return BRS_OK;
	}
	if (!is_2xx(resp->status))
		return unexpected(resp);
	s->merge_next++;
	s->stats.bytes_up += sl->body.len;
	struct brs_sync_manifest_t *m = &s->own;
	size_t i = 0, j = 0;
	while (i < m->n_segs && m->segs[i].first != sl->first)
		i++;
	for (j = i; j < m->n_segs && m->segs[j].last != sl->last; j++)
		;
	if (j >= m->n_segs) {
		// the run changed meanwhile: the merged object is not needed
		BRS_TRY(refs_add(&s->garbage, 's', sl->n));
		return state_save(s);
	}
	for (size_t k = i; k <= j; k++)
		BRS_TRY(refs_add(&s->garbage, 's', m->segs[k].n));
	brs_sync_manifest_remove(m, i, j - i + 1);
	BRS_TRY(brs_sync_manifest_insert(m, i, sl->n, sl->first, sl->last, sl->body.len, &sl->vv));
	s->manifest_dirty = true;
	return state_save(s);
}

static bool snapshot_due(const brs_sync_t *s) {
	if (!s->host.snapshot_export)
		return false;
	const uint64_t covered = brs_vv_get(&s->own.snap.covers, s->device);
	uint64_t bytes		   = 0;
	for (size_t i = 0; i < s->own.n_segs; i++)
		if (s->own.segs[i].last > covered)
			bytes += s->own.segs[i].size;
	if (bytes > SNAP_BYTES)
		return true;
	return s->now >= s->snap_from + SNAP_EVERY_MS && !vv_eq(&s->applied, &s->own.snap.covers);
}

static int build_snapshot(brs_sync_t *s, struct slot_t *sl) {
	brs_buf_t st = BRS_BUF_INIT, payload = BRS_BUF_INIT;
	int rc = s->host.snapshot_export(s->host.ctx, &st, &sl->vv);
	if (rc == BRS_OK)
		rc = brs_sync_snapshot_encode(s->device, &sl->vv, st.data, st.len, &payload);
	if (rc == BRS_OK)
		rc = dev_path(&sl->path, s->tag, 'p', s->next_snap);
	if (rc == BRS_OK)
		rc = brs_sync_seal(s->seg_key, BRS_OBJ_SNAPSHOT, (const char *)sl->path.data, payload.data, payload.len, &sl->body);
	brs_buf_free(&st);
	brs_buf_free(&payload);
	// beyond what any reader would open: no snapshot, the segments stay. And never one with own
	// ops not in segments yet (the host made some meanwhile): a device importing it would make
	// segments depending on them, and the segment that brings them could depend on those
	if (rc == BRS_ERR_RANGE || (rc == BRS_OK && brs_vv_get(&sl->vv, s->device) > s->uploaded)) {
		s->snap_state = 2;
		return ST_DONE;
	}
	BRS_TRY(rc);
	sl->type			= RQ_SNAPSHOT_PUT;
	sl->req.kind		= BRS_REQ_PUT;
	sl->req.create_only = true;
	sl->n				= s->next_snap;
	s->snap_state		= 1;
	return ST_ISSUED;
}

static int done_snapshot_put(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	s->next_snap = MAX(s->next_snap, sl->n + 1);
	s->dirty	 = true;
	if (resp->status == 412) {
		s->orphans	  = true;
		s->snap_state = ++s->conflicts > MAX_CONFLICTS ? 2 : 0;
		return BRS_OK;
	}
	if (!is_2xx(resp->status))
		return unexpected(resp);
	s->snap_state = 2;
	s->stats.bytes_up += sl->body.len;
	// the old snapshot goes once the manifest names the new one
	if (s->own.snap.n)
		BRS_TRY(refs_add(&s->garbage, 'p', s->own.snap.n));
	BRS_TRY(brs_vv_copy(&s->own.snap.covers, &sl->vv));
	s->own.snap.n	  = sl->n;
	s->own.snap.size  = sl->body.len;
	s->own.snap.time  = s->now;
	s->snap_from	  = s->now;
	s->manifest_dirty = true;
	return state_save(s);
}

// own segments the own snapshot covers and every device active within ACTIVE_MS has applied;
// the newest one always stays, it carries the numbering of the seqs
static int collect_garbage(brs_sync_t *s) {
	if (!s->own.snap.n || !s->list_ok || !s->manifests_ok)
		return BRS_OK;
	uint64_t limit = brs_vv_get(&s->own.snap.covers, s->device);
	for (size_t i = 0; i < s->n_peers; i++) {
		const struct peer_t *p = &s->peers[i];
		if (p->have && p->m.time + ACTIVE_MS >= s->now)
			limit = MIN(limit, brs_vv_get(&p->m.applied, s->device));
	}
	size_t k = 0;
	while (k + 1 < s->own.n_segs && s->own.segs[k].last <= limit) {
		BRS_TRY(refs_add(&s->garbage, 's', s->own.segs[k].n));
		k++;
	}
	if (k) {
		brs_sync_manifest_remove(&s->own, 0, k);
		s->manifest_dirty = true;
		s->dirty		  = true;
	}
	return BRS_OK;
}

static int issue_compact(brs_sync_t *s, struct slot_t *sl) {
	int rc;
	switch (s->step) {
	case CS_MERGE:
		if (s->merge_busy)
			return ST_WAIT;
		while (s->merge_next < s->n_merges) {
			const struct merge_t *mg = &s->merges[s->merge_next];
			rc						 = build_segment(s, sl, s->next_seg, mg->first, mg->last, SIZE_MAX, &mg->deps);
			// the host no longer has those ops in one piece: leave the run
			if (rc == BRS_ERR_CORRUPT || rc == ST_DONE || (rc == ST_ISSUED && sl->last != mg->last)) {
				s->merge_next++;
				continue;
			}
			BRS_TRY(rc);
			sl->type	  = RQ_MERGE_PUT;
			s->merge_busy = true;
			return ST_ISSUED;
		}
		s->step = CS_SNAP;
		// fall through
	case CS_SNAP:
		if (s->snap_state == 1)
			return ST_WAIT;
		if (s->snap_state == 0) {
			BRS_TRY(refresh_applied(s));
			// only when all own ops are in segments (see build_snapshot), and the host has them
			// all (a snapshot covering fewer would replace one covering more)
			if (brs_vv_get(&s->applied, s->device) == s->uploaded && !own_behind(s) && snapshot_due(s)) {
				rc = build_snapshot(s, sl);
				if (rc != ST_DONE)
					return rc;
			}
			s->snap_state = 2;
		}
		BRS_TRY(collect_garbage(s));
		s->step = CS_MANIFEST;
		// fall through
	case CS_MANIFEST:
		if ((s->manifest_dirty || s->garbage.n) && s->own_checked) {
			s->step = CS_MANIFEST_WAIT;
			return issue_manifest_put(s, sl);
		}
		s->step = CS_ORPHANS;
		// fall through
	case CS_ORPHANS:
		// only against a manifest of ours that the storage is known to hold: an object it lists
		// is never an orphan, even if this state does not know it
		if (s->orphans && s->manifest_ms && !s->manifest_dirty) {
			if (s->orph_next < 2) {
				sl->kind = s->orph_next++ == 0 ? 's' : 'p';
				brs_buf_reset(&sl->path);
				BRS_TRY(brs_buf_printf(&sl->path, DEVICES_PATH "%s/%c/", s->tag, sl->kind));
				BRS_TRY(brs_buf_cstr(&sl->path));
				sl->type	 = RQ_OWN_LIST;
				sl->req.kind = BRS_REQ_LIST;
				return ST_ISSUED;
			}
			if (s->inflight)
				return ST_WAIT;
			s->orphans = false;
			s->dirty   = true;
		}
		s->step = CS_DELETE;
		// fall through
	case CS_DELETE: {
		for (size_t i = 0; i < s->deletes.n; i++) {
			struct ref_t *e = &s->deletes.e[i];
			if (e->state != 0)
				continue;
			e->state = 1;
			BRS_TRY(dev_path(&sl->path, s->tag, e->kind, e->n));
			sl->type	 = RQ_DELETE;
			sl->req.kind = BRS_REQ_DELETE;
			sl->idx		 = i;
			return ST_ISSUED;
		}
		if (s->inflight)
			return ST_WAIT;
		size_t kept = 0;
		for (size_t i = 0; i < s->deletes.n; i++)
			if (s->deletes.e[i].state != 2)
				s->deletes.e[kept++] = s->deletes.e[i];
		if (kept != s->deletes.n) {
			s->deletes.n = kept;
			BRS_TRY(state_save(s));
		}
		s->step = CS_DONE;
	}
		// fall through
	default:
		return s->step == CS_MANIFEST_WAIT ? ST_WAIT : ST_DONE;
	}
}

static int done_delete(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	if (!is_2xx(resp->status) && resp->status != 404)
		return unexpected(resp);
	if (sl->idx < s->deletes.n)
		s->deletes.e[sl->idx].state = 2;
	return BRS_OK;
}


/* =========================================================
 * the round
 * ========================================================= */

static void slot_clear(struct slot_t *sl) {
	sl->used = false;
	sl->type = 0;
	sl->peer = sl->idx = 0;
	sl->device = sl->n = sl->first = sl->last = sl->count = 0;
	sl->kind											  = 0;
	memset(&sl->blob, 0, sizeof sl->blob);
	sl->vv.n = 0;
	brs_buf_reset(&sl->path);
	brs_buf_reset(&sl->body);
	brs_buf_reset(&sl->aux);
	memset(&sl->req, 0, sizeof sl->req);
}

static void slot_free(struct slot_t *sl) {
	brs_vv_free(&sl->vv);
	brs_buf_free(&sl->path);
	brs_buf_free(&sl->body);
	brs_buf_free(&sl->aux);
}

static int enter(brs_sync_t *s) {
	s->step		 = 0;
	s->active	 = false;
	s->conflicts = 0;
	switch (s->phase) {
	case PH_KEYCHECK:
		s->active = !s->key_ok;
		break;
	case PH_OWN:
		// known: the manifest still, also if this state never wrote one (a backup from before)
		s->active	   = (s->flags & (s->own_known ? BRS_SYNC_ALL : BRS_SYNC_PUSH | BRS_SYNC_COMPACT)) != 0;
		s->own_next	   = 0;
		s->own_objects = false;
		s->own_found   = false;
		break;
	case PH_LIST:
		s->active = s->flags & (BRS_SYNC_PULL | BRS_SYNC_COMPACT);
		break;
	case PH_MANIFESTS:
		s->active		= s->list_ok;
		s->manifests_ok = s->list_ok;
		for (size_t i = 0; i < s->n_peers; i++)
			s->peers[i].want = s->peers[i].listed;
		break;
	case PH_PULL:
		s->active = (s->flags & BRS_SYNC_PULL) && s->list_ok;
		if (s->active) {
			// queued from earlier rounds: maybe their turn came
			BRS_TRY(refresh_applied(s));
			BRS_TRY(apply_ready(s));
		}
		break;
	case PH_PUSH:
		s->active  = (s->flags & BRS_SYNC_PUSH) && s->own_known;
		s->n_blobs = s->blob_next = 0;
		s->blob_busy			  = 0;
		s->seg_put				  = false;
		s->reread				  = 0;
		s->reread_out			  = 0;
		s->step					  = PS_SEGS;
		if (s->active && s->host.blobs_to_upload && s->host.blob_path && s->host.blob_uploaded) {
			s->blob_err = BRS_OK;
			BRS_TRY(s->host.blobs_to_upload(s->host.ctx, collect_id, s));
			BRS_TRY(s->blob_err);
		}
		break;
	case PH_BLOBS:
		s->active  = (s->flags & BRS_SYNC_BLOBS) && s->host.blobs_wanted && s->host.temp_path && s->host.blob_downloaded;
		s->n_blobs = s->blob_next = 0;
		if (s->active) {
			s->blob_err = BRS_OK;
			BRS_TRY(s->host.blobs_wanted(s->host.ctx, collect_id, s));
			BRS_TRY(s->blob_err);
		}
		break;
	case PH_COMPACT:
		s->active	  = (s->flags & BRS_SYNC_COMPACT) && s->own_known;
		s->merge_next = 0;
		s->merge_busy = false;
		s->snap_state = 0;
		s->orph_next  = 0;
		s->step		  = CS_MERGE;
		for (size_t i = 0; i < s->deletes.n; i++)
			s->deletes.e[i].state = 0;
		if (s->active)
			BRS_TRY(plan_merges(s));
		break;
	case PH_END:
		break;
	}
	return BRS_OK;
}

static int issue(brs_sync_t *s, struct slot_t *sl) {
	if (!s->active)
		return ST_DONE;
	switch (s->phase) {
	case PH_KEYCHECK:
		return issue_keycheck(s, sl);
	case PH_OWN:
		return issue_own(s, sl);
	case PH_LIST:
		return issue_list(s, sl);
	case PH_MANIFESTS:
		return issue_manifests(s, sl);
	case PH_PULL:
		return issue_pull(s, sl);
	case PH_PUSH:
		return issue_push(s, sl);
	case PH_BLOBS:
		return issue_blob_get(s, sl);
	case PH_COMPACT:
		return issue_compact(s, sl);
	case PH_END:
		break;
	}
	return ST_DONE;
}

static int handle(brs_sync_t *s, struct slot_t *sl, const struct brs_resp_t *resp) {
	switch (sl->type) {
	case RQ_KEYCHECK_GET:
		return done_keycheck_get(s, resp);
	case RQ_KEYCHECK_PUT:
		return done_keycheck_put(s, resp);
	case RQ_OWN_GET:
		return done_own_get(s, sl, resp);
	case RQ_OWN_LIST:
		return done_own_list(s, sl, resp);
	case RQ_LIST:
		return done_list(s, resp);
	case RQ_MANIFEST_GET:
		return done_manifest_get(s, sl, resp);
	case RQ_SNAPSHOT_GET:
		return done_snapshot_get(s, sl, resp);
	case RQ_SEGMENT_GET:
		return done_segment_get(s, sl, resp);
	case RQ_SEGMENT_PUT:
		return done_segment_put(s, sl, resp);
	case RQ_MERGE_PUT:
		return done_merge_put(s, sl, resp);
	case RQ_SNAPSHOT_PUT:
		return done_snapshot_put(s, sl, resp);
	case RQ_MANIFEST_PUT:
		return done_manifest_put(s, sl, resp);
	case RQ_NOTIFY:
		return done_notify(s, resp);
	case RQ_BLOB_PUT:
		return done_blob_put(s, sl, resp);
	case RQ_BLOB_GET:
		return done_blob_get(s, sl, resp);
	case RQ_DELETE:
		return done_delete(s, sl, resp);
	}
	return BRS_ERR_STATE;
}

// a GET whose body was over its max_len: an object that cannot be what it should, handled as
// one that does not open (the device is skipped for the round, the keycheck is foreign); a blob
// is skipped
static int too_long(brs_sync_t *s, struct slot_t *sl) {
	if (sl->type == RQ_BLOB_GET) {
		s->stats.skipped++;
		return BRS_OK;
	}
	static const struct brs_resp_t unreadable = {.status = 200};
	return handle(s, sl, &unreadable);
}

// end the round: what is still out is forgotten, but its memory stays until it is completed
static int finish(brs_sync_t *s) {
	int err = s->err;
	for (unsigned i = 0; i < s->max_inflight; i++) {
		struct slot_t *sl = s->slots[i];
		if (!sl)
			continue;
		if (sl->used) {
			if (own_put(sl->type))
				own_put_lost(s, sl);
			sl->next_late = s->late;
			s->late		  = sl;
			s->slots[i]	  = NULL;
			continue;
		}
		slot_clear(sl);
		slot_free(sl);
	}
	s->inflight = 0;
	if (s->dirty) {
		const int rc = state_save(s);
		if (rc < 0 && err >= 0)
			err = rc;
	}
	merges_free(s);
	free(s->blobs);
	s->blobs   = NULL;
	s->n_blobs = s->cap_blobs = s->blob_next = 0;
	free(s->skipsegs);
	s->skipsegs	  = NULL;
	s->n_skipsegs = s->cap_skipsegs = 0;
	s->stats.pending				= (uint32_t)s->n_queue;
	s->result						= err < 0 ? err : BRS_OK;
	s->result_stats					= s->stats;
	s->running						= false;
	return err < 0 ? err : BRS_DONE;
}


/* =========================================================
 * public
 * ========================================================= */

int brs_sync_new(brs_sync_t **out, const struct brs_sync_cfg_t *cfg) {
	*out = NULL;
	if (!cfg || !cfg->master_key || !cfg->host || !cfg->device)
		return BRS_ERR_INVALID;
	const struct brs_sync_host_t *h = cfg->host;
	if (!h->own_ops || !h->apply || !h->applied || !h->state_load || !h->state_save)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_crypto_init());
	brs_sync_t *s = calloc(1, sizeof *s);
	if (!s)
		return BRS_ERR_NOMEM;
	s->host			= *h;
	s->device		= cfg->device;
	s->max_inflight = cfg->max_inflight ? cfg->max_inflight : 4;
	s->slots		= calloc(s->max_inflight, sizeof *s->slots);
	if (cfg->device_name)
		s->name = strdup(cfg->device_name);
	int rc = !s->slots || (cfg->device_name && !s->name) ? BRS_ERR_NOMEM : BRS_OK;
	if (rc == BRS_OK)
		rc = brs_subkey(cfg->master_key, BRS_SUBKEY_SEGMENT, s->seg_key);
	if (rc == BRS_OK)
		rc = brs_subkey(cfg->master_key, BRS_SUBKEY_PATH, s->path_key);
	if (rc == BRS_OK)
		rc = brs_subkey(cfg->master_key, BRS_SUBKEY_KEYCHECK, s->kc_key);
	if (rc < 0) {
		brs_sync_free(s);
		return rc;
	}
	tag_of(s, s->device, s->tag);
	brs_sync_manifest_init(&s->own);
	persistent_reset(s);
	*out = s;
	return BRS_OK;
}

void brs_sync_free(brs_sync_t *s) {
	if (!s)
		return;
	if (s->slots)
		for (unsigned i = 0; i < s->max_inflight; i++)
			if (s->slots[i]) {
				slot_free(s->slots[i]);
				free(s->slots[i]);
			}
	free(s->slots);
	// requests still out die with the engine: the platform must not complete them now
	while (s->late) {
		struct slot_t *sl = s->late;
		s->late			  = sl->next_late;
		slot_free(sl);
		free(sl);
	}
	for (size_t i = 0; i < s->n_peers; i++)
		peer_free(&s->peers[i]);
	free(s->peers);
	for (size_t i = 0; i < s->n_queue; i++)
		qseg_free(s->queue[i]);
	free(s->queue);
	brs_sync_manifest_free(&s->own);
	brs_buf_free(&s->own_etag);
	refs_free(&s->garbage);
	refs_free(&s->deletes);
	brs_vv_free(&s->applied);
	merges_free(s);
	free(s->blobs);
	free(s->skipsegs);
	free(s->name);
	brs_wipe(s->seg_key, sizeof s->seg_key);
	brs_wipe(s->path_key, sizeof s->path_key);
	brs_wipe(s->kc_key, sizeof s->kc_key);
	free(s);
}

void brs_sync_tag(const brs_sync_t *s, char tag[BRS_SYNC_TAG_LEN + 1]) { memcpy(tag, s->tag, BRS_SYNC_TAG_LEN + 1); }

int brs_sync_begin(brs_sync_t *s, unsigned flags) {
	if (s->running) {
		// a round that already failed, abandoned by its driver
		if (s->err >= 0)
			return BRS_ERR_STATE;
		finish(s);
	}
	if (flags & ~(unsigned)BRS_SYNC_ALL)
		return BRS_ERR_INVALID;
	memset(&s->stats, 0, sizeof s->stats);
	s->err	 = BRS_OK;
	s->flags = flags;
	s->now	 = clock_now(s);
	if (!s->loaded) {
		BRS_TRY(state_load(s));
		s->loaded = true;
	}
	BRS_TRY(refresh_applied(s));
	s->own_pos = 0;
	BRS_TRY(refresh_own_pos(s));
	for (size_t i = 0; i < s->n_peers; i++) {
		struct peer_t *p = &s->peers[i];
		p->listed = p->skip = p->want = p->busy = p->refetched = p->snap_bad = false;
	}
	s->list_ok = s->manifests_ok = false;
	s->own_bad = s->own_snap_bad = false;
	s->own_checked				 = false;
	s->seg_bytes				 = 0;
	s->seg_busy					 = 0;
	s->snap_busy				 = false;
	s->n_skipsegs				 = 0;
	s->inflight					 = 0;
	s->running					 = true;
	s->phase					 = PH_KEYCHECK;
	const int rc				 = enter(s);
	if (rc < 0) {
		s->err = rc;
		finish(s);
		return rc;
	}
	return BRS_OK;
}

int brs_sync_next(brs_sync_t *s, struct brs_req_t *req) {
	if (!s->running)
		return BRS_ERR_STATE;
	for (;;) {
		if (s->err < 0 || s->phase == PH_END)
			return finish(s);
		if (s->inflight >= s->max_inflight)
			return BRS_ERR_BUSY;
		if (s->stats.requests >= MAX_ROUND_REQUESTS) {
			s->err = BRS_ERR_STATE;
			continue;
		}
		struct slot_t *sl = NULL;
		for (unsigned i = 0; !sl && i < s->max_inflight; i++) {
			if (!s->slots[i] && !(s->slots[i] = calloc(1, sizeof **s->slots))) {
				s->err = BRS_ERR_NOMEM;
				break;
			}
			if (!s->slots[i]->used)
				sl = s->slots[i];
		}
		if (!sl) {
			if (s->err >= 0)
				s->err = BRS_ERR_STATE;
			continue;
		}
		slot_clear(sl);
		const int rc = issue(s, sl);
		if (rc < 0) {
			s->err = rc;
			continue;
		}
		if (rc == ST_ISSUED) {
			sl->used = true;
			if (++s->next_id == 0)
				s->next_id = 1;
			sl->id		 = s->next_id;
			sl->req.id	 = sl->id;
			sl->req.path = (const char *)sl->path.data;
			// a hostile storage must not make the platform read without end
			if (sl->req.kind == BRS_REQ_LIST && !sl->req.max_len)
				sl->req.max_len = BRS_SYNC_LIST_MAX_LEN;
			else if (sl->req.kind == BRS_REQ_GET && !sl->req.max_len)
				sl->req.max_len = BRS_OBJ_MAX_LEN;
			if (!sl->req.body_path && (sl->req.kind == BRS_REQ_PUT || sl->req.kind == BRS_REQ_NOTIFY)) {
				sl->req.body	 = sl->body.data;
				sl->req.body_len = sl->body.len;
			}
			*req = sl->req;
			s->inflight++;
			s->stats.requests++;
			return BRS_OK;
		}
		if (rc == ST_WAIT) {
			if (s->inflight)
				return BRS_ERR_BUSY;
			// waiting for nothing: a bug, never a hang
			s->err = BRS_ERR_STATE;
			continue;
		}
		if (s->inflight)
			return BRS_ERR_BUSY;
		s->phase++;
		const int erc = enter(s);
		if (erc < 0)
			s->err = erc;
	}
}

// a request of a round that ended: its answer comes too late to matter, its memory goes
static bool complete_late(brs_sync_t *s, uint32_t id) {
	for (struct slot_t **at = &s->late; *at; at = &(*at)->next_late)
		if ((*at)->id == id) {
			struct slot_t *sl = *at;
			*at				  = sl->next_late;
			slot_free(sl);
			free(sl);
			return true;
		}
	return false;
}

int brs_sync_complete(brs_sync_t *s, uint32_t id, const struct brs_resp_t *resp) {
	if (!resp)
		return BRS_ERR_INVALID;
	if (complete_late(s, id))
		return BRS_OK;
	if (!s->running)
		return BRS_ERR_STATE;
	struct slot_t *sl = NULL;
	for (unsigned i = 0; !sl && i < s->max_inflight; i++)
		if (s->slots[i] && s->slots[i]->used && s->slots[i]->id == id)
			sl = s->slots[i];
	if (!sl)
		return BRS_ERR_INVALID;
	int rc;
	if (resp->status == 0 && resp->err == BRS_ERR_RANGE && sl->req.kind == BRS_REQ_GET)
		rc = too_long(s, sl);
	else if (resp->status == 0) {
		rc = resp->err < 0 ? resp->err : BRS_ERR_NET;
		if (own_put(sl->type))
			own_put_lost(s, sl);
	} else {
		if (sl->req.kind == BRS_REQ_GET && resp->status == 200)
			s->stats.bytes_down += resp->body_len;
		rc = handle(s, sl, resp);
	}
	sl->used = false;
	s->inflight--;
	slot_clear(sl);
	if (rc < 0) {
		if (s->err >= 0)
			s->err = rc;
		return rc;
	}
	return BRS_OK;
}

int brs_sync_result(const brs_sync_t *s, struct brs_sync_stats_t *stats) {
	if (stats)
		*stats = s->result_stats;
	return s->result;
}

void brs_sync_cancel(brs_sync_t *s) {
	if (!s->running)
		return;
	if (s->err >= 0)
		s->err = BRS_ERR_STATE;
	finish(s);
}
