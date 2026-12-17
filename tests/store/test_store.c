#include <dirent.h>
#include <sqlite3.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "store/op.h"
#include "store/store.h"
#include "test.h"
#include "util/utf8.h"


/* =========================================================
 * helpers
 * ========================================================= */

static const uint8_t KEY[BRS_KEY_BYTES] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26,
		27, 28, 29, 30, 31, 32};

#define T0 1765000000000ull // a wall clock in December 2025
#define DAY_MS (24ull * 3600 * 1000)

// a store with its own fake clock
struct peer_t {
	brs_store_t *s;
	uint64_t now;
	char dir[256];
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

// a store in memory, its blobs in a fresh directory
static int peer_open(struct peer_t *p, const char *db) {
	memset(p, 0, sizeof *p);
	p->now			= T0;
	const char *tmp = getenv("TMPDIR");
	snprintf(p->dir, sizeof p->dir, "%s/brs-store-XXXXXX", tmp && *tmp ? tmp : "/tmp");
	if (!mkdtemp(p->dir))
		return BRS_ERR_IO;
	char blobs[300], path[300];
	snprintf(blobs, sizeof blobs, "%s/blobs", p->dir);
	snprintf(path, sizeof path, "%s/%s", p->dir, db ? db : "");
	const struct brs_store_cfg_t cfg =
			{.path = db ? path : ":memory:", .master_key = KEY, .blob_dir = blobs, .wall_ms = peer_clock, .clock_arg = p};
	return brs_store_open(&cfg, &p->s);
}

static void peer_close(struct peer_t *p) {
	brs_store_close(p->s);
	p->s = NULL;
	if (p->dir[0])
		rm_rf(p->dir);
}

static int text_of(brs_store_t *s, const brs_id_t *id, char *out, size_t cap) {
	brs_buf_t b = BRS_BUF_INIT;
	int rc		= brs_store_note_text(s, id, &b);
	if (rc >= 0)
		snprintf(out, cap, "%.*s", (int)b.len, b.data ? (const char *)b.data : "");
	brs_buf_free(&b);
	return rc;
}

// one note's metadata, copied out of the callback
struct info_t {
	struct brs_note_info_t n;
	char title[256], snippet[256], tags[256];
	brs_id_t blobs[8];
	brs_id_t image; // first_image, zero if NULL
};

static int copy_info(void *arg, const struct brs_note_info_t *n) {
	struct info_t *i = arg;
	i->n			 = *n;
	snprintf(i->title, sizeof i->title, "%s", n->title);
	snprintf(i->snippet, sizeof i->snippet, "%s", n->snippet);
	// tags joined with ','
	i->tags[0]	  = 0;
	const char *t = n->tags;
	for (size_t k = 0; k < n->n_tags; k++, t += strlen(t) + 1) {
		if (k)
			strncat(i->tags, ",", sizeof i->tags - strlen(i->tags) - 1);
		strncat(i->tags, t, sizeof i->tags - strlen(i->tags) - 1);
	}
	for (size_t k = 0; k < n->n_blobs && k < 8; k++)
		i->blobs[k] = n->blobs[k];
	memset(&i->image, 0, sizeof i->image);
	if (n->first_image)
		i->image = *n->first_image;
	return 0;
}

// note ids of a listing, in order
struct list_t {
	brs_id_t id[64];
	size_t n;
};

static int collect_note(void *arg, const struct brs_note_info_t *n) {
	struct list_t *l = arg;
	if (l->n < 64)
		l->id[l->n++] = n->id;
	return 0;
}

static size_t list_notes(brs_store_t *s, const struct brs_note_filter_t *f, struct list_t *l) {
	l->n = 0;
	return brs_store_notes(s, f, collect_note, l) < 0 ? SIZE_MAX : l->n;
}

struct folders_t {
	brs_id_t id[32];
	char name[32][64];
	uint32_t notes[32];
	size_t n;
};

static int collect_folder(void *arg, const struct brs_folder_info_t *f) {
	struct folders_t *l = arg;
	if (l->n < 32) {
		l->id[l->n] = f->id;
		snprintf(l->name[l->n], sizeof l->name[0], "%s", f->name);
		l->notes[l->n++] = f->notes;
	}
	return 0;
}

static size_t list_folders(brs_store_t *s, struct folders_t *l) {
	l->n = 0;
	return brs_store_folders(s, collect_folder, l) < 0 ? SIZE_MAX : l->n;
}

static int edit_doc(brs_store_t *s, const brs_id_t *note, size_t pos, size_t del, const char *ins) {
	brs_doc_t *d;
	int rc = brs_doc_open(s, note, &d);
	if (rc < 0)
		return rc;
	rc = brs_doc_edit(d, pos, del, ins, strlen(ins));
	brs_doc_close(d);
	return rc;
}


/* =========================================================
 * ops between stores: segments, as the sync engine makes them
 * ========================================================= */

struct seg_t {
	uint64_t device;
	struct brs_op_t *ops;
	uint8_t **data;
	size_t n;
	brs_vv_t deps; // what the device had applied before the first op (its own entry included)
};

struct net_t {
	struct peer_t *peers;
	size_t n_peers;
	struct seg_t *segs;
	size_t n_segs, cap_segs;
	uint64_t published[8]; // per peer: own seqs in segments
	size_t next[8][8];	   // per receiver and sender: the next segment index of the sender to apply
};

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

// the new own ops of peer i become a segment
static int publish(struct net_t *net, size_t i) {
	struct peer_t *p   = &net->peers[i];
	struct seg_t g	   = {.device = brs_store_device(p->s)};
	struct collect_t c = {.seg = &g};
	BRS_TRY(brs_store_own_ops(p->s, net->published[i], collect_op, &c));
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

// the k-th segment of a device, or NULL
static struct seg_t *seg_of(struct net_t *net, uint64_t device, size_t k) {
	for (size_t i = 0; i < net->n_segs; i++)
		if (net->segs[i].device == device && k-- == 0)
			return &net->segs[i];
	return NULL;
}

// apply the next segment of sender at receiver if its dependencies are there: 1 if applied
static int deliver(struct net_t *net, size_t to, size_t from) {
	if (to == from)
		return 0;
	struct peer_t *r = &net->peers[to];
	struct seg_t *g	 = seg_of(net, brs_store_device(net->peers[from].s), net->next[to][from]);
	brs_vv_t have	 = BRS_VV_INIT;
	if (!g)
		return 0;
	int rc			 = brs_store_applied(r->s, &have);
	const bool ready = rc >= 0 && brs_vv_covers(&have, &g->deps);
	brs_vv_free(&have);
	if (rc < 0)
		return rc;
	if (!ready)
		return 0;
	BRS_TRY(brs_store_apply(r->s, g->ops, g->n));
	net->next[to][from]++;
	return 1;
}

// everything to everyone
static int settle(struct net_t *net) {
	for (size_t i = 0; i < net->n_peers; i++)
		BRS_TRY(publish(net, i));
	for (bool progress = true; progress;) {
		progress = false;
		for (size_t to = 0; to < net->n_peers; to++)
			for (size_t from = 0; from < net->n_peers; from++) {
				const int rc = deliver(net, to, from);
				BRS_TRY(rc);
				progress |= rc > 0;
			}
		// merges of duplicate folders write ops while applying: publish those too
		for (size_t i = 0; i < net->n_peers; i++) {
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

// the visible state of a store as text: folders, notes with their places and text
static int dump_note(void *arg, const struct brs_note_info_t *n) {
	brs_buf_t *b   = ((void **)arg)[0];
	brs_store_t *s = ((void **)arg)[1];
	char id[33], folder[33];
	brs_id_hex(&n->id, id);
	brs_id_hex(&n->folder, folder);
	brs_buf_printf(b, "note %s folder %s pinned %d trash %d title [%s] snippet [%s] tasks %u/%u\n  dates %llx %llx %llx\n  text [", id,
			folder, n->pinned, n->trashed, n->title, n->snippet, n->tasks_done, n->tasks_total, (unsigned long long)n->created,
			(unsigned long long)n->updated, (unsigned long long)n->changed);
	brs_store_note_text(s, &n->id, b);
	brs_buf_printf(b, "]\n");
	return 0;
}

static int dump_folder(void *arg, const struct brs_folder_info_t *f) {
	char id[33];
	brs_id_hex(&f->id, id);
	return brs_buf_printf(arg, "folder %s [%s] order %lld notes %u\n", id, f->name, (long long)f->order, f->notes) < 0;
}

static int dump_tag(void *arg, const char *tag, uint32_t n) { return brs_buf_printf(arg, "tag %s %u\n", tag, n) < 0; }

static int dump(brs_store_t *s, brs_buf_t *b) {
	brs_buf_reset(b);
	BRS_TRY(brs_store_flush(s));
	BRS_TRY(brs_store_folders(s, dump_folder, b));
	void *args[]				  = {b, s};
	struct brs_note_filter_t live = {0}, trash = {.trash = true};
	BRS_TRY(brs_store_notes(s, &live, dump_note, args));
	BRS_TRY(brs_store_notes(s, &trash, dump_note, args));
	BRS_TRY(brs_store_tags(s, dump_tag, b));
	return brs_buf_cstr(b);
}


/* =========================================================
 * open
 * ========================================================= */

TEST(open_reopen) {
	struct peer_t a, b;
	CHECK_OK(peer_open(&a, "lib.db"));
	CHECK_OK(peer_open(&b, NULL));
	CHECK(brs_store_device(a.s) != 0 && brs_store_device(a.s) != brs_store_device(b.s));
	const uint64_t dev = brs_store_device(a.s);
	brs_id_t note;
	CHECK_OK(brs_store_note_create(a.s, NULL, "привіт", strlen("привіт"), &note));
	brs_vv_t vv = BRS_VV_INIT;
	CHECK_OK(brs_store_applied(a.s, &vv));
	CHECK_EQ_U64(brs_vv_get(&vv, dev), 1 + 6); // the create, then 6 code points
	brs_store_close(a.s);

	char path[300], blobs[300];
	snprintf(path, sizeof path, "%s/lib.db", a.dir);
	snprintf(blobs, sizeof blobs, "%s/blobs", a.dir);
	const struct brs_store_cfg_t cfg = {.path = path, .master_key = KEY, .blob_dir = blobs, .wall_ms = peer_clock, .clock_arg = &a};
	// another key is refused
	uint8_t other[BRS_KEY_BYTES];
	memcpy(other, KEY, sizeof other);
	other[0] ^= 1;
	struct brs_store_cfg_t wrong = cfg;
	wrong.master_key			 = other;
	brs_store_t *w;
	CHECK_EQ_INT(brs_store_open(&wrong, &w), BRS_ERR_CRYPTO);
	CHECK_OK(brs_store_open(&cfg, &a.s));
	CHECK_EQ_U64(brs_store_device(a.s), dev);
	brs_vv_t vv2 = BRS_VV_INIT;
	CHECK_OK(brs_store_applied(a.s, &vv2));
	CHECK(brs_vv_covers(&vv2, &vv) && brs_vv_covers(&vv, &vv2));
	char text[64];
	CHECK_OK(text_of(a.s, &note, text, sizeof text));
	CHECK_EQ_STR(text, "привіт");
	// the clock goes on above the stored ops, even with the wall clock behind
	a.now = T0 - 100000;
	brs_id_t f;
	CHECK_OK(brs_store_folder_create(a.s, "Робота", &f));
	struct info_t i;
	CHECK_OK(brs_store_note_get(a.s, &note, copy_info, &i));
	brs_vv_free(&vv);
	brs_vv_free(&vv2);
	peer_close(&a);
	peer_close(&b);
}


/* =========================================================
 * folders and notes
 * ========================================================= */

TEST(folders_crud) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	brs_id_t work, home, ideas;
	CHECK_OK(brs_store_folder_create(a.s, "Робота", &work));
	CHECK_OK(brs_store_folder_create(a.s, "Дім", &home));
	CHECK_OK(brs_store_folder_create(a.s, "Ідеї", &ideas));
	CHECK_EQ_INT(brs_store_folder_create(a.s, "РОБОТА", NULL), BRS_ERR_CONFLICT);
	CHECK_EQ_INT(brs_store_folder_create(a.s, "  ", NULL), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_store_folder_rename(a.s, &home, "робота"), BRS_ERR_CONFLICT);
	CHECK_OK(brs_store_folder_rename(a.s, &home, "Домашнє"));
	CHECK_OK(brs_store_folder_rename(a.s, &work, "РОБОТА")); // its own name in another case

	struct folders_t l;
	CHECK_EQ_INT(list_folders(a.s, &l), 4);
	CHECK(brs_id_is_zero(&l.id[0]));
	CHECK_EQ_STR(l.name[1], "РОБОТА");
	CHECK_EQ_STR(l.name[2], "Домашнє");
	CHECK_EQ_STR(l.name[3], "Ідеї");

	// reorder: ideas first, then work to the end, then home before ideas
	CHECK_OK(brs_store_folder_move(a.s, &ideas, &work));
	CHECK_EQ_INT(list_folders(a.s, &l), 4);
	CHECK(brs_id_eq(&l.id[1], &ideas) && brs_id_eq(&l.id[2], &work) && brs_id_eq(&l.id[3], &home));
	CHECK_OK(brs_store_folder_move(a.s, &work, NULL));
	CHECK_EQ_INT(list_folders(a.s, &l), 4);
	CHECK(brs_id_eq(&l.id[1], &ideas) && brs_id_eq(&l.id[2], &home) && brs_id_eq(&l.id[3], &work));
	// many moves into the same gap: renumbering keeps the order right
	for (int k = 0; k < 40; k++) {
		const brs_id_t *moved = k % 2 ? &home : &work;
		CHECK_OK(brs_store_folder_move(a.s, moved, &ideas));
		CHECK_EQ_INT(list_folders(a.s, &l), 4);
		size_t at_moved = 0, at_ideas = 0;
		for (size_t j = 0; j < l.n; j++) {
			at_moved = brs_id_eq(&l.id[j], moved) ? j : at_moved;
			at_ideas = brs_id_eq(&l.id[j], &ideas) ? j : at_ideas;
		}
		CHECK_EQ_INT(at_moved + 1, at_ideas);
	}

	// delete: the notes go to the trash
	brs_id_t n1, n2, n3;
	CHECK_OK(brs_store_note_create(a.s, &work, "one", 3, &n1));
	CHECK_OK(brs_store_note_create(a.s, &work, "two", 3, &n2));
	CHECK_OK(brs_store_note_create(a.s, &ideas, "three", 5, &n3));
	CHECK_EQ_INT(list_folders(a.s, &l), 4);
	for (size_t k = 0; k < l.n; k++)
		if (brs_id_eq(&l.id[k], &work))
			CHECK_EQ_INT(l.notes[k], 2);
	CHECK_OK(brs_store_folder_delete(a.s, &work));
	CHECK_EQ_INT(brs_store_folder_delete(a.s, &work), BRS_ERR_NOTFOUND);
	CHECK_EQ_INT(brs_store_folder_rename(a.s, &work, "x"), BRS_ERR_NOTFOUND);
	CHECK_EQ_INT(list_folders(a.s, &l), 3);
	struct list_t notes;
	const struct brs_note_filter_t trash = {.trash = true};
	CHECK_EQ_INT(list_notes(a.s, &trash, &notes), 2);
	// a deleted folder's name is free again
	CHECK_OK(brs_store_folder_create(a.s, "Робота", NULL));
	// restoring a note of a deleted folder puts it into the default one
	CHECK_OK(brs_store_note_restore(a.s, &n1));
	struct info_t i;
	CHECK_OK(brs_store_note_get(a.s, &n1, copy_info, &i));
	CHECK(!i.n.trashed && brs_id_is_zero(&i.n.folder));
	CHECK_EQ_INT(brs_store_note_restore(a.s, &n1), BRS_DONE);
	CHECK_EQ_INT(brs_store_note_move(a.s, &n1, &work), BRS_ERR_NOTFOUND);
	peer_close(&a);
}

TEST(notes_crud) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	brs_id_t f, n1, n2, n3;
	CHECK_OK(brs_store_folder_create(a.s, "Списки", &f));
	const char *t1 = "# Покупки\n\n- [x] хліб\n- [ ] молоко #їжа\n";
	CHECK_OK(brs_store_note_create(a.s, &f, t1, strlen(t1), &n1));
	a.now += 1000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "Друга нотатка\nз текстом", strlen("Друга нотатка\nз текстом"), &n2));
	a.now += 1000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "", 0, &n3));

	struct info_t i;
	CHECK_OK(brs_store_note_get(a.s, &n1, copy_info, &i));
	CHECK_EQ_STR(i.title, "Покупки");
	CHECK_EQ_INT(i.n.tasks_total, 2);
	CHECK_EQ_INT(i.n.tasks_done, 1);
	CHECK_EQ_STR(i.tags, "їжа");
	CHECK(brs_id_eq(&i.n.folder, &f));
	CHECK(!i.n.pinned && !i.n.trashed);
	CHECK(i.n.created && i.n.updated >= i.n.created);
	CHECK(strstr(i.snippet, "хліб") != NULL);
	CHECK(strstr(i.snippet, "Покупки") == NULL);
	CHECK_OK(brs_store_note_get(a.s, &n2, copy_info, &i));
	CHECK_EQ_STR(i.title, "Друга нотатка");
	CHECK_EQ_STR(i.snippet, "з текстом");
	CHECK_OK(brs_store_note_get(a.s, &n3, copy_info, &i));
	CHECK_EQ_STR(i.title, "");

	// all notes, newest first; pinned first when asked
	struct list_t l;
	CHECK_EQ_INT(list_notes(a.s, NULL, &l), 3);
	CHECK(brs_id_eq(&l.id[0], &n3) && brs_id_eq(&l.id[2], &n1));
	a.now += 1000;
	CHECK_OK(brs_store_note_pin(a.s, &n2, true));
	a.now += 1000;
	CHECK_OK(edit_doc(a.s, &n1, 0, 0, "!")); // n1 is the newest now
	const struct brs_note_filter_t pinned = {.pinned_first = true};
	CHECK_EQ_INT(list_notes(a.s, &pinned, &l), 3);
	CHECK(brs_id_eq(&l.id[0], &n2) && brs_id_eq(&l.id[1], &n1) && brs_id_eq(&l.id[2], &n3));
	const struct brs_note_filter_t in_f = {.by_folder = true, .folder = f};
	CHECK_EQ_INT(list_notes(a.s, &in_f, &l), 1);
	const struct brs_note_filter_t in_default = {.by_folder = true};
	CHECK_EQ_INT(list_notes(a.s, &in_default, &l), 2);
	const struct brs_note_filter_t paged = {.limit = 1, .offset = 1};
	CHECK_EQ_INT(list_notes(a.s, &paged, &l), 1);
	size_t count;
	CHECK_OK(brs_store_note_count(a.s, NULL, &count));
	CHECK_EQ_INT(count, 3);

	// move, trash, restore, purge
	CHECK_OK(brs_store_note_move(a.s, &n2, &f));
	CHECK_EQ_INT(list_notes(a.s, &in_f, &l), 2);
	CHECK_OK(brs_store_note_trash(a.s, &n3));
	const struct brs_note_filter_t trash = {.trash = true};
	CHECK_EQ_INT(list_notes(a.s, &trash, &l), 1);
	CHECK_OK(brs_store_note_get(a.s, &n3, copy_info, &i));
	CHECK(i.n.trashed && i.n.trashed_ms == a.now);
	CHECK_OK(brs_store_note_restore(a.s, &n3));
	CHECK_EQ_INT(list_notes(a.s, &trash, &l), 0);
	CHECK_OK(brs_store_note_purge(a.s, &n3));
	CHECK_EQ_INT(brs_store_note_get(a.s, &n3, copy_info, &i), BRS_ERR_NOTFOUND);
	CHECK_EQ_INT(brs_store_note_pin(a.s, &n3, true), BRS_ERR_NOTFOUND);
	brs_doc_t *d;
	CHECK_EQ_INT(brs_doc_open(a.s, &n3, &d), BRS_ERR_NOTFOUND);
	CHECK_EQ_INT(list_notes(a.s, NULL, &l), 2);
	brs_id_t nowhere;
	brs_id_new(&nowhere);
	CHECK_EQ_INT(brs_store_note_create(a.s, &nowhere, "x", 1, NULL), BRS_ERR_NOTFOUND);
	CHECK_EQ_INT(brs_store_note_create(a.s, NULL, "\xff", 1, NULL), BRS_ERR_INVALID);
	peer_close(&a);
}

