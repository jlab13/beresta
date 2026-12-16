#include <stdlib.h>
#include <string.h>

#include "crdt/text.h"
#include "util/utf8.h"


/* =========================================================
 * the document
 *
 * An array of runs in document order, tombstones included. A run is code points one device
 * inserted one after another: ids (device, seq + k) for k < len; the first code point has the
 * left origin `left`, every other one the code point before it, and all share the right origin
 * `right`. Their text lives in an arena that only grows (a tombstone keeps its text for undo
 * and history), so a split copies no text, and two runs merge back only if their text is
 * adjacent there.
 *
 * Notes are small, so lookups are linear scans; two caches keep the common cases O(1): the
 * visible position of one run (where the last edit was, so typing at the cursor walks a run or
 * two) and the run of the last id lookup (the ops of a remote typist land next to each other).
 * ========================================================= */

#define OP_VERSION 1
#define STATE_VERSION 1

enum { OP_INSERT = 1, OP_DELETE = 2 };

// flags of an insert op: the origins it has, and whether an origin is of the inserting device
// (then only the difference of the seqs is stored)
enum { INS_LEFT = 1, INS_LEFT_SAME = 2, INS_RIGHT = 4, INS_RIGHT_SAME = 8, INS_ALL = 15 };

// flags of a run in the encoded state
enum { ST_DELETED = 1, ST_LEFT = 2, ST_LEFT_PREV = 4, ST_RIGHT = 8, ST_ALL = 15 };

// the shortest delete range (u64le device, varint seq, varint len) and state run (flags,
// device, seq, len): they bound counts read from untrusted input before anything is allocated
#define RANGE_MIN 10
#define RUN_MIN 4

struct run_t {
	uint64_t device;
	uint64_t seq;
	struct brs_text_id_t left;
	struct brs_text_id_t right;
	uint32_t off;	 // text in the arena
	uint32_t nbytes; // its size
	uint32_t len;	 // code points
	bool deleted;
};

// the greatest seq of a device: brs_text_devices(), and a fast "not there" for new ids
struct dev_t {
	uint64_t device;
	uint64_t max_seq;
};

struct brs_text_t {
	struct run_t *runs;
	size_t nruns;
	size_t cap;
	brs_buf_t arena;
	size_t vis; // visible code points
	// visible code points before runs[cache_run] (cache_run <= nruns)
	size_t cache_run;
	size_t cache_pos;
	size_t hint;		// run of the last id lookup
	struct dev_t *devs; // sorted by device
	size_t ndevs;
	size_t devcap;
};

// a code point of the content (tombstones included): its run and offset there
struct at_t {
	size_t run;
	uint32_t off;
};

// new code points to integrate: an insert op, or a run another state has
struct item_t {
	uint64_t device;
	uint64_t seq;
	uint32_t len;
	uint32_t nbytes;
	struct brs_text_id_t left;
	struct brs_text_id_t right;
	bool deleted;
	const uint8_t *text;
};

static const struct brs_text_id_t NONE = {0, 0};

static inline bool id_none(struct brs_text_id_t id) { return id.device == 0 && id.seq == 0; }
static inline bool id_eq(struct brs_text_id_t a, struct brs_text_id_t b) { return a.device == b.device && a.seq == b.seq; }
static inline struct brs_text_id_t mkid(uint64_t device, uint64_t seq) { return (struct brs_text_id_t){device, seq}; }

static inline struct brs_text_id_t run_id(const struct run_t *r, uint32_t k) { return mkid(r->device, r->seq + k); }
static inline bool run_has(const struct run_t *r, struct brs_text_id_t id) {
	return r->device == id.device && id.seq >= r->seq && id.seq - r->seq < r->len;
}
static inline size_t run_vis(const struct run_t *r) { return r->deleted ? 0 : r->len; }
static inline const uint8_t *run_text(const brs_text_t *t, const struct run_t *r) { return t->arena.data + r->off; }

// byte offset of code point k (<= len) of r
static uint32_t run_byte(const brs_text_t *t, const struct run_t *r, uint32_t k) {
	return k == r->len ? r->nbytes : (uint32_t)brs_utf8_offset((const char *)run_text(t, r), r->nbytes, k);
}

// b continues a: they are one run as far as the items go (the encoder merges such runs)
static inline bool run_follows(const struct run_t *a, const struct run_t *b) {
	return a->device == b->device && b->seq == a->seq + a->len && b->left.device == a->device && b->left.seq == b->seq - 1 &&
		   id_eq(a->right, b->right) && a->deleted == b->deleted;
}

// b continues a and can join it in memory: its text right after a's
static inline bool run_joins(const struct run_t *a, const struct run_t *b) {
	return run_follows(a, b) && (uint64_t)a->off + a->nbytes == b->off && (uint64_t)a->len + b->len <= UINT32_MAX;
}

static inline int at_cmp(struct at_t a, struct at_t b) {
	if (a.run != b.run)
		return a.run < b.run ? -1 : 1;
	return a.off < b.off ? -1 : a.off > b.off;
}

// the byte count of the UTF-8 sequence that starts with c (valid UTF-8 only)
static inline uint32_t utf8_len(uint8_t c) { return c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4; }

// an array grown by doubling to hold need elements of size sz; NULL if out of memory (p stays)
static void *grow(void *p, size_t *cap, size_t need, size_t sz) {
	if (need > SIZE_MAX / sz)
		return NULL;
	size_t c = *cap ? *cap : 8;
	while (c < need)
		c = c > SIZE_MAX / sz / 2 ? need : c * 2;
	void *q = realloc(p, c * sz);
	if (q)
		*cap = c;
	return q;
}


/* =========================================================
 * devices
 * ========================================================= */

