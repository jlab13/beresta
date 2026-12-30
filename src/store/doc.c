#include <stdlib.h>
#include <string.h>

#include "store/internal.h"
#include "util/utf8.h"


/* =========================================================
 * undo
 *
 * Undo works on ids, not positions, so edits of other devices in between change nothing:
 * - an INS step holds the ids of code points this device inserted (runs; each run lies in
 *   document order). Undoing it deletes those that are still visible.
 * - a DEL step holds deleted text with the ids it had. Undoing it inserts the text again where
 *   the tombstone of its first id is.
 * Undoing a step makes the opposite step, which goes on the other stack. Text put back gets new
 * ids; INS steps that held the old ids get the new ones too (remap), so undoing an insert also
 * takes away its own text that was deleted and put back meanwhile.
 * ========================================================= */

struct undo_step_t {
	bool ins;
	struct brs_text_range_t *runs;
	size_t n_runs, cap_runs;
	char *text; // DEL: the text, NUL-terminated
	size_t text_len;
};

struct undo_group_t {
	struct undo_step_t *steps;
	size_t n, cap;
};

struct undo_stack_t {
	struct undo_group_t *g;
	size_t n, cap;
};

// a visible change for the listener, kept until the transaction commits
struct change_t {
	size_t pos, del;
	char *ins;
	size_t ins_len;
};

struct brs_doc_t {
	brs_store_t *s;
	brs_doc_t *next;
	brs_id_t note;
	brs_text_t *t;
	int64_t upto;	  // the greatest ops.n of the note's text ops in t
	unsigned unsaved; // own ops since the state was written
	bool purged;
	bool reload_due; // the next sync loads the text instead of merging (store_doc_reload_due)

	brs_buf_t text; // UTF-8 of t, NUL-terminated, if text_ok
	bool text_ok;
	brs_md_t *md;
	bool md_ok;
	bool derive_due;
	uint64_t derived_ms;

	brs_text_change_cb cb;
	void *cb_arg;
	struct change_t *changes;
	size_t n_changes, cap_changes;
	bool changes_lost;

	struct undo_stack_t undo, redo;
	bool group_open;
	uint64_t last_edit_ms;
};

static void step_free(struct undo_step_t *st) {
	free(st->runs);
	free(st->text);
}

static void group_free(struct undo_group_t *g) {
	for (size_t i = 0; i < g->n; i++)
		step_free(&g->steps[i]);
	free(g->steps);
	*g = (struct undo_group_t){0};
}

static void stack_clear(struct undo_stack_t *k) {
	for (size_t i = 0; i < k->n; i++)
		group_free(&k->g[i]);
	k->n = 0;
}

static void stack_free(struct undo_stack_t *k) {
	stack_clear(k);
	free(k->g);
	*k = (struct undo_stack_t){0};
}

static int stack_push(struct undo_stack_t *k, struct undo_group_t *g) {
	if (k->n == STORE_UNDO_MAX) {
		group_free(&k->g[0]);
		memmove(k->g, k->g + 1, (k->n - 1) * sizeof *k->g);
		k->n--;
	}
	if (k->n == k->cap) {
		const size_t cap	   = k->cap ? k->cap * 2 : 8;
		struct undo_group_t *p = realloc(k->g, cap * sizeof *p);
		if (!p)
			return BRS_ERR_NOMEM;
		k->g   = p;
		k->cap = cap;
	}
	k->g[k->n++] = *g;
	*g			 = (struct undo_group_t){0};
	return BRS_OK;
}

static struct undo_step_t *group_add(struct undo_group_t *g) {
	if (g->n == g->cap) {
		const size_t cap	  = g->cap ? g->cap * 2 : 4;
		struct undo_step_t *p = realloc(g->steps, cap * sizeof *p);
		if (!p)
			return NULL;
		g->steps = p;
		g->cap	 = cap;
	}
	struct undo_step_t *st = &g->steps[g->n++];
	*st					   = (struct undo_step_t){0};
	return st;
}

static int step_add_run(struct undo_step_t *st, struct brs_text_range_t r) {
	if (st->n_runs == st->cap_runs) {
		const size_t cap		   = st->cap_runs ? st->cap_runs * 2 : 4;
		struct brs_text_range_t *p = realloc(st->runs, cap * sizeof *p);
		if (!p)
			return BRS_ERR_NOMEM;
		st->runs	 = p;
		st->cap_runs = cap;
	}
	st->runs[st->n_runs++] = r;
	return BRS_OK;
}