struct events_t {
	int note, gone, folder, tags, blob;
};

static void on_event(void *arg, const struct brs_store_event_t *ev) {
	struct events_t *e = arg;
	switch (ev->obj) {
	case BRS_OBJ_NOTE:
		e->note++;
		break;
	case BRS_OBJ_NOTE_GONE:
		e->gone++;
		break;
	case BRS_OBJ_FOLDER:
		e->folder++;
		break;
	case BRS_OBJ_TAGS:
		e->tags++;
		break;
	case BRS_OBJ_BLOB:
		e->blob++;
		break;
	}
}

TEST(events) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	struct events_t e = {0};
	brs_store_set_listener(a.s, on_event, &e);
	brs_id_t f, n;
	CHECK_OK(brs_store_folder_create(a.s, "Папка", &f));
	CHECK_EQ_INT(e.folder, 1);
	CHECK_OK(brs_store_note_create(a.s, &f, "a #тег", strlen("a #тег"), &n));
	CHECK_EQ_INT(e.note, 1);
	CHECK_EQ_INT(e.tags, 1);
	CHECK_OK(edit_doc(a.s, &n, 0, 0, "b"));
	CHECK_EQ_INT(e.note, 2);
	CHECK_EQ_INT(e.tags, 1); // the tags did not change
	CHECK_OK(brs_store_note_trash(a.s, &n));
	CHECK_EQ_INT(e.tags, 2); // the tag's count did
	CHECK_OK(brs_store_note_purge(a.s, &n));
	CHECK_EQ_INT(e.gone, 1);
	peer_close(&a);
}

static int collect_tag(void *arg, const char *tag, uint32_t n) {
	char *out = arg;
	char one[64];
	snprintf(one, sizeof one, "%s%s:%u", *out ? "," : "", tag, n);
	strncat(out, one, 255 - strlen(out));
	return 0;
}

TEST(tags_folding) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	brs_id_t n1, n2, n3;
	CHECK_OK(brs_store_note_create(a.s, NULL, "перша #Робота #дім", strlen("перша #Робота #дім"), &n1));
	a.now += 10;
	CHECK_OK(brs_store_note_create(a.s, NULL, "друга #РОБОТА #робота", strlen("друга #РОБОТА #робота"), &n2));
	a.now += 10;
	// NFD: и + U+0306 is й
	CHECK_OK(brs_store_note_create(a.s, NULL, "третя #Ми\xcc\x86", strlen("третя #Ми\xcc\x86"), &n3));
	char tags[256] = "";
	CHECK_OK(brs_store_tags(a.s, collect_tag, tags));
	CHECK_EQ_STR(tags, "дім:1,Ми\xcc\x86:1,Робота:2"); // as written: NFD stays NFD
	struct info_t i;
	CHECK_OK(brs_store_note_get(a.s, &n2, copy_info, &i));
	CHECK_EQ_STR(i.tags, "РОБОТА"); // one per folded tag, as written first in the note
	struct list_t l;
	const struct brs_note_filter_t by_tag = {.tag = "#рОбОтА"};
	CHECK_EQ_INT(list_notes(a.s, &by_tag, &l), 2);
	const struct brs_note_filter_t by_nfc = {.tag = "мй"};
	CHECK_EQ_INT(list_notes(a.s, &by_nfc, &l), 1);
	// the oldest note's spelling goes when that note is trashed
	CHECK_OK(brs_store_note_trash(a.s, &n1));
	tags[0] = 0;
	CHECK_OK(brs_store_tags(a.s, collect_tag, tags));
	CHECK_EQ_STR(tags, "Ми\xcc\x86:1,РОБОТА:1");
	peer_close(&a);
}

struct hits_t {
	brs_id_t id[16];
	size_t n;
	char snippet[256];
};

static int collect_hit(void *arg, const struct brs_search_hit_t *h) {
	struct hits_t *x = arg;
	if (x->n == 0)
		snprintf(x->snippet, sizeof x->snippet, "%s", h->snippet ? h->snippet : "");
	if (x->n < 16)
		x->id[x->n++] = h->note;
	return 0;
}

TEST(search_hits) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	brs_id_t n1, n2, n3;
	CHECK_OK(brs_store_note_create(a.s, NULL, "Рецепт\nм'ята і лимон", strlen("Рецепт\nм'ята і лимон"), &n1));
	CHECK_OK(brs_store_note_create(a.s, NULL, "Словник\nслова й речення", strlen("Словник\nслова й речення"), &n2));
	CHECK_OK(brs_store_note_create(a.s, NULL, "Інше\nм’ята в саду", strlen("Інше\nм’ята в саду"), &n3));
	struct hits_t h = {0};
	CHECK_OK(brs_store_search(a.s, "слов", strlen("слов"), 0, false, collect_hit, &h));
	CHECK_EQ_INT(h.n, 1);
	CHECK(brs_id_eq(&h.id[0], &n2));
	h.n = 0;
	CHECK_OK(brs_store_search(a.s, "мʼята", strlen("мʼята"), 0, false, collect_hit, &h));
	CHECK_EQ_INT(h.n, 2);
	// the trash is searched only when asked
	CHECK_OK(brs_store_note_trash(a.s, &n3));
	h.n = 0;
	CHECK_OK(brs_store_search(a.s, "м'ята", strlen("м'ята"), 0, false, collect_hit, &h));
	CHECK_EQ_INT(h.n, 1);
	h.n = 0;
	CHECK_OK(brs_store_search(a.s, "м'ята", strlen("м'ята"), 0, true, collect_hit, &h));
	CHECK_EQ_INT(h.n, 2);
	h.n = 0;
	CHECK_OK(brs_store_search(a.s, "м'ята", strlen("м'ята"), 1, true, collect_hit, &h));
	CHECK_EQ_INT(h.n, 1);
	// an edit in an open document is found once flushed by the search itself
	brs_doc_t *d;
	CHECK_OK(brs_store_note_purge(a.s, &n3));
	CHECK_OK(brs_doc_open(a.s, &n1, &d));
	CHECK_OK(brs_doc_edit(d, brs_doc_length(d), 0, " та імбир", strlen(" та імбир")));
	h.n = 0;
	CHECK_OK(brs_store_search(a.s, "імб", strlen("імб"), 0, false, collect_hit, &h));
	CHECK_EQ_INT(h.n, 1);
	brs_doc_close(d);
	h.n = 0;
	CHECK_OK(brs_store_search(a.s, "", 0, 0, false, collect_hit, &h));
	CHECK_EQ_INT(h.n, 0);
	peer_close(&a);
}


/* =========================================================
 * documents
 * ========================================================= */

// what a UI does with the deltas: its own copy of the text
struct ui_t {
	char text[4096];
	int calls;
};

static void ui_apply(void *arg, const struct brs_text_change_t *c) {
	struct ui_t *u		 = arg;
	const size_t len	 = strlen(u->text);
	const size_t at		 = brs_utf8_offset(u->text, len, c->pos);
	const size_t del_end = brs_utf8_offset(u->text, len, c->pos + c->del);
	char rest[4096];
	snprintf(rest, sizeof rest, "%s", u->text + del_end);
	snprintf(u->text + at, sizeof u->text - at, "%.*s%s", (int)c->ins_len, c->ins, rest);
	u->calls++;
}

// type text one code point at a time at pos, as a keyboard does (and the UI's copy with it)
static int type_ui(brs_doc_t *d, struct ui_t *ui, size_t pos, const char *text) {
	for (const char *p = text; *p;) {
		uint32_t cp;
		const size_t n = brs_utf8_decode((const uint8_t *)p, strlen(p), &cp);
		BRS_TRY(brs_doc_edit(d, pos, 0, p, n));
		if (ui) {
			const struct brs_text_change_t c = {pos, 0, p, n};
			const int calls					 = ui->calls;
			ui_apply(ui, &c);
			ui->calls = calls;
		}
		pos++;
		p += n;
	}
	return BRS_OK;
}

static int type(brs_doc_t *d, size_t pos, const char *text) { return type_ui(d, NULL, pos, text); }

TEST(doc_edit_undo_redo) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	brs_id_t n;
	CHECK_OK(brs_store_note_create(a.s, NULL, "", 0, &n));
	brs_doc_t *d;
	CHECK_OK(brs_doc_open(a.s, &n, &d));
	struct ui_t ui = {0};
	brs_doc_set_listener(d, ui_apply, &ui);
	CHECK(!brs_doc_can_undo(d));

	CHECK_OK(type(d, 0, "Привіт"));
	a.now += 2000; // a pause ends the group
	CHECK_OK(type(d, 6, " світе"));
	brs_doc_undo_boundary(d);
	CHECK_OK(brs_doc_edit(d, 0, 6, "Добрий день", strlen("Добрий день")));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "Добрий день світе");
	snprintf(ui.text, sizeof ui.text, "%s", brs_doc_text(d, NULL));
	CHECK_EQ_INT(brs_doc_edit(d, 100, 0, "x", 1), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_doc_edit(d, 0, 0, "", 0), BRS_DONE);

	size_t cursor;
	CHECK_OK(brs_doc_undo(d, &cursor));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "Привіт світе");
	CHECK_EQ_STR(ui.text, "Привіт світе");
	CHECK_OK(brs_doc_undo(d, &cursor));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "Привіт");
	CHECK_EQ_INT(cursor, 6);
	CHECK_OK(brs_doc_undo(d, &cursor));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "");
	CHECK_EQ_INT(brs_doc_undo(d, &cursor), BRS_DONE);
	CHECK_OK(brs_doc_redo(d, &cursor));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "Привіт");
	CHECK_OK(brs_doc_redo(d, &cursor));
	CHECK_OK(brs_doc_redo(d, &cursor));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "Добрий день світе");
	CHECK_EQ_STR(ui.text, "Добрий день світе");
	CHECK_EQ_INT(brs_doc_redo(d, &cursor), BRS_DONE);

	// typing and backspacing in one group: undo gives back the start
	a.now += 2000;
	CHECK_OK(type(d, 17, "!!!"));
	CHECK_OK(brs_doc_edit(d, 19, 1, "", 0));
	CHECK_OK(brs_doc_edit(d, 16, 2, "", 0)); // an older char and one own of this group
	CHECK_EQ_STR(brs_doc_text(d, NULL), "Добрий день світ!");
	CHECK_OK(brs_doc_undo(d, NULL));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "Добрий день світе");
	CHECK_OK(brs_doc_redo(d, NULL));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "Добрий день світ!");
	CHECK_OK(brs_doc_undo(d, NULL));

	// a deletion of own text, then undo of both: the text put back goes too
	a.now += 2000;
	CHECK_OK(type(d, 0, "abc "));
	a.now += 2000;
	CHECK_OK(brs_doc_edit(d, 1, 1, "", 0));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "ac Добрий день світе");
	CHECK_OK(brs_doc_undo(d, NULL));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "abc Добрий день світе");
	CHECK_OK(brs_doc_undo(d, NULL));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "Добрий день світе");
	CHECK_OK(brs_doc_redo(d, NULL));
	CHECK_OK(brs_doc_redo(d, NULL));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "ac Добрий день світе");
	CHECK_OK(brs_doc_undo(d, NULL));
	CHECK_OK(brs_doc_undo(d, NULL));
	CHECK_EQ_STR(brs_doc_text(d, NULL), "Добрий день світе");
	brs_doc_close(d);

	// what the document wrote is in the store
	char text[128];
	CHECK_OK(text_of(a.s, &n, text, sizeof text));
	CHECK_EQ_STR(text, "Добрий день світе");
	CHECK_OK(brs_doc_open(a.s, &n, &d));
	brs_doc_t *d2;
	CHECK_EQ_INT(brs_doc_open(a.s, &n, &d2), BRS_ERR_BUSY);
	CHECK_EQ_STR(brs_doc_text(d, NULL), "Добрий день світе");
	CHECK(!brs_doc_can_undo(d)); // the history lives with the open document
	brs_doc_close(d);
	peer_close(&a);
}