static size_t dev_lower(const brs_text_t *t, uint64_t device) {
	size_t lo = 0, hi = t->ndevs;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (t->devs[mid].device < device)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

static const struct dev_t *dev_find(const brs_text_t *t, uint64_t device) {
	const size_t i = dev_lower(t, device);
	return i < t->ndevs && t->devs[i].device == device ? &t->devs[i] : NULL;
}

static int dev_reserve(brs_text_t *t, size_t extra) {
	if (extra > SIZE_MAX - t->ndevs)
		return BRS_ERR_NOMEM;
	if (t->ndevs + extra <= t->devcap)
		return BRS_OK;
	struct dev_t *devs = grow(t->devs, &t->devcap, t->ndevs + extra, sizeof *devs);
	if (!devs)
		return BRS_ERR_NOMEM;
	t->devs = devs;
	return BRS_OK;
}

// device has seqs up to last (room reserved with dev_reserve)
static void dev_note(brs_text_t *t, uint64_t device, uint64_t last) {
	const size_t i = dev_lower(t, device);
	if (i < t->ndevs && t->devs[i].device == device) {
		t->devs[i].max_seq = MAX(t->devs[i].max_seq, last);
		return;
	}
	memmove(&t->devs[i + 1], &t->devs[i], (t->ndevs - i) * sizeof *t->devs);
	t->devs[i] = (struct dev_t){device, last};
	t->ndevs++;
}


/* =========================================================
 * runs: every change of the array keeps the position cache valid
 * ========================================================= */

static int runs_reserve(brs_text_t *t, size_t extra) {
	if (extra > SIZE_MAX - t->nruns)
		return BRS_ERR_NOMEM;
	if (t->nruns + extra <= t->cap)
		return BRS_OK;
	struct run_t *runs = grow(t->runs, &t->cap, t->nruns + extra, sizeof *runs);
	if (!runs)
		return BRS_ERR_NOMEM;
	t->runs = runs;
	return BRS_OK;
}

// room for one integrated item of nbytes
static int reserve_item(brs_text_t *t, size_t nbytes) {
	if ((uint64_t)t->arena.len + nbytes > UINT32_MAX)
		return BRS_ERR_RANGE;
	BRS_TRY(runs_reserve(t, 3));
	BRS_TRY(dev_reserve(t, 1));
	return brs_buf_reserve(&t->arena, nbytes);
}

static void runs_insert(brs_text_t *t, size_t idx, const struct run_t *run) {
	memmove(&t->runs[idx + 1], &t->runs[idx], (t->nruns - idx) * sizeof *t->runs);
	t->runs[idx] = *run;
	t->nruns++;
	t->vis += run_vis(run);
	if (t->cache_run >= idx) {
		t->cache_run++;
		t->cache_pos += run_vis(run);
	}
}

// split runs[idx] before its code point k (0 < k < len)
static void runs_split(brs_text_t *t, size_t idx, uint32_t k) {
	struct run_t *a		= &t->runs[idx];
	const uint32_t boff = run_byte(t, a, k);
	struct run_t b		= *a;
	b.seq += k;
	b.len -= k;
	b.off += boff;
	b.nbytes -= boff;
	b.left	  = run_id(a, k - 1);
	a->len	  = k;
	a->nbytes = boff;
	memmove(&t->runs[idx + 2], &t->runs[idx + 1], (t->nruns - idx - 1) * sizeof *t->runs);
	t->runs[idx + 1] = b;
	t->nruns++;
	if (t->cache_run > idx)
		t->cache_run++;
}

// join runs[idx + 1] into runs[idx] if it continues it; true if it did
static bool runs_merge(brs_text_t *t, size_t idx) {
	if (idx + 1 >= t->nruns || !run_joins(&t->runs[idx], &t->runs[idx + 1]))
		return false;
	struct run_t *a = &t->runs[idx];
	if (t->cache_run == idx + 1) {
		t->cache_run = idx;
		t->cache_pos -= run_vis(a);
	} else if (t->cache_run > idx + 1)
		t->cache_run--;
	a->len += a[1].len;
	a->nbytes += a[1].nbytes;
	memmove(a + 1, a + 2, (t->nruns - idx - 2) * sizeof *t->runs);
	t->nruns--;
	return true;
}

// append the item r to runs[idx], which it joins
static void runs_extend(brs_text_t *t, size_t idx, const struct run_t *r) {
	t->runs[idx].len += r->len;
	t->runs[idx].nbytes += r->nbytes;
	t->vis += run_vis(r);
	if (t->cache_run > idx)
		t->cache_pos += run_vis(r);
}

// make the visible runs[idx] a tombstone
static void runs_delete(brs_text_t *t, size_t idx) {
	struct run_t *r = &t->runs[idx];
	r->deleted		= true;
	t->vis -= r->len;
	if (t->cache_run > idx)
		t->cache_pos -= r->len;
}

// try to join the runs at the candidate boundaries (c[i], c[i] + 1); from the right, so a join
// never moves a run another candidate names
static void runs_merge_at(brs_text_t *t, size_t *c, size_t n) {
	for (size_t i = 1; i < n; i++)
		for (size_t j = i; j > 0 && c[j - 1] < c[j]; j--) {
			const size_t x = c[j];
			c[j]		   = c[j - 1];
			c[j - 1]	   = x;
		}
	for (size_t i = 0; i < n; i++)
		if (i == 0 || c[i] != c[i - 1])
			runs_merge(t, c[i]);
}


/* =========================================================
 * positions and lookups
 * ========================================================= */

static inline void cache_at(brs_text_t *t, size_t run, size_t before) {
	t->cache_run = run;
	t->cache_pos = before;
}

// visible code points before runs[r], walked from the nearest of the start, the cache, the end
static size_t pos_before(const brs_text_t *t, size_t r) {
	size_t i = t->cache_run, p = t->cache_pos;
	size_t d = i > r ? i - r : r - i;
	if (r < d) {
		i = p = 0;
		d	  = r;
	}
	if (t->nruns - r < d) {
		i = t->nruns;
		p = t->vis;
	}
	while (i < r)
		p += run_vis(&t->runs[i++]);
	while (i > r)
		p -= run_vis(&t->runs[--i]);
	return p;
}

// the visible code point pos: its run, offset there and the visible code points before the
// run; pos == vis gives (nruns, 0). Tombstones before the code point are passed, so an insert
// at pos lands after them (findItemAtPos of the reference with stick_end = false)
static void seek(const brs_text_t *t, size_t pos, size_t *run, uint32_t *off, size_t *before) {
	size_t i = t->cache_run, p = t->cache_pos;
	size_t d = p > pos ? p - pos : pos - p;
	if (pos < d) {
		i = p = 0;
		d	  = pos;
	}
	if (t->vis - pos < d) {
		i = t->nruns;
		p = t->vis;
	}
	while (p > pos)
		p -= run_vis(&t->runs[--i]);
	while (i < t->nruns && (t->runs[i].deleted || p + t->runs[i].len <= pos))
		p += run_vis(&t->runs[i++]);
	*run	= i;
	*off	= (uint32_t)(pos - p);
	*before = p;
}

// the code point of id, searched outwards from the run of the last lookup
static bool find_id(const brs_text_t *t, struct brs_text_id_t id, struct at_t *at) {
	const struct dev_t *d = dev_find(t, id.device);
	if (!d || id.seq == 0 || id.seq > d->max_seq || t->nruns == 0)
		return false;
	const size_t n = t->nruns, h = MIN(t->hint, n - 1);
	for (size_t i = 0; i <= h || h + i < n; i++) {
		if (h + i < n && run_has(&t->runs[h + i], id)) {
			at->run = h + i;
			goto found;
		}
		if (i > 0 && i <= h && run_has(&t->runs[h - i], id)) {
			at->run = h - i;
			goto found;
		}
	}
	return false;
found:
	at->off = (uint32_t)(id.seq - t->runs[at->run].seq);
	return true;
}

static bool locate(brs_text_t *t, struct brs_text_id_t id, struct at_t *at) {
	if (!find_id(t, id, at))
		return false;
	t->hint = at->run;
	return true;
}

// how many of the ids [seq, seq + n) of device t has: 0 none, 1 all, -1 some
static int ids_state(const brs_text_t *t, uint64_t device, uint64_t seq, uint64_t n) {
	const struct dev_t *d = dev_find(t, device);
	if (!d || seq > d->max_seq)
		return 0;
	uint64_t have = 0;
	for (size_t i = 0; i < t->nruns; i++) {
		const struct run_t *r = &t->runs[i];
		if (r->device != device)
			continue;
		const uint64_t a = MAX(seq, r->seq), b = MIN(seq + n, r->seq + r->len);
		if (a < b)
			have += b - a;
	}
	return have == 0 ? 0 : have == n ? 1 : -1;
}

// every id of the range is in t
static bool range_known(brs_text_t *t, const struct brs_text_range_t *rg) {
	const uint64_t end = rg->seq + rg->len;
	for (uint64_t s = rg->seq; s < end;) {
		struct at_t at;
		if (!locate(t, mkid(rg->device, s), &at))
			return false;
		s = t->runs[at.run].seq + t->runs[at.run].len;
	}
	return true;
}

static bool range_valid(const struct brs_text_range_t *rg) {
	return rg->device != 0 && rg->seq != 0 && rg->len != 0 && rg->len <= UINT64_MAX - rg->seq;
}


/* =========================================================
 * visible changes, merged while they are deletes at one position
 * ========================================================= */

struct emit_t {
	brs_text_change_cb cb;
	void *arg;
	bool pending;
	struct brs_text_change_t ch;
};

static void emit_flush(struct emit_t *e) {
	if (e->pending) {
		e->pending = false;
		e->cb(e->arg, &e->ch);
	}
}

static void emit_delete(struct emit_t *e, size_t pos, size_t n) {
	if (!e->cb)
		return;
	if (e->pending && e->ch.pos == pos) {
		e->ch.del += n;
		return;
	}
	emit_flush(e);
	e->ch	   = (struct brs_text_change_t){pos, n, NULL, 0};
	e->pending = true;
}

// the text pointer is only valid now: flushed at once
static void emit_insert(struct emit_t *e, size_t pos, const uint8_t *s, size_t n) {
	if (!e->cb)
		return;
	if (!e->pending || e->ch.pos != pos) {
		emit_flush(e);
		e->ch = (struct brs_text_change_t){pos, 0, NULL, 0};
	}
	e->ch.ins	  = (const char *)s;
	e->ch.ins_len = n;
	e->pending	  = true;
	emit_flush(e);
}


/* =========================================================
 * integration (YjsMod)
 * ========================================================= */

// the left origin of runs[i] against that of the new item: < 0 before it, 0 the same, > 0
// after it. An origin lies before its item, so only runs[lo, i) (after the new item's left
// origin, which ends runs[lo - 1]) need a look
static int cmp_left(const brs_text_t *t, const struct item_t *it, size_t lo, size_t i) {
	const struct brs_text_id_t ol = t->runs[i].left;
	if (id_eq(ol, it->left))
		return 0;
	if (id_none(ol))
		return -1;
	if (id_none(it->left))
		return 1;
	for (size_t j = lo; j < i; j++)
		if (run_has(&t->runs[j], ol))
			return 1;
	return -1;
}

// the same for the right origins; the new one starts runs[hi], the one of runs[i] lies after
// runs[i]: before hi only if it is in runs(i, hi)
static int cmp_right(const brs_text_t *t, const struct item_t *it, size_t i, size_t hi) {
	const struct brs_text_id_t orr = t->runs[i].right;
	if (id_eq(orr, it->right))
		return 0;
	if (id_none(orr))
		return 1;
	if (id_none(it->right))
		return -1;
	for (size_t j = i + 1; j < hi; j++)
		if (run_has(&t->runs[j], orr))
			return -1;
	return 1;
}

// put the item between its origins at l and r (NULL: the start / end of the text), where the
// YjsMod rules (integrateYjsMod of josephg/reference-crdts) say; the visible position where it
// went. Origins known and in order, room reserved (reserve_item), so it cannot fail
static size_t integrate(brs_text_t *t, const struct item_t *it, const struct at_t *l, const struct at_t *r, struct emit_t *em) {
	// split so the left origin ends a run and the right one starts a run: the scan then
	// compares whole runs, as the later code points of a run never stop it (their left
	// origin is after the new item's)
	size_t lo = 0, hi = 0;
	if (r) {
		hi = r->run;
		if (r->off > 0)
			runs_split(t, hi++, r->off);
	}
	if (l) {
		lo = l->run + 1;
		if (l->off + 1 < t->runs[l->run].len) {
			runs_split(t, l->run, l->off + 1);
			hi++;
		}
	}
	if (!r)
		hi = t->nruns;

	size_t dest	  = lo;
	bool scanning = false;
	for (size_t i = lo;; i++) {
		if (!scanning)
			dest = i;
		if (i == hi)
			break;
		const int cl = cmp_left(t, it, lo, i);
		if (cl < 0)
			break;
		if (cl > 0)
			continue;
		const int cr = cmp_right(t, it, i, hi);
		if (cr < 0)
			scanning = true;
		else if (cr == 0 && it->device < t->runs[i].device)
			break;
		else
			scanning = false;
	}

	const struct run_t nr = {it->device, it->seq, it->left, it->right, (uint32_t)t->arena.len, it->nbytes, it->len, it->deleted};
	(void)brs_buf_append(&t->arena, it->text, it->nbytes); // reserved
	dev_note(t, it->device, it->seq + it->len - 1);
	size_t cand[4], nc = 0, run, pos;
	if (lo > 0)
		cand[nc++] = lo - 1;
	if (dest > 0 && run_joins(&t->runs[dest - 1], &nr)) {
		// typing: the run before grows in place
		run					= dest - 1;
		const size_t before = pos_before(t, run);
		pos					= before + run_vis(&t->runs[run]);
		runs_extend(t, run, &nr);
		cache_at(t, run, before);
		cand[nc++] = run;
		if (hi > 0)
			cand[nc++] = hi - 1;
	} else {
		run = dest;
		pos = pos_before(t, run);
		runs_insert(t, run, &nr);
		cache_at(t, run, pos);
		if (run > 0)
			cand[nc++] = run - 1;
		cand[nc++] = run;
		cand[nc++] = hi; // the split at the right origin, moved by the insert
	}
	t->hint = run;
	if (!it->deleted)
		emit_insert(em, pos, t->arena.data + nr.off, nr.nbytes);
	runs_merge_at(t, cand, nc);
	return pos;
}


/* =========================================================
 * deletion
 * ========================================================= */

// make code points [k, k + m) of the visible runs[r] tombstones
static void delete_piece(brs_text_t *t, size_t r, uint32_t k, uint32_t m, struct emit_t *em) {
	const size_t before = pos_before(t, r);
	cache_at(t, r, before);
	if (k > 0)
		runs_split(t, r++, k);
	if (m < t->runs[r].len)
		runs_split(t, r, m);
	runs_delete(t, r);
	emit_delete(em, before + k, m);
	runs_merge(t, r);
	if (r > 0)
		runs_merge(t, r - 1);
	t->hint = r > 0 ? r - 1 : 0;
}

// delete what is still visible of a range of known ids; at most two splits
static void delete_range(brs_text_t *t, const struct brs_text_range_t *rg, struct emit_t *em) {
	const uint64_t end = rg->seq + rg->len;
	for (uint64_t s = rg->seq; s < end;) {
		struct at_t at;
		if (!locate(t, mkid(rg->device, s), &at))
			return; // checked by the caller
		const struct run_t *run = &t->runs[at.run];
		const uint64_t m		= MIN(end - s, (uint64_t)run->len - at.off);
		if (!run->deleted)
			delete_piece(t, at.run, at.off, (uint32_t)m, em);
		s += m;
	}
}

// a growing list of id ranges
struct ranges_t {
	struct brs_text_range_t *v;
	size_t n;
	size_t cap;
};

// join: the range may extend the last one if its ids continue it
static int ranges_add(struct ranges_t *rs, uint64_t device, uint64_t seq, uint64_t len, bool join) {
	if (join && rs->n) {
		struct brs_text_range_t *last = &rs->v[rs->n - 1];
		if (last->device == device && last->seq + last->len == seq) {
			last->len += len;
			return BRS_OK;
		}
	}
	if (rs->n == rs->cap) {
		struct brs_text_range_t *v = grow(rs->v, &rs->cap, rs->n + 1, sizeof *v);
		if (!v)
			return BRS_ERR_NOMEM;
		rs->v = v;
	}
	rs->v[rs->n++] = (struct brs_text_range_t){device, seq, len};
	return BRS_OK;
}

// the ids of the visible code points [pos, pos + count), their text appended to text (if not
// NULL). A range never spans anything else of the document, a tombstone included: an undo
// puts a deleted range back right after its own last tombstone, which keeps the order only if
// nothing lay between its code points
static int collect_visible(const brs_text_t *t, size_t pos, size_t count, struct ranges_t *rs, brs_buf_t *text) {
	size_t r, before, prev = SIZE_MAX;
	uint32_t k;
	seek(t, pos, &r, &k, &before);
	while (count > 0) {
		const size_t i			= r++;
		const struct run_t *run = &t->runs[i];
		if (run->deleted)
			continue;
		const uint32_t m = (uint32_t)MIN(count, (size_t)(run->len - k));
		BRS_TRY(ranges_add(rs, run->device, run->seq + k, m, prev != SIZE_MAX && i == prev + 1));
		prev = i;
		if (text) {
			const uint32_t a = run_byte(t, run, k), b = run_byte(t, run, k + m);
			BRS_TRY(brs_buf_append(text, run_text(t, run) + a, b - a));
		}
		count -= m;
		k = 0;
	}
	return BRS_OK;
}

// the visible code points of the given known ranges
static int collect_ids(brs_text_t *t, const struct brs_text_range_t *ranges, size_t n, struct ranges_t *rs) {
	for (size_t i = 0; i < n; i++) {
		const struct brs_text_range_t *rg = &ranges[i];
		const uint64_t end				  = rg->seq + rg->len;
		for (uint64_t s = rg->seq; s < end;) {
			struct at_t at;
			if (!locate(t, mkid(rg->device, s), &at))
				return BRS_ERR_NOTFOUND;
			const struct run_t *run = &t->runs[at.run];
			const uint64_t m		= MIN(end - s, (uint64_t)run->len - at.off);
			if (!run->deleted)
				BRS_TRY(ranges_add(rs, rg->device, s, m, true));
			s += m;
		}
	}
	return BRS_OK;
}

static int op_delete_encode(brs_buf_t *b, const struct ranges_t *rs) {
	BRS_TRY(brs_buf_put_u8(b, OP_VERSION));
	BRS_TRY(brs_buf_put_u8(b, OP_DELETE));
	BRS_TRY(brs_buf_put_varint(b, rs->n));
	for (size_t i = 0; i < rs->n; i++) {
		BRS_TRY(brs_buf_put_u64le(b, rs->v[i].device));
		BRS_TRY(brs_buf_put_varint(b, rs->v[i].seq));
		BRS_TRY(brs_buf_put_varint(b, rs->v[i].len));
	}
	return BRS_OK;
}

// encode the op of rs into op_out, then delete the ranges (all known); nothing changes on an
// error
static int delete_ranges(brs_text_t *t, const struct ranges_t *rs, brs_buf_t *op_out, struct emit_t *em) {
	const size_t mark = op_out ? op_out->len : 0;
	int rc			  = BRS_OK;
	if (op_out)
		rc = op_delete_encode(op_out, rs);
	if (rc == BRS_OK)
		rc = rs->n > (SIZE_MAX - t->nruns) / 2 ? BRS_ERR_NOMEM : runs_reserve(t, 2 * rs->n);
	if (rc < 0) {
		if (op_out)
			op_out->len = mark;
		return rc;
	}
	for (size_t i = 0; i < rs->n; i++)
		delete_range(t, &rs->v[i], em);
	emit_flush(em);
	return BRS_OK;
}


/* =========================================================
 * life, reading
 * ========================================================= */

brs_text_t *brs_text_new(void) { return calloc(1, sizeof(brs_text_t)); }

void brs_text_free(brs_text_t *t) {
	if (!t)
		return;
	free(t->runs);
	free(t->devs);
	brs_buf_free(&t->arena);
	free(t);
}

size_t brs_text_length(const brs_text_t *t) { return t->vis; }

int brs_text_read(const brs_text_t *t, brs_buf_t *out) {
	size_t total = 0;
	for (size_t i = 0; i < t->nruns; i++)
		if (!t->runs[i].deleted)
			total += t->runs[i].nbytes;
	BRS_TRY(brs_buf_reserve(out, total));
	for (size_t i = 0; i < t->nruns; i++) {
		const struct run_t *r = &t->runs[i];
		if (!r->deleted)
			BRS_TRY(brs_buf_append(out, run_text(t, r), r->nbytes));
	}
	return BRS_OK;
}

void brs_text_devices(const brs_text_t *t, void (*fn)(void *arg, uint64_t device, uint64_t max_seq), void *arg) {
	for (size_t i = 0; i < t->ndevs; i++)
		fn(arg, t->devs[i].device, t->devs[i].max_seq);
}


/* =========================================================
 * local edits
 * ========================================================= */

static int op_put_origin(brs_buf_t *b, struct brs_text_id_t o, uint64_t seq, bool same) {
	if (same)
		return brs_buf_put_svarint(b, (int64_t)(seq - o.seq));
	BRS_TRY(brs_buf_put_u64le(b, o.device));
	return brs_buf_put_varint(b, o.seq);
}

static int op_insert_encode(brs_buf_t *b, const struct item_t *it) {
	uint8_t flags = 0;
	if (!id_none(it->left))
		flags |= INS_LEFT | (it->left.device == it->device ? INS_LEFT_SAME : 0);
	if (!id_none(it->right))
		flags |= INS_RIGHT | (it->right.device == it->device ? INS_RIGHT_SAME : 0);
	BRS_TRY(brs_buf_put_u8(b, OP_VERSION));
	BRS_TRY(brs_buf_put_u8(b, OP_INSERT));
	BRS_TRY(brs_buf_put_u64le(b, it->device));
	BRS_TRY(brs_buf_put_varint(b, it->seq));
	BRS_TRY(brs_buf_put_u8(b, flags));
	if (flags & INS_LEFT)
		BRS_TRY(op_put_origin(b, it->left, it->seq, flags & INS_LEFT_SAME));
	if (flags & INS_RIGHT)
		BRS_TRY(op_put_origin(b, it->right, it->seq, flags & INS_RIGHT_SAME));
	return brs_buf_put_bytes(b, it->text, it->nbytes);
}

// a local insert between the code points at l and r (NULL: none); *used and *pos_out (if
// not NULL) = its code point count and visible position
static int insert_between(brs_text_t *t, uint64_t device, uint64_t seq, const struct at_t *l, const struct at_t *r, const char *utf8,
		size_t nbytes, brs_buf_t *op_out, uint64_t *used, size_t *pos_out) {
	const size_t n		   = brs_utf8_count(utf8, nbytes);
	const struct item_t it = {device, seq, (uint32_t)n, (uint32_t)nbytes, l ? run_id(&t->runs[l->run], l->off) : NONE,
			r ? run_id(&t->runs[r->run], r->off) : NONE, false, (const uint8_t *)utf8};
	const size_t mark	   = op_out ? op_out->len : 0;
	int rc				   = BRS_OK;
	if (op_out)
		rc = op_insert_encode(op_out, &it);
	if (rc == BRS_OK)
		rc = reserve_item(t, nbytes);
	if (rc < 0) {
		if (op_out)
			op_out->len = mark;
		return rc;
	}
	struct emit_t em = {0};
	const size_t pos = integrate(t, &it, l, r, &em);
	if (used)
		*used = n;
	if (pos_out)
		*pos_out = pos;
	return BRS_OK;
}

static bool insert_valid(const brs_text_t *t, uint64_t device, uint64_t seq, const char *utf8, size_t nbytes) {
	if (!device || !seq || !utf8 || !nbytes || nbytes > UINT32_MAX || !brs_utf8_valid(utf8, nbytes))
		return false;
	const size_t n = brs_utf8_count(utf8, nbytes);
	return n <= UINT64_MAX - seq && ids_state(t, device, seq, n) == 0;
}

int brs_text_insert(brs_text_t *t, uint64_t device, uint64_t seq, size_t pos, const char *utf8, size_t nbytes, brs_buf_t *op_out,
		uint64_t *used) {
	if (!insert_valid(t, device, seq, utf8, nbytes))
		return BRS_ERR_INVALID;
	if (pos > t->vis)
		return BRS_ERR_RANGE;
	// the origins: the code points around the insert point, tombstones included
	size_t run, before;
	uint32_t k;
	seek(t, pos, &run, &k, &before);
	cache_at(t, run, before);
	struct at_t l = {0, 0}, r = {run, k};
	if (k > 0)
		l = (struct at_t){run, k - 1};
	else if (run > 0)
		l = (struct at_t){run - 1, t->runs[run - 1].len - 1};
	return insert_between(t, device, seq, k > 0 || run > 0 ? &l : NULL, run < t->nruns ? &r : NULL, utf8, nbytes, op_out, used, NULL);
}

int brs_text_insert_after(brs_text_t *t, uint64_t device, uint64_t seq, const struct brs_text_id_t *after, const char *utf8, size_t nbytes,
		brs_buf_t *op_out, uint64_t *used, size_t *pos_out) {
	if (!insert_valid(t, device, seq, utf8, nbytes))
		return BRS_ERR_INVALID;
	// the right origin: whatever follows `after` in the document, a tombstone included, so the
	// new code points go right behind it and before anything else there
	struct at_t l = {0, 0}, r = {0, 0};
	const bool has_l = after && !id_none(*after);
	if (has_l && !locate(t, *after, &l))
		return BRS_ERR_NOTFOUND;
	if (has_l)
		r = l.off + 1 < t->runs[l.run].len ? (struct at_t){l.run, l.off + 1} : (struct at_t){l.run + 1, 0};
	return insert_between(t, device, seq, has_l ? &l : NULL, r.run < t->nruns ? &r : NULL, utf8, nbytes, op_out, used, pos_out);
}

int brs_text_delete(brs_text_t *t, size_t pos, size_t count, brs_buf_t *op_out, brs_buf_t *deleted) {
	if (pos > t->vis || count > t->vis - pos)
		return BRS_ERR_RANGE;
	if (count == 0)
		return BRS_DONE;
	const size_t mark  = deleted ? deleted->len : 0;
	struct ranges_t rs = {0};
	struct emit_t em   = {0};
	int rc			   = collect_visible(t, pos, count, &rs, deleted);
	if (rc == BRS_OK)
		rc = delete_ranges(t, &rs, op_out, &em);
	if (rc < 0 && deleted)
		deleted->len = mark;
	free(rs.v);
	return rc;
}

int brs_text_delete_ids(brs_text_t *t, const struct brs_text_range_t *ranges, size_t n, brs_text_change_cb cb, void *arg,
		brs_buf_t *op_out) {
	for (size_t i = 0; i < n; i++)
		if (!range_valid(&ranges[i]))
			return BRS_ERR_INVALID;
	for (size_t i = 0; i < n; i++)
		if (!range_known(t, &ranges[i]))
			return BRS_ERR_NOTFOUND;
	struct ranges_t rs = {0};
	struct emit_t em   = {cb, arg, false, {0}};
	int rc			   = collect_ids(t, ranges, n, &rs);
	if (rc == BRS_OK)
		rc = rs.n ? delete_ranges(t, &rs, op_out, &em) : BRS_DONE;
	free(rs.v);
	return rc;
}

int brs_text_ids(const brs_text_t *t, size_t pos, size_t count, struct brs_text_range_t **ranges, size_t *n) {
	if (pos > t->vis || count > t->vis - pos)
		return BRS_ERR_RANGE;
	struct ranges_t rs = {0};
	int rc			   = collect_visible(t, pos, count, &rs, NULL);
	if (rc == BRS_OK && rs.n) {
		struct brs_text_range_t *v = *n > SIZE_MAX / sizeof *v - rs.n ? NULL : realloc(*ranges, (*n + rs.n) * sizeof *v);
		if (v) {
			memcpy(v + *n, rs.v, rs.n * sizeof *v);
			*ranges = v;
			*n += rs.n;
		} else
			rc = BRS_ERR_NOMEM;
	}
	free(rs.v);
	return rc;
}


/* =========================================================
 * remote ops
 * ========================================================= */

static struct brs_text_id_t op_get_origin(brs_reader_t *rd, uint64_t device, uint64_t seq, bool same) {
	if (same)
		return mkid(device, seq - (uint64_t)brs_get_svarint(rd));
	const uint64_t d = brs_get_u64le(rd);
	return mkid(d, brs_get_varint(rd));
}

static bool origin_valid(struct brs_text_id_t o) { return o.device != 0 && o.seq != 0; }

static int apply_insert(brs_text_t *t, brs_reader_t *rd, struct emit_t *em) {
	struct item_t it	= {0};
	it.device			= brs_get_u64le(rd);
	it.seq				= brs_get_varint(rd);
	const uint8_t flags = brs_get_u8(rd);
	if (flags & INS_LEFT)
		it.left = op_get_origin(rd, it.device, it.seq, flags & INS_LEFT_SAME);
	if (flags & INS_RIGHT)
		it.right = op_get_origin(rd, it.device, it.seq, flags & INS_RIGHT_SAME);
	size_t nbytes;
	it.text = brs_get_bytes(rd, &nbytes);
	if (brs_reader_finish(rd) != BRS_OK || (flags & ~INS_ALL) || ((flags & INS_LEFT_SAME) && !(flags & INS_LEFT)) ||
			((flags & INS_RIGHT_SAME) && !(flags & INS_RIGHT)) || !it.device || !it.seq || ((flags & INS_LEFT) && !origin_valid(it.left)) ||
			((flags & INS_RIGHT) && !origin_valid(it.right)) || !nbytes || nbytes > UINT32_MAX ||
			!brs_utf8_valid((const char *)it.text, nbytes))
		return BRS_ERR_CORRUPT;
	const size_t n = brs_utf8_count((const char *)it.text, nbytes);
	if (n > UINT64_MAX - it.seq)
		return BRS_ERR_CORRUPT;
	it.len	  = (uint32_t)n;
	it.nbytes = (uint32_t)nbytes;

	const int have = ids_state(t, it.device, it.seq, n);
	if (have > 0)
		return BRS_OK; // applied before
	if (have < 0)
		return BRS_ERR_CORRUPT; // an insert is atomic: some of its ids only if forged
	struct at_t l = {0, 0}, r = {0, 0};
	const bool has_l = flags & INS_LEFT, has_r = flags & INS_RIGHT;
	if ((has_l && !locate(t, it.left, &l)) || (has_r && !locate(t, it.right, &r)))
		return BRS_ERR_MISSING;
	if (has_l && has_r && at_cmp(l, r) >= 0)
		return BRS_ERR_CORRUPT;
	BRS_TRY(reserve_item(t, nbytes));
	integrate(t, &it, has_l ? &l : NULL, has_r ? &r : NULL, em);
	return BRS_OK;
}

static int apply_delete(brs_text_t *t, brs_reader_t *rd, struct emit_t *em) {
	const uint64_t n = brs_get_varint(rd);
	if (!brs_reader_ok(rd) || n == 0 || n > brs_reader_left(rd) / RANGE_MIN)
		return BRS_ERR_CORRUPT;
	struct ranges_t rs = {malloc((size_t)n * sizeof *rs.v), (size_t)n, (size_t)n};
	if (!rs.v)
		return BRS_ERR_NOMEM;
	for (size_t i = 0; i < rs.n; i++) {
		rs.v[i].device = brs_get_u64le(rd);
		rs.v[i].seq	   = brs_get_varint(rd);
		rs.v[i].len	   = brs_get_varint(rd);
	}
	int rc = brs_reader_finish(rd);
	for (size_t i = 0; rc == BRS_OK && i < rs.n; i++)
		if (!range_valid(&rs.v[i]))
			rc = BRS_ERR_CORRUPT;
	for (size_t i = 0; rc == BRS_OK && i < rs.n; i++)
		if (!range_known(t, &rs.v[i]))
			rc = BRS_ERR_MISSING;
	if (rc == BRS_OK)
		rc = delete_ranges(t, &rs, NULL, em);
	free(rs.v);
	return rc;
}

int brs_text_apply(brs_text_t *t, const uint8_t *op, size_t len, brs_text_change_cb cb, void *arg) {
	if (!op || len < 2)
		return BRS_ERR_CORRUPT;
	brs_reader_t rd;
	brs_reader_init(&rd, op, len);
	const uint8_t version = brs_get_u8(&rd), kind = brs_get_u8(&rd);
	if (!brs_reader_ok(&rd))
		return BRS_ERR_CORRUPT;
	if (version != OP_VERSION)
		return BRS_ERR_VERSION;
	struct emit_t em = {cb, arg, false, {0}};
	switch (kind) {
	case OP_INSERT:
		return apply_insert(t, &rd, &em);
	case OP_DELETE:
		return apply_delete(t, &rd, &em);
	default:
		return BRS_ERR_CORRUPT;
	}
}


/* =========================================================
 * positions
 * ========================================================= */

int brs_text_anchor(const brs_text_t *t, size_t pos, int8_t assoc, struct brs_text_anchor_t *out) {
	if (assoc == 0)
		return BRS_ERR_INVALID;
	if (pos > t->vis)
		return BRS_ERR_RANGE;
	out->assoc = assoc;
	out->id	   = NONE;
	if (assoc > 0 ? pos == t->vis : pos == 0)
		return BRS_OK;
	size_t run, before;
	uint32_t k;
	seek(t, assoc > 0 ? pos : pos - 1, &run, &k, &before);
	out->id = run_id(&t->runs[run], k);
	return BRS_OK;
}

int brs_text_anchor_pos(const brs_text_t *t, const struct brs_text_anchor_t *a, size_t *pos) {
	if (a->assoc == 0)
		return BRS_ERR_INVALID;
	if (id_none(a->id)) {
		*pos = a->assoc > 0 ? t->vis : 0;
		return BRS_OK;
	}
	struct at_t at;
	if (!find_id(t, a->id, &at))
		return BRS_ERR_NOTFOUND;
	const struct run_t *r = &t->runs[at.run];
	*pos				  = pos_before(t, at.run) + (r->deleted ? 0 : at.off + (a->assoc < 0));
	return BRS_OK;
}


/* =========================================================
 * state: encoding
 *
 * Runs are written as the longest runs the items allow (run_follows), whatever pieces memory
 * holds them in, and devices by their index in the sorted device table: equal states encode
 * to equal bytes.
 * ========================================================= */

static int encode(const brs_text_t *t, brs_buf_t *out) {
	size_t n = 0, nbytes = 0;
	for (size_t i = 0; i < t->nruns; i++) {
		n += i == 0 || !run_follows(&t->runs[i - 1], &t->runs[i]);
		nbytes += t->runs[i].nbytes;
	}
	BRS_TRY(brs_buf_reserve(out, nbytes + 8 * t->ndevs + 16 * n + 32)); // most of it: no growing in the loops
	BRS_TRY(brs_buf_put_u8(out, STATE_VERSION));
	BRS_TRY(brs_buf_put_varint(out, t->ndevs));
	for (size_t i = 0; i < t->ndevs; i++)
		BRS_TRY(brs_buf_put_u64le(out, t->devs[i].device));
	BRS_TRY(brs_buf_put_varint(out, n));
	struct brs_text_id_t prev_last = NONE;
	for (size_t i = 0; i < t->nruns;) {
		const struct run_t *r = &t->runs[i];
		uint64_t len		  = r->len;
		size_t j			  = i + 1;
		for (; j < t->nruns && run_follows(&t->runs[j - 1], &t->runs[j]); j++)
			len += t->runs[j].len;
		uint8_t flags = r->deleted ? ST_DELETED : 0;
		if (!id_none(r->left))
			flags |= ST_LEFT | (i > 0 && id_eq(r->left, prev_last) ? ST_LEFT_PREV : 0);
		if (!id_none(r->right))
			flags |= ST_RIGHT;
		BRS_TRY(brs_buf_put_u8(out, flags));
		BRS_TRY(brs_buf_put_varint(out, dev_lower(t, r->device)));
		BRS_TRY(brs_buf_put_varint(out, r->seq));
		BRS_TRY(brs_buf_put_varint(out, len));
		if ((flags & ST_LEFT) && !(flags & ST_LEFT_PREV)) {
			BRS_TRY(brs_buf_put_varint(out, dev_lower(t, r->left.device)));
			BRS_TRY(brs_buf_put_varint(out, r->left.seq));
		}
		if (flags & ST_RIGHT) {
			BRS_TRY(brs_buf_put_varint(out, dev_lower(t, r->right.device)));
			BRS_TRY(brs_buf_put_varint(out, r->right.seq));
		}
		prev_last = mkid(r->device, r->seq + len - 1);
		i		  = j;
	}
	BRS_TRY(brs_buf_put_varint(out, nbytes));
	for (size_t i = 0; i < t->nruns; i++)
		BRS_TRY(brs_buf_append(out, run_text(t, &t->runs[i]), t->runs[i].nbytes));
	return BRS_OK;
}

int brs_text_encode(const brs_text_t *t, brs_buf_t *out) {
	const size_t mark = out->len;
	const int rc	  = encode(t, out);
	if (rc < 0)
		out->len = mark;
	return rc;
}


/* =========================================================
 * state: decoding
 *
 * Besides the bytes, the decoder checks what the integration relies on: ids are unique, every
 * origin exists, a left origin lies before its run and a right one after it.
 * ========================================================= */

// a run in the id index
struct key_t {
	uint64_t device;
	uint64_t seq;
	uint64_t len;
	size_t i;
};

static int key_cmp(const void *a, const void *b) {
	const struct key_t *x = a, *y = b;
	if (x->device != y->device)
		return x->device < y->device ? -1 : 1;
	return x->seq < y->seq ? -1 : x->seq > y->seq;
}

// the key holding id in keys sorted by key_cmp
static const struct key_t *key_find(const struct key_t *keys, size_t n, struct brs_text_id_t id) {
	size_t lo = 0, hi = n;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (keys[mid].device < id.device || (keys[mid].device == id.device && keys[mid].seq <= id.seq))
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo == 0)
		return NULL;
	const struct key_t *k = &keys[lo - 1];
	return k->device == id.device && id.seq - k->seq < k->len ? k : NULL;
}