// a DEL step of text whose code points had the ids runs (the arrays are taken over)
static int step_del(struct undo_group_t *g, struct brs_text_range_t *runs, size_t n_runs, const char *text, size_t len) {
	struct undo_step_t *st = group_add(g);
	char *copy			   = malloc(len + 1);
	if (!st || !copy) {
		if (st)
			g->n--;
		free(copy);
		free(runs);
		return BRS_ERR_NOMEM;
	}
	memcpy(copy, text, len);
	copy[len] = 0;
	*st		  = (struct undo_step_t){.runs = runs, .n_runs = n_runs, .cap_runs = n_runs, .text = copy, .text_len = len};
	return BRS_OK;
}

// INS steps of g that hold ids of old (runs in text order) hold the new run [seq, ...) as well
static int remap_group(struct undo_group_t *g, const struct brs_text_range_t *old, size_t n_old, uint64_t device, uint64_t seq) {
	for (size_t i = 0; i < g->n; i++) {
		struct undo_step_t *st = &g->steps[i];
		if (!st->ins)
			continue;
		const size_t n_runs = st->n_runs;
		uint64_t k			= 0;
		for (size_t j = 0; j < n_old; k += old[j].len, j++)
			for (size_t r = 0; r < n_runs; r++) {
				const struct brs_text_range_t *x = &st->runs[r];
				if (x->device != old[j].device)
					continue;
				const uint64_t lo = MAX(x->seq, old[j].seq), hi = MIN(x->seq + x->len, old[j].seq + old[j].len);
				if (lo < hi)
					BRS_TRY(step_add_run(st, (struct brs_text_range_t){device, seq + k + (lo - old[j].seq), hi - lo}));
			}
	}
	return BRS_OK;
}

static int remap(brs_doc_t *d, struct undo_group_t *current, const struct brs_text_range_t *old, size_t n_old, uint64_t seq) {
	for (size_t i = 0; i < d->undo.n; i++)
		BRS_TRY(remap_group(&d->undo.g[i], old, n_old, d->s->device, seq));
	for (size_t i = 0; i < d->redo.n; i++)
		BRS_TRY(remap_group(&d->redo.g[i], old, n_old, d->s->device, seq));
	return current ? remap_group(current, old, n_old, d->s->device, seq) : BRS_OK;
}

// are all ids of runs inside INS steps of g (deleting what this group typed)?
static bool covered_by(const struct undo_group_t *g, const struct brs_text_range_t *runs, size_t n) {
	for (size_t i = 0; i < n; i++) {
		uint64_t seq = runs[i].seq, end = runs[i].seq + runs[i].len;
		// runs of a step are disjoint; walk the range through them
		bool progress = true;
		while (seq < end && progress) {
			progress = false;
			for (size_t j = 0; j < g->n && seq < end; j++) {
				const struct undo_step_t *st = &g->steps[j];
				for (size_t r = 0; st->ins && r < st->n_runs; r++) {
					const struct brs_text_range_t *x = &st->runs[r];
					if (x->device == runs[i].device && x->seq <= seq && seq < x->seq + x->len) {
						seq		 = x->seq + x->len;
						progress = true;
					}
				}
			}
		}
		if (seq < end)
			return false;
	}
	return true;
}


/* =========================================================
 * the text an edit makes: CRDT ops collected into NOTE_TEXT ops
 * ========================================================= */

static void doc_changed(brs_doc_t *d);

struct edit_t {
	brs_doc_t *d;
	struct brs_opdata_t op;
	brs_buf_t bufs[BRS_OP_TEXT_MAX];
	uint64_t seq;  // of the op being collected
	uint64_t used; // seqs its inserts took
};

static void edit_init(struct edit_t *e, brs_doc_t *d) {
	memset(e, 0, sizeof *e);
	e->d	   = d;
	e->op.kind = BRS_OP_NOTE_TEXT;
	e->op.id   = d->note;
	e->seq	   = store_next_seq(d->s);
}

static void edit_free(struct edit_t *e) {
	for (size_t i = 0; i < BRS_ARRAY_SIZE(e->bufs); i++)
		brs_buf_free(&e->bufs[i]);
}