TEST(doc_remote_and_undo) {
	struct peer_t peers[2];
	CHECK_OK(peer_open(&peers[0], NULL));
	CHECK_OK(peer_open(&peers[1], NULL));
	struct net_t net = {.peers = peers, .n_peers = 2};
	brs_store_t *a = peers[0].s, *b = peers[1].s;
	brs_id_t n;
	CHECK_OK(brs_store_note_create(a, NULL, "спільний текст", strlen("спільний текст"), &n));
	CHECK_OK(settle(&net));

	brs_doc_t *da, *db;
	CHECK_OK(brs_doc_open(a, &n, &da));
	CHECK_OK(brs_doc_open(b, &n, &db));
	struct ui_t ua = {0}, ub = {0};
	snprintf(ua.text, sizeof ua.text, "%s", brs_doc_text(da, NULL));
	snprintf(ub.text, sizeof ub.text, "%s", brs_doc_text(db, NULL));
	brs_doc_set_listener(da, ui_apply, &ua);
	brs_doc_set_listener(db, ui_apply, &ub);
	struct brs_text_anchor_t caret;
	CHECK_OK(brs_doc_anchor(da, 8, 1, &caret)); // before " текст"

	// a types in the middle, b at the start and the end
	CHECK_OK(type_ui(da, &ua, 8, " мій"));
	CHECK_OK(type_ui(db, &ub, 0, ">> "));
	CHECK_OK(type_ui(db, &ub, brs_doc_length(db), " <<"));
	CHECK_OK(settle(&net));
	CHECK_EQ_STR(brs_doc_text(da, NULL), ">> спільний мій текст <<");
	CHECK_EQ_STR(brs_doc_text(db, NULL), ">> спільний мій текст <<");
	CHECK_EQ_STR(ua.text, ">> спільний мій текст <<");
	CHECK_EQ_STR(ub.text, ">> спільний мій текст <<");
	size_t pos;
	CHECK_OK(brs_doc_anchor_pos(da, &caret, &pos));
	CHECK_EQ_INT(pos, 15); // the anchor moved with the text: before " текст"

	// a undoes its typing: b's text stays
	CHECK_OK(brs_doc_undo(da, NULL));
	CHECK_EQ_STR(brs_doc_text(da, NULL), ">> спільний текст <<");
	CHECK_EQ_STR(ua.text, ">> спільний текст <<");
	CHECK_OK(settle(&net));
	CHECK_EQ_STR(brs_doc_text(db, NULL), ">> спільний текст <<");
	CHECK_EQ_STR(ub.text, ">> спільний текст <<");
	// b types into the place, a redoes: both texts are there
	CHECK_OK(type_ui(db, &ub, 11, " наш"));
	CHECK_OK(settle(&net));
	CHECK_OK(brs_doc_redo(da, NULL));
	CHECK_OK(settle(&net));
	CHECK_EQ_STR(brs_doc_text(da, NULL), brs_doc_text(db, NULL));
	CHECK(strstr(brs_doc_text(da, NULL), "мій") && strstr(brs_doc_text(da, NULL), "наш"));
	CHECK_EQ_STR(ua.text, brs_doc_text(da, NULL));
	CHECK_EQ_STR(ub.text, brs_doc_text(db, NULL));

	// b deletes a's word; a's undo of it has nothing to take: the next group goes
	brs_doc_close(da);
	brs_doc_close(db);
	CHECK_OK(brs_store_note_purge(a, &n));
	CHECK_OK(brs_doc_open(b, &n, &db));
	CHECK_OK(settle(&net));
	CHECK_EQ_INT(brs_doc_edit(db, 0, 0, "x", 1), BRS_ERR_STATE);
	brs_doc_close(db);
	net_free(&net);
	peer_close(&peers[0]);
	peer_close(&peers[1]);
}

TEST(doc_tasks_spans) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	brs_id_t n;
	const char *text = "# Справи\n- [ ] перша\n- [x] друга\n";
	CHECK_OK(brs_store_note_create(a.s, NULL, text, strlen(text), &n));
	brs_doc_t *d;
	CHECK_OK(brs_doc_open(a.s, &n, &d));
	struct ui_t ui;
	snprintf(ui.text, sizeof ui.text, "%s", text);
	brs_doc_set_listener(d, ui_apply, &ui);
	const struct brs_md_task_t *tasks;
	size_t n_tasks;
	CHECK_OK(brs_doc_tasks(d, &tasks, &n_tasks));
	CHECK_EQ_INT(n_tasks, 2);
	CHECK(!tasks[0].checked && tasks[1].checked);
	const uint32_t first = tasks[0].pos;
	CHECK_OK(brs_doc_toggle_task(d, first - 1)); // on the '['
	CHECK_EQ_STR(brs_doc_text(d, NULL), "# Справи\n- [x] перша\n- [x] друга\n");
	CHECK_EQ_STR(ui.text, brs_doc_text(d, NULL));
	CHECK_EQ_INT(brs_doc_toggle_task(d, 0), BRS_ERR_NOTFOUND);
	CHECK_OK(brs_doc_tasks(d, &tasks, &n_tasks));
	CHECK(tasks[0].checked);
	CHECK_OK(brs_doc_toggle_task(d, tasks[1].pos));
	CHECK_EQ_STR(ui.text, "# Справи\n- [x] перша\n- [ ] друга\n");
	CHECK_OK(brs_doc_undo(d, NULL));
	CHECK_EQ_STR(ui.text, "# Справи\n- [x] перша\n- [x] друга\n");
	const struct brs_md_span_t *spans;
	size_t n_spans;
	CHECK_OK(brs_doc_spans(d, &spans, &n_spans));
	bool heading = false;
	for (size_t i = 0; i < n_spans; i++)
		heading |= spans[i].kind == BRS_MD_HEADING && spans[i].start == 0;
	CHECK(heading);
	CHECK_OK(brs_doc_flush(d));
	struct info_t i;
	CHECK_OK(brs_store_note_get(a.s, &n, copy_info, &i));
	CHECK_EQ_INT(i.n.tasks_done, 2);
	brs_doc_close(d);
	peer_close(&a);
}

// a long note: what an edit costs, and the derived data catch up when flushed
TEST(doc_long_note) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	brs_buf_t text = BRS_BUF_INIT;
	CHECK_OK(brs_buf_printf(&text, "# Довга\n\n"));
	while (text.len < 100 * 1024)
		CHECK_OK(brs_buf_printf(&text, "- [ ] пункт %zu з **жирним** і `кодом` #тег%zu\n", text.len, text.len % 7));
	brs_id_t n;
	CHECK_OK(brs_store_note_create(a.s, NULL, (const char *)text.data, text.len, &n));
	brs_doc_t *d;
	CHECK_OK(brs_doc_open(a.s, &n, &d));
	const uint64_t t0 = brs_wall_ms();
	const int edits	  = 200;
	for (int k = 0; k < edits; k++) {
		a.now += 50; // typing: the derived data wait
		CHECK_OK(brs_doc_edit(d, 9 + (size_t)k, 0, "ж", strlen("ж")));
	}
	const uint64_t t1 = brs_wall_ms();
	fprintf(stderr, "  100 KB note: %.2f ms per edit\n", (double)(t1 - t0) / edits);
	struct info_t i;
	CHECK_OK(brs_store_flush(a.s));
	CHECK_OK(brs_store_note_get(a.s, &n, copy_info, &i));
	CHECK(strncmp(i.snippet, "жжж", strlen("жжж")) == 0);
	brs_doc_close(d);
	brs_buf_free(&text);
	peer_close(&a);
}


/* =========================================================
 * sync between stores
 * ========================================================= */

TEST(lww_conflicts) {
	struct peer_t peers[2];
	CHECK_OK(peer_open(&peers[0], NULL));
	CHECK_OK(peer_open(&peers[1], NULL));
	struct net_t net = {.peers = peers, .n_peers = 2};
	brs_store_t *a = peers[0].s, *b = peers[1].s;
	brs_id_t n, fa;
	CHECK_OK(brs_store_note_create(a, NULL, "x", 1, &n));
	CHECK_OK(brs_store_folder_create(a, "A", &fa));
	CHECK_OK(settle(&net));

	// concurrent: a pins at t+1, b unpins... at t+2 (later wins), b moves at t+1, a moves at t+3
	peers[0].now = peers[1].now = T0 + 10000;
	CHECK_OK(brs_store_note_pin(a, &n, true));
	CHECK_OK(brs_store_note_move(b, &n, &fa));
	peers[1].now += 1;
	CHECK_OK(brs_store_note_pin(b, &n, false));
	peers[0].now += 3;
	CHECK_OK(brs_store_note_move(a, &n, NULL));
	CHECK_OK(settle(&net));
	struct info_t ia, ib;
	CHECK_OK(brs_store_note_get(a, &n, copy_info, &ia));
	CHECK_OK(brs_store_note_get(b, &n, copy_info, &ib));
	CHECK(!ia.n.pinned && !ib.n.pinned);
	CHECK(brs_id_is_zero(&ia.n.folder) && brs_id_is_zero(&ib.n.folder));
	CHECK_EQ_U64(ia.n.updated, ib.n.updated);

	// a clock far behind still wins over what it has seen (the HLC)
	peers[0].now = T0;
	CHECK_OK(brs_store_note_pin(a, &n, true));
	CHECK_OK(settle(&net));
	CHECK_OK(brs_store_note_get(b, &n, copy_info, &ib));
	CHECK(ib.n.pinned);

	// a folder deleted on a while b moves a note into it: the note shows in the trash
	brs_id_t n2;
	CHECK_OK(brs_store_note_create(b, NULL, "y", 1, &n2));
	CHECK_OK(settle(&net));
	CHECK_OK(brs_store_folder_delete(a, &fa));
	CHECK_OK(brs_store_note_move(b, &n2, &fa));
	CHECK_OK(settle(&net));
	CHECK_OK(brs_store_note_get(a, &n2, copy_info, &ia));
	CHECK_OK(brs_store_note_get(b, &n2, copy_info, &ib));
	CHECK(ia.n.trashed && ib.n.trashed);
	CHECK(ia.n.trashed_ms > 0);
	// a restore made after the state a purge saw wins over it, in either order of arrival
	CHECK_OK(brs_store_note_purge(a, &n2));
	peers[1].now += 100000;
	CHECK_OK(brs_store_note_restore(b, &n2));
	CHECK_OK(settle(&net));
	CHECK_OK(brs_store_note_get(a, &n2, copy_info, &ia));
	CHECK_OK(brs_store_note_get(b, &n2, copy_info, &ib));
	CHECK(!ia.n.trashed && !ib.n.trashed);
	CHECK_EQ_STR(ia.title, "y");
	// a purge of what both have seen holds
	CHECK_OK(brs_store_note_purge(b, &n2));
	CHECK_OK(settle(&net));
	CHECK_EQ_INT(brs_store_note_get(a, &n2, copy_info, &ia), BRS_ERR_NOTFOUND);
	CHECK_EQ_INT(brs_store_note_get(b, &n2, copy_info, &ib), BRS_ERR_NOTFOUND);

	// ops out of order are refused, again-delivered ops skipped
	struct seg_t *last = &net.segs[net.n_segs - 1];
	CHECK_OK(brs_store_apply(a, last->ops, last->n));
	brs_vv_t va = BRS_VV_INIT, vb = BRS_VV_INIT;
	CHECK_OK(brs_store_applied(a, &va));
	CHECK_OK(brs_store_applied(b, &vb));
	CHECK(brs_vv_covers(&va, &vb) && brs_vv_covers(&vb, &va));
	struct brs_op_t gap = last->ops[0];
	gap.seq += 1000;
	CHECK_EQ_INT(brs_store_apply(a, &gap, 1), BRS_ERR_MISSING);
	gap.seq = brs_vv_get(&va, gap.device) + 1;
	gap.len = 3;
	CHECK(brs_store_apply(a, &gap, 1) < 0);
	brs_vv_free(&va);
	brs_vv_free(&vb);
	net_free(&net);
	peer_close(&peers[0]);
	peer_close(&peers[1]);
}

TEST(duplicate_folders_merge) {
	struct peer_t peers[3];
	for (int i = 0; i < 3; i++)
		CHECK_OK(peer_open(&peers[i], NULL));
	struct net_t net = {.peers = peers, .n_peers = 3};
	brs_id_t f[3], n[3];
	const char *names[] = {"Робота", "РОБОТА", "робота"};
	for (int i = 0; i < 3; i++) {
		CHECK_OK(brs_store_folder_create(peers[i].s, names[i], &f[i]));
		CHECK_OK(brs_store_note_create(peers[i].s, &f[i], "x", 1, &n[i]));
	}
	CHECK_OK(settle(&net));
	brs_id_t least = f[0];
	for (int i = 1; i < 3; i++)
		if (brs_id_cmp(&f[i], &least) < 0)
			least = f[i];
	for (int i = 0; i < 3; i++) {
		struct folders_t l;
		CHECK_EQ_INT(list_folders(peers[i].s, &l), 2);
		CHECK(brs_id_eq(&l.id[1], &least));
		CHECK_EQ_INT(l.notes[1], 3);
		// a note moved into a merged folder shows in the survivor
		struct info_t info;
		CHECK_OK(brs_store_note_get(peers[i].s, &n[i], copy_info, &info));
		CHECK(brs_id_eq(&info.n.folder, &least));
	}
	net_free(&net);
	for (int i = 0; i < 3; i++)
		peer_close(&peers[i]);
}

static const char *const WORDS[]		= {"кіт", "пес", " ", "\n", "#тег ", "#ТЕГ ", "- [ ] ", "мʼята", "a", "😀", "**", "#"};
static const char *const FOLDER_NAMES[] = {"Робота", "РОБОТА", "Дім", "дім", "Ідеї"};

struct rnd_peer_t {
	brs_doc_t *doc; // one open document, kept across deliveries
	struct ui_t ui;
};

static size_t pick_note(brs_store_t *s, uint64_t *seed, brs_id_t *out, bool trash) {
	struct list_t l;
	const struct brs_note_filter_t f = {.trash = trash};
	if (list_notes(s, &f, &l) == 0 || l.n == SIZE_MAX)
		return 0;
	*out = l.id[test_rand(seed) % l.n];
	return 1;
}

static void pick_folder(brs_store_t *s, uint64_t *seed, brs_id_t *out) {
	struct folders_t l;
	list_folders(s, &l);
	*out = l.id[test_rand(seed) % l.n];
}

// one random action of a peer; errors that the action may meet are fine
static int random_action(struct peer_t *p, struct rnd_peer_t *r, uint64_t *seed) {
	brs_store_t *s = p->s;
	brs_id_t id, f;
	char text[64];
	p->now += test_rand(seed) % 3000;
	switch (test_rand(seed) % 17) {
	case 0:
	case 1: {
		pick_folder(s, seed, &f);
		snprintf(text, sizeof text, "%s %s", WORDS[test_rand(seed) % BRS_ARRAY_SIZE(WORDS)],
				WORDS[test_rand(seed) % BRS_ARRAY_SIZE(WORDS)]);
		return brs_store_note_create(s, &f, text, strlen(text), NULL);
	}
	case 2:
	case 3:
	case 4:
	case 5: {
		if (!r->doc) {
			if (!pick_note(s, seed, &id, false))
				return BRS_OK;
			BRS_TRY(brs_doc_open(s, &id, &r->doc));
			snprintf(r->ui.text, sizeof r->ui.text, "%s", brs_doc_text(r->doc, NULL));
			brs_doc_set_listener(r->doc, ui_apply, &r->ui);
		}
		const size_t len = brs_doc_length(r->doc);
		const size_t pos = len ? test_rand(seed) % (len + 1) : 0;
		const size_t del = len > pos && test_rand(seed) % 3 == 0 ? test_rand(seed) % MIN(len - pos, 5) : 0;
		const char *w	 = test_rand(seed) % 4 ? WORDS[test_rand(seed) % BRS_ARRAY_SIZE(WORDS)] : "";
		int rc			 = brs_doc_edit(r->doc, pos, del, w, strlen(w));
		if (rc == BRS_ERR_STATE)
			return BRS_OK; // purged meanwhile
		BRS_TRY(rc);
		// the UI makes the same edit
		const struct brs_text_change_t c = {pos, del, w, strlen(w)};
		ui_apply(&r->ui, &c);
		if (test_rand(seed) % 4 == 0)
			brs_doc_undo_boundary(r->doc);
		return BRS_OK;
	}
	case 6:
		if (r->doc) {
			const int rc = test_rand(seed) % 2 ? brs_doc_undo(r->doc, NULL) : brs_doc_redo(r->doc, NULL);
			return rc == BRS_ERR_STATE ? BRS_OK : rc;
		}
		return BRS_OK;
	case 7:
		if (r->doc) {
			brs_doc_close(r->doc);
			r->doc = NULL;
		}
		return BRS_OK;
	case 8:
		if (!pick_note(s, seed, &id, false))
			return BRS_OK;
		pick_folder(s, seed, &f);
		return brs_store_note_move(s, &id, &f);
	case 9:
		return pick_note(s, seed, &id, false) ? brs_store_note_pin(s, &id, test_rand(seed) % 2) : BRS_OK;
	case 10:
		return pick_note(s, seed, &id, false) ? brs_store_note_trash(s, &id) : BRS_OK;
	case 11:
		return pick_note(s, seed, &id, true) ? brs_store_note_restore(s, &id) : BRS_OK;
	case 12: {
		if (!pick_note(s, seed, &id, true) || test_rand(seed) % 3)
			return BRS_OK;
		const int rc = brs_store_note_purge(s, &id);
		return rc;
	}
	case 13: {
		const int rc = brs_store_folder_create(s, FOLDER_NAMES[test_rand(seed) % BRS_ARRAY_SIZE(FOLDER_NAMES)], NULL);
		return rc == BRS_ERR_CONFLICT ? BRS_OK : rc;
	}
	case 14: {
		pick_folder(s, seed, &f);
		if (brs_id_is_zero(&f))
			return BRS_OK;
		const int rc = brs_store_folder_rename(s, &f, FOLDER_NAMES[test_rand(seed) % BRS_ARRAY_SIZE(FOLDER_NAMES)]);
		return rc == BRS_ERR_CONFLICT ? BRS_OK : rc;
	}
	case 15: {
		// an import's dates, a year or so back
		if (!pick_note(s, seed, &id, test_rand(seed) % 4 == 0))
			return BRS_OK;
		const uint64_t created = T0 - DAY_MS * (1 + test_rand(seed) % 400);
		return brs_store_note_set_dates(s, &id, created, created + test_rand(seed) % (30 * DAY_MS));
	}
	default: {
		pick_folder(s, seed, &f);
		if (brs_id_is_zero(&f) || test_rand(seed) % 4)
			return BRS_OK;
		return brs_store_folder_delete(s, &f);
	}
	}
}