// a device by its index in the table
static uint64_t get_dev(brs_reader_t *rd, const uint64_t *devs, uint64_t ndev) {
	const uint64_t d = brs_get_varint(rd);
	if (d >= ndev) {
		rd->err = BRS_ERR_CORRUPT;
		return 0;
	}
	return devs[d];
}

static struct brs_text_id_t get_id(brs_reader_t *rd, const uint64_t *devs, uint64_t ndev) {
	const uint64_t d = get_dev(rd, devs, ndev);
	return mkid(d, brs_get_varint(rd));
}

static int decode_runs(brs_text_t *t, brs_reader_t *rd, const uint64_t *devs, uint64_t ndev) {
	const uint64_t n = brs_get_varint(rd);
	if (!brs_reader_ok(rd) || n > brs_reader_left(rd) / RUN_MIN)
		return BRS_ERR_CORRUPT;
	BRS_TRY(runs_reserve(t, (size_t)n));
	for (size_t i = 0; i < n; i++) {
		struct run_t *r		= &t->runs[i];
		const uint8_t flags = brs_get_u8(rd);
		*r					= (struct run_t){0};
		r->device			= get_dev(rd, devs, ndev);
		r->seq				= brs_get_varint(rd);
		const uint64_t len	= brs_get_varint(rd);
		r->deleted			= flags & ST_DELETED;
		if ((flags & ~ST_ALL) || ((flags & ST_LEFT_PREV) && (!(flags & ST_LEFT) || i == 0)))
			return BRS_ERR_CORRUPT;
		if (flags & ST_LEFT_PREV)
			r->left = run_id(&t->runs[i - 1], t->runs[i - 1].len - 1);
		else if (flags & ST_LEFT)
			r->left = get_id(rd, devs, ndev);
		if (flags & ST_RIGHT)
			r->right = get_id(rd, devs, ndev);
		if (!brs_reader_ok(rd) || !r->seq || !len || len > UINT32_MAX || len > UINT64_MAX - r->seq || ((flags & ST_LEFT) && !r->left.seq) ||
				((flags & ST_RIGHT) && !r->right.seq))
			return BRS_ERR_CORRUPT;
		r->len = (uint32_t)len;
		t->nruns++;
	}
	return BRS_OK;
}