// write the collected op
static int edit_flush(struct edit_t *e) {
	if (e->op.n_text == 0)
		return BRS_OK;
	for (size_t i = 0; i < e->op.n_text; i++)
		e->op.text[i] = (struct brs_op_text_t){e->bufs[i].data, e->bufs[i].len};
	int64_t n;
	BRS_TRY(store_op_local(e->d->s, &e->op, e->seq, e->used ? e->used : 1, &n));
	e->d->upto = n;
	e->d->unsaved++;
	for (size_t i = 0; i < e->op.n_text; i++)
		brs_buf_reset(&e->bufs[i]);
	e->op.n_text = 0;
	e->seq		 = store_next_seq(e->d->s);
	e->used		 = 0;
	return BRS_OK;
}

// the buffer for the next CRDT op (the op is written first if it is full)
static int edit_buf(struct edit_t *e, brs_buf_t **out) {
	if (e->op.n_text == BRS_OP_TEXT_MAX)
		BRS_TRY(edit_flush(e));
	*out = &e->bufs[e->op.n_text];
	return BRS_OK;
}

static int edit_insert(struct edit_t *e, size_t pos, const char *text, size_t len, uint64_t *seq) {
	brs_buf_t *b;
	BRS_TRY(edit_buf(e, &b));
	uint64_t used;
	*seq = e->seq + e->used;
	doc_changed(e->d);
	BRS_TRY(brs_text_insert(e->d->t, e->d->s->device, *seq, pos, text, len, b, &used));
	e->used += used;
	e->op.n_text++;
	return BRS_OK;
}

// insert right after the code point `after` (a tombstone, for an undo); *pos = where it went
static int edit_insert_after(struct edit_t *e, const struct brs_text_id_t *after, const char *text, size_t len, uint64_t *seq,
		size_t *pos) {
	brs_buf_t *b;
	BRS_TRY(edit_buf(e, &b));
	uint64_t used;
	*seq = e->seq + e->used;
	doc_changed(e->d);
	BRS_TRY(brs_text_insert_after(e->d->t, e->d->s->device, *seq, after, text, len, b, &used, pos));
	e->used += used;
	e->op.n_text++;
	return BRS_OK;
}

static int edit_delete(struct edit_t *e, size_t pos, size_t count, brs_buf_t *deleted) {
	brs_buf_t *b;
	BRS_TRY(edit_buf(e, &b));
	doc_changed(e->d);
	BRS_TRY(brs_text_delete(e->d->t, pos, count, b, deleted));
	e->op.n_text++;
	return BRS_OK;
}


/* =========================================================
 * the document's text, derived data and listener
 * ========================================================= */

static int doc_text(brs_doc_t *d) {
	if (d->text_ok)
		return BRS_OK;
	brs_buf_reset(&d->text);
	BRS_TRY(brs_text_read(d->t, &d->text));
	BRS_TRY(brs_buf_cstr(&d->text));
	d->text_ok = true;
	return BRS_OK;
}

static int doc_parse(brs_doc_t *d) {
	if (d->md_ok)
		return BRS_OK;
	BRS_TRY(doc_text(d));
	BRS_TRY(brs_md_parse(d->md, (const char *)d->text.data, d->text.len));
	d->md_ok = true;
	return BRS_OK;
}

static void doc_changed(brs_doc_t *d) {
	d->text_ok = false;
	d->md_ok   = false;
}

static int change_add(brs_doc_t *d, size_t pos, size_t del, const char *ins, size_t len) {
	if (d->n_changes == d->cap_changes) {
		const size_t cap   = d->cap_changes ? d->cap_changes * 2 : 8;
		struct change_t *p = realloc(d->changes, cap * sizeof *p);
		if (!p)
			return BRS_ERR_NOMEM;
		d->changes	   = p;
		d->cap_changes = cap;
	}
	char *copy = NULL;
	if (len && !(copy = malloc(len)))
		return BRS_ERR_NOMEM;
	if (len)
		memcpy(copy, ins, len);
	d->changes[d->n_changes++] = (struct change_t){pos, del, copy, len};
	return BRS_OK;
}