TEST(random_convergence) {
	const uint64_t seed0 = test_seed(0x5eed5eed1234ull);
	uint64_t seed		 = seed0;
	enum { N = 3 };
	struct peer_t peers[N];
	struct rnd_peer_t rp[N];
	memset(rp, 0, sizeof rp);
	for (int i = 0; i < N; i++) {
		CHECK_OK(peer_open(&peers[i], NULL));
		peers[i].now = T0 + (uint64_t)i * 7919; // clocks that disagree
	}
	struct net_t net = {.peers = peers, .n_peers = N};
	brs_buf_t da = BRS_BUF_INIT, db = BRS_BUF_INIT;
	int failed = 0;
	for (int round = 0; round < 400 && !failed; round++) {
		const size_t i = test_rand(&seed) % N;
		const int what = (int)(test_rand(&seed) % 10);
		int rc;
		if (what < 6)
			rc = random_action(&peers[i], &rp[i], &seed);
		else if (what < 8)
			rc = publish(&net, i);
		else {
			rc = deliver(&net, i, test_rand(&seed) % N);
			if (rc > 0)
				rc = BRS_OK;
		}
		if (rc < 0 && rc != BRS_ERR_NOTFOUND) {
			fprintf(stderr, "  seed %#llx round %d: error %d (%s)\n", (unsigned long long)seed0, round, rc, brs_strerror(rc));
			failed = 1;
		}
		// the UI copy of an open document follows every change
		if (rp[i].doc && strcmp(rp[i].ui.text, brs_doc_text(rp[i].doc, NULL)) != 0) {
			fprintf(stderr, "  seed %#llx round %d: UI text differs\n", (unsigned long long)seed0, round);
			failed = 1;
		}
	}
	CHECK(!failed);
	CHECK_OK(settle(&net));
	CHECK_OK(dump(peers[0].s, &da));
	for (int i = 1; i < N; i++) {
		CHECK_OK(dump(peers[i].s, &db));
		if (strcmp((char *)da.data, (char *)db.data) != 0) {
			fprintf(stderr, "  seed %#llx: peer 0 and %d differ\n--- 0\n%s--- %d\n%s", (unsigned long long)seed0, i, (char *)da.data, i,
					(char *)db.data);
			CHECK(0);
		}
	}
	for (int i = 0; i < N; i++) {
		if (rp[i].doc) {
			CHECK_EQ_STR(rp[i].ui.text, brs_doc_text(rp[i].doc, NULL));
			brs_doc_close(rp[i].doc);
		}
	}

	// a snapshot of peer 0 into a fresh store gives the same state
	struct peer_t fresh;
	CHECK_OK(peer_open(&fresh, NULL));
	brs_buf_t snap	= BRS_BUF_INIT;
	brs_vv_t covers = BRS_VV_INIT;
	CHECK_OK(brs_store_snapshot_export(peers[0].s, &snap, &covers));
	CHECK_OK(brs_store_snapshot_import(fresh.s, snap.data, snap.len, &covers));
	CHECK_OK(dump(fresh.s, &db));
	if (strcmp((char *)da.data, (char *)db.data) != 0) {
		fprintf(stderr, "  seed %#llx: snapshot differs\n--- 0\n%s--- fresh\n%s", (unsigned long long)seed0, (char *)da.data,
				(char *)db.data);
		CHECK(0);
	}
	// and importing it again, or into a peer that has it all, changes nothing
	CHECK_OK(brs_store_snapshot_import(fresh.s, snap.data, snap.len, &covers));
	CHECK_OK(brs_store_snapshot_import(peers[1].s, snap.data, snap.len, &covers));
	CHECK_OK(dump(fresh.s, &db));
	CHECK_EQ_STR((char *)db.data, (char *)da.data);
	CHECK_OK(dump(peers[1].s, &db));
	CHECK_EQ_STR((char *)db.data, (char *)da.data);
	// the fresh store goes on from there with ops
	brs_vv_t have = BRS_VV_INIT;
	CHECK_OK(brs_store_applied(fresh.s, &have));
	CHECK(brs_vv_covers(&have, &covers));
	brs_vv_free(&have);
	brs_vv_free(&covers);
	brs_buf_free(&snap);
	peer_close(&fresh);

	brs_buf_free(&da);
	brs_buf_free(&db);
	net_free(&net);
	for (int i = 0; i < N; i++)
		peer_close(&peers[i]);
}

TEST(snapshot_merge) {
	struct peer_t a, b;
	CHECK_OK(peer_open(&a, NULL));
	CHECK_OK(peer_open(&b, NULL));
	brs_id_t f, n1, n2;
	CHECK_OK(brs_store_folder_create(a.s, "Спільна", &f));
	CHECK_OK(brs_store_note_create(a.s, &f, "з a", strlen("з a"), &n1));
	CHECK_OK(brs_store_note_create(b.s, NULL, "з b", strlen("з b"), &n2));
	brs_buf_t sa = BRS_BUF_INIT, sb = BRS_BUF_INIT, da = BRS_BUF_INIT, db = BRS_BUF_INIT;
	brs_vv_t ca = BRS_VV_INIT, cb = BRS_VV_INIT;
	CHECK_OK(brs_store_snapshot_export(a.s, &sa, &ca));
	CHECK_OK(brs_store_snapshot_export(b.s, &sb, &cb));
	CHECK_OK(brs_store_snapshot_import(a.s, sb.data, sb.len, &cb));
	CHECK_OK(brs_store_snapshot_import(b.s, sa.data, sa.len, &ca));
	CHECK_OK(dump(a.s, &da));
	CHECK_OK(dump(b.s, &db));
	CHECK_EQ_STR((char *)da.data, (char *)db.data);
	// ops covered by the snapshot are skipped, later ones apply
	CHECK_OK(edit_doc(a.s, &n1, 0, 0, "ще "));
	struct net_t net = {
			.peers	 = (struct peer_t[]){a, b},
			.n_peers = 2
	};
	CHECK_OK(settle(&net));
	char text[64];
	CHECK_OK(text_of(b.s, &n1, text, sizeof text));
	CHECK_EQ_STR(text, "ще з a");
	// a damaged snapshot changes nothing
	sa.data[sa.len / 2] ^= 0xff;
	sa.len -= 3;
	CHECK(brs_store_snapshot_import(b.s, sa.data, sa.len, &ca) < 0);
	CHECK_OK(dump(b.s, &db));
	CHECK_OK(dump(a.s, &da));
	CHECK_EQ_STR((char *)da.data, (char *)db.data);
	net_free(&net);
	brs_vv_free(&ca);
	brs_vv_free(&cb);
	brs_buf_free(&sa);
	brs_buf_free(&sb);
	brs_buf_free(&da);
	brs_buf_free(&db);
	peer_close(&a);
	peer_close(&b);
}


/* =========================================================
 * blobs and the trash
 * ========================================================= */

static int write_file(const char *path, const void *data, size_t len) {
	FILE *f = fopen(path, "wb");
	if (!f)
		return BRS_ERR_IO;
	const bool ok = fwrite(data, 1, len, f) == len;
	return fclose(f) == 0 && ok ? BRS_OK : BRS_ERR_IO;
}

static int read_file(const char *path, brs_buf_t *out) {
	FILE *f = fopen(path, "rb");
	if (!f)
		return BRS_ERR_IO;
	char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0)
		brs_buf_append(out, buf, n);
	fclose(f);
	return BRS_OK;
}

static void collect_id(void *arg, const brs_id_t *id) {
	struct list_t *l = arg;
	if (l->n < 64)
		l->id[l->n++] = *id;
}

static int copy_blob(void *arg, const struct brs_blob_info_t *b) {
	*(struct brs_blob_info_t *)arg		  = *b;
	((struct brs_blob_info_t *)arg)->mime = NULL;
	((struct brs_blob_info_t *)arg)->name = NULL;
	return 0;
}

TEST(blobs) {
	struct peer_t peers[2];
	CHECK_OK(peer_open(&peers[0], NULL));
	CHECK_OK(peer_open(&peers[1], NULL));
	struct net_t net = {.peers = peers, .n_peers = 2};
	brs_store_t *a = peers[0].s, *b = peers[1].s;
	char src[300];
	snprintf(src, sizeof src, "%s/photo.jpg", peers[0].dir);
	uint8_t data[150000];
	for (size_t i = 0; i < sizeof data; i++)
		data[i] = (uint8_t)(i * 7 + i / 300);
	CHECK_OK(write_file(src, data, sizeof data));

	brs_id_t thumb, id, again;
	CHECK_OK(brs_store_blob_add_mem(a, "thumb", 5, "image/jpeg", "thumb.jpg", NULL, 16, 12, &thumb));
	CHECK_OK(brs_store_blob_add(a, src, "image/jpeg", "Фото.jpg", &thumb, 4032, 3024, &id));
	CHECK_EQ_INT(brs_store_blob_add(a, src, "image/jpeg", "copy.jpg", NULL, 0, 0, &again), BRS_DONE);
	CHECK(brs_id_eq(&id, &again));
	struct brs_blob_info_t info;
	CHECK_OK(brs_store_blob_get(a, &id, copy_blob, &info));
	CHECK(info.size == sizeof data && info.width == 4032 && info.local && !info.uploaded && brs_id_eq(&info.thumb, &thumb));
	brs_buf_t path = BRS_BUF_INIT, got = BRS_BUF_INIT;
	CHECK_OK(brs_store_blob_open(a, &id, &path));
	CHECK(strstr((char *)path.data, ".jpg") != NULL);
	CHECK_OK(read_file((char *)path.data, &got));
	CHECK(got.len == sizeof data && memcmp(got.data, data, sizeof data) == 0);

	struct list_t up = {0};
	CHECK_OK(brs_store_blobs_to_upload(a, collect_id, &up));
	CHECK_EQ_INT(up.n, 2);

	// a note links it; b gets the ops and wants the blob and its thumbnail
	char hex[33], text[128];
	brs_id_hex(&id, hex);
	snprintf(text, sizeof text, "Фото\n![Фото](blob:%s)\n", hex);
	brs_id_t n;
	CHECK_OK(brs_store_note_create(a, NULL, text, strlen(text), &n));
	struct info_t ni;
	CHECK_OK(brs_store_note_get(a, &n, copy_info, &ni));
	CHECK_EQ_INT(ni.n.n_blobs, 1);
	CHECK(brs_id_eq(&ni.blobs[0], &id));
	struct list_t want = {0};
	CHECK_OK(brs_store_blobs_wanted(a, collect_id, &want));
	CHECK_EQ_INT(want.n, 0);
	CHECK_OK(settle(&net));
	CHECK_OK(brs_store_blobs_wanted(b, collect_id, &want));
	CHECK_EQ_INT(want.n, 2);
	brs_buf_reset(&path);
	CHECK_EQ_INT(brs_store_blob_open(b, &id, &path), BRS_ERR_MISSING);

	// the "transfer": a's encrypted file, through the host functions
	struct brs_sync_host_t ha, hb;
	brs_store_host(a, &ha);
	brs_store_host(b, &hb);
	for (size_t k = 0; k < up.n; k++) {
		brs_buf_t from = BRS_BUF_INIT, tmp = BRS_BUF_INIT, bytes = BRS_BUF_INIT;
		CHECK_OK(ha.blob_path(ha.ctx, &up.id[k], &from));
		CHECK_OK(read_file((char *)from.data, &bytes));
		CHECK_OK(ha.blob_uploaded(ha.ctx, &up.id[k]));
		CHECK_OK(hb.temp_path(hb.ctx, &tmp));
		CHECK_OK(write_file((char *)tmp.data, bytes.data, bytes.len));
		CHECK_OK(hb.blob_downloaded(hb.ctx, &up.id[k], (char *)tmp.data));
		brs_buf_free(&from);
		brs_buf_free(&tmp);
		brs_buf_free(&bytes);
	}
	struct list_t none = {0};
	CHECK_OK(brs_store_blobs_to_upload(a, collect_id, &none));
	CHECK_EQ_INT(none.n, 0);
	CHECK_OK(brs_store_blobs_wanted(b, collect_id, &none));
	CHECK_EQ_INT(none.n, 0);
	brs_buf_reset(&path);
	brs_buf_reset(&got);
	CHECK_OK(brs_store_blob_open(b, &id, &path));
	CHECK_OK(read_file((char *)path.data, &got));
	CHECK(got.len == sizeof data && memcmp(got.data, data, sizeof data) == 0);

	// a file that is not the blob is refused
	brs_buf_t tmp = BRS_BUF_INIT;
	CHECK_OK(hb.temp_path(hb.ctx, &tmp));
	CHECK_OK(write_file((char *)tmp.data, data, 1000));
	CHECK(hb.blob_downloaded(hb.ctx, &thumb, (char *)tmp.data) < 0);
	CHECK_OK(brs_store_blob_cache_clear(b));
	brs_buf_free(&tmp);
	brs_buf_free(&path);
	brs_buf_free(&got);
	net_free(&net);
	peer_close(&peers[0]);
	peer_close(&peers[1]);
}

TEST(purge_after_30_days) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	brs_id_t f, n1, n2, n3;
	CHECK_OK(brs_store_folder_create(a.s, "Стара", &f));
	CHECK_OK(brs_store_note_create(a.s, NULL, "сміття", strlen("сміття"), &n1));
	CHECK_OK(brs_store_note_create(a.s, &f, "у папці", strlen("у папці"), &n2));
	CHECK_OK(brs_store_note_create(a.s, NULL, "лишається", strlen("лишається"), &n3));
	CHECK_OK(brs_store_note_trash(a.s, &n1));
	a.now += 10ull * 24 * 3600 * 1000;
	CHECK_OK(brs_store_folder_delete(a.s, &f));
	size_t purged;
	a.now += 19ull * 24 * 3600 * 1000;
	CHECK_OK(brs_store_maintain(a.s, &purged));
	CHECK_EQ_INT(purged, 0);
	a.now += 2ull * 24 * 3600 * 1000; // 31 days after the first trashing
	CHECK_OK(brs_store_maintain(a.s, &purged));
	CHECK_EQ_INT(purged, 1);
	struct info_t i;
	CHECK_EQ_INT(brs_store_note_get(a.s, &n1, copy_info, &i), BRS_ERR_NOTFOUND);
	CHECK_OK(brs_store_note_get(a.s, &n2, copy_info, &i));
	a.now += (BRS_STORE_TRASH_DAYS - 20) * 24ull * 3600 * 1000;
	CHECK_OK(brs_store_maintain(a.s, &purged));
	CHECK_EQ_INT(purged, 1);
	CHECK_EQ_INT(brs_store_note_get(a.s, &n2, copy_info, &i), BRS_ERR_NOTFOUND);
	CHECK_OK(brs_store_note_get(a.s, &n3, copy_info, &i));
	struct hits_t h = {0};
	CHECK_OK(brs_store_search(a.s, "сміття", strlen("сміття"), 0, true, collect_hit, &h));
	CHECK_EQ_INT(h.n, 0);
	peer_close(&a);
}


/* =========================================================
 * listeners that write, folder counts, list order, images, the cache
 * ========================================================= */

struct rec_t {
	brs_store_t *s;
	brs_id_t del; // the folder to delete from the listener, once
	bool armed;
	int rc;
	struct brs_store_event_t ev[64];
	size_t n;
};

static void on_rec(void *arg, const struct brs_store_event_t *ev) {
	struct rec_t *r = arg;
	if (r->n < 64)
		r->ev[r->n++] = *ev;
	if (r->armed) {
		r->armed = false;
		r->rc	 = brs_store_folder_delete(r->s, &r->del);
	}
}

static size_t rec_count(const struct rec_t *r, enum brs_store_obj_t obj, const brs_id_t *id) {
	size_t n = 0;
	for (size_t i = 0; i < r->n; i++)
		n += r->ev[i].obj == obj && (!id || brs_id_eq(&r->ev[i].id, id));
	return n;
}

