#include <dirent.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "store/store.h"
#include "sync/sync.h"
#include "test.h"


/* =========================================================
 * stores that sync through the real engine and a storage in memory
 * ========================================================= */

static const uint8_t KEY[BRS_KEY_BYTES] = {9, 8, 7, 6, 5, 4, 3, 2, 1};

#define T0 1765000000000ull

struct obj_t {
	char *path;
	brs_buf_t data;
};

// a "dumb" storage: objects by path
struct storage_t {
	struct obj_t *o;
	size_t n, cap;
};

static struct obj_t *find(struct storage_t *st, const char *path) {
	for (size_t i = 0; i < st->n; i++)
		if (!strcmp(st->o[i].path, path))
			return &st->o[i];
	return NULL;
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

static int write_file(const char *path, const void *data, size_t len) {
	FILE *f = fopen(path, "wb");
	if (!f)
		return BRS_ERR_IO;
	const bool ok = fwrite(data, 1, len, f) == len;
	return fclose(f) == 0 && ok ? BRS_OK : BRS_ERR_IO;
}

// perform one request; resp points into st or into entries
static void perform(struct storage_t *st, const struct brs_req_t *req, struct brs_resp_t *resp, struct brs_list_entry_t **entries) {
	memset(resp, 0, sizeof *resp);
	struct obj_t *o = req->path ? find(st, req->path) : NULL;
	switch (req->kind) {
	case BRS_REQ_GET:
		if (!o)
			resp->status = 404;
		else if (req->save_path)
			resp->status = write_file(req->save_path, o->data.data, o->data.len) == BRS_OK ? 200 : 0;
		else {
			resp->status   = 200;
			resp->body	   = o->data.data;
			resp->body_len = o->data.len;
		}
		break;
	case BRS_REQ_PUT:
		if (o && req->create_only) {
			resp->status = 412;
			break;
		}
		if (!o) {
			if (st->n == st->cap) {
				st->cap = st->cap ? st->cap * 2 : 32;
				st->o	= realloc(st->o, st->cap * sizeof *st->o);
			}
			o		= &st->o[st->n++];
			o->path = strdup(req->path);
			brs_buf_init(&o->data);
		}
		brs_buf_reset(&o->data);
		if (req->body_path)
			read_file(req->body_path, &o->data);
		else
			brs_buf_append(&o->data, req->body, req->body_len);
		resp->status = 200;
		break;
	case BRS_REQ_DELETE:
		if (o) {
			free(o->path);
			brs_buf_free(&o->data);
			*o = st->o[--st->n];
		}
		resp->status = 204;
		break;
	case BRS_REQ_LIST: {
		const size_t plen = strlen(req->path);
		*entries		  = calloc(st->n + 1, sizeof **entries);
		size_t n		  = 0;
		for (size_t i = 0; i < st->n; i++) {
			if (strncmp(st->o[i].path, req->path, plen) != 0)
				continue;
			const char *rest  = st->o[i].path + plen;
			const char *slash = strchr(rest, '/');
			char *name		  = slash ? strndup(rest, (size_t)(slash - rest + 1)) : strdup(rest);
			bool dup		  = false;
			for (size_t j = 0; j < n && !dup; j++)
				dup = !strcmp((*entries)[j].name, name);
			if (dup) {
				free(name);
				continue;
			}
			(*entries)[n++] = (struct brs_list_entry_t){name, slash ? 0 : st->o[i].data.len, NULL};
		}
		resp->status	= 200;
		resp->entries	= *entries;
		resp->n_entries = n;
		break;
	}
	case BRS_REQ_NOTIFY:
		resp->status = 204;
		break;
	}
}

static void storage_free(struct storage_t *st) {
	for (size_t i = 0; i < st->n; i++) {
		free(st->o[i].path);
		brs_buf_free(&st->o[i].data);
	}
	free(st->o);
}

struct dev_t {
	brs_store_t *s;
	brs_sync_t *sync;
	struct brs_sync_host_t host;
	uint64_t now;
	char dir[256];
};

static uint64_t dev_clock(void *arg) { return ((struct dev_t *)arg)->now; }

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

static int dev_open(struct dev_t *d) {
	memset(d, 0, sizeof *d);
	d->now			= T0;
	const char *tmp = getenv("TMPDIR");
	snprintf(d->dir, sizeof d->dir, "%s/brs-sync-XXXXXX", tmp && *tmp ? tmp : "/tmp");
	if (!mkdtemp(d->dir))
		return BRS_ERR_IO;
	char db[300];
	snprintf(db, sizeof db, "%s/lib.db", d->dir);
	const struct brs_store_cfg_t cfg = {.path = db, .master_key = KEY, .wall_ms = dev_clock, .clock_arg = d};
	BRS_TRY(brs_store_open(&cfg, &d->s));
	brs_store_host(d->s, &d->host);
	const struct brs_sync_cfg_t scfg = {.master_key = KEY, .device = brs_store_device(d->s), .host = &d->host};
	return brs_sync_new(&d->sync, &scfg);
}

static void dev_close(struct dev_t *d) {
	brs_sync_free(d->sync);
	brs_store_close(d->s);
	rm_rf(d->dir);
}

// one round, requests performed one at a time
static int round_trip(struct dev_t *d, struct storage_t *st, unsigned flags) {
	BRS_TRY(brs_sync_begin(d->sync, flags));
	for (;;) {
		struct brs_req_t req;
		int rc = brs_sync_next(d->sync, &req);
		if (rc == BRS_DONE)
			break;
		BRS_TRY(rc);
		struct brs_resp_t resp;
		struct brs_list_entry_t *entries = NULL;
		perform(st, &req, &resp, &entries);
		rc = brs_sync_complete(d->sync, req.id, &resp);
		if (entries) {
			for (size_t i = 0; i < resp.n_entries; i++)
				free((char *)entries[i].name);
			free(entries);
		}
		BRS_TRY(rc);
	}
	return brs_sync_result(d->sync, NULL);
}

static int text_of(brs_store_t *s, const brs_id_t *id, char *out, size_t cap) {
	brs_buf_t b = BRS_BUF_INIT;
	int rc		= brs_store_note_text(s, id, &b);
	if (rc >= 0)
		snprintf(out, cap, "%.*s", (int)b.len, b.data ? (const char *)b.data : "");
	brs_buf_free(&b);
	return rc;
}

static int count_notes(void *arg, const struct brs_note_info_t *n) {
	(*(size_t *)arg)++;
	return 0;
}


/* =========================================================
 * tests
 * ========================================================= */

TEST(sync_through_engine) {
	struct storage_t st = {0};
	struct dev_t a, b, c;
	CHECK_OK(dev_open(&a));
	CHECK_OK(dev_open(&b));
	CHECK_OK(dev_open(&c));

	// a writes, b pulls
	brs_id_t f, n;
	CHECK_OK(brs_store_folder_create(a.s, "Робота", &f));
	CHECK_OK(brs_store_note_create(a.s, &f, "план #робота", strlen("план #робота"), &n));
	char path[300];
	snprintf(path, sizeof path, "%s/scan.png", a.dir);
	uint8_t data[70000];
	for (size_t i = 0; i < sizeof data; i++)
		data[i] = (uint8_t)(i ^ (i >> 8));
	CHECK_OK(write_file(path, data, sizeof data));
	brs_id_t blob;
	CHECK_OK(brs_store_blob_add(a.s, path, "image/png", "scan.png", NULL, 10, 10, &blob));
	char hex[33], text[256];
	brs_id_hex(&blob, hex);
	brs_doc_t *d;
	CHECK_OK(brs_doc_open(a.s, &n, &d));
	snprintf(text, sizeof text, "\n![скан](blob:%s)", hex);
	CHECK_OK(brs_doc_edit(d, brs_doc_length(d), 0, text, strlen(text)));
	brs_doc_close(d);
	CHECK_OK(round_trip(&a, &st, BRS_SYNC_ALL));
	CHECK_OK(round_trip(&b, &st, BRS_SYNC_ALL));
	CHECK_OK(text_of(b.s, &n, text, sizeof text));
	CHECK(strncmp(text, "план #робота\n![скан](blob:", strlen("план #робота\n![скан](blob:")) == 0);
	brs_buf_t opened = BRS_BUF_INIT, got = BRS_BUF_INIT;
	CHECK_OK(brs_store_blob_open(b.s, &blob, &opened));
	CHECK_OK(read_file((char *)opened.data, &got));
	CHECK(got.len == sizeof data && memcmp(got.data, data, sizeof data) == 0);

	// both edit the note at once, b's doc stays open through the sync
	CHECK_OK(brs_doc_open(b.s, &n, &d));
	CHECK_OK(brs_doc_edit(d, 0, 0, "Б: ", strlen("Б: ")));
	brs_doc_t *da;
	CHECK_OK(brs_doc_open(a.s, &n, &da));
	CHECK_OK(brs_doc_edit(da, 4, 0, " на тиждень", strlen(" на тиждень")));
	brs_doc_close(da);
	CHECK_OK(brs_store_note_pin(a.s, &n, true));
	CHECK_OK(round_trip(&a, &st, BRS_SYNC_ALL));
	CHECK_OK(round_trip(&b, &st, BRS_SYNC_ALL));
	CHECK_OK(round_trip(&a, &st, BRS_SYNC_ALL));
	char ta[256], tb[256];
	CHECK_OK(text_of(a.s, &n, ta, sizeof ta));
	CHECK_OK(text_of(b.s, &n, tb, sizeof tb));
	CHECK_EQ_STR(ta, tb);
	CHECK(strncmp(ta, "Б: план на тиждень", strlen("Б: план на тиждень")) == 0);
	CHECK_EQ_STR(brs_doc_text(d, NULL), tb);
	brs_doc_close(d);

	// a third device joins later: compaction may have made a snapshot; it gets everything
	for (int k = 0; k < 5; k++) {
		a.now += 3600 * 1000;
		CHECK_OK(brs_store_note_create(a.s, NULL, "ще", strlen("ще"), NULL));
		CHECK_OK(round_trip(&a, &st, BRS_SYNC_ALL));
	}
	CHECK_OK(round_trip(&c, &st, BRS_SYNC_ALL));
	size_t na = 0, nc = 0;
	CHECK_OK(brs_store_notes(a.s, NULL, count_notes, &na));
	CHECK_OK(brs_store_notes(c.s, NULL, count_notes, &nc));
	CHECK_EQ_INT(na, 6);
	CHECK_EQ_INT(nc, na);
	char tc[256];
	CHECK_OK(text_of(c.s, &n, tc, sizeof tc));
	CHECK_EQ_STR(tc, ta);
	brs_buf_reset(&opened);
	CHECK_OK(brs_store_blob_open(c.s, &blob, &opened));

	// nothing new: a round sends nothing
	CHECK_OK(round_trip(&c, &st, BRS_SYNC_ALL));
	struct brs_sync_stats_t stats;
	CHECK_OK(round_trip(&b, &st, BRS_SYNC_ALL));
	CHECK_OK(round_trip(&b, &st, BRS_SYNC_ALL));
	CHECK_OK(brs_sync_result(b.sync, &stats));
	CHECK_EQ_U64(stats.ops_sent, 0);
	CHECK_EQ_U64(stats.ops_applied, 0);

	brs_buf_free(&opened);
	brs_buf_free(&got);
	dev_close(&a);
	dev_close(&b);
	dev_close(&c);
	storage_free(&st);
}

static int copy_file(const char *from, const char *to) {
	brs_buf_t b = BRS_BUF_INIT;
	int rc		= read_file(from, &b);
	if (rc >= 0)
		rc = write_file(to, b.data, b.len);
	brs_buf_free(&b);
	return rc;
}

// the store and the engine stop, as the app does
static void dev_stop(struct dev_t *d) {
	brs_sync_free(d->sync);
	brs_store_close(d->s);
	d->sync = NULL;
	d->s	= NULL;
}

// and start again on the database at db (the engine's state is in it too)
static int dev_start(struct dev_t *d, const char *db) {
	const struct brs_store_cfg_t cfg = {.path = db, .master_key = KEY, .wall_ms = dev_clock, .clock_arg = d};
	BRS_TRY(brs_store_open(&cfg, &d->s));
	brs_store_host(d->s, &d->host);
	const struct brs_sync_cfg_t scfg = {.master_key = KEY, .device = brs_store_device(d->s), .host = &d->host};
	return brs_sync_new(&d->sync, &scfg);
}

TEST(restored_from_backup) {
	// a's database comes back from a backup made before its last upload: the engine brings the
	// lost own ops back, and new ones take the seqs after them
	struct storage_t st = {0};
	struct dev_t a, b;
	CHECK_OK(dev_open(&a));
	CHECK_OK(dev_open(&b));
	char db[300], bak[300];
	snprintf(db, sizeof db, "%s/lib.db", a.dir);
	snprintf(bak, sizeof bak, "%s/backup.db", a.dir);
	brs_id_t n1, n2, n3;
	CHECK_OK(brs_store_note_create(a.s, NULL, "один", strlen("один"), &n1));
	CHECK_OK(round_trip(&a, &st, BRS_SYNC_ALL));
	dev_stop(&a);
	CHECK_OK(copy_file(db, bak));
	CHECK_OK(dev_start(&a, db));
	a.now += 60000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "два", strlen("два"), &n2));
	CHECK_OK(round_trip(&a, &st, BRS_SYNC_ALL));
	CHECK_OK(round_trip(&b, &st, BRS_SYNC_ALL));
	// restored: "два" is gone from the database, the storage has it
	dev_stop(&a);
	CHECK_OK(dev_start(&a, bak));
	CHECK_OK(round_trip(&a, &st, BRS_SYNC_ALL));
	char t[64];
	CHECK_OK(text_of(a.s, &n2, t, sizeof t));
	CHECK_EQ_STR(t, "два");
	a.now += 60000;
	CHECK_OK(brs_store_note_create(a.s, NULL, "три", strlen("три"), &n3));
	CHECK_OK(round_trip(&a, &st, BRS_SYNC_ALL));
	CHECK_OK(round_trip(&b, &st, BRS_SYNC_ALL));
	CHECK_OK(text_of(b.s, &n3, t, sizeof t));
	CHECK_EQ_STR(t, "три");
	size_t na = 0, nb = 0;
	CHECK_OK(brs_store_notes(a.s, NULL, count_notes, &na));
	CHECK_OK(brs_store_notes(b.s, NULL, count_notes, &nb));
	CHECK_EQ_INT(na, 3);
	CHECK_EQ_INT(nb, 3);
	dev_close(&a);
	dev_close(&b);
	storage_free(&st);
}