// hand the collected changes to the listener (or drop them)
static void changes_end(brs_doc_t *d, bool deliver) {
	// taken out first: the listener may call undo or toggle_task, which collect anew
	struct change_t *changes = d->changes;
	const size_t n = d->n_changes, cap = d->cap_changes;
	d->changes	 = NULL;
	d->n_changes = d->cap_changes = 0;
	for (size_t i = 0; i < n; i++) {
		const struct change_t *c = &changes[i];
		if (deliver && d->cb) {
			const struct brs_text_change_t tc = {c->pos, c->del, c->ins ? c->ins : "", c->ins_len};
			d->cb(d->cb_arg, &tc);
		}
		free(c->ins);
	}
	if (!d->changes) {
		d->changes	   = changes;
		d->cap_changes = cap;
	} else
		free(changes);
}

// derived data and the CRDT state, in the caller's transaction
static int doc_write(brs_doc_t *d, bool force) {
	if (d->purged)
		return BRS_OK;
	const uint64_t now = store_now_ms(d->s);
	if (d->derive_due && (force || brs_text_length(d->t) < STORE_DERIVE_SMALL || now - d->derived_ms >= STORE_DERIVE_MS)) {
		BRS_TRY(doc_parse(d));
		BRS_TRY(store_derive(d->s, &d->note, (const char *)d->text.data, d->text.len, d->md, true));
		d->derive_due = false;
		d->derived_ms = now;
	}
	if (d->unsaved && (force || d->unsaved >= STORE_SAVE_OPS)) {
		BRS_TRY(store_text_save(d->s, &d->note, d->t, d->upto));
		d->unsaved = 0;
	}
	return BRS_OK;
}

// after a failed transaction t may hold ops that are not in the database (and seqs that will be
// used again): load it from there, and tell the listener what the text is now. The undo
// history may name ids that are gone, so it goes too
static void doc_reload(brs_doc_t *d, size_t ui_len) {
	brs_text_t *t;
	int64_t upto;
	if (store_text_load(d->s, &d->note, &t, &upto) < 0)
		return; // keep what there is; the next edit will fail the same way
	brs_text_free(d->t);
	d->t	   = t;
	d->upto	   = upto;
	d->unsaved = 1;
	doc_changed(d);
	stack_clear(&d->undo);
	stack_clear(&d->redo);
	d->group_open = false;
	if (d->cb && doc_text(d) >= 0) {
		const struct brs_text_change_t tc = {0, ui_len, (const char *)d->text.data, d->text.len};
		d->cb(d->cb_arg, &tc);
	}
}


/* =========================================================
 * open and close
 * ========================================================= */

brs_doc_t *store_doc_find(brs_store_t *s, const brs_id_t *note) {
	for (brs_doc_t *d = s->docs; d; d = d->next)
		if (brs_id_eq(&d->note, note))
			return d;
	return NULL;
}

int brs_doc_open(brs_store_t *s, const brs_id_t *note, brs_doc_t **out) {
	*out = NULL;
	bool exists, purged;
	BRS_TRY(store_note_state(s, note, &exists, &purged));
	if (!exists || purged)
		return BRS_ERR_NOTFOUND;
	if (store_doc_find(s, note))
		return BRS_ERR_BUSY;
	brs_doc_t *d = calloc(1, sizeof *d);
	if (!d)
		return BRS_ERR_NOMEM;
	d->s	= s;
	d->note = *note;
	int rc	= (d->md = brs_md_new()) ? BRS_OK : BRS_ERR_NOMEM;
	if (rc >= 0)
		rc = store_text_load(s, note, &d->t, &d->upto);
	if (rc < 0) {
		brs_md_free(d->md);
		free(d);
		return rc;
	}
	d->derived_ms = store_now_ms(s);
	d->next		  = s->docs;
	s->docs		  = d;
	*out		  = d;
	return BRS_OK;
}

int brs_doc_flush(brs_doc_t *d) {
	if (d->purged || (!d->derive_due && !d->unsaved))
		return BRS_OK;
	BRS_TRY(store_txn_begin(d->s));
	return store_txn_end(d->s, doc_write(d, true));
}

int store_doc_flush_all(brs_store_t *s) {
	for (brs_doc_t *d = s->docs; d; d = d->next)
		BRS_TRY(brs_doc_flush(d));
	return BRS_OK;
}