TEST(listener_writes) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	brs_id_t fa, fb, na[3], nb[2];
	CHECK_OK(brs_store_folder_create(a.s, "A", &fa));
	CHECK_OK(brs_store_folder_create(a.s, "B", &fb));
	for (int i = 0; i < 3; i++)
		CHECK_OK(brs_store_note_create(a.s, &fa, "a", 1, &na[i]));
	CHECK_OK(brs_store_note_create(a.s, &fb, "b1 #x", strlen("b1 #x"), &nb[0]));
	CHECK_OK(brs_store_note_create(a.s, &fb, "b2 #y", strlen("b2 #y"), &nb[1]));
	struct rec_t r = {.s = a.s, .del = fb, .armed = true};
	brs_store_set_listener(a.s, on_rec, &r);
	// the listener deletes B at the first event of A's deletion: every event comes once
	CHECK_OK(brs_store_folder_delete(a.s, &fa));
	CHECK_OK(r.rc);
	CHECK_EQ_INT(r.n, 8);
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, &fa), 1);
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, &fb), 1);
	for (int i = 0; i < 3; i++)
		CHECK_EQ_INT(rec_count(&r, BRS_OBJ_NOTE, &na[i]), 1);
	for (int i = 0; i < 2; i++)
		CHECK_EQ_INT(rec_count(&r, BRS_OBJ_NOTE, &nb[i]), 1);
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_TAGS, NULL), 1);
	size_t n;
	CHECK_OK(brs_store_note_count(a.s, &(struct brs_note_filter_t){.trash = true}, &n));
	CHECK_EQ_INT(n, 5);
	// and once more, the store still works
	r.n = 0;
	CHECK_OK(brs_store_note_restore(a.s, &nb[0]));
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_NOTE, &nb[0]), 1);
	peer_close(&a);
}

TEST(folder_count_events) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	const brs_id_t zero = {0};
	brs_id_t f, g, n, m;
	CHECK_OK(brs_store_folder_create(a.s, "Ф", &f));
	CHECK_OK(brs_store_folder_create(a.s, "Г", &g));
	struct rec_t r = {0};
	brs_store_set_listener(a.s, on_rec, &r);
	CHECK_OK(brs_store_note_create(a.s, &f, "x", 1, &n));
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, &f), 1);
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, NULL), 1); // not the default folder
	r.n = 0;
	CHECK_OK(brs_store_note_move(a.s, &n, &g));
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, &f), 1);
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, &g), 1);
	r.n = 0;
	CHECK_OK(brs_store_note_pin(a.s, &n, true));
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, NULL), 0);
	r.n = 0;
	CHECK_OK(edit_doc(a.s, &n, 1, 0, "y"));
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, NULL), 0);
	r.n = 0;
	CHECK_OK(brs_store_note_trash(a.s, &n));
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, &g), 1);
	r.n = 0;
	CHECK_OK(brs_store_note_restore(a.s, &n));
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, &g), 1);
	r.n = 0;
	CHECK_OK(brs_store_note_purge(a.s, &n)); // from a folder, not the trash
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, &g), 1);
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_NOTE_GONE, &n), 1);
	r.n = 0;
	CHECK_OK(brs_store_note_create(a.s, NULL, "z", 1, &m));
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, &zero), 1);
	CHECK_OK(brs_store_note_trash(a.s, &m));
	r.n = 0;
	CHECK_OK(brs_store_note_purge(a.s, &m)); // from the trash: no folder count changes
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_FOLDER, NULL), 0);
	peer_close(&a);
}

TEST(updated_is_content) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	brs_id_t f, n1, n2;
	CHECK_OK(brs_store_folder_create(a.s, "Ф", &f));
	CHECK_OK(brs_store_note_create(a.s, NULL, "перша", strlen("перша"), &n1));
	a.now += 60000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "друга", strlen("друга"), &n2));
	struct info_t i;
	CHECK_OK(brs_store_note_get(a.s, &n1, copy_info, &i));
	// created by NOTE_CREATE, its text by the NOTE_TEXT after it (the next hlc)
	const brs_hlc_t updated = i.n.updated;
	CHECK(brs_hlc_ms(updated) == T0 && updated > i.n.created);
	CHECK_EQ_U64(i.n.changed, updated);
	// moving and pinning change the note, not its content: it stays below the second
	a.now += 60000;
	CHECK_OK(brs_store_note_pin(a.s, &n1, true));
	CHECK_OK(brs_store_note_move(a.s, &n1, &f));
	CHECK_OK(brs_store_note_get(a.s, &n1, copy_info, &i));
	CHECK_EQ_U64(i.n.updated, updated);
	CHECK(brs_hlc_ms(i.n.changed) == T0 + 120000);
	struct list_t l;
	CHECK_EQ_INT(list_notes(a.s, NULL, &l), 2);
	CHECK(brs_id_eq(&l.id[0], &n2));
	// an edit does bring it up
	a.now += 60000;
	CHECK_OK(edit_doc(a.s, &n1, 0, 0, "!"));
	CHECK_OK(brs_store_note_get(a.s, &n1, copy_info, &i));
	CHECK(brs_hlc_ms(i.n.updated) == T0 + 180000);
	CHECK_EQ_INT(list_notes(a.s, NULL, &l), 2);
	CHECK(brs_id_eq(&l.id[0], &n1));
	// a snapshot carries both
	struct peer_t b;
	CHECK_OK(peer_open(&b, NULL));
	brs_buf_t snap	= BRS_BUF_INIT;
	brs_vv_t covers = BRS_VV_INIT;
	CHECK_OK(brs_store_snapshot_export(a.s, &snap, &covers));
	CHECK_OK(brs_store_snapshot_import(b.s, snap.data, snap.len, &covers));
	struct info_t j;
	CHECK_OK(brs_store_note_get(b.s, &n2, copy_info, &j));
	CHECK_OK(brs_store_note_get(a.s, &n2, copy_info, &i));
	CHECK_EQ_U64(j.n.updated, i.n.updated);
	CHECK_EQ_U64(j.n.changed, i.n.changed);
	brs_buf_free(&snap);
	brs_vv_free(&covers);
	peer_close(&b);
	peer_close(&a);
}

TEST(snapshot_version_1) {
	// a snapshot of the first format (no changed): one note in the default folder
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	const brs_id_t id =
						   {
								   {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}
	  },
				   zero = {0};
	const brs_hlc_t at	= (T0 - 5000) << 16;
	brs_buf_t b			= BRS_BUF_INIT;
	CHECK_OK(brs_buf_put_u8(&b, 1));
	CHECK_OK(brs_buf_put_varint(&b, 0)); // folders
	CHECK_OK(brs_buf_put_varint(&b, 1)); // notes
	CHECK_OK(brs_buf_append(&b, id.b, sizeof id.b));
	CHECK_OK(brs_buf_put_u64le(&b, at));
	CHECK_OK(brs_buf_put_u64le(&b, at + 7));
	CHECK_OK(brs_buf_append(&b, zero.b, sizeof zero.b));
	for (int k = 0; k < 4; k++) {
		if (k)
			CHECK_OK(brs_buf_put_varint(&b, 0));
		CHECK_OK(brs_buf_put_u64le(&b, at));
		CHECK_OK(brs_buf_put_u64le(&b, 99));
	}
	CHECK_OK(brs_buf_put_varint(&b, 0)); // text
	CHECK_OK(brs_buf_put_varint(&b, 0)); // blobs
	CHECK_OK(brs_store_snapshot_import(a.s, b.data, b.len, NULL));
	struct info_t i;
	CHECK_OK(brs_store_note_get(a.s, &id, copy_info, &i));
	CHECK_EQ_U64(i.n.updated, at + 7);
	CHECK_EQ_U64(i.n.changed, at + 7);
	struct list_t l;
	CHECK_EQ_INT(list_notes(a.s, NULL, &l), 1);
	b.data[0] = 4;
	CHECK_EQ_INT(brs_store_snapshot_import(a.s, b.data, b.len, NULL), BRS_ERR_VERSION);
	brs_buf_free(&b);
	peer_close(&a);
}

TEST(sort_orders) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	// created in this order; alphabetically: apple, гора, Ґанок, іграшка, їжак, мак, м'ята,
	// Яблуко, then the untitled one
	static const char *const texts[] = {"Яблуко", "м'ята", "їжак\nтекст", "", "Ґанок", "apple", "іграшка", "мак", "гора"};
	static const int alpha[]		 = {5, 8, 4, 6, 2, 7, 1, 0, 3};
	const size_t n					 = BRS_ARRAY_SIZE(texts);
	brs_id_t ids[BRS_ARRAY_SIZE(texts)];
	for (size_t k = 0; k < n; k++) {
		a.now += 1000;
		CHECK_OK(brs_store_note_create(a.s, NULL, texts[k], strlen(texts[k]), &ids[k]));
	}
	struct list_t l;
	struct brs_note_filter_t f = {.sort = BRS_SORT_TITLE};
	CHECK_EQ_INT(list_notes(a.s, &f, &l), n);
	for (size_t k = 0; k < n; k++)
		CHECK(brs_id_eq(&l.id[k], &ids[alpha[k]]));
	// the newest first; pinned ones before the others if asked; paging keeps the order
	CHECK_OK(edit_doc(a.s, &ids[0], 0, 0, "Червоне ")); // updated, not created
	CHECK_OK(brs_store_note_pin(a.s, &ids[2], true));
	f = (struct brs_note_filter_t){.sort = BRS_SORT_CREATED, .pinned_first = true, .limit = 3, .offset = 1};
	CHECK_EQ_INT(list_notes(a.s, &f, &l), 3);
	CHECK(brs_id_eq(&l.id[0], &ids[8]));
	CHECK(brs_id_eq(&l.id[1], &ids[7]));
	CHECK(brs_id_eq(&l.id[2], &ids[6]));
	f = (struct brs_note_filter_t){.sort = BRS_SORT_UPDATED};
	CHECK_EQ_INT(list_notes(a.s, &f, &l), n);
	CHECK(brs_id_eq(&l.id[0], &ids[0]));
	f.sort = (enum brs_note_sort_t)7;
	CHECK_EQ_INT(brs_store_notes(a.s, &f, collect_note, &l), BRS_ERR_INVALID);
	peer_close(&a);
}

// schema 3 back to 2: no dates register, the list index on updated
#define DOWN_TO_2                                                                                                                          \
	"DROP INDEX notes_view; ALTER TABLE notes DROP COLUMN dates_created; ALTER TABLE notes DROP COLUMN dates_updated; "                    \
	"ALTER TABLE notes DROP COLUMN dates_hlc; ALTER TABLE notes DROP COLUMN dates_dev; "                                                   \
	"ALTER TABLE notes DROP COLUMN shown_created; ALTER TABLE notes DROP COLUMN shown_updated; "                                           \
	"CREATE INDEX notes_view ON notes (purged, in_trash, view_folder, updated); "

/* =========================================================
 * the dates of an import
 * ========================================================= */

// the ids of a listing in the order asked
static bool listed(brs_store_t *s, const struct brs_note_filter_t *f, const brs_id_t *a, const brs_id_t *b, const brs_id_t *c) {
	struct list_t l;
	return list_notes(s, f, &l) == 3 && brs_id_eq(&l.id[0], a) && brs_id_eq(&l.id[1], b) && brs_id_eq(&l.id[2], c);
}

TEST(note_dates) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	struct events_t e = {0};
	brs_store_set_listener(a.s, on_event, &e);
	brs_id_t n1, n2, n3;
	CHECK_OK(brs_store_note_create(a.s, NULL, "перша", strlen("перша"), &n1));
	a.now += 1000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "друга", strlen("друга"), &n2));
	a.now += 1000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "третя", strlen("третя"), &n3));
	// the importer finishes a note (more text, attachments), then gives it its dates: n3, the
	// newest here, is the oldest there
	a.now += 1000;
	CHECK_OK(edit_doc(a.s, &n3, 0, 0, "Ще "));
	const uint64_t c1 = T0 - 200 * DAY_MS, u1 = T0 - 100 * DAY_MS, c3 = T0 - 400 * DAY_MS, u3 = T0 - 300 * DAY_MS;
	const int events = e.note;
	CHECK_OK(brs_store_note_set_dates(a.s, &n3, c3, u3));
	CHECK_EQ_INT(e.note, events + 1);
	CHECK_OK(brs_store_note_set_dates(a.s, &n1, c1, u1));
	struct info_t i;
	CHECK_OK(brs_store_note_get(a.s, &n3, copy_info, &i));
	CHECK_EQ_U64(i.n.created, brs_hlc_from_ms(c3));
	CHECK_EQ_U64(i.n.updated, brs_hlc_from_ms(u3));
	CHECK_EQ_U64(brs_hlc_ms(i.n.changed), T0 + 3000); // the real time of the last change
	const struct brs_note_filter_t by_updated = {.sort = BRS_SORT_UPDATED}, by_created = {.sort = BRS_SORT_CREATED};
	CHECK(listed(a.s, &by_updated, &n2, &n1, &n3));
	CHECK(listed(a.s, &by_created, &n2, &n1, &n3));
	// an edit of the text afterwards shows its own time; created stays
	a.now += 1000;
	CHECK_OK(edit_doc(a.s, &n3, 0, 0, "!"));
	CHECK_OK(brs_store_note_get(a.s, &n3, copy_info, &i));
	CHECK_EQ_U64(brs_hlc_ms(i.n.updated), T0 + 4000);
	CHECK_EQ_U64(i.n.created, brs_hlc_from_ms(c3));
	CHECK(listed(a.s, &by_updated, &n3, &n2, &n1));
	CHECK(listed(a.s, &by_created, &n2, &n1, &n3));
	// moving or pinning it does not
	a.now += 1000;
	CHECK_OK(brs_store_note_pin(a.s, &n1, true));
	CHECK_OK(brs_store_note_get(a.s, &n1, copy_info, &i));
	CHECK_EQ_U64(i.n.updated, brs_hlc_from_ms(u1));
	// dates set after the edit win again, a later call over an earlier one
	CHECK_OK(brs_store_note_set_dates(a.s, &n3, c3, u3 + DAY_MS));
	CHECK_OK(brs_store_note_get(a.s, &n3, copy_info, &i));
	CHECK_EQ_U64(i.n.updated, brs_hlc_from_ms(u3 + DAY_MS));
	CHECK(listed(a.s, &by_updated, &n2, &n1, &n3));
	CHECK_OK(brs_store_note_set_dates(a.s, &n1, c3 - DAY_MS, c3 - DAY_MS));
	CHECK_OK(brs_store_note_get(a.s, &n1, copy_info, &i));
	CHECK_EQ_U64(i.n.created, brs_hlc_from_ms(c3 - DAY_MS));
	CHECK_EQ_U64(i.n.updated, brs_hlc_from_ms(c3 - DAY_MS));
	CHECK(listed(a.s, &by_updated, &n2, &n3, &n1));
	CHECK(listed(a.s, &by_created, &n2, &n3, &n1));
	// pinned first still
	const struct brs_note_filter_t pinned = {.sort = BRS_SORT_UPDATED, .pinned_first = true};
	CHECK(listed(a.s, &pinned, &n1, &n2, &n3));

	// what makes no sense, an unknown note
	CHECK_EQ_INT(brs_store_note_set_dates(a.s, &n1, 0, 5), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_store_note_set_dates(a.s, &n1, 10, 9), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_store_note_set_dates(a.s, &n1, 5, 1ull << 48), BRS_ERR_INVALID);
	const brs_id_t unknown = {
			{9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9}
	};
	CHECK_EQ_INT(brs_store_note_set_dates(a.s, &unknown, c1, u1), BRS_ERR_NOTFOUND);
	CHECK_OK(brs_store_note_get(a.s, &n1, copy_info, &i));
	CHECK_EQ_U64(i.n.created, brs_hlc_from_ms(c3 - DAY_MS));

	// a trashed note takes them ("Recently Deleted" imported), a purged one is gone
	CHECK_OK(brs_store_note_trash(a.s, &n2));
	CHECK_OK(brs_store_note_set_dates(a.s, &n2, c1, u1));
	struct list_t l;
	CHECK_EQ_INT(list_notes(a.s, &(struct brs_note_filter_t){.trash = true}, &l), 1);
	CHECK_OK(brs_store_note_get(a.s, &n2, copy_info, &i));
	CHECK_EQ_U64(i.n.updated, brs_hlc_from_ms(u1));
	CHECK(i.n.trashed);
	CHECK_OK(brs_store_note_purge(a.s, &n2));
	CHECK_EQ_INT(brs_store_note_set_dates(a.s, &n2, c1, u1), BRS_ERR_NOTFOUND);

	// a snapshot carries them
	struct peer_t b;
	CHECK_OK(peer_open(&b, NULL));
	brs_buf_t snap = BRS_BUF_INIT, da = BRS_BUF_INIT, db = BRS_BUF_INIT;
	brs_vv_t covers = BRS_VV_INIT;
	CHECK_OK(brs_store_snapshot_export(a.s, &snap, &covers));
	CHECK_OK(brs_store_snapshot_import(b.s, snap.data, snap.len, &covers));
	CHECK_OK(dump(a.s, &da));
	CHECK_OK(dump(b.s, &db));
	CHECK_EQ_STR((char *)db.data, (char *)da.data);
	CHECK_OK(brs_store_note_get(b.s, &n3, copy_info, &i));
	CHECK_EQ_U64(i.n.updated, brs_hlc_from_ms(u3 + DAY_MS));
	brs_buf_free(&snap);
	brs_buf_free(&da);
	brs_buf_free(&db);
	brs_vv_free(&covers);
	peer_close(&b);
	peer_close(&a);
}

