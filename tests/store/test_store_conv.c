// randomized convergence test of src/store (written by the reviewer of the store): N peers
// (file databases), random ops of every kind, segments delivered in random causal orders,
// snapshots imported into fresh and non-empty stores, restarts. Every run must end with the
// same state on every peer. ctest runs a few seeds; for more:
// test_store_conv <seed-from> <seed-count> <steps> [verbose]
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "search/norm.h"
#include "store/store.h"
#include "test.h"
#include "util/utf8.h"
#include <sqlite3.h>

static const uint8_t KEY[BRS_KEY_BYTES] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26,
		27, 28, 29, 30, 31, 32};
#define T0 1765000000000ull
#define DAY (24ull * 3600 * 1000)
#define MAXP 8

static int verbose;
static brs_buf_t trace;
#define LOG(...)                                                                                                                           \
	do {                                                                                                                                   \
		brs_buf_printf(&trace, __VA_ARGS__);                                                                                               \
		if (verbose)                                                                                                                       \
			fprintf(stderr, __VA_ARGS__);                                                                                                  \
	} while (0)

struct ui_t {
	char text[16384];
};

static void ui_apply(void *arg, const struct brs_text_change_t *c) {
	struct ui_t *u		 = arg;
	const size_t len	 = strlen(u->text);
	const size_t at		 = brs_utf8_offset(u->text, len, c->pos);
	const size_t del_end = brs_utf8_offset(u->text, len, c->pos + c->del);
	static char rest[16384];
	snprintf(rest, sizeof rest, "%s", u->text + del_end);
	snprintf(u->text + at, sizeof u->text - at, "%.*s%s", (int)c->ins_len, c->ins, rest);
}

struct peer_t {
	bool used;
	brs_store_t *s;
	uint64_t now;
	uint64_t device;
	char dir[256], db[300];
	brs_doc_t *doc;
	struct ui_t ui;
	bool has_bak; // bak holds a copy of the database made under this device id
	bool catchup; // restored: its own segments come back to it, as the engine sends them
	bool spare;	  // restored: a slot is kept for the ghost of its id if it forks
	char bak[320];
};

static uint64_t peer_clock(void *arg) { return ((struct peer_t *)arg)->now; }

static void rm_rf(const char *path) {
	DIR *d = opendir(path);
	if (d) {
		struct dirent *e;
		while ((e = readdir(d)) != NULL) {
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
				continue;
			char sub[512];
			snprintf(sub, sizeof sub, "%s/%s", path, e->d_name);
			rm_rf(sub);
		}
		closedir(d);
		rmdir(path);
	} else
		unlink(path);
}

static int store_open_p(struct peer_t *p) {
	char blobs[400];
	snprintf(blobs, sizeof blobs, "%s/blobs", p->dir);
	const struct brs_store_cfg_t cfg = {.path = p->db, .master_key = KEY, .blob_dir = blobs, .wall_ms = peer_clock, .clock_arg = p};
	return brs_store_open(&cfg, &p->s);
}

static int peer_open(struct peer_t *p, uint64_t now) {
	memset(p, 0, sizeof *p);
	p->now			= now;
	const char *tmp = getenv("TMPDIR");
	snprintf(p->dir, sizeof p->dir, "%s/brs-conv-XXXXXX", tmp && *tmp ? tmp : "/tmp");
	if (!mkdtemp(p->dir))
		return BRS_ERR_IO;
	snprintf(p->db, sizeof p->db, "%s/lib.db", p->dir);
	BRS_TRY(store_open_p(p));
	p->used	  = true;
	p->device = brs_store_device(p->s);
	return BRS_OK;
}

static void doc_close(struct peer_t *p) {
	if (p->doc)
		brs_doc_close(p->doc);
	p->doc = NULL;
}

static void peer_close(struct peer_t *p) {
	doc_close(p);
	brs_store_close(p->s);
	p->s = NULL;
	rm_rf(p->dir);
	p->used = false;
}

/* ==== the network ==== */

struct seg_t {
	uint64_t device;
	struct brs_op_t *ops;
	uint8_t **data;
	size_t n;
	brs_vv_t deps;
};

struct net_t {
	struct peer_t peers[MAXP];
	size_t n_peers;
	struct seg_t *segs;
	size_t n_segs, cap_segs;
	uint64_t published[MAXP];
	size_t next[MAXP][MAXP];
};

// slots taken or kept for ghosts
static size_t slots(const struct net_t *net) {
	size_t n = net->n_peers;
	for (size_t i = 0; i < net->n_peers; i++)
		n += net->peers[i].used && net->peers[i].spare;
	return n;
}

struct collect_t {
	struct seg_t *seg;
	size_t cap;
};

static int collect_op(void *arg, const struct brs_op_t *op) {
	struct collect_t *c = arg;
	struct seg_t *g		= c->seg;
	if (g->n == c->cap) {
		c->cap	= c->cap ? c->cap * 2 : 16;
		g->ops	= realloc(g->ops, c->cap * sizeof *g->ops);
		g->data = realloc(g->data, c->cap * sizeof *g->data);
	}
	g->data[g->n] = malloc(op->len);
	memcpy(g->data[g->n], op->data, op->len);
	g->ops[g->n]	  = *op;
	g->ops[g->n].data = g->data[g->n];
	g->n++;
	return 0;
}