void brs_doc_close(brs_doc_t *d) {
	if (!d)
		return;
	brs_doc_flush(d); // a failure leaves the ops in the database: the state is rebuilt from them
	for (brs_doc_t **p = &d->s->docs; *p; p = &(*p)->next)
		if (*p == d) {
			*p = d->next;
			break;
		}
	changes_end(d, false);
	free(d->changes);
	stack_free(&d->undo);
	stack_free(&d->redo);
	brs_text_free(d->t);
	brs_md_free(d->md);
	brs_buf_free(&d->text);
	free(d);
}

void brs_doc_note(const brs_doc_t *d, brs_id_t *out) { *out = d->note; }

void brs_doc_set_listener(brs_doc_t *d, brs_text_change_cb cb, void *arg) {
	d->cb	  = cb;
	d->cb_arg = arg;
}

const char *brs_doc_text(brs_doc_t *d, size_t *len) {
	if (doc_text(d) < 0)
		return NULL;
	if (len)
		*len = d->text.len;
	return (const char *)d->text.data;
}

size_t brs_doc_length(brs_doc_t *d) { return brs_text_length(d->t); }


/* =========================================================
 * remote changes
 * ========================================================= */

static void collect_change(void *arg, const struct brs_text_change_t *c) {
	brs_doc_t *d = arg;
	if (change_add(d, c->pos, c->del, c->ins, c->ins_len) < 0)
		d->changes_lost = true;
}

void store_doc_reload_due(brs_doc_t *d, bool due) { d->reload_due = due; }

int store_doc_sync(brs_doc_t *d, const brs_text_t *t, int64_t upto) {
	if (d->reload_due) {
		// ids of its own ops changed: a merge would put the text in twice
		d->reload_due = false;
		d->unsaved	  = 0;
		d->derive_due = false;
		doc_reload(d, brs_text_length(d->t));
		d->unsaved = 0; // the database has it
		return BRS_OK;
	}
	// t holds everything d has (the own ops are in the database) and the new ops on top. The
	// listener hears the changes once the text has them all, as for undo
	const size_t before = brs_text_length(d->t);
	d->changes_lost		= false;
	int rc				= brs_text_merge(d->t, t, collect_change, d);
	doc_changed(d);
	if (upto > d->upto)
		d->upto = upto;
	// the transaction wrote the state and the derived data
	d->unsaved	  = 0;
	d->derive_due = false;
	if (rc < 0) {
		changes_end(d, false);
		doc_reload(d, brs_text_length(d->t));
	} else if (d->changes_lost) {
		// out of memory for the deltas: the whole text is one
		changes_end(d, false);
		if (doc_text(d) >= 0 && d->cb) {
			const struct brs_text_change_t all = {0, before, (const char *)d->text.data, d->text.len};
			d->cb(d->cb_arg, &all);
		}
	} else
		changes_end(d, true);
	return rc;
}

void store_doc_purged(brs_doc_t *d) {
	d->purged = true;
	stack_clear(&d->undo);
	stack_clear(&d->redo);
}


/* =========================================================
 * edits
 * ========================================================= */

// does the next edit start a new undo group (none open, or after a pause)?
static bool group_new(const brs_doc_t *d, uint64_t now) {
	return !d->group_open || d->undo.n == 0 || now - d->last_edit_ms >= STORE_UNDO_PAUSE_MS;
}