TEST(note_dates_snapshot_2) {
	// a snapshot of version 2 has no dates: the same note without the 18 bytes of the register
	struct peer_t a, b, c;
	CHECK_OK(peer_open(&a, NULL));
	CHECK_OK(peer_open(&b, NULL));
	CHECK_OK(peer_open(&c, NULL));
	brs_id_t n;
	CHECK_OK(brs_store_note_create(a.s, NULL, "нотатка", strlen("нотатка"), &n));
	brs_buf_t snap = BRS_BUF_INIT, da = BRS_BUF_INIT, db = BRS_BUF_INIT;
	CHECK_OK(brs_store_snapshot_export(a.s, &snap, NULL));
	// version, no folders, one note: id, three hlcs, folder and its stamp, three registers of a
	// one-byte value and a stamp; then the dates (0, 0 and a zero stamp)
	const size_t at = 3 + 16 + 24 + 16 + 16 + 3 * (1 + 16);
	CHECK(snap.len > at + 18 && snap.data[0] == 3);
	static const uint8_t none[18] = {0};
	CHECK(memcmp(snap.data + at, none, sizeof none) == 0);
	CHECK_OK(brs_store_snapshot_import(b.s, snap.data, snap.len, NULL));
	memmove(snap.data + at, snap.data + at + 18, snap.len - at - 18);
	snap.len -= 18;
	snap.data[0] = 2;
	CHECK_OK(brs_store_snapshot_import(c.s, snap.data, snap.len, NULL));
	CHECK_OK(dump(b.s, &da));
	CHECK_OK(dump(c.s, &db));
	CHECK_EQ_STR((char *)db.data, (char *)da.data);
	// dates without a stamp, or a stamp with impossible dates: damaged
	snap.data[0]  = 3;
	brs_buf_t bad = BRS_BUF_INIT;
	brs_buf_append(&bad, snap.data, at);
	const uint8_t dates[] = {5, 4};
	brs_buf_append(&bad, dates, sizeof dates);
	brs_buf_put_u64le(&bad, 1ull << 40);
	brs_buf_put_u64le(&bad, 7);
	brs_buf_append(&bad, snap.data + at, snap.len - at);
	CHECK_EQ_INT(brs_store_snapshot_import(c.s, bad.data, bad.len, NULL), BRS_ERR_CORRUPT);
	bad.data[at]	 = 4;
	bad.data[at + 1] = 5;
	CHECK_OK(brs_store_snapshot_import(c.s, bad.data, bad.len, NULL));
	struct info_t i;
	CHECK_OK(brs_store_note_get(c.s, &n, copy_info, &i));
	CHECK_EQ_U64(i.n.created, brs_hlc_from_ms(4));
	CHECK(brs_hlc_ms(i.n.updated) == T0); // the text is later than the stamp
	memset(bad.data + at + 2, 0, 8);
	CHECK_EQ_INT(brs_store_snapshot_import(c.s, bad.data, bad.len, NULL), BRS_ERR_CORRUPT);
	brs_buf_free(&bad);
	brs_buf_free(&snap);
	brs_buf_free(&da);
	brs_buf_free(&db);
	peer_close(&a);
	peer_close(&b);
	peer_close(&c);
}

// every peer shows the note with these dates (ms)
static bool dates_are(struct peer_t *p, size_t n, const brs_id_t *note, uint64_t created, uint64_t updated) {
	for (size_t k = 0; k < n; k++) {
		struct info_t i;
		if (brs_store_note_get(p[k].s, note, copy_info, &i) < 0 || brs_hlc_ms(i.n.created) != created ||
				brs_hlc_ms(i.n.updated) != updated) {
			fprintf(stderr, "  peer %zu: created %llu updated %llu\n", k, (unsigned long long)brs_hlc_ms(i.n.created),
					(unsigned long long)brs_hlc_ms(i.n.updated));
			return false;
		}
	}
	return true;
}

static bool same_dumps(struct peer_t *p, size_t n) {
	brs_buf_t a = BRS_BUF_INIT, b = BRS_BUF_INIT;
	bool same = dump(p[0].s, &a) >= 0;
	for (size_t k = 1; same && k < n; k++)
		same = dump(p[k].s, &b) >= 0 && strcmp((char *)a.data, (char *)b.data) == 0;
	brs_buf_free(&a);
	brs_buf_free(&b);
	return same;
}

TEST(note_dates_sync) {
	// a sets the dates while b edits the text: the later hlc decides, on every peer, whichever
	// op comes first (c takes a's then b's, d the other way round)
	enum { A, B, C, D, N };
	struct peer_t p[N];
	for (int k = 0; k < N; k++)
		CHECK_OK(peer_open(&p[k], NULL));
	struct net_t net = {.peers = p, .n_peers = N};
	brs_id_t n;
	CHECK_OK(brs_store_note_create(p[A].s, NULL, "спільна", strlen("спільна"), &n));
	CHECK_OK(settle(&net));
	const uint64_t c = T0 - 50 * DAY_MS, u = T0 - 40 * DAY_MS;

	// the edit is later
	p[A].now = T0 + 10000;
	CHECK_OK(brs_store_note_set_dates(p[A].s, &n, c, u));
	p[B].now = T0 + 20000;
	CHECK_OK(edit_doc(p[B].s, &n, 0, 0, "b "));
	CHECK_OK(publish(&net, A));
	CHECK_OK(publish(&net, B));
	CHECK_EQ_INT(deliver(&net, C, A), 1);
	CHECK(dates_are(&p[C], 1, &n, c, u));
	CHECK_EQ_INT(deliver(&net, C, B), 1);
	CHECK_EQ_INT(deliver(&net, D, B), 1);
	CHECK(dates_are(&p[D], 1, &n, T0, T0 + 20000));
	CHECK_EQ_INT(deliver(&net, D, A), 1);
	CHECK_EQ_INT(deliver(&net, A, B), 1);
	CHECK_EQ_INT(deliver(&net, B, A), 1);
	CHECK(dates_are(p, N, &n, c, T0 + 20000));
	CHECK(same_dumps(p, N));

	// the dates are later (a has not seen the edit)
	p[B].now = T0 + 30000;
	CHECK_OK(edit_doc(p[B].s, &n, 0, 0, "ще "));
	p[A].now = T0 + 40000;
	CHECK_OK(brs_store_note_set_dates(p[A].s, &n, c, u + 1));
	CHECK_OK(publish(&net, A));
	CHECK_OK(publish(&net, B));
	CHECK_EQ_INT(deliver(&net, C, A), 1);
	CHECK_EQ_INT(deliver(&net, C, B), 1);
	CHECK_EQ_INT(deliver(&net, D, B), 1);
	CHECK(dates_are(&p[D], 1, &n, c, T0 + 30000));
	CHECK_EQ_INT(deliver(&net, D, A), 1);
	CHECK_EQ_INT(deliver(&net, A, B), 1);
	CHECK_EQ_INT(deliver(&net, B, A), 1);
	CHECK(dates_are(p, N, &n, c, u + 1));
	CHECK(same_dumps(p, N));

	// two imports at once: the later one, on both
	p[A].now = T0 + 50000;
	CHECK_OK(brs_store_note_set_dates(p[A].s, &n, c - 1, u));
	p[B].now = T0 + 50001;
	CHECK_OK(brs_store_note_set_dates(p[B].s, &n, c - 2, u));
	CHECK_OK(settle(&net));
	CHECK(dates_are(p, N, &n, c - 2, u));
	CHECK(same_dumps(p, N));
	// an edit after them all, anywhere
	p[C].now = T0 + 60000;
	CHECK_OK(edit_doc(p[C].s, &n, 0, 0, "c "));
	CHECK_OK(settle(&net));
	CHECK(dates_are(p, N, &n, c - 2, T0 + 60000));
	CHECK(same_dumps(p, N));

	net_free(&net);
	for (int k = 0; k < N; k++)
		peer_close(&p[k]);
}

TEST(migrate_from_2) {
	// a database of schema 2: no dates register
	struct peer_t a;
	CHECK_OK(peer_open(&a, "lib.db"));
	brs_id_t n1, n2;
	CHECK_OK(brs_store_note_create(a.s, NULL, "Бета", strlen("Бета"), &n1));
	a.now += 60000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "Альфа", strlen("Альфа"), &n2));
	a.now += 60000;
	CHECK_OK(brs_store_note_pin(a.s, &n1, true));
	struct info_t before;
	CHECK_OK(brs_store_note_get(a.s, &n1, copy_info, &before));
	CHECK_EQ_INT(sqlite3_exec(brs_store_db(a.s), DOWN_TO_2 "PRAGMA user_version = 2", NULL, NULL, NULL), SQLITE_OK);
	char path[300], blobs[300];
	snprintf(path, sizeof path, "%s/lib.db", a.dir);
	snprintf(blobs, sizeof blobs, "%s/blobs", a.dir);
	brs_store_close(a.s);
	const struct brs_store_cfg_t cfg = {.path = path, .master_key = KEY, .blob_dir = blobs, .wall_ms = peer_clock, .clock_arg = &a};
	CHECK_OK(brs_store_open(&cfg, &a.s));
	struct info_t i;
	CHECK_OK(brs_store_note_get(a.s, &n1, copy_info, &i));
	CHECK_EQ_U64(i.n.created, before.n.created);
	CHECK_EQ_U64(i.n.updated, before.n.updated);
	CHECK_EQ_U64(i.n.changed, before.n.changed);
	struct list_t l;
	CHECK_EQ_INT(list_notes(a.s, NULL, &l), 2);
	CHECK(brs_id_eq(&l.id[0], &n2));
	CHECK_EQ_INT(list_notes(a.s, &(struct brs_note_filter_t){.sort = BRS_SORT_CREATED}, &l), 2);
	CHECK(brs_id_eq(&l.id[0], &n2));
	CHECK_OK(brs_store_note_set_dates(a.s, &n2, T0 - DAY_MS, T0 - DAY_MS));
	CHECK_EQ_INT(list_notes(a.s, NULL, &l), 2);
	CHECK(brs_id_eq(&l.id[0], &n1));
	peer_close(&a);
}

static int note_text_with(brs_buf_t *b, const char *before, const brs_id_t *blob, const char *after) {
	char hex[BRS_ID_HEX_LEN + 1];
	brs_id_hex(blob, hex);
	return brs_buf_printf(b, "%s(blob:%s)%s", before, hex, after);
}

TEST(first_image) {
	struct peer_t peers[2];
	CHECK_OK(peer_open(&peers[0], NULL));
	CHECK_OK(peer_open(&peers[1], NULL));
	brs_store_t *a = peers[0].s, *c = peers[1].s;
	brs_id_t pdf, png;
	CHECK_OK(brs_store_blob_add_mem(a, "%PDF-1.4", 8, "application/pdf", "doc.pdf", NULL, 0, 0, &pdf));
	CHECK_OK(brs_store_blob_add_mem(a, "\x89PNG....", 8, "image/png", "pic.png", NULL, 4, 4, &png));
	brs_buf_t t = BRS_BUF_INIT;
	CHECK_OK(note_text_with(&t, "Звіт\n![doc]", &pdf, "\n"));
	CHECK_OK(note_text_with(&t, "![pic]", &png, ""));
	brs_id_t n;
	CHECK_OK(brs_store_note_create(a, NULL, (const char *)t.data, t.len, &n));
	struct info_t i;
	CHECK_OK(brs_store_note_get(a, &n, copy_info, &i));
	CHECK_EQ_INT(i.n.n_blobs, 2);
	CHECK(brs_id_eq(&i.image, &png));
	// a note on another device links the image before its description arrives
	brs_id_t m;
	CHECK_OK(brs_store_note_create(c, NULL, (const char *)t.data, t.len, &m));
	CHECK_OK(brs_store_note_get(c, &m, copy_info, &i));
	CHECK(brs_id_is_zero(&i.image));
	struct rec_t r = {0};
	brs_store_set_listener(c, on_rec, &r);
	struct net_t net = {.peers = peers, .n_peers = 2};
	CHECK_OK(settle(&net));
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_NOTE, &m), 1);
	CHECK_OK(brs_store_note_get(c, &m, copy_info, &i));
	CHECK(brs_id_eq(&i.image, &png));
	net_free(&net);
	brs_buf_free(&t);
	peer_close(&peers[0]);
	peer_close(&peers[1]);
}

static bool blob_cached(brs_store_t *s, const brs_id_t *id) {
	struct brs_blob_info_t b = {0};
	return brs_store_blob_get(s, id, copy_blob, &b) >= 0 && b.cached;
}

TEST(blob_cache_trim) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	static uint8_t data[3][3000];
	brs_id_t id[3];
	for (int k = 0; k < 3; k++) {
		memset(data[k], 'a' + k, sizeof data[k]);
		char name[16];
		snprintf(name, sizeof name, "f%d.txt", k);
		CHECK_OK(brs_store_blob_add_mem(a.s, data[k], 1000 * (size_t)(k + 1), "text/plain", name, NULL, 0, 0, &id[k]));
		CHECK(!blob_cached(a.s, &id[k]));
	}
	brs_buf_t path = BRS_BUF_INIT;
	for (int k = 0; k < 3; k++) {
		a.now += 1000;
		brs_buf_reset(&path);
		CHECK_OK(brs_store_blob_open(a.s, &id[k], &path));
		CHECK(blob_cached(a.s, &id[k]));
	}
	a.now += 1000;
	brs_buf_reset(&path);
	CHECK_OK(brs_store_blob_open(a.s, &id[0], &path)); // the first is the most recent now
	// 6000 bytes; at most 5000: the least recently opened (the second, 2000) goes
	CHECK_OK(brs_store_blob_cache_trim(a.s, 5000));
	CHECK(blob_cached(a.s, &id[0]));
	CHECK(!blob_cached(a.s, &id[1]));
	CHECK(blob_cached(a.s, &id[2]));
	CHECK_OK(brs_store_blob_cache_trim(a.s, 4000)); // fits already
	CHECK(blob_cached(a.s, &id[2]));
	brs_buf_reset(&path);
	CHECK_OK(brs_store_blob_open(a.s, &id[1], &path)); // decrypted again
	brs_buf_t back = BRS_BUF_INIT;
	CHECK_OK(read_file((const char *)path.data, &back));
	CHECK(back.len == 2000 && memcmp(back.data, data[1], 2000) == 0);
	CHECK_OK(brs_store_blob_cache_clear(a.s));
	for (int k = 0; k < 3; k++)
		CHECK(!blob_cached(a.s, &id[k]));
	brs_buf_free(&back);
	brs_buf_free(&path);
	peer_close(&a);
}

TEST(migrate_from_1) {
	// a database of schema 1: updated counted every op, no changed, no title key
	struct peer_t a;
	CHECK_OK(peer_open(&a, "lib.db"));
	brs_id_t n1, n2;
	CHECK_OK(brs_store_note_create(a.s, NULL, "Бета", strlen("Бета"), &n1));
	a.now += 60000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "Альфа", strlen("Альфа"), &n2));
	a.now += 60000;
	CHECK_OK(brs_store_note_pin(a.s, &n1, true));
	CHECK_EQ_INT(sqlite3_exec(brs_store_db(a.s),
						 "UPDATE notes SET updated = changed; ALTER TABLE notes DROP COLUMN changed; "
						 "ALTER TABLE notes DROP COLUMN title_key; ALTER TABLE notes DROP COLUMN purge_base; "
						 "ALTER TABLE notes DROP COLUMN erased; "
						 "ALTER TABLE notes DROP COLUMN trash_seen_ms; DROP TABLE note_base; " DOWN_TO_2 "PRAGMA user_version = 1",
						 NULL, NULL, NULL),
			SQLITE_OK);
	char path[300];
	snprintf(path, sizeof path, "%s/lib.db", a.dir);
	char blobs[300];
	snprintf(blobs, sizeof blobs, "%s/blobs", a.dir);
	brs_store_close(a.s);
	const struct brs_store_cfg_t cfg = {.path = path, .master_key = KEY, .blob_dir = blobs, .wall_ms = peer_clock, .clock_arg = &a};
	CHECK_OK(brs_store_open(&cfg, &a.s));
	struct info_t i;
	CHECK_OK(brs_store_note_get(a.s, &n1, copy_info, &i));
	CHECK(brs_hlc_ms(i.n.updated) == T0);
	CHECK(brs_hlc_ms(i.n.changed) == T0 + 120000);
	struct list_t l;
	CHECK_EQ_INT(list_notes(a.s, &(struct brs_note_filter_t){.sort = BRS_SORT_TITLE}, &l), 2);
	CHECK(brs_id_eq(&l.id[0], &n2));
	CHECK_EQ_INT(list_notes(a.s, NULL, &l), 2);
	CHECK(brs_id_eq(&l.id[0], &n2));
	peer_close(&a);
}