TEST(fork_through_engine) {
	// a's database comes back from a backup and writes before it syncs: the round ends with
	// BRS_ERR_CONFLICT before anything goes up; a moves to a new id, its engine is made again,
	// and every device ends with both histories
	struct storage_t st = {0};
	struct dev_t a, b;
	CHECK_OK(dev_open(&a));
	CHECK_OK(dev_open(&b));
	char db[300], bak[300];
	snprintf(db, sizeof db, "%s/lib.db", a.dir);
	snprintf(bak, sizeof bak, "%s/backup.db", a.dir);
	brs_id_t n1, n2, n3;
	CHECK_OK(brs_store_note_create(a.s, NULL, "спільна", strlen("спільна"), &n1));
	CHECK_OK(round_trip(&a, &st, BRS_SYNC_ALL));
	dev_stop(&a);
	CHECK_OK(copy_file(db, bak));
	CHECK_OK(dev_start(&a, db));
	a.now += 60000;
	brs_doc_t *d;
	CHECK_OK(brs_doc_open(a.s, &n1, &d));
	CHECK_OK(brs_doc_edit(d, 0, 0, "з a: ", strlen("з a: ")));
	brs_doc_close(d);
	CHECK_OK(brs_store_note_create(a.s, NULL, "з копії, що згоріла", strlen("з копії, що згоріла"), &n2));
	CHECK_OK(round_trip(&a, &st, BRS_SYNC_ALL));
	CHECK_OK(round_trip(&b, &st, BRS_SYNC_ALL));

	dev_stop(&a);
	CHECK_OK(dev_start(&a, bak));
	a.now += 60000;
	CHECK_OK(brs_doc_open(a.s, &n1, &d));
	CHECK_OK(brs_doc_edit(d, brs_doc_length(d), 0, " і тут", strlen(" і тут")));
	brs_doc_close(d);
	CHECK_OK(brs_store_note_create(a.s, NULL, "після відновлення", strlen("після відновлення"), &n3));
	const uint64_t old = brs_store_device(a.s);
	CHECK_EQ_INT(round_trip(&a, &st, BRS_SYNC_ALL), BRS_ERR_CONFLICT);
	bool forked = false;
	CHECK_OK(brs_store_diverged(a.s, &forked));
	CHECK(forked);
	CHECK_EQ_INT(round_trip(&a, &st, BRS_SYNC_ALL), BRS_ERR_CONFLICT); // until it moves
	uint64_t dev;
	CHECK_OK(brs_store_rehome(a.s, &dev));
	CHECK(dev > old);
	brs_sync_free(a.sync);
	brs_store_host(a.s, &a.host);
	const struct brs_sync_cfg_t scfg = {.master_key = KEY, .device = dev, .host = &a.host};
	CHECK_OK(brs_sync_new(&a.sync, &scfg));
	CHECK_OK(round_trip(&a, &st, BRS_SYNC_ALL));
	CHECK_OK(round_trip(&b, &st, BRS_SYNC_ALL));
	CHECK_OK(round_trip(&a, &st, BRS_SYNC_ALL));
	char ta[256], tb[256];
	CHECK_OK(text_of(a.s, &n1, ta, sizeof ta));
	CHECK_OK(text_of(b.s, &n1, tb, sizeof tb));
	CHECK_EQ_STR(ta, "з a: спільна і тут");
	CHECK_EQ_STR(tb, ta);
	CHECK_OK(text_of(a.s, &n2, ta, sizeof ta));
	CHECK_EQ_STR(ta, "з копії, що згоріла");
	CHECK_OK(text_of(b.s, &n3, tb, sizeof tb));
	CHECK_EQ_STR(tb, "після відновлення");
	size_t na = 0, nb = 0;
	CHECK_OK(brs_store_notes(a.s, NULL, count_notes, &na));
	CHECK_OK(brs_store_notes(b.s, NULL, count_notes, &nb));
	CHECK_EQ_INT(na, 3);
	CHECK_EQ_INT(nb, 3);
	dev_close(&a);
	dev_close(&b);
	storage_free(&st);
}

int main(void) {
	RUN(sync_through_engine);
	RUN(restored_from_backup);
	RUN(fork_through_engine);
	return test_summary();
}