// lay the content over the runs
static int decode_text(brs_text_t *t, brs_reader_t *rd) {
	size_t nbytes;
	const uint8_t *s = brs_get_bytes(rd, &nbytes);
	if (!s || nbytes > UINT32_MAX || !brs_utf8_valid((const char *)s, nbytes))
		return BRS_ERR_CORRUPT;
	uint32_t p = 0;
	for (size_t i = 0; i < t->nruns; i++) {
		struct run_t *r = &t->runs[i];
		r->off			= p;
		for (uint32_t k = 0; k < r->len; k++) {
			if (p >= nbytes)
				return BRS_ERR_CORRUPT;
			p += utf8_len(s[p]);
		}
		r->nbytes = p - r->off;
		t->vis += run_vis(r);
	}
	if (p != nbytes)
		return BRS_ERR_CORRUPT;
	return brs_buf_append(&t->arena, s, nbytes);
}

static int decode_check(brs_text_t *t, uint64_t ndev) {
	const size_t n = t->nruns;
	if (n == 0)
		return ndev == 0 ? BRS_OK : BRS_ERR_CORRUPT;
	struct key_t *keys = malloc(n * sizeof *keys);
	if (!keys)
		return BRS_ERR_NOMEM;
	for (size_t i = 0; i < n; i++)
		keys[i] = (struct key_t){t->runs[i].device, t->runs[i].seq, t->runs[i].len, i};
	qsort(keys, n, sizeof *keys, key_cmp);
	int rc			 = dev_reserve(t, (size_t)ndev);
	uint64_t devices = 0;
	for (size_t i = 0; rc == BRS_OK && i < n; i++) {
		const struct key_t *k = &keys[i];
		if (i > 0 && k[-1].device == k->device && k->seq - k[-1].seq < k[-1].len)
			rc = BRS_ERR_CORRUPT; // ids overlap
		else if (i + 1 == n || k[1].device != k->device) {
			if (devices++ == ndev)
				rc = BRS_ERR_CORRUPT;
			else
				t->devs[t->ndevs++] = (struct dev_t){k->device, k->seq + k->len - 1};
		}
	}
	if (rc == BRS_OK && devices != ndev)
		rc = BRS_ERR_CORRUPT; // a device without code points
	for (size_t i = 0; rc == BRS_OK && i < n; i++) {
		const struct run_t *r = &t->runs[i];
		const struct key_t *l = id_none(r->left) ? NULL : key_find(keys, n, r->left);
		const struct key_t *g = id_none(r->right) ? NULL : key_find(keys, n, r->right);
		if ((!id_none(r->left) && (!l || l->i >= i)) || (!id_none(r->right) && (!g || g->i <= i)))
			rc = BRS_ERR_CORRUPT;
	}
	free(keys);
	return rc;
}