static int edit_in(brs_doc_t *d, size_t pos, size_t del, const char *ins, size_t len, bool report) {
	const uint64_t now	 = store_now_ms(d->s);
	const bool new_group = group_new(d, now);
	struct edit_t e;
	edit_init(&e, d);
	struct brs_text_range_t *ids = NULL;
	size_t n_ids				 = 0;
	brs_buf_t deleted			 = BRS_BUF_INIT;
	int rc						 = BRS_OK;
	if (del) {
		rc = brs_text_ids(d->t, pos, del, &ids, &n_ids);
		if (rc >= 0)
			rc = edit_delete(&e, pos, del, &deleted);
	}
	// typing on right after the last insert of this group extends its INS step
	struct undo_group_t *g		  = new_group ? NULL : &d->undo.g[d->undo.n - 1];
	struct undo_step_t *last	  = g && g->n && g->steps[g->n - 1].ins ? &g->steps[g->n - 1] : NULL;
	struct brs_text_range_t *grow = NULL;
	uint64_t seq				  = 0;
	if (rc >= 0 && len) {
		if (last && last->n_runs) {
			struct brs_text_range_t *r		 = &last->runs[last->n_runs - 1];
			const struct brs_text_anchor_t a = {
					{r->device, r->seq + r->len - 1},
					 -1
			   };
			size_t after;
			if (r->device == d->s->device && r->seq + r->len == e.seq + e.used && brs_text_anchor_pos(d->t, &a, &after) >= 0 &&
					after == pos)
				grow = r;
		}
		rc = edit_insert(&e, pos, ins, len, &seq);
	}
	const uint64_t used = e.used;
	if (rc >= 0)
		rc = edit_flush(&e);
	if (rc >= 0) {
		d->derive_due = true;
		rc			  = doc_write(d, false);
	}
	if (rc >= 0 && report)
		rc = change_add(d, pos, del, ins, len);
	edit_free(&e);
	if (rc >= 0) {
		// the undo history; a failure here loses history, not text
		stack_clear(&d->redo);
		d->last_edit_ms = now;
		d->group_open	= true;
		if (new_group) {
			struct undo_group_t fresh = {0};
			if (stack_push(&d->undo, &fresh) < 0)
				d->group_open = false;
		}
		struct undo_group_t *grp = d->group_open ? &d->undo.g[d->undo.n - 1] : NULL;
		if (grp && n_ids && !covered_by(grp, ids, n_ids)) {
			step_del(grp, ids, n_ids, (const char *)deleted.data, deleted.len);
			ids = NULL;
		}
		if (grp && used && grow)
			grow->len += used;
		else if (grp && used) {
			struct undo_step_t *st = group_add(grp);
			if (st) {
				st->ins = true;
				if (step_add_run(st, (struct brs_text_range_t){d->s->device, seq, used}) < 0)
					grp->n--;
			}
		}
	}
	free(ids);
	brs_buf_free(&deleted);
	return rc;
}

int brs_doc_edit(brs_doc_t *d, size_t pos, size_t del, const char *ins, size_t len) {
	if (d->purged)
		return BRS_ERR_STATE;
	if ((!ins && len) || (len && !brs_utf8_valid(ins, len)))
		return BRS_ERR_INVALID;
	const size_t length = brs_text_length(d->t);
	if (pos > length || del > length - pos)
		return BRS_ERR_RANGE;
	if (!del && !len)
		return BRS_DONE;
	BRS_TRY(store_txn_begin(d->s));
	const int rc = store_txn_end(d->s, edit_in(d, pos, del, ins, len, false));
	changes_end(d, false);
	if (rc < 0)
		doc_reload(d, length - del + brs_utf8_count(ins, len));
	return rc;
}

void brs_doc_undo_boundary(brs_doc_t *d) { d->group_open = false; }

bool brs_doc_can_undo(const brs_doc_t *d) { return d->undo.n > 0; }

bool brs_doc_can_redo(const brs_doc_t *d) { return d->redo.n > 0; }


/* =========================================================
 * undo and redo
 * ========================================================= */

struct span_t {
	size_t start, end;
};

static int cmp_span(const void *a, const void *b) {
	const struct span_t *x = a, *y = b;
	return x->start < y->start ? -1 : x->start > y->start;
}