static void seg_free(struct seg_t *g) {
	for (size_t k = 0; k < g->n; k++)
		free(g->data[k]);
	free(g->ops);
	free(g->data);
	brs_vv_free(&g->deps);
}

// a peer whose stream forked (restored from a backup, wrote before it synced) moves to a new
// id, as the library does on BRS_ERR_CONFLICT. The old id's segments stay on the network: a
// ghost peer (no store) stands for it, so everyone, the peer itself too, still gets them
static int rehome(struct net_t *net, size_t i) {
	struct peer_t *p = &net->peers[i];
	bool forked		 = false;
	BRS_TRY(brs_store_diverged(p->s, &forked));
	if (!forked)
		return BRS_ERR_CONFLICT;
	if (net->n_peers == MAXP)
		return BRS_ERR_STATE;
	p->spare = false;
	uint64_t dev;
	const int rc = brs_store_rehome(p->s, &dev);
	LOG("p%zu rehome %016llx -> %016llx: %d\n", i, (unsigned long long)p->device, (unsigned long long)dev, rc);
	BRS_TRY(rc);
	const size_t k	  = net->n_peers++;
	struct peer_t *gh = &net->peers[k];
	memset(gh, 0, sizeof *gh);
	gh->device = p->device;
	for (size_t x = 0; x < k; x++) {
		net->next[x][k] = net->next[x][i];
		net->next[x][i] = 0;
	}
	net->next[i][k]	  = 0;
	net->published[k] = net->published[i];
	net->published[i] = 0;
	p->device		  = dev;
	p->catchup		  = false;
	p->has_bak		  = false; // a copy under the old id
	return BRS_OK;
}

static int publish(struct net_t *net, size_t i) {
	struct peer_t *p   = &net->peers[i];
	struct seg_t g	   = {.device = p->device};
	struct collect_t c = {.seg = &g};
	int rc			   = brs_store_own_ops(p->s, net->published[i], collect_op, &c);
	if (rc == BRS_ERR_CONFLICT) {
		seg_free(&g);
		BRS_TRY(rehome(net, i));
		g  = (struct seg_t){.device = p->device};
		c  = (struct collect_t){.seg = &g};
		rc = brs_store_own_ops(p->s, net->published[i], collect_op, &c);
	}
	if (rc < 0) {
		seg_free(&g);
		return rc;
	}
	if (!g.n)
		return BRS_OK;
	BRS_TRY(brs_store_applied(p->s, &g.deps));
	BRS_TRY(brs_vv_set(&g.deps, g.device, g.ops[0].seq - 1));
	net->published[i] = g.ops[g.n - 1].seq + g.ops[g.n - 1].span - 1;
	if (net->n_segs == net->cap_segs) {
		net->cap_segs = net->cap_segs ? net->cap_segs * 2 : 64;
		net->segs	  = realloc(net->segs, net->cap_segs * sizeof *net->segs);
	}
	net->segs[net->n_segs++] = g;
	return BRS_OK;
}

static struct seg_t *seg_of(struct net_t *net, uint64_t device, size_t k) {
	for (size_t i = 0; i < net->n_segs; i++)
		if (net->segs[i].device == device && k-- == 0)
			return &net->segs[i];
	return NULL;
}

static int deliver(struct net_t *net, size_t to, size_t from) {
	if (!net->peers[to].used || (to == from && !net->peers[to].catchup))
		return 0;
	struct peer_t *r = &net->peers[to];
	struct seg_t *g	 = seg_of(net, net->peers[from].device, net->next[to][from]);
	if (!g) {
		if (to == from)
			r->catchup = false;
		return 0;
	}
	brs_vv_t have = BRS_VV_INIT;
	int rc		  = brs_store_applied(r->s, &have);
	bool ready	  = rc >= 0 && brs_vv_covers(&have, &g->deps);
	brs_vv_free(&have);
	if (rc < 0)
		return rc;
	if (!ready)
		return 0;
	rc = brs_store_apply(r->s, g->ops, g->n);
	if (rc == BRS_ERR_CONFLICT) {
		LOG("  apply %zu<-%zu: forked\n", to, from);
		return rehome(net, to);
	}
	if (rc < 0) {
		LOG("  apply %zu<-%zu failed %d\n", to, from, rc);
		return rc;
	}
	net->next[to][from]++;
	return 1;
}

static int settle(struct net_t *net) {
	for (size_t i = 0; i < net->n_peers; i++)
		if (net->peers[i].used)
			BRS_TRY(publish(net, i));
	for (bool progress = true; progress;) {
		progress = false;
		for (size_t to = 0; to < net->n_peers; to++)
			for (size_t from = 0; from < net->n_peers; from++) {
				const int rc = deliver(net, to, from);
				BRS_TRY(rc);
				progress |= rc > 0;
			}
		for (size_t i = 0; i < net->n_peers; i++) {
			if (!net->peers[i].used)
				continue;
			const uint64_t before = net->published[i];
			BRS_TRY(publish(net, i));
			progress |= net->published[i] != before;
		}
	}
	return BRS_OK;
}

static void net_free(struct net_t *net) {
	for (size_t i = 0; i < net->n_segs; i++) {
		for (size_t k = 0; k < net->segs[i].n; k++)
			free(net->segs[i].data[k]);
		free(net->segs[i].ops);
		free(net->segs[i].data);
		brs_vv_free(&net->segs[i].deps);
	}
	free(net->segs);
}