static int decode(brs_text_t *t, const uint8_t *data, size_t len) {
	if (!data || len == 0)
		return BRS_ERR_CORRUPT;
	brs_reader_t rd;
	brs_reader_init(&rd, data, len);
	const uint8_t version = brs_get_u8(&rd);
	if (!brs_reader_ok(&rd))
		return BRS_ERR_CORRUPT;
	if (version != STATE_VERSION)
		return BRS_ERR_VERSION;
	const uint64_t ndev = brs_get_varint(&rd);
	if (!brs_reader_ok(&rd) || ndev > brs_reader_left(&rd) / 8)
		return BRS_ERR_CORRUPT;
	uint64_t *devs = malloc(ndev ? (size_t)ndev * sizeof *devs : 1);
	if (!devs)
		return BRS_ERR_NOMEM;
	int rc = BRS_OK;
	for (size_t i = 0; i < ndev; i++) {
		devs[i] = brs_get_u64le(&rd);
		if (!devs[i] || (i > 0 && devs[i] <= devs[i - 1]))
			rc = BRS_ERR_CORRUPT;
	}
	if (rc == BRS_OK)
		rc = decode_runs(t, &rd, devs, ndev);
	free(devs);
	if (rc == BRS_OK)
		rc = decode_text(t, &rd);
	if (rc == BRS_OK)
		rc = brs_reader_finish(&rd);
	if (rc == BRS_OK)
		rc = decode_check(t, ndev);
	if (rc < 0)
		return rc;
	// the text is in one piece now: join what the encoder may have left apart
	size_t w = 0;
	for (size_t i = 1; i < t->nruns; i++) {
		if (run_joins(&t->runs[w], &t->runs[i])) {
			t->runs[w].len += t->runs[i].len;
			t->runs[w].nbytes += t->runs[i].nbytes;
		} else
			t->runs[++w] = t->runs[i];
	}
	if (t->nruns)
		t->nruns = w + 1;
	return BRS_OK;
}