// the visible positions of the code points of an INS step, as sorted disjoint spans
static int step_spans(brs_text_t *t, const struct undo_step_t *st, struct span_t **out, size_t *n_out) {
	struct span_t *spans = NULL;
	size_t n = 0, cap = 0;
	struct brs_text_range_t *ids = NULL;
	size_t n_ids				 = 0;
	int rc						 = BRS_OK;
	for (size_t i = 0; rc >= 0 && i < st->n_runs; i++) {
		const struct brs_text_range_t *r = &st->runs[i];
		const struct brs_text_anchor_t a =
											   {
													   {r->device, r->seq},
														  1
		   },
									   b = {{r->device, r->seq + r->len - 1}, -1};
		size_t p, q;
		if ((rc = brs_text_anchor_pos(t, &a, &p)) < 0 || (rc = brs_text_anchor_pos(t, &b, &q)) < 0)
			break;
		if (q <= p)
			continue; // all deleted
		n_ids = 0;
		if ((rc = brs_text_ids(t, p, q - p, &ids, &n_ids)) < 0)
			break;
		size_t pos = p;
		for (size_t j = 0; j < n_ids; pos += ids[j].len, j++) {
			const struct brs_text_range_t *x = &ids[j];
			if (x->device != r->device)
				continue;
			const uint64_t lo = MAX(x->seq, r->seq), hi = MIN(x->seq + x->len, r->seq + r->len);
			if (lo >= hi)
				continue;
			if (n == cap) {
				cap				  = cap ? cap * 2 : 8;
				struct span_t *p2 = realloc(spans, cap * sizeof *p2);
				if (!p2) {
					rc = BRS_ERR_NOMEM;
					break;
				}
				spans = p2;
			}
			const size_t at = pos + (size_t)(lo - x->seq);
			spans[n++]		= (struct span_t){at, at + (size_t)(hi - lo)};
		}
	}
	free(ids);
	if (rc < 0) {
		free(spans);
		return rc;
	}
	// sort and join neighbours
	if (n > 1)
		qsort(spans, n, sizeof *spans, cmp_span);
	size_t m = 0;
	for (size_t i = 0; i < n; i++) {
		if (m && spans[m - 1].end >= spans[i].start)
			spans[m - 1].end = MAX(spans[m - 1].end, spans[i].end);
		else
			spans[m++] = spans[i];
	}
	*out   = spans;
	*n_out = m;
	return BRS_OK;
}

// take back one step: its opposite goes into inv; *cursor = where the caret goes
static int invert_step(brs_doc_t *d, struct edit_t *e, struct undo_group_t *current, const struct undo_step_t *st, struct undo_group_t *inv,
		size_t *cursor) {
	if (st->ins) {
		struct span_t *spans;
		size_t n;
		BRS_TRY(step_spans(d->t, st, &spans, &n));
		int rc = BRS_OK;
		// from the end, so the positions before stay right
		for (size_t i = n; rc >= 0 && i-- > 0;) {
			const size_t len			 = spans[i].end - spans[i].start;
			struct brs_text_range_t *ids = NULL;
			size_t n_ids				 = 0;
			brs_buf_t text				 = BRS_BUF_INIT;
			rc							 = brs_text_ids(d->t, spans[i].start, len, &ids, &n_ids);
			if (rc >= 0)
				rc = edit_delete(e, spans[i].start, len, &text);
			if (rc >= 0)
				rc = change_add(d, spans[i].start, len, NULL, 0);
			if (rc >= 0) {
				rc	= step_del(inv, ids, n_ids, (const char *)text.data, text.len);
				ids = NULL;
			}
			free(ids);
			brs_buf_free(&text);
			*cursor = spans[i].start;
		}
		free(spans);
		return rc;
	}
	if (!st->n_runs || !st->text_len)
		return BRS_OK;
	// each run of the deleted text goes back right after its own last tombstone: tombstones
	// never move, so the pieces come back in their order whatever was deleted or put back
	// around them (the position before the text would not do when that neighbour was deleted
	// and put back too: "hello world" would come back as "hello dlrow")
	struct undo_step_t *ins = group_add(inv);
	if (!ins)
		return BRS_ERR_NOMEM;
	ins->ins   = true;
	size_t off = 0;
	for (size_t i = 0; i < st->n_runs && off < st->text_len; i++) {
		const struct brs_text_range_t r	 = st->runs[i];
		const size_t nb					 = brs_utf8_offset(st->text + off, st->text_len - off, r.len);
		const struct brs_text_id_t after = {r.device, r.seq + r.len - 1};
		uint64_t seq;
		size_t pos;
		BRS_TRY(edit_insert_after(e, &after, st->text + off, nb, &seq, &pos));
		BRS_TRY(change_add(d, pos, 0, st->text + off, nb));
		BRS_TRY(remap(d, current, &r, 1, seq));
		// the same group's steps may have moved: find the new step again
		ins = &inv->steps[inv->n - 1];
		BRS_TRY(step_add_run(ins, (struct brs_text_range_t){d->s->device, seq, r.len}));
		*cursor = pos + (size_t)r.len;
		off += nb;
	}
	return BRS_OK;
}