struct idlist_t {
	brs_id_t id[256];
	size_t n;
};

static int collect_note(void *arg, const struct brs_note_info_t *n) {
	struct idlist_t *l = arg;
	if (l->n < 256)
		l->id[l->n++] = n->id;
	return 0;
}

static const char *hx(const brs_id_t *id) {
	static char b[4][33];
	static int k;
	k = (k + 1) % 4;
	brs_id_hex(id, b[k]);
	b[k][8] = 0;
	return b[k];
}

/* ==== the visible state ==== */

struct dump_ctx_t {
	brs_buf_t *b;
	brs_store_t *s;
};

static int dump_note(void *arg, const struct brs_note_info_t *n) {
	struct dump_ctx_t *c = arg;
	char id[33], folder[33];
	brs_id_hex(&n->id, id);
	brs_id_hex(&n->folder, folder);
	brs_buf_printf(c->b,
			"note %.8s folder %.8s created %llx updated %llx pinned %d trash %d/%llu title [%s] snippet [%s] tasks %u/%u tags [", id,
			folder, (unsigned long long)n->created, (unsigned long long)n->updated, n->pinned, n->trashed,
			(unsigned long long)n->trashed_ms, n->title, n->snippet, n->tasks_done, n->tasks_total);
	const char *t = n->tags;
	for (size_t k = 0; k < n->n_tags; k++, t += strlen(t) + 1)
		brs_buf_printf(c->b, "%s,", t);
	brs_buf_printf(c->b, "] blobs [");
	for (size_t k = 0; k < n->n_blobs; k++) {
		char h[33];
		brs_id_hex(&n->blobs[k], h);
		brs_buf_printf(c->b, "%.8s,", h);
	}
	brs_buf_printf(c->b, "]\n  text [");
	brs_store_note_text(c->s, &n->id, c->b);
	brs_buf_printf(c->b, "]\n");
	return 0;
}

struct fold_list_t {
	char f[64][128];
	size_t n;
	bool dup;
};

static int dump_folder(void *arg, const struct brs_folder_info_t *f) {
	void **a			   = arg;
	brs_buf_t *b		   = a[0];
	struct fold_list_t *fl = a[1];
	char id[33];
	brs_id_hex(&f->id, id);
	brs_buf_printf(b, "folder %.8s [%s] order %lld notes %u\n", id, f->name, (long long)f->order, f->notes);
	if (!brs_id_is_zero(&f->id)) {
		brs_buf_t fold = BRS_BUF_INIT;
		brs_norm_fold(f->name, strlen(f->name), &fold);
		brs_buf_cstr(&fold);
		for (size_t i = 0; i < fl->n; i++)
			if (!strcmp(fl->f[i], (char *)fold.data))
				fl->dup = true;
		if (fl->n < 64)
			snprintf(fl->f[fl->n++], 128, "%s", (char *)fold.data);
		brs_buf_free(&fold);
	}
	return 0;
}

static int dump_tag(void *arg, const char *tag, uint32_t n) { return brs_buf_printf(arg, "tag %s %u\n", tag, n) < 0; }

static int dump_blob(void *arg, const struct brs_blob_info_t *bi) {
	char h[33], th[33];
	brs_id_hex(&bi->id, h);
	brs_id_hex(&bi->thumb, th);
	return brs_buf_printf(arg, "blob %.8s size %llu mime [%s] name [%s] thumb %.8s %ux%u\n", h, (unsigned long long)bi->size, bi->mime,
				   bi->name, th, bi->width, bi->height) < 0;
}

struct hits_t {
	brs_id_t id[256];
	size_t n;
};

static int collect_hit(void *arg, const struct brs_search_hit_t *h) {
	struct hits_t *x = arg;
	if (x->n < 256)
		x->id[x->n++] = h->note;
	return 0;
}

static int cmp_id(const void *a, const void *b) { return memcmp(a, b, sizeof(brs_id_t)); }