int brs_text_decode(brs_text_t **out, const uint8_t *data, size_t len) {
	*out		  = NULL;
	brs_text_t *t = brs_text_new();
	if (!t)
		return BRS_ERR_NOMEM;
	const int rc = decode(t, data, len);
	if (rc < 0) {
		brs_text_free(t);
		return rc;
	}
	*out = t;
	return BRS_OK;
}


/* =========================================================
 * state: merging
 *
 * What t lacks of a run of other is a suffix of it (each code point's left origin is the one
 * before it). Those pieces are integrated in an order where both origins of each are already
 * there (a depth-first walk over the origins), then other's tombstones are applied.
 * ========================================================= */

struct merge_t {
	struct item_t *items; // what t lacks, in the document order of other
	size_t n;
	size_t cap;
	struct key_t *keys; // the items by id
	size_t *order;		// the order to integrate them in
	size_t *stack;
	uint8_t *state; // 0 new, 1 waiting for its origins, 2 ordered
	uint8_t *next;	// origins of the item checked so far
	size_t bytes;	// text of all items
	size_t ndel;	// tombstone runs of other
};

static void merge_free(struct merge_t *m) {
	free(m->items);
	free(m->keys);
	free(m->order);
	free(m->stack);
	free(m->state);
	free(m->next);
}