static int invert_group(brs_doc_t *d, struct undo_group_t *g, struct undo_group_t *inv, size_t *cursor) {
	struct edit_t e;
	edit_init(&e, d);
	int rc = BRS_OK;
	for (size_t i = g->n; rc >= 0 && i-- > 0;)
		rc = invert_step(d, &e, g, &g->steps[i], inv, cursor);
	if (rc >= 0)
		rc = edit_flush(&e);
	if (rc >= 0) {
		d->derive_due = true;
		rc			  = doc_write(d, false);
	}
	edit_free(&e);
	return rc;
}

// undo (from = undo, to = redo) or redo
static int undo_redo(brs_doc_t *d, struct undo_stack_t *from, struct undo_stack_t *to, size_t *cursor) {
	if (d->purged)
		return BRS_ERR_STATE;
	if (from->n == 0)
		return BRS_DONE;
	d->group_open = false;
	// a group whose text other devices deleted meanwhile changes nothing: take the next one
	while (from->n) {
		const size_t length		= brs_text_length(d->t);
		struct undo_group_t g	= from->g[--from->n];
		struct undo_group_t inv = {0};
		size_t where			= 0;
		int rc					= store_txn_begin(d->s);
		if (rc >= 0)
			rc = store_txn_end(d->s, invert_group(d, &g, &inv, &where));
		doc_changed(d);
		if (rc < 0) {
			changes_end(d, false);
			group_free(&inv);
			from->g[from->n++] = g; // back where it was (the slot is still there)
			doc_reload(d, length);
			return rc;
		}
		group_free(&g);
		const bool changed = d->n_changes > 0;
		if (inv.n)
			stack_push(to, &inv); // a failure loses the way back, not text
		group_free(&inv);
		changes_end(d, true); // last: the listener may undo again
		if (changed) {
			if (cursor)
				*cursor = where;
			return BRS_OK;
		}
	}
	return BRS_DONE;
}

int brs_doc_undo(brs_doc_t *d, size_t *cursor) { return undo_redo(d, &d->undo, &d->redo, cursor); }

int brs_doc_redo(brs_doc_t *d, size_t *cursor) { return undo_redo(d, &d->redo, &d->undo, cursor); }


/* =========================================================
 * anchors, Markdown, tasks
 * ========================================================= */

int brs_doc_anchor(brs_doc_t *d, size_t pos, int8_t assoc, struct brs_text_anchor_t *out) { return brs_text_anchor(d->t, pos, assoc, out); }

int brs_doc_anchor_pos(brs_doc_t *d, const struct brs_text_anchor_t *a, size_t *pos) { return brs_text_anchor_pos(d->t, a, pos); }

int brs_doc_spans(brs_doc_t *d, const struct brs_md_span_t **spans, size_t *n) {
	BRS_TRY(doc_parse(d));
	*spans = brs_md_spans(d->md, n);
	return BRS_OK;
}

int brs_doc_md(brs_doc_t *d, const brs_md_t **md) {
	BRS_TRY(doc_parse(d));
	*md = d->md;
	return BRS_OK;
}

int brs_doc_tasks(brs_doc_t *d, const struct brs_md_task_t **tasks, size_t *n) {
	BRS_TRY(doc_parse(d));
	*tasks = brs_md_tasks(d->md, n);
	return BRS_OK;
}

int brs_doc_toggle_task(brs_doc_t *d, size_t pos) {
	if (d->purged)
		return BRS_ERR_STATE;
	BRS_TRY(doc_parse(d));
	size_t n;
	const struct brs_md_task_t *tasks = brs_md_tasks(d->md, &n);
	const struct brs_md_task_t *task  = NULL;
	for (size_t i = 0; i < n && !task; i++)
		if ((size_t)tasks[i].pos + 1 >= pos && pos + 1 >= (size_t)tasks[i].pos)
			task = &tasks[i];
	if (!task)
		return BRS_ERR_NOTFOUND;
	const size_t at		= task->pos;
	const char *mark	= task->checked ? " " : "x";
	d->group_open		= false; // a toggle is an undo group of its own
	const size_t length = brs_text_length(d->t);
	BRS_TRY(store_txn_begin(d->s));
	const int rc  = store_txn_end(d->s, edit_in(d, at, 1, mark, 1, true));
	d->group_open = false;
	changes_end(d, rc >= 0);
	if (rc < 0)
		doc_reload(d, length);
	return rc;
}