static int dump(brs_store_t *s, brs_buf_t *b, bool *dup) {
	brs_buf_reset(b);
	BRS_TRY(brs_store_flush(s));
	struct fold_list_t fl = {0};
	void *fa[]			  = {b, &fl};
	BRS_TRY(brs_store_folders(s, dump_folder, fa));
	if (dup)
		*dup = fl.dup;
	struct dump_ctx_t c			  = {b, s};
	struct brs_note_filter_t live = {0}, trash = {.trash = true}, pin = {.pinned_first = true};
	BRS_TRY(brs_store_notes(s, &live, dump_note, &c));
	BRS_TRY(brs_store_notes(s, &trash, dump_note, &c));
	struct idlist_t *pl = calloc(1, sizeof *pl);
	BRS_TRY(brs_store_notes(s, &pin, collect_note, pl));
	brs_buf_printf(b, "pinned-first order:");
	for (size_t i = 0; i < pl->n; i++)
		brs_buf_printf(b, " %.8s", hx(&pl->id[i]));
	brs_buf_printf(b, "\n");
	free(pl);
	BRS_TRY(brs_store_tags(s, dump_tag, b));
	// blobs
	sqlite3_stmt *st;
	if (sqlite3_prepare_v2(brs_store_db(s), "SELECT id FROM blobs WHERE hlc != 0 ORDER BY id", -1, &st, NULL) != SQLITE_OK)
		return BRS_ERR_DB;
	brs_id_t ids[256];
	size_t n = 0;
	while (sqlite3_step(st) == SQLITE_ROW && n < 256)
		memcpy(ids[n++].b, sqlite3_column_blob(st, 0), 16);
	sqlite3_finalize(st);
	for (size_t i = 0; i < n; i++)
		BRS_TRY(brs_store_blob_get(s, &ids[i], dump_blob, b));
	// search, as sets
	static const char *const Q[] = {"кіт", "пес", "тег", "мʼята", "a", "x"};
	for (size_t q = 0; q < BRS_ARRAY_SIZE(Q); q++)
		for (int tr = 0; tr < 2; tr++) {
			struct hits_t h = {0};
			BRS_TRY(brs_store_search(s, Q[q], strlen(Q[q]), 200, tr, collect_hit, &h));
			qsort(h.id, h.n, sizeof h.id[0], cmp_id);
			brs_buf_printf(b, "search %s/%d:", Q[q], tr);
			for (size_t i = 0; i < h.n; i++) {
				char hx[33];
				brs_id_hex(&h.id[i], hx);
				brs_buf_printf(b, " %.8s", hx);
			}
			brs_buf_printf(b, "\n");
		}
	return brs_buf_cstr(b);
}

/* ==== random actions ==== */

static const char *const WORDS[] = {"кіт", "пес", " ", "\n", "#тег ", "#ТЕГ ", "- [ ] ", "- [x] ", "мʼята", "a", "😀", "**", "#", "x"};
static const char *const FOLDER_NAMES[] = {"Робота", "РОБОТА", "Дім", "дім", "Ідеї", "робота"};

static bool pick_note(brs_store_t *s, uint64_t *seed, brs_id_t *out, bool trash) {
	struct idlist_t l				 = {0};
	const struct brs_note_filter_t f = {.trash = trash};
	if (brs_store_notes(s, &f, collect_note, &l) < 0 || l.n == 0)
		return false;
	*out = l.id[test_rand(seed) % l.n];
	return true;
}

static int collect_folder(void *arg, const struct brs_folder_info_t *f) {
	struct idlist_t *l = arg;
	if (l->n < 256)
		l->id[l->n++] = f->id;
	return 0;
}

static void pick_folder(brs_store_t *s, uint64_t *seed, brs_id_t *out) {
	struct idlist_t l = {0};
	brs_store_folders(s, collect_folder, &l);
	*out = l.id[test_rand(seed) % l.n];
}

static bool ok_err(int rc) { return rc >= 0 || rc == BRS_ERR_NOTFOUND || rc == BRS_ERR_CONFLICT || rc == BRS_ERR_STATE; }

// the saved snapshots for later joins/imports
struct snap_t {
	brs_buf_t data;
	brs_vv_t covers;
};
static struct snap_t snaps[64];
static size_t n_snaps;

static int take_snapshot(struct net_t *net, size_t j, struct snap_t *out) {
	// the engine writes a snapshot only once its own ops it covers are in segments
	BRS_TRY(publish(net, j));
	out->data	= (brs_buf_t)BRS_BUF_INIT;
	out->covers = (brs_vv_t)BRS_VV_INIT;
	return brs_store_snapshot_export(net->peers[j].s, &out->data, &out->covers);
}

static int copy_file(const char *from, const char *to) {
	FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
	int rc = in && out ? BRS_OK : BRS_ERR_IO;
	char buf[65536];
	size_t n;
	while (rc >= 0 && (n = fread(buf, 1, sizeof buf, in)) > 0)
		if (fwrite(buf, 1, n, out) != n)
			rc = BRS_ERR_IO;
	if (in && ferror(in))
		rc = BRS_ERR_IO;
	if (out && fclose(out) != 0)
		rc = BRS_ERR_IO;
	if (in)
		fclose(in);
	return rc;
}

static int open_doc(struct peer_t *p, uint64_t *seed) {
	if (p->doc)
		return BRS_OK;
	brs_id_t id;
	if (!pick_note(p->s, seed, &id, test_rand(seed) % 5 == 0))
		return BRS_DONE;
	BRS_TRY(brs_doc_open(p->s, &id, &p->doc));
	snprintf(p->ui.text, sizeof p->ui.text, "%s", brs_doc_text(p->doc, NULL));
	brs_doc_set_listener(p->doc, ui_apply, &p->ui);
	LOG("    open doc %s\n", hx(&id));
	return BRS_OK;
}