static int merge_collect(brs_text_t *t, const brs_text_t *o, struct merge_t *m) {
	for (size_t i = 0; i < o->nruns; i++) {
		const struct run_t *r = &o->runs[i];
		const uint64_t end	  = r->seq + r->len;
		uint64_t s			  = r->seq;
		struct at_t at;
		m->ndel += r->deleted;
		while (s < end && locate(t, mkid(r->device, s), &at))
			s = t->runs[at.run].seq + t->runs[at.run].len;
		if (s >= end)
			continue;
		if (ids_state(t, r->device, s, end - s) != 0)
			return BRS_ERR_CORRUPT;
		if (m->n == m->cap) {
			struct item_t *items = grow(m->items, &m->cap, m->n + 1, sizeof *items);
			if (!items)
				return BRS_ERR_NOMEM;
			m->items = items;
		}
		const uint32_t k = (uint32_t)(s - r->seq), boff = run_byte(o, r, k);
		m->items[m->n++] = (struct item_t){r->device, s, r->len - k, r->nbytes - boff, k ? mkid(r->device, s - 1) : r->left, r->right,
				r->deleted, run_text(o, r) + boff};
		m->bytes += r->nbytes - boff;
	}
	return BRS_OK;
}

static int merge_plan(brs_text_t *t, struct merge_t *m) {
	const size_t n = m->n;
	if (n == 0)
		return BRS_OK;
	m->keys	 = malloc(n * sizeof *m->keys);
	m->order = malloc(n * sizeof *m->order);
	m->stack = malloc(n * sizeof *m->stack);
	m->state = calloc(n, 1);
	m->next	 = calloc(n, 1);
	if (!m->keys || !m->order || !m->stack || !m->state || !m->next)
		return BRS_ERR_NOMEM;
	for (size_t i = 0; i < n; i++)
		m->keys[i] = (struct key_t){m->items[i].device, m->items[i].seq, m->items[i].len, i};
	qsort(m->keys, n, sizeof *m->keys, key_cmp);
	size_t no = 0;
	for (size_t p = 0; p < n; p++) {
		if (m->state[p])
			continue;
		size_t sp	   = 0;
		m->stack[sp++] = p;
		m->state[p]	   = 1;
		while (sp) {
			const size_t q			= m->stack[sp - 1];
			const struct item_t *it = &m->items[q];
			bool pushed				= false;
			while (m->next[q] < 2 && !pushed) {
				const struct brs_text_id_t d = m->next[q] == 0 ? it->left : it->right;
				struct at_t at;
				const struct key_t *k = NULL;
				if (!id_none(d) && !locate(t, d, &at)) {
					k = key_find(m->keys, n, d);
					if (!k || m->state[k->i] == 1)
						return BRS_ERR_CORRUPT; // an origin nowhere, or a cycle
				}
				if (k && m->state[k->i] == 0) {
					m->state[k->i] = 1;
					m->stack[sp++] = k->i;
					pushed		   = true;
				} else
					m->next[q]++;
			}
			if (!pushed) {
				sp--;
				m->state[q]	   = 2;
				m->order[no++] = q;
			}
		}
	}
	return BRS_OK;
}