/* =========================================================
 * the trash timer and purges between devices
 * ========================================================= */

static size_t note_rows(brs_store_t *s, const char *sql) {
	sqlite3_stmt *st;
	if (sqlite3_prepare_v2(brs_store_db(s), sql, -1, &st, NULL) != SQLITE_OK)
		return SIZE_MAX;
	const size_t n = sqlite3_step(st) == SQLITE_ROW ? (size_t)sqlite3_column_int64(st, 0) : SIZE_MAX;
	sqlite3_finalize(st);
	return n;
}

TEST(trash_timer) {
	struct peer_t peers[3];
	for (int i = 0; i < 3; i++)
		CHECK_OK(peer_open(&peers[i], NULL));
	brs_store_t *a = peers[0].s, *b = peers[1].s, *c = peers[2].s;
	struct net_t net = {.peers = peers, .n_peers = 3};
	size_t purged;
	struct info_t ia, ib;

	// a device away for 35 days creates a note in a folder deleted meanwhile: the note is in
	// the trash from its creation, not from the deletion, and is not purged at once
	brs_id_t f, n;
	CHECK_OK(brs_store_folder_create(a, "Стара", &f));
	CHECK_OK(settle(&net));
	CHECK_OK(brs_store_folder_delete(a, &f));
	for (int i = 0; i < 3; i++)
		peers[i].now += 35 * DAY_MS;
	CHECK_OK(brs_store_note_create(b, &f, "нова", strlen("нова"), &n));
	CHECK_OK(settle(&net));
	CHECK_OK(brs_store_note_get(a, &n, copy_info, &ia));
	CHECK_OK(brs_store_note_get(b, &n, copy_info, &ib));
	CHECK(ia.n.trashed && ib.n.trashed);
	CHECK_EQ_U64(ia.n.trashed_ms, T0 + 35 * DAY_MS);
	CHECK_EQ_U64(ib.n.trashed_ms, ia.n.trashed_ms);
	CHECK_OK(brs_store_maintain(a, &purged));
	CHECK_EQ_INT(purged, 0);
	for (int i = 0; i < 3; i++)
		peers[i].now += 31 * DAY_MS;
	CHECK_OK(brs_store_maintain(a, &purged));
	CHECK_EQ_INT(purged, 1);
	CHECK_OK(settle(&net));
	CHECK_EQ_INT(brs_store_note_get(c, &n, copy_info, &ia), BRS_ERR_NOTFOUND);

	// a new device 40 days behind trashes its own note; a device 31 days ahead sees it:
	// neither the far trash time nor the far clock purges it before 30 days pass on each
	peer_close(&peers[2]);
	CHECK_OK(peer_open(&peers[2], NULL));
	c				 = peers[2].s;
	net.published[2] = 0;
	for (int i = 0; i < 3; i++)
		net.next[i][2] = net.next[2][i] = 0;
	peers[2].now = peers[0].now - 40 * DAY_MS;
	peers[1].now = peers[0].now + 31 * DAY_MS;
	brs_id_t m;
	CHECK_OK(brs_store_note_create(c, NULL, "давня", strlen("давня"), &m));
	CHECK_OK(brs_store_note_trash(c, &m));
	CHECK_OK(brs_store_note_get(c, &m, copy_info, &ib));
	CHECK_EQ_U64(ib.n.trashed_ms, peers[2].now);
	CHECK_OK(settle(&net));
	CHECK_OK(brs_store_maintain(a, &purged));
	CHECK_EQ_INT(purged, 0);
	CHECK_OK(brs_store_maintain(b, &purged));
	CHECK_EQ_INT(purged, 0);
	CHECK_OK(brs_store_note_get(a, &m, copy_info, &ia));
	CHECK(ia.n.trashed);
	peers[0].now += 30 * DAY_MS;
	CHECK_OK(brs_store_maintain(a, &purged));
	CHECK_EQ_INT(purged, 1);

	net_free(&net);
	for (int i = 0; i < 3; i++)
		peer_close(&peers[i]);
}

TEST(purge_and_restore) {
	struct peer_t peers[2];
	for (int i = 0; i < 2; i++)
		CHECK_OK(peer_open(&peers[i], NULL));
	brs_store_t *a = peers[0].s, *b = peers[1].s;
	struct net_t net = {.peers = peers, .n_peers = 2};
	struct info_t ia, ib;
	size_t purged;

	// a trashes; b, away, restores it and edits it on day 29; a purges it on day 31: when they
	// meet, the restore wins (it came after the trashing the purge saw), with the text
	brs_id_t n;
	CHECK_OK(brs_store_note_create(a, NULL, "план", strlen("план"), &n));
	CHECK_OK(edit_doc(a, &n, 4, 0, " на рік"));
	CHECK_OK(settle(&net));
	CHECK_OK(brs_store_note_trash(a, &n));
	CHECK_OK(settle(&net));
	peers[1].now += 29 * DAY_MS;
	CHECK_OK(brs_store_note_restore(b, &n));
	CHECK_OK(edit_doc(b, &n, 0, 0, "Новий "));
	peers[0].now += 31 * DAY_MS;
	CHECK_OK(brs_store_maintain(a, &purged));
	CHECK_EQ_INT(purged, 1);
	CHECK_EQ_INT(brs_store_note_get(a, &n, copy_info, &ia), BRS_ERR_NOTFOUND);
	struct rec_t r = {0};
	brs_store_set_listener(a, on_rec, &r);
	CHECK_OK(settle(&net));
	CHECK_EQ_INT(rec_count(&r, BRS_OBJ_NOTE, &n), 1);
	brs_store_set_listener(a, NULL, NULL);
	CHECK_OK(brs_store_note_get(a, &n, copy_info, &ia));
	CHECK_OK(brs_store_note_get(b, &n, copy_info, &ib));
	CHECK(!ia.n.trashed && !ib.n.trashed);
	char ta[64], tb[64];
	CHECK_OK(text_of(a, &n, ta, sizeof ta));
	CHECK_OK(text_of(b, &n, tb, sizeof tb));
	CHECK_EQ_STR(ta, "Новий план на рік");
	CHECK_EQ_STR(tb, ta);
	struct hits_t h = {0};
	CHECK_OK(brs_store_search(a, "новий", strlen("новий"), 0, false, collect_hit, &h));
	CHECK_EQ_INT(h.n, 1);

	// purged on both: hidden, its text kept (a restore that was made before the purge was
	// seen can still come, and wins)
	CHECK_OK(brs_store_note_purge(b, &n));
	CHECK_OK(settle(&net));
	CHECK_EQ_INT(brs_store_note_get(a, &n, copy_info, &ia), BRS_ERR_NOTFOUND);
	h.n = 0;
	CHECK_OK(brs_store_search(a, "новий", strlen("новий"), 0, true, collect_hit, &h));
	CHECK_EQ_INT(h.n, 0);
	peers[0].now += 400 * DAY_MS;
	CHECK_OK(brs_store_maintain(a, &purged));
	CHECK_EQ_INT(note_rows(a, "SELECT count(*) FROM note_text"), 1);
	CHECK_EQ_INT(note_rows(a, "SELECT count(*) FROM note_tags"), 0);
	net_free(&net);
	for (int i = 0; i < 2; i++)
		peer_close(&peers[i]);
}

TEST(merge_into_deleted_folder) {
	// c merges b's "Робота" into a's while a deletes its own: b's note goes to the trash with
	// the merge (day 35), not with the deletion (day 0)
	for (int attempt = 0; attempt < 64; attempt++) {
		struct peer_t peers[3];
		for (int i = 0; i < 3; i++)
			CHECK_OK(peer_open(&peers[i], NULL));
		struct net_t net = {.peers = peers, .n_peers = 3};
		brs_id_t fa, fb, n;
		CHECK_OK(brs_store_folder_create(peers[0].s, "Робота", &fa));
		CHECK_OK(brs_store_folder_create(peers[1].s, "робота", &fb));
		if (brs_id_cmp(&fa, &fb) < 0) {
			CHECK_OK(brs_store_note_create(peers[1].s, &fb, "нотатка b", strlen("нотатка b"), &n));
			CHECK_OK(publish(&net, 0));
			CHECK_OK(publish(&net, 1));
			CHECK_OK(brs_store_folder_delete(peers[0].s, &fa));
			CHECK_OK(publish(&net, 0));
			peers[2].now += 35 * DAY_MS;
			CHECK_EQ_INT(deliver(&net, 2, 0), 1); // a's create only
			CHECK_EQ_INT(deliver(&net, 2, 1), 1);
			for (int i = 0; i < 2; i++)
				peers[i].now += 35 * DAY_MS;
			CHECK_OK(settle(&net));
			for (int i = 0; i < 3; i++) {
				struct info_t in;
				CHECK_OK(brs_store_note_get(peers[i].s, &n, copy_info, &in));
				CHECK(in.n.trashed);
				CHECK_EQ_U64(in.n.trashed_ms, T0 + 35 * DAY_MS);
			}
			attempt = 64;
		}
		net_free(&net);
		for (int i = 0; i < 3; i++)
			peer_close(&peers[i]);
	}
}

// the document's text, checked against a mirror that applies the listener's deltas
static bool doc_is(brs_doc_t *d, struct ui_t *ui, const char *want) {
	const char *t = brs_doc_text(d, NULL);
	if (strcmp(t, want) || strcmp(ui->text, want)) {
		fprintf(stderr, "  doc [%s] mirror [%s] want [%s]\n", t, ui->text, want);
		return false;
	}
	return true;
}

// edits as the UI makes them: its mirror follows them itself
static int ui_edit(brs_doc_t *d, struct ui_t *ui, size_t pos, size_t del, const char *ins) {
	const struct brs_text_change_t c = {pos, del, ins, strlen(ins)};
	ui_apply(ui, &c);
	return brs_doc_edit(d, pos, del, ins, strlen(ins));
}

TEST(doc_undo_deletes) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, NULL));
	// three times: backspaces in one undo group, each in its own, a word then its space
	for (int round = 0; round < 5; round++) {
		brs_id_t n;
		CHECK_OK(brs_store_note_create(a.s, NULL, "hello world", 11, &n));
		brs_doc_t *d;
		CHECK_OK(brs_doc_open(a.s, &n, &d));
		struct ui_t ui = {.calls = 0};
		snprintf(ui.text, sizeof ui.text, "hello world");
		brs_doc_set_listener(d, ui_apply, &ui);
		a.now += 5000;
		if (round < 2) {
			// 5 × backspace
			for (int i = 0; i < 5; i++) {
				a.now += round == 0 ? 100 : 2000;
				CHECK_OK(ui_edit(d, &ui, 10 - (size_t)i, 1, ""));
			}
			CHECK(doc_is(d, &ui, "hello "));
			for (int i = 0; i < (round == 0 ? 1 : 5); i++)
				CHECK_OK(brs_doc_undo(d, NULL));
			CHECK(doc_is(d, &ui, "hello world"));
			CHECK_EQ_INT(brs_doc_undo(d, NULL), BRS_DONE);
			CHECK_OK(brs_doc_redo(d, NULL));
			CHECK(doc_is(d, &ui, round == 0 ? "hello " : "hello worl"));
			while (brs_doc_can_undo(d))
				CHECK_OK(brs_doc_undo(d, NULL));
			CHECK(doc_is(d, &ui, "hello world"));
		} else if (round < 4) {
			// select "world" and delete it, then backspace the space
			CHECK_OK(ui_edit(d, &ui, 6, 5, ""));
			a.now += round == 2 ? 100 : 2000;
			CHECK_OK(ui_edit(d, &ui, 5, 1, ""));
			CHECK(doc_is(d, &ui, "hello"));
			CHECK_OK(brs_doc_undo(d, NULL));
			CHECK(doc_is(d, &ui, round == 2 ? "hello world" : "hello "));
			if (round == 3) {
				CHECK_OK(brs_doc_undo(d, NULL));
				CHECK(doc_is(d, &ui, "hello world"));
			}
		} else {
			// neighbours deleted apart and put back in another order
			CHECK_OK(ui_edit(d, &ui, 2, 1, "")); // "helo world"
			a.now += 2000;
			CHECK_OK(ui_edit(d, &ui, 2, 1, "")); // "heo world"
			a.now += 2000;
			CHECK_OK(ui_edit(d, &ui, 1, 1, "")); // "ho world"
			a.now += 2000;
			CHECK_OK(ui_edit(d, &ui, 3, 2, ""));
			CHECK(doc_is(d, &ui, "ho rld"));
			CHECK_OK(brs_doc_undo(d, NULL));
			CHECK_OK(brs_doc_undo(d, NULL));
			CHECK_OK(brs_doc_redo(d, NULL));
			CHECK(doc_is(d, &ui, "ho world"));
			CHECK_OK(brs_doc_undo(d, NULL));
			CHECK(doc_is(d, &ui, "heo world"));
			CHECK_OK(brs_doc_undo(d, NULL));
			CHECK_OK(brs_doc_undo(d, NULL));
			CHECK(doc_is(d, &ui, "hello world"));
		}
		brs_doc_close(d);
		char t[64];
		CHECK_OK(text_of(a.s, &n, t, sizeof t));
		CHECK_EQ_STR(t, "hello world");
	}
	peer_close(&a);
}

static int copy_file(const char *from, const char *to) {
	brs_buf_t b = BRS_BUF_INIT;
	int rc		= read_file(from, &b);
	if (rc >= 0)
		rc = write_file(to, b.data, b.len);
	brs_buf_free(&b);
	return rc;
}

static void seg_free(struct seg_t *g) {
	for (size_t k = 0; k < g->n; k++)
		free(g->data[k]);
	free(g->ops);
	free(g->data);
	brs_vv_free(&g->deps);
	memset(g, 0, sizeof *g);
}

static int reopen_at(struct peer_t *p, const char *path) {
	char blobs[300];
	snprintf(blobs, sizeof blobs, "%s/blobs", p->dir);
	const struct brs_store_cfg_t cfg = {.path = path, .master_key = KEY, .blob_dir = blobs, .wall_ms = peer_clock, .clock_arg = p};
	return brs_store_open(&cfg, &p->s);
}

TEST(restored_backup) {
	struct peer_t a, b;
	CHECK_OK(peer_open(&a, "lib.db"));
	CHECK_OK(peer_open(&b, NULL));
	char db[300], bak[300], bak2[300];
	snprintf(db, sizeof db, "%s/lib.db", a.dir);
	snprintf(bak, sizeof bak, "%s/backup.db", a.dir);
	snprintf(bak2, sizeof bak2, "%s/backup2.db", a.dir);
	brs_id_t n1, n2, n3, n4;
	CHECK_OK(brs_store_note_create(a.s, NULL, "one", 3, &n1));
	brs_store_close(a.s);
	CHECK_OK(copy_file(db, bak));
	CHECK_OK(copy_file(db, bak2));
	CHECK_OK(reopen_at(&a, db));
	a.now += 1000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "two", 3, &n2));
	// what the storage has of a
	struct seg_t up	   = {0};
	struct collect_t c = {.seg = &up};
	CHECK_OK(brs_store_own_ops(a.s, 0, collect_op, &c));
	CHECK_OK(brs_store_apply(b.s, up.ops, up.n));
	brs_store_close(a.s);

	// restored from the backup: the op it lost comes back from the storage, new ops go after it
	CHECK_OK(reopen_at(&a, bak));
	CHECK_OK(brs_store_apply(a.s, up.ops, up.n));
	struct info_t i;
	CHECK_OK(brs_store_note_get(a.s, &n2, copy_info, &i));
	CHECK_EQ_STR(i.title, "two");
	a.now += 1000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "three", 5, &n3));
	struct seg_t more	= {0};
	struct collect_t c2 = {.seg = &more};
	const uint64_t last = up.ops[up.n - 1].seq + up.ops[up.n - 1].span - 1;
	CHECK_OK(brs_store_own_ops(a.s, last, collect_op, &c2));
	CHECK(more.n > 0 && more.ops[0].seq == last + 1);
	CHECK_OK(brs_store_apply(b.s, more.ops, more.n));
	brs_buf_t da = BRS_BUF_INIT, dbb = BRS_BUF_INIT;
	CHECK_OK(dump(a.s, &da));
	CHECK_OK(dump(b.s, &dbb));
	CHECK(da.len == dbb.len && memcmp(da.data, dbb.data, da.len) == 0);
	CHECK_OK(brs_store_note_get(b.s, &n3, copy_info, &i));
	brs_store_close(a.s);

	// restored again, and it writes before it syncs: its stream forked, the storage's ops are
	// refused
	CHECK_OK(reopen_at(&a, bak2));
	CHECK_OK(brs_store_note_create(a.s, NULL, "four", 4, &n4));
	CHECK_EQ_INT(brs_store_apply(a.s, up.ops, up.n), BRS_ERR_CONFLICT);
	CHECK_EQ_INT(brs_store_note_get(a.s, &n2, copy_info, &i), BRS_ERR_NOTFOUND);

	brs_buf_free(&da);
	brs_buf_free(&dbb);
	seg_free(&up);
	seg_free(&more);
	peer_close(&a);
	peer_close(&b);
}