static int random_action(struct net_t *net, size_t i, uint64_t *seed) {
	struct peer_t *p = &net->peers[i];
	brs_store_t *s	 = p->s;
	brs_id_t id, f, g;
	char text[64];
	p->now += test_rand(seed) % 3000;
	const unsigned what = (unsigned)(test_rand(seed) % 30);
	switch (what) {
	case 0:
	case 1: {
		pick_folder(s, seed, &f);
		snprintf(text, sizeof text, "%s %s", WORDS[test_rand(seed) % BRS_ARRAY_SIZE(WORDS)],
				WORDS[test_rand(seed) % BRS_ARRAY_SIZE(WORDS)]);
		int rc = brs_store_note_create(s, &f, text, strlen(text), &id);
		LOG("p%zu create note %s in %s [%s] -> %d\n", i, rc >= 0 ? hx(&id) : "-", hx(&f), text, rc);
		return rc;
	}
	case 2:
	case 3:
	case 4:
	case 5:
	case 6: {
		int rc = open_doc(p, seed);
		if (rc == BRS_DONE)
			return BRS_OK;
		BRS_TRY(rc);
		const size_t len = brs_doc_length(p->doc);
		const size_t pos = len ? test_rand(seed) % (len + 1) : 0;
		const size_t del = len > pos && test_rand(seed) % 3 == 0 ? test_rand(seed) % MIN(len - pos, 5) : 0;
		const char *w	 = test_rand(seed) % 4 ? WORDS[test_rand(seed) % BRS_ARRAY_SIZE(WORDS)] : "";
		brs_id_t nid;
		brs_doc_note(p->doc, &nid);
		rc = brs_doc_edit(p->doc, pos, del, w, strlen(w));
		LOG("p%zu edit %s pos %zu del %zu ins [%s] -> %d\n", i, hx(&nid), pos, del, w, rc);
		if (rc == BRS_ERR_STATE)
			return BRS_OK;
		BRS_TRY(rc);
		const struct brs_text_change_t c = {pos, del, w, strlen(w)};
		if (rc != BRS_DONE)
			ui_apply(&p->ui, &c);
		if (test_rand(seed) % 4 == 0)
			brs_doc_undo_boundary(p->doc);
		return BRS_OK;
	}
	case 7:
		if (p->doc) {
			const bool u = test_rand(seed) % 2;
			int rc		 = u ? brs_doc_undo(p->doc, NULL) : brs_doc_redo(p->doc, NULL);
			LOG("p%zu %s -> %d\n", i, u ? "undo" : "redo", rc);
			return rc == BRS_ERR_STATE ? BRS_OK : rc;
		}
		return BRS_OK;
	case 8:
		if (p->doc) {
			const struct brs_md_task_t *tasks;
			size_t n;
			BRS_TRY(brs_doc_tasks(p->doc, &tasks, &n));
			if (!n)
				return BRS_OK;
			const size_t pos = tasks[test_rand(seed) % n].pos;
			int rc			 = brs_doc_toggle_task(p->doc, pos);
			LOG("p%zu toggle task at %zu -> %d\n", i, pos, rc);
			return rc == BRS_ERR_STATE ? BRS_OK : rc;
		}
		return BRS_OK;
	case 9:
		LOG("p%zu close doc\n", i);
		doc_close(p);
		return BRS_OK;
	case 10: {
		if (!pick_note(s, seed, &id, false))
			return BRS_OK;
		pick_folder(s, seed, &f);
		int rc = brs_store_note_move(s, &id, &f);
		LOG("p%zu move %s to %s -> %d\n", i, hx(&id), hx(&f), rc);
		return rc;
	}
	case 11: {
		if (!pick_note(s, seed, &id, test_rand(seed) % 4 == 0))
			return BRS_OK;
		const bool pin = test_rand(seed) % 2;
		int rc		   = brs_store_note_pin(s, &id, pin);
		LOG("p%zu pin %s %d -> %d\n", i, hx(&id), pin, rc);
		return rc;
	}
	case 12: {
		if (!pick_note(s, seed, &id, false))
			return BRS_OK;
		int rc = brs_store_note_trash(s, &id);
		LOG("p%zu trash %s -> %d\n", i, hx(&id), rc);
		return rc;
	}
	case 13: {
		if (!pick_note(s, seed, &id, true))
			return BRS_OK;
		int rc = brs_store_note_restore(s, &id);
		LOG("p%zu restore %s -> %d\n", i, hx(&id), rc);
		return rc;
	}
	case 14: {
		if (!pick_note(s, seed, &id, test_rand(seed) % 3 != 0) || test_rand(seed) % 2)
			return BRS_OK;
		int rc = brs_store_note_purge(s, &id);
		LOG("p%zu purge %s -> %d\n", i, hx(&id), rc);
		return rc;
	}
	case 15:
	case 16: {
		const char *name = FOLDER_NAMES[test_rand(seed) % BRS_ARRAY_SIZE(FOLDER_NAMES)];
		int rc			 = brs_store_folder_create(s, name, &id);
		LOG("p%zu folder create [%s] %s -> %d\n", i, name, rc >= 0 ? hx(&id) : "-", rc);
		return rc;
	}
	case 17:
	case 18: {
		pick_folder(s, seed, &f);
		if (brs_id_is_zero(&f))
			return BRS_OK;
		const char *name = FOLDER_NAMES[test_rand(seed) % BRS_ARRAY_SIZE(FOLDER_NAMES)];
		int rc			 = brs_store_folder_rename(s, &f, name);
		LOG("p%zu folder rename %s [%s] -> %d\n", i, hx(&f), name, rc);
		return rc;
	}
	case 19: {
		pick_folder(s, seed, &f);
		pick_folder(s, seed, &g);
		if (brs_id_is_zero(&f))
			return BRS_OK;
		const bool end = brs_id_is_zero(&g);
		int rc		   = brs_store_folder_move(s, &f, end ? NULL : &g);
		LOG("p%zu folder move %s before %s -> %d\n", i, hx(&f), end ? "end" : hx(&g), rc);
		return rc;
	}
	case 20: {
		pick_folder(s, seed, &f);
		if (brs_id_is_zero(&f) || test_rand(seed) % 2)
			return BRS_OK;
		int rc = brs_store_folder_delete(s, &f);
		LOG("p%zu folder delete %s -> %d\n", i, hx(&f), rc);
		return rc;
	}
	case 21: {
		// a blob from a small set of contents, linked from the open doc
		static const char *const CONTENT[] = {"one", "two", "three"};
		static const char *const MIME[]	   = {"image/png", "text/plain"};
		const char *c					   = CONTENT[test_rand(seed) % 3];
		char name[16];
		snprintf(name, sizeof name, "n%u", (unsigned)(test_rand(seed) % 5));
		int rc = brs_store_blob_add_mem(s, c, strlen(c), MIME[test_rand(seed) % 2], name, NULL, (uint32_t)(test_rand(seed) % 3), 7, &id);
		LOG("p%zu blob add %s [%s] -> %d\n", i, rc >= 0 ? hx(&id) : "-", name, rc);
		BRS_TRY(rc);
		if (p->doc) {
			char link[80], h[33];
			brs_id_hex(&id, h);
			snprintf(link, sizeof link, "![x](blob:%s)", h);
			const size_t len = brs_doc_length(p->doc);
			rc				 = brs_doc_edit(p->doc, len, 0, link, strlen(link));
			if (rc >= 0) {
				const struct brs_text_change_t ch = {len, 0, link, strlen(link)};
				ui_apply(&p->ui, &ch);
			}
			return rc == BRS_ERR_STATE ? BRS_OK : rc;
		}
		return BRS_OK;
	}
	case 22: {
		// time passes; sometimes over a month
		const uint64_t jump = test_rand(seed) % 4 == 0 ? (uint64_t)(28 + test_rand(seed) % 5) * DAY : test_rand(seed) % DAY;
		p->now += jump;
		size_t purged;
		int rc = brs_store_maintain(s, &purged);
		LOG("p%zu maintain after +%llus: purged %zu -> %d\n", i, (unsigned long long)(jump / 1000), purged, rc);
		return rc;
	}
	case 23: {
		// restart
		doc_close(p);
		brs_store_close(p->s);
		p->s   = NULL;
		int rc = store_open_p(p);
		LOG("p%zu restart -> %d\n", i, rc);
		return rc;
	}
	case 24: {
		// a backup of the closed database
		doc_close(p);
		brs_store_close(p->s);
		p->s = NULL;
		char bak[sizeof p->bak]; // gcc's -Wrestrict cannot tell p->dir and p->bak apart
		snprintf(bak, sizeof bak, "%s/backup.db", p->dir);
		memcpy(p->bak, bak, sizeof bak);
		int rc = copy_file(p->db, p->bak);
		if (rc >= 0)
			p->has_bak = true;
		const int orc = store_open_p(p);
		LOG("p%zu backup -> %d\n", i, rc);
		return rc < 0 ? rc : orc;
	}
	case 25: {
		// the database comes back from the backup; the actions after may write before it syncs.
		// Everything is sent to it again (it lost what came after the backup), its own segments
		// too, from the first (the engine sends them from own_sent + 1)
		if (!p->has_bak || (!p->spare && slots(net) >= MAXP))
			return BRS_OK;
		p->spare = true;
		doc_close(p);
		brs_store_close(p->s);
		p->s = NULL;
		char side[340];
		snprintf(side, sizeof side, "%s-wal", p->db);
		unlink(side);
		snprintf(side, sizeof side, "%s-shm", p->db);
		unlink(side);
		int rc = copy_file(p->bak, p->db);
		if (rc >= 0)
			rc = store_open_p(p);
		for (size_t k = 0; k < net->n_peers; k++)
			net->next[i][k] = 0;
		p->catchup = true;
		LOG("p%zu restored from its backup -> %d\n", i, rc);
		return rc;
	}
	default:
		if (getenv("INJECT") && i == 0)
			sqlite3_exec(brs_store_db(s), "UPDATE notes SET pinned = 1 - pinned WHERE id = (SELECT id FROM notes WHERE purged = 0 LIMIT 1)",
					NULL, NULL, NULL);
		return BRS_OK;
	}
}