static int merge_apply(brs_text_t *t, const brs_text_t *o, const struct merge_t *m, struct emit_t *em) {
	if ((uint64_t)t->arena.len + m->bytes > UINT32_MAX)
		return BRS_ERR_RANGE;
	if (m->n > SIZE_MAX / 8 || m->ndel > SIZE_MAX / 8)
		return BRS_ERR_NOMEM;
	BRS_TRY(runs_reserve(t, 3 * m->n + 2 * m->ndel));
	BRS_TRY(dev_reserve(t, m->n));
	BRS_TRY(brs_buf_reserve(&t->arena, m->bytes));
	for (size_t i = 0; i < m->n; i++) {
		const struct item_t *it = &m->items[m->order[i]];
		struct at_t l = {0, 0}, r = {0, 0};
		const bool has_l = !id_none(it->left), has_r = !id_none(it->right);
		if ((has_l && !locate(t, it->left, &l)) || (has_r && !locate(t, it->right, &r)) || (has_l && has_r && at_cmp(l, r) >= 0)) {
			emit_flush(em);
			return BRS_ERR_CORRUPT;
		}
		integrate(t, it, has_l ? &l : NULL, has_r ? &r : NULL, em);
	}
	for (size_t i = 0; i < o->nruns; i++) {
		const struct run_t *r = &o->runs[i];
		if (r->deleted)
			delete_range(t, &(struct brs_text_range_t){r->device, r->seq, r->len}, em);
	}
	emit_flush(em);
	return BRS_OK;
}

// t has nothing yet: take a copy
static int merge_copy(brs_text_t *t, const brs_text_t *o, struct emit_t *em) {
	brs_buf_t text = BRS_BUF_INIT;
	int rc		   = em->cb && o->vis ? brs_text_read(o, &text) : BRS_OK;
	if (rc == BRS_OK)
		rc = runs_reserve(t, o->nruns);
	if (rc == BRS_OK)
		rc = dev_reserve(t, o->ndevs);
	if (rc == BRS_OK)
		rc = brs_buf_reserve(&t->arena, o->arena.len);
	if (rc == BRS_OK) {
		memcpy(t->runs, o->runs, o->nruns * sizeof *t->runs);
		memcpy(t->devs, o->devs, o->ndevs * sizeof *t->devs);
		(void)brs_buf_append(&t->arena, o->arena.data, o->arena.len);
		t->nruns = o->nruns;
		t->ndevs = o->ndevs;
		t->vis	 = o->vis;
		cache_at(t, 0, 0);
		if (o->vis)
			emit_insert(em, 0, text.data, text.len);
	}
	brs_buf_free(&text);
	return rc;
}

int brs_text_merge(brs_text_t *t, const brs_text_t *other, brs_text_change_cb cb, void *arg) {
	if (t == other || other->nruns == 0)
		return BRS_OK;
	struct emit_t em = {cb, arg, false, {0}};
	if (t->nruns == 0)
		return merge_copy(t, other, &em);
	struct merge_t m = {0};
	int rc			 = merge_collect(t, other, &m);
	if (rc == BRS_OK)
		rc = merge_plan(t, &m);
	if (rc == BRS_OK)
		rc = merge_apply(t, other, &m, &em);
	merge_free(&m);
	return rc;
}