static int count_hit(void *arg, const struct brs_search_hit_t *h) {
	++*(int *)arg;
	return 0;
}

TEST(search_index_rebuilt) {
	struct peer_t a;
	CHECK_OK(peer_open(&a, "lib.db"));
	char db[300];
	snprintf(db, sizeof db, "%s/lib.db", a.dir);
	brs_id_t n;
	CHECK_OK(brs_store_note_create(a.s, NULL, "мʼята і кіт", strlen("мʼята і кіт"), &n));
	brs_store_close(a.s);
	// the index made anew and the app stopped before it was filled (as an older version could)
	sqlite3 *raw;
	CHECK_EQ_INT(sqlite3_open(db, &raw), SQLITE_OK);
	CHECK_EQ_INT(sqlite3_exec(raw, "DROP TABLE search_fts; DROP TABLE search_note; DELETE FROM meta WHERE key = 'search_indexed'", NULL,
						 NULL, NULL),
			SQLITE_OK);
	CHECK_EQ_INT(brs_search_init(raw), BRS_DONE);
	sqlite3_close(raw);
	CHECK_OK(reopen_at(&a, db));
	int h = 0;
	CHECK_OK(brs_store_search(a.s, "кіт", strlen("кіт"), 0, false, count_hit, &h));
	CHECK_EQ_INT(h, 1);
	peer_close(&a);
}

TEST(far_clock) {
	// a device 50 years ahead does not drag the others' clocks there
	struct peer_t peers[2];
	for (int i = 0; i < 2; i++)
		CHECK_OK(peer_open(&peers[i], NULL));
	struct net_t net = {.peers = peers, .n_peers = 2};
	peers[1].now += 50 * 365 * DAY_MS;
	brs_id_t n, m;
	CHECK_OK(brs_store_note_create(peers[1].s, NULL, "з майбутнього", strlen("з майбутнього"), &n));
	CHECK_OK(settle(&net));
	CHECK_OK(brs_store_note_create(peers[0].s, NULL, "тепер", strlen("тепер"), &m));
	struct info_t i;
	CHECK_OK(brs_store_note_get(peers[0].s, &m, copy_info, &i));
	CHECK(brs_hlc_ms(i.n.created) <= peers[0].now + DAY_MS);
	CHECK_OK(brs_store_note_get(peers[0].s, &n, copy_info, &i));
	CHECK_EQ_STR(i.title, "з майбутнього");
	net_free(&net);
	for (int k = 0; k < 2; k++)
		peer_close(&peers[k]);
}

TEST(rebuild_after_snapshot) {
	// b joins from a's snapshot, then edits: a state it cannot read is rebuilt from the
	// snapshot's text and the ops after it
	struct peer_t a, b;
	CHECK_OK(peer_open(&a, NULL));
	CHECK_OK(peer_open(&b, "lib.db"));
	brs_id_t n;
	CHECK_OK(brs_store_note_create(a.s, NULL, "з знімка", strlen("з знімка"), &n));
	CHECK_OK(edit_doc(a.s, &n, 0, 0, "текст "));
	brs_buf_t snap	= BRS_BUF_INIT;
	brs_vv_t covers = BRS_VV_INIT;
	CHECK_OK(brs_store_snapshot_export(a.s, &snap, &covers));
	CHECK_OK(brs_store_snapshot_import(b.s, snap.data, snap.len, &covers));
	CHECK_OK(edit_doc(b.s, &n, 0, 0, "ще "));
	brs_store_close(b.s);
	char db[300];
	snprintf(db, sizeof db, "%s/lib.db", b.dir);
	sqlite3 *raw;
	CHECK_EQ_INT(sqlite3_open(db, &raw), SQLITE_OK);
	CHECK_EQ_INT(sqlite3_exec(raw, "UPDATE note_text SET state = x'ff00'", NULL, NULL, NULL), SQLITE_OK);
	sqlite3_close(raw);
	CHECK_OK(reopen_at(&b, db));
	char t[64];
	CHECK_OK(text_of(b.s, &n, t, sizeof t));
	CHECK_EQ_STR(t, "ще текст з знімка");
	brs_buf_free(&snap);
	brs_vv_free(&covers);
	peer_close(&a);
	peer_close(&b);
}

static int blob_name(void *arg, const struct brs_blob_info_t *b) {
	snprintf(arg, 32, "%s", b->name);
	return 0;
}

TEST(blob_tie_unsigned) {
	// one file described by two devices with the same stamp: the smaller device (unsigned) wins
	// on every replica, in either order; one device has the top bit set
	const brs_id_t blob = {
			{9, 9, 9}
	 };
	const uint64_t devs[2]	   = {0x8000000000000001ull, 0x0000000000000002ull};
	const char *const names[2] = {"high.png", "low.png"};
	brs_buf_t enc[2]		   = {BRS_BUF_INIT, BRS_BUF_INIT};
	struct brs_op_t ops[2];
	for (int i = 0; i < 2; i++) {
		const struct brs_opdata_t d = {
				.kind	  = BRS_OP_BLOB_ADD,
				.hlc	  = (T0 - 1000) << 16,
				.id		  = blob,
				.str	  = "image/png",
				.str_len  = 9,
				.size	  = 3,
				.name	  = names[i],
				.name_len = strlen(names[i]),
		};
		CHECK_OK(brs_op_encode(&d, &enc[i]));
		ops[i] = (struct brs_op_t){.device = devs[i], .seq = 1, .span = 1, .data = enc[i].data, .len = enc[i].len};
	}
	for (int order = 0; order < 2; order++) {
		struct peer_t a;
		CHECK_OK(peer_open(&a, NULL));
		CHECK_OK(brs_store_apply(a.s, &ops[order], 1));
		CHECK_OK(brs_store_apply(a.s, &ops[1 - order], 1));
		char name[32];
		CHECK_OK(brs_store_blob_get(a.s, &blob, blob_name, name));
		CHECK_EQ_STR(name, "low.png");
		peer_close(&a);
	}
	brs_buf_free(&enc[0]);
	brs_buf_free(&enc[1]);
}

// own ops after `after`, as a segment
static int own_seg(brs_store_t *s, uint64_t after, struct seg_t *g) {
	memset(g, 0, sizeof *g);
	struct collect_t c = {.seg = g};
	return brs_store_own_ops(s, after, collect_op, &c);
}

static uint64_t seg_last(const struct seg_t *g) { return g->n ? g->ops[g->n - 1].seq + g->ops[g->n - 1].span - 1 : 0; }

static bool same_state(brs_store_t *a, brs_store_t *b) {
	brs_buf_t da = BRS_BUF_INIT, db = BRS_BUF_INIT;
	bool same = dump(a, &da) >= 0 && dump(b, &db) >= 0 && !strcmp((char *)da.data, (char *)db.data);
	if (!same)
		fprintf(stderr, "  a:\n%s  b:\n%s", da.data ? (char *)da.data : "", db.data ? (char *)db.data : "");
	brs_buf_free(&da);
	brs_buf_free(&db);
	return same;
}

static bool has_text(brs_store_t *s, const brs_id_t *n, const char *want) {
	char t[512];
	if (text_of(s, n, t, sizeof t) < 0)
		return false;
	if (strstr(t, want))
		return true;
	fprintf(stderr, "  [%s] lacks [%s]\n", t, want);
	return false;
}

TEST(fork_rehome) {
	struct peer_t a, b;
	CHECK_OK(peer_open(&a, "lib.db"));
	CHECK_OK(peer_open(&b, NULL));
	char db[300], bak[300], bak2[300];
	snprintf(db, sizeof db, "%s/lib.db", a.dir);
	snprintf(bak, sizeof bak, "%s/backup.db", a.dir);
	snprintf(bak2, sizeof bak2, "%s/backup2.db", a.dir);
	const uint64_t old = brs_store_device(a.s);
	brs_id_t n1, n2, n3, n4, n5;
	CHECK_OK(brs_store_note_create(a.s, NULL, "спільна основа", strlen("спільна основа"), &n1));
	struct seg_t up1, up2, mine, up3, more;
	CHECK_OK(own_seg(a.s, 0, &up1));
	CHECK_OK(brs_store_apply(b.s, up1.ops, up1.n));
	brs_store_close(a.s);
	CHECK_OK(copy_file(db, bak));
	CHECK_OK(reopen_at(&a, db));
	// what the storage gets from a after the backup
	a.now += 1000;
	// the first op after the backup edits n1: its CRDT ids are those the restored copy gives
	// its own edits of n1, so they must be renumbered
	CHECK_OK(edit_doc(a.s, &n1, 0, 0, "з a: "));
	CHECK_OK(brs_store_note_create(a.s, NULL, "втрачена", strlen("втрачена"), &n2));
	CHECK_OK(own_seg(a.s, seg_last(&up1), &up2));
	CHECK_OK(brs_store_apply(b.s, up2.ops, up2.n));
	brs_store_close(a.s);

	// restored, and it writes before it syncs: inserts after its own new text, a delete of it,
	// a delete of the old text, a new note
	CHECK_OK(reopen_at(&a, bak));
	a.now += 1000;
	brs_doc_t *d;
	CHECK_OK(brs_doc_open(a.s, &n1, &d));
	struct ui_t ui = {.calls = 0};
	snprintf(ui.text, sizeof ui.text, "%s", brs_doc_text(d, NULL));
	brs_doc_set_listener(d, ui_apply, &ui);
	const size_t len = brs_doc_length(d);
	CHECK_OK(ui_edit(d, &ui, len, 0, " ХY"));
	CHECK_OK(ui_edit(d, &ui, len + 2, 0, "Z")); // between Х and Y: origins in the new text
	CHECK_OK(ui_edit(d, &ui, len - 2, 4, ""));	// "ва Х": one range across the fork point
	CHECK_OK(ui_edit(d, &ui, 0, 8, ""));		// "спільна " goes
	CHECK(doc_is(d, &ui, "осноZY"));
	CHECK_OK(brs_store_note_create(a.s, NULL, "нова", strlen("нова"), &n3));
	CHECK_OK(edit_doc(a.s, &n3, 4, 0, " і ще"));
	CHECK_OK(brs_store_note_pin(a.s, &n1, true));

	// the storage's ops of a: the first part matches, the second forks
	CHECK_OK(brs_store_apply(a.s, up1.ops, up1.n));
	CHECK_EQ_INT(brs_store_apply(a.s, up2.ops, up2.n), BRS_ERR_CONFLICT);
	bool forked = false;
	CHECK_OK(brs_store_diverged(a.s, &forked));
	CHECK(forked);
	CHECK_EQ_INT(own_seg(a.s, 0, &mine), BRS_ERR_CONFLICT);
	free(mine.ops);
	free(mine.data);
	brs_buf_t snap = BRS_BUF_INIT;
	CHECK_EQ_INT(brs_store_snapshot_export(a.s, &snap, NULL), BRS_ERR_CONFLICT);
	CHECK_EQ_INT(brs_store_apply(a.s, up1.ops, up1.n), BRS_ERR_CONFLICT);
	// it stays forked across a restart
	brs_doc_close(d);
	brs_store_close(a.s);
	CHECK_OK(reopen_at(&a, bak));
	CHECK_OK(brs_store_diverged(a.s, &forked));
	CHECK(forked);
	CHECK_OK(brs_doc_open(a.s, &n1, &d));
	snprintf(ui.text, sizeof ui.text, "%s", brs_doc_text(d, NULL));
	brs_doc_set_listener(d, ui_apply, &ui);

	uint64_t dev;
	CHECK_OK(brs_store_rehome(a.s, &dev));
	CHECK(dev > old);
	CHECK_EQ_U64(brs_store_device(a.s), dev);
	CHECK_OK(brs_store_diverged(a.s, &forked));
	CHECK(!forked);
	CHECK_EQ_INT(brs_store_rehome(a.s, &dev), BRS_ERR_STATE);
	CHECK(doc_is(d, &ui, "осноZY"));
	CHECK(has_text(a.s, &n3, "нова і ще"));
	// the storage's ops of the old id come in like another device's; the own ones go out
	CHECK_OK(brs_store_apply(a.s, up1.ops, up1.n));
	CHECK_OK(brs_store_apply(a.s, up2.ops, up2.n));
	CHECK(doc_is(d, &ui, "з a: осноZY"));
	CHECK_OK(own_seg(a.s, 0, &mine));
	CHECK(mine.n > 0 && mine.ops[0].device == dev && mine.ops[0].seq == 1);
	CHECK_OK(brs_store_apply(b.s, mine.ops, mine.n));
	CHECK(same_state(a.s, b.s));
	CHECK(has_text(b.s, &n2, "втрачена"));
	CHECK(has_text(b.s, &n3, "нова і ще"));
	CHECK(has_text(b.s, &n1, "з a: осноZY"));
	// the document goes on under the new id
	CHECK_OK(ui_edit(d, &ui, 0, 0, "!"));
	brs_doc_close(d);
	struct seg_t tail;
	CHECK_OK(own_seg(a.s, seg_last(&mine), &tail));
	CHECK_OK(brs_store_apply(b.s, tail.ops, tail.n));
	CHECK(has_text(b.s, &n1, "!з a: осноZY"));

	// later the same again, under the new id: a second rehome
	brs_store_close(a.s);
	CHECK_OK(copy_file(bak, bak2));
	CHECK_OK(reopen_at(&a, bak));
	a.now += 1000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "четверта", strlen("четверта"), &n4));
	CHECK_OK(own_seg(a.s, seg_last(&tail), &up3));
	CHECK_OK(brs_store_apply(b.s, up3.ops, up3.n));
	brs_store_close(a.s);
	CHECK_OK(reopen_at(&a, bak2));
	a.now += 1000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "п'ята, довга назва", strlen("п'ята, довга назва"), &n5));
	// it wrote more than the storage has: the engine asks for what follows the storage's
	CHECK_EQ_INT(own_seg(a.s, seg_last(&up3), &more), BRS_ERR_CONFLICT);
	free(more.ops);
	free(more.data);
	uint64_t dev2;
	CHECK_OK(brs_store_rehome(a.s, &dev2));
	CHECK(dev2 > dev);
	CHECK_OK(brs_store_apply(a.s, up3.ops, up3.n));
	CHECK_OK(own_seg(a.s, 0, &more));
	CHECK_OK(brs_store_apply(b.s, more.ops, more.n));
	CHECK(same_state(a.s, b.s));
	CHECK(has_text(a.s, &n4, "четверта"));
	CHECK(has_text(b.s, &n5, "п'ята"));

	brs_buf_free(&snap);
	seg_free(&up1);
	seg_free(&up2);
	seg_free(&mine);
	seg_free(&tail);
	seg_free(&up3);
	seg_free(&more);
	peer_close(&a);
	peer_close(&b);
}

int main(void) {
	RUN(open_reopen);
	RUN(folders_crud);
	RUN(notes_crud);
	RUN(events);
	RUN(tags_folding);
	RUN(search_hits);
	RUN(doc_edit_undo_redo);
	RUN(doc_remote_and_undo);
	RUN(doc_tasks_spans);
	RUN(doc_long_note);
	RUN(lww_conflicts);
	RUN(duplicate_folders_merge);
	RUN(random_convergence);
	RUN(snapshot_merge);
	RUN(blobs);
	RUN(purge_after_30_days);
	RUN(listener_writes);
	RUN(folder_count_events);
	RUN(updated_is_content);
	RUN(snapshot_version_1);
	RUN(sort_orders);
	RUN(note_dates);
	RUN(note_dates_snapshot_2);
	RUN(note_dates_sync);
	RUN(first_image);
	RUN(blob_cache_trim);
	RUN(migrate_from_1);
	RUN(migrate_from_2);
	RUN(trash_timer);
	RUN(purge_and_restore);
	RUN(merge_into_deleted_folder);
	RUN(doc_undo_deletes);
	RUN(restored_backup);
	RUN(search_index_rebuilt);
	RUN(far_clock);
	RUN(rebuild_after_snapshot);
	RUN(blob_tie_unsigned);
	RUN(fork_rehome);
	return test_summary();
}