static int compare_all(struct net_t *net, uint64_t seed0, const char *when) {
	brs_buf_t a = BRS_BUF_INIT, b = BRS_BUF_INIT;
	int first = -1, bad = 0;
	for (size_t i = 0; i < net->n_peers && !bad; i++) {
		if (!net->peers[i].used)
			continue;
		bool dup = false;
		int rc	 = dump(net->peers[i].s, first < 0 ? &a : &b, &dup);
		if (rc < 0) {
			fprintf(stderr, "seed %#llx %s: dump of p%zu failed %d\n", (unsigned long long)seed0, when, i, rc);
			bad = 1;
			break;
		}
		if (dup) {
			fprintf(stderr, "seed %#llx %s: p%zu shows two live folders with the same name\n%s", (unsigned long long)seed0, when, i,
					(char *)(first < 0 ? a : b).data);
			bad = 1;
		}
		if (first < 0) {
			first = (int)i;
			continue;
		}
		if (strcmp((char *)a.data, (char *)b.data) != 0) {
			fprintf(stderr, "seed %#llx %s: p%d and p%zu differ\n--- p%d\n%s--- p%zu\n%s", (unsigned long long)seed0, when, first, i, first,
					(char *)a.data, i, (char *)b.data);
			bad = 1;
		}
	}
	brs_buf_free(&a);
	brs_buf_free(&b);
	return bad;
}

static int add_peer_from(struct net_t *net, const struct snap_t *sn, uint64_t now, size_t *out) {
	if (slots(net) >= MAXP)
		return BRS_DONE;
	const size_t k = net->n_peers;
	BRS_TRY(peer_open(&net->peers[k], now));
	net->n_peers++;
	if (sn)
		BRS_TRY(brs_store_snapshot_import(net->peers[k].s, sn->data.data, sn->data.len, &sn->covers));
	*out = k;
	return BRS_OK;
}

static int run(uint64_t seed0, int steps) {
	uint64_t seed	  = seed0 ? seed0 : 1;
	struct net_t *net = calloc(1, sizeof *net);
	brs_buf_reset(&trace);
	n_snaps	   = 0;
	int failed = 0;
	enum { N0 = 3 };
	for (size_t i = 0; i < N0; i++) {
		if (peer_open(&net->peers[i], T0 + i * 7919 + (test_rand(&seed) % 2 ? 0 : test_rand(&seed) % 100000)) < 0)
			return 2;
	}
	net->n_peers = N0;
	for (int step = 0; step < steps && !failed; step++) {
		const size_t i = test_rand(&seed) % net->n_peers;
		if (!net->peers[i].used)
			continue;
		const unsigned what = (unsigned)(test_rand(&seed) % 100);
		int rc				= BRS_OK;
		if (what < 55)
			rc = random_action(net, i, &seed);
		else if (what < 68) {
			rc = publish(net, i);
		} else if (what < 88) {
			const size_t from = test_rand(&seed) % net->n_peers;
			rc				  = deliver(net, i, from);
			if (rc > 0)
				LOG("p%zu <- seg of p%zu\n", i, from);
			if (rc > 0)
				rc = BRS_OK;
		} else if (what < 92) {
			// snapshot of j into i (non-empty), current or an older one
			const size_t j = test_rand(&seed) % net->n_peers;
			if (j == i || !net->peers[j].used)
				continue;
			struct snap_t sn;
			if ((rc = take_snapshot(net, j, &sn)) >= 0) {
				const struct snap_t *use = &sn;
				if (n_snaps && test_rand(&seed) % 3 == 0)
					use = &snaps[test_rand(&seed) % n_snaps];
				rc = brs_store_snapshot_import(net->peers[i].s, use->data.data, use->data.len, &use->covers);
				LOG("p%zu import snapshot (%s) of p%zu -> %d\n", i, use == &sn ? "now" : "old", j, rc);
				if (rc == BRS_ERR_CONFLICT)
					rc = rehome(net, i);
				if (n_snaps < 64 && use == &sn)
					snaps[n_snaps++] = sn;
				else {
					brs_buf_free(&sn.data);
					brs_vv_free(&sn.covers);
				}
			}
		} else if (what < 94) {
			// a new device joins from a snapshot (current or old)
			const size_t j = test_rand(&seed) % net->n_peers;
			if (!net->peers[j].used || slots(net) >= MAXP)
				continue;
			struct snap_t sn;
			if ((rc = take_snapshot(net, j, &sn)) >= 0) {
				const struct snap_t *use = &sn;
				if (n_snaps && test_rand(&seed) % 2 == 0)
					use = &snaps[test_rand(&seed) % n_snaps];
				size_t k;
				rc = add_peer_from(net, use, net->peers[j].now + 5000, &k);
				LOG("p%zu joins from snapshot (%s) of p%zu -> %d\n", k, use == &sn ? "now" : "old", j, rc);
				if (n_snaps < 64 && use == &sn)
					snaps[n_snaps++] = sn;
				else {
					brs_buf_free(&sn.data);
					brs_vv_free(&sn.covers);
				}
			}
		} else if (what < 95) {
			char when[64];
			snprintf(when, sizeof when, "checkpoint at step %d", step);
			if ((rc = settle(net)) >= 0)
				failed |= compare_all(net, seed0, when);
			LOG("-- settle at step %d -> %d\n", step, rc);
		}
		if (!ok_err(rc)) {
			fprintf(stderr, "seed %#llx step %d: error %d (%s)\n", (unsigned long long)seed0, step, rc, brs_strerror(rc));
			failed = 1;
		}
		for (size_t k = 0; k < net->n_peers && !failed; k++) {
			struct peer_t *p = &net->peers[k];
			if (p->used && p->doc && strcmp(p->ui.text, brs_doc_text(p->doc, NULL)) != 0) {
				fprintf(stderr, "seed %#llx step %d: p%zu UI text differs:\n ui  [%s]\n doc [%s]\n", (unsigned long long)seed0, step, k,
						p->ui.text, brs_doc_text(p->doc, NULL));
				failed = 1;
			}
		}
	}
	if (!failed) {
		int rc = settle(net);
		if (rc < 0) {
			fprintf(stderr, "seed %#llx: settle %d\n", (unsigned long long)seed0, rc);
			failed = 1;
		} else
			failed |= compare_all(net, seed0, "end");
	}
	if (!failed) {
		// a fresh store from a snapshot of each peer, and an old snapshot plus all the ops
		brs_buf_t a = BRS_BUF_INIT, b = BRS_BUF_INIT;
		dump(net->peers[0].s, &a, NULL);
		for (size_t j = 0; j < net->n_peers && !failed; j++) {
			if (!net->peers[j].used)
				continue;
			struct snap_t sn;
			take_snapshot(net, j, &sn);
			struct peer_t fresh;
			peer_open(&fresh, T0);
			int rc = brs_store_snapshot_import(fresh.s, sn.data.data, sn.data.len, &sn.covers);
			if (rc >= 0)
				rc = dump(fresh.s, &b, NULL);
			if (rc < 0 || strcmp((char *)a.data, (char *)b.data) != 0) {
				fprintf(stderr, "seed %#llx: fresh store from snapshot of p%zu differs (%d)\n--- p0\n%s--- fresh\n%s",
						(unsigned long long)seed0, j, rc, (char *)a.data, (char *)b.data);
				failed = 1;
			}
			// the same snapshot into every peer changes nothing
			for (size_t k = 0; k < net->n_peers && !failed; k++) {
				if (!net->peers[k].used)
					continue;
				rc = brs_store_snapshot_import(net->peers[k].s, sn.data.data, sn.data.len, &sn.covers);
				if (rc >= 0)
					rc = dump(net->peers[k].s, &b, NULL);
				if (rc < 0 || strcmp((char *)a.data, (char *)b.data) != 0) {
					fprintf(stderr, "seed %#llx: p%zu after importing the final snapshot of p%zu differs (%d)\n--- p0\n%s--- p%zu\n%s",
							(unsigned long long)seed0, k, j, rc, (char *)a.data, k, (char *)b.data);
					failed = 1;
				}
			}
			peer_close(&fresh);
			brs_buf_free(&sn.data);
			brs_vv_free(&sn.covers);
		}
		// old snapshots + all ops: new peers join, settle, everything equal
		for (size_t q = 0; q < 2 && n_snaps && !failed && slots(net) < MAXP; q++) {
			size_t k;
			const struct snap_t *use = &snaps[test_rand(&seed) % n_snaps];
			if (add_peer_from(net, use, T0 + 400 * DAY, &k) < 0) {
				failed = 1;
				break;
			}
			LOG("end: p%zu joins from an old snapshot\n", k);
			int rc = settle(net);
			if (rc < 0) {
				fprintf(stderr, "seed %#llx: settle after old join %d\n", (unsigned long long)seed0, rc);
				failed = 1;
			} else
				failed |= compare_all(net, seed0, "after a join from an old snapshot");
		}
		// a fresh store that gets every segment, in a causal order of its own
		if (!failed && slots(net) < MAXP) {
			size_t k;
			add_peer_from(net, NULL, T0 + 500 * DAY, &k);
			int rc = settle(net);
			if (rc < 0) {
				fprintf(stderr, "seed %#llx: settle after fresh join %d\n", (unsigned long long)seed0, rc);
				failed = 1;
			} else
				failed |= compare_all(net, seed0, "after a fresh join (all ops)");
		}
		// restarts change nothing
		if (!failed) {
			for (size_t k = 0; k < net->n_peers; k++)
				if (net->peers[k].used) {
					doc_close(&net->peers[k]);
					brs_store_close(net->peers[k].s);
					net->peers[k].s = NULL;
					if (store_open_p(&net->peers[k]) < 0)
						failed = 1;
				}
			if (!failed)
				failed |= compare_all(net, seed0, "after restarts");
		}
		brs_buf_free(&a);
		brs_buf_free(&b);
	}
	if (failed && !verbose)
		fprintf(stderr, "---- trace of seed %#llx\n%s", (unsigned long long)seed0, trace.data ? (char *)trace.data : "");
	for (size_t i = 0; i < net->n_peers; i++)
		if (net->peers[i].used)
			peer_close(&net->peers[i]);
	net_free(net);
	free(net);
	for (size_t i = 0; i < n_snaps; i++) {
		brs_buf_free(&snaps[i].data);
		brs_vv_free(&snaps[i].covers);
	}
	return failed;
}

int main(int argc, char **argv) {
	const uint64_t from	 = argc > 1 ? strtoull(argv[1], NULL, 0) : 1;
	const uint64_t count = argc > 2 ? strtoull(argv[2], NULL, 0) : 6;
	const int steps		 = argc > 3 ? atoi(argv[3]) : 250;
	verbose				 = argc > 4 ? atoi(argv[4]) : 0;
	int fails			 = 0;
	for (uint64_t sd = from; sd < from + count; sd++) {
		const int f = run(sd * 0x9E3779B97F4A7C15ull, steps);
		if (f) {
			fails++;
			fprintf(stderr, "FAILED seed index %llu (seed %#llx)\n", (unsigned long long)sd,
					(unsigned long long)(sd * 0x9E3779B97F4A7C15ull));
		}
	}
	fprintf(stderr, "%d of %llu runs failed\n", fails, (unsigned long long)count);
	brs_buf_free(&trace);
	return fails != 0;
}
