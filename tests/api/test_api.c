#include <pthread.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "test.h"

#include "api/api.h"
#include "util/buf.h"
#include "util/common.h"
#include "util/utf8.h"


/* =========================================================
 * helpers
 * ========================================================= */

static char tmp_dir[256];
static uint8_t key[BRS_KEY_LEN];
static uint64_t now_ms = 1765843200000; // 2025-12-16

static uint64_t test_clock(void) { return now_ms; }

static brs_lib_t *open_lib(const char *name) {
	char path[512];
	snprintf(path, sizeof path, "%s/%s.db", tmp_dir, name);
	const struct brs_lib_cfg_t cfg = {.path = path, .key = key, .device_name = name, .clock = test_clock};
	brs_lib_t *lib				   = NULL;
	const int rc				   = brs_lib_open(&cfg, &lib);
	if (rc != BRS_OK)
		fprintf(stderr, "  brs_lib_open(%s): %s\n", name, brs_strerror(rc));
	return lib;
}

// every op of `from` (own and those it applied) goes to `to`, as sync would carry them
struct ops_t {
	brs_buf_t data;
	struct brs_op_t *ops;
	size_t n, cap;
	size_t *offsets;
};

static int collect(void *arg, const struct brs_op_t *op) {
	struct ops_t *o = arg;
	if (o->n == o->cap) {
		o->cap	   = o->cap ? o->cap * 2 : 64;
		o->ops	   = realloc(o->ops, o->cap * sizeof *o->ops);
		o->offsets = realloc(o->offsets, o->cap * sizeof *o->offsets);
	}
	o->offsets[o->n] = o->data.len;
	o->ops[o->n++]	 = *op;
	return brs_buf_append(&o->data, op->data, op->len);
}

static void transfer(brs_lib_t *from, brs_lib_t *to, uint64_t *after) {
	struct ops_t o = {.data = BRS_BUF_INIT};
	CHECK_OK(brs_store_own_ops(from->store, *after, collect, &o));
	for (size_t i = 0; i < o.n; i++) {
		o.ops[i].data = o.data.data + o.offsets[i];
		*after		  = o.ops[i].seq + o.ops[i].span - 1;
	}
	if (o.n)
		CHECK_EQ_INT(brs_store_apply(to->store, o.ops, o.n), BRS_OK);
	brs_buf_free(&o.data);
	free(o.ops);
	free(o.offsets);
}

static int copy_note(void *arg, const struct brs_note_t *n) {
	struct brs_note_t *out = arg;
	free((char *)out->title);
	free((char *)out->snippet);
	*out		 = *n;
	out->title	 = strdup(n->title);
	out->snippet = strdup(n->snippet ? n->snippet : "");
	out->id = out->folder = NULL;
	return 0;
}

static int count_note(void *arg, const struct brs_note_t *n) {
	(*(int *)arg)++;
	return 0;
}


/* =========================================================
 * keys and the library
 * ========================================================= */

TEST(keys) {
	uint8_t k[BRS_KEY_LEN], back[BRS_KEY_LEN];
	brs_key_generate(k);
	char text[80];
	CHECK_OK(brs_key_to_recovery(k, text, sizeof text));
	CHECK_EQ_INT((int)strlen(text), BRS_RECOVERY_LEN);
	CHECK_OK(brs_key_from_recovery(text, back));
	CHECK(!memcmp(back, k, sizeof k));
	char small[64];
	CHECK_EQ_INT(brs_key_to_recovery(k, small, sizeof small), BRS_ERR_RANGE);
	text[3] = text[3] == '0' ? '1' : '0';
	CHECK_EQ_INT(brs_key_from_recovery(text, back), BRS_ERR_INVALID);
}

// the QR code of a second device: key and storage, no credentials
TEST(pairing) {
	uint8_t k[BRS_KEY_LEN], back[BRS_KEY_LEN];
	brs_key_generate(k);
	char text[512], uri[256];
	CHECK_OK(brs_pairing_encode(k, "s3://AKIA:s3cr%2Ft@bucket/notes?endpoint=https://x.r2.cloudflarestorage.com&region=auto", text,
			sizeof text));
	CHECK(!strncmp(text, "beresta:1:", 10));
	CHECK(strstr(text, "AKIA") == NULL && strstr(text, "s3cr") == NULL);
	CHECK_EQ_INT((int)strcspn(text + 10, ":"), 55);
	CHECK_OK(brs_pairing_decode(text, back, uri, sizeof uri));
	CHECK(!memcmp(k, back, sizeof k));
	CHECK_EQ_STR(uri, "s3://bucket/notes?endpoint=https://x.r2.cloudflarestorage.com&region=auto");

	// a path in Cyrillic, an '@' after the authority, a scanner's newline, any case of the prefix
	const char *webdav = "webdavs://cloud.example.org/remote.php/dav/files/я@дім/Нотатки";
	CHECK_OK(brs_pairing_encode(k, webdav, text, sizeof text));
	for (const char *p = text; *p; p++)
		CHECK((unsigned char)*p < 0x80 && *p != ' ' && *p != '?' && *p != '#');
	char loud[520];
	snprintf(loud, sizeof loud, "  BERESTA%s\n", text + 7);
	memset(back, 0, sizeof back);
	CHECK_OK(brs_pairing_decode(loud, back, uri, sizeof uri));
	CHECK_EQ_STR(uri, webdav);
	CHECK(!memcmp(k, back, sizeof k));

	// the key alone
	CHECK_OK(brs_pairing_encode(k, NULL, text, sizeof text));
	CHECK_EQ_INT((int)strlen(text), 10 + 55);
	strcpy(uri, "x");
	CHECK_OK(brs_pairing_decode(text, back, uri, sizeof uri));
	CHECK_EQ_STR(uri, "");
	CHECK_OK(brs_pairing_decode(text, back, NULL, 0));

	// damaged, newer, too small, not one at all
	CHECK_OK(brs_pairing_encode(k, "dir:/x", text, sizeof text));
	const char was = text[20];
	text[20]	   = was == '0' ? '1' : '0';
	CHECK_EQ_INT(brs_pairing_decode(text, back, uri, sizeof uri), BRS_ERR_INVALID);
	text[20] = was;
	CHECK_OK(brs_pairing_decode(text, back, uri, sizeof uri));
	text[8] = '2';
	CHECK_EQ_INT(brs_pairing_decode(text, back, uri, sizeof uri), BRS_ERR_VERSION);
	text[8] = '1';
	CHECK_EQ_INT(brs_pairing_decode(text, back, uri, 6), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_pairing_encode(k, "dir:/x", text, 66), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_pairing_decode("https://example.org", back, uri, sizeof uri), BRS_ERR_INVALID);
	char bad[512];
	snprintf(bad, sizeof bad, "%.*s:dir%%2", 65, text);
	CHECK_EQ_INT(brs_pairing_decode(bad, back, uri, sizeof uri), BRS_ERR_INVALID);
	snprintf(bad, sizeof bad, "%.*s:dir%%00", 65, text);
	CHECK_EQ_INT(brs_pairing_decode(bad, back, uri, sizeof uri), BRS_ERR_INVALID);
	snprintf(bad, sizeof bad, "%.*s:%%FF", 65, text);
	CHECK_EQ_INT(brs_pairing_decode(bad, back, uri, sizeof uri), BRS_ERR_INVALID);
	// the longest URI fits the documented size
	char long_uri[200];
	memset(long_uri, ' ', sizeof long_uri - 1);
	long_uri[sizeof long_uri - 1] = 0;
	char longest[67 + 3 * sizeof long_uri];
	CHECK_OK(brs_pairing_encode(k, long_uri, longest, 67 + 3 * strlen(long_uri)));
	CHECK_OK(brs_pairing_decode(longest, back, uri, sizeof uri));
	CHECK_EQ_STR(uri, long_uri);
}

TEST(wrong_key) {
	brs_lib_t *lib = open_lib("wrongkey");
	CHECK(lib);
	brs_lib_close(lib);
	uint8_t other[BRS_KEY_LEN];
	brs_key_generate(other);
	char path[512];
	snprintf(path, sizeof path, "%s/wrongkey.db", tmp_dir);
	const struct brs_lib_cfg_t cfg = {.path = path, .key = other};
	brs_lib_t *bad				   = NULL;
	CHECK_EQ_INT(brs_lib_open(&cfg, &bad), BRS_ERR_CRYPTO);
	CHECK(bad == NULL);
}


/* =========================================================
 * folders, notes, tags, search
 * ========================================================= */

struct folders_t {
	int n;
	char ids[8][BRS_ID_LEN + 1];
	char names[8][64];
	uint32_t notes[8];
};

static int list_folder(void *arg, const struct brs_folder_t *f) {
	struct folders_t *fs = arg;
	if (fs->n < 8) {
		snprintf(fs->ids[fs->n], sizeof fs->ids[0], "%s", f->id);
		snprintf(fs->names[fs->n], sizeof fs->names[0], "%s", f->name);
		fs->notes[fs->n] = f->notes;
	}
	fs->n++;
	return 0;
}

TEST(folders_and_notes) {
	brs_lib_t *lib = open_lib("notes");
	CHECK(lib);
	char work[BRS_ID_LEN + 1], note[BRS_ID_LEN + 1];
	CHECK_OK(brs_folder_create(lib, "Робота", work));
	CHECK_EQ_INT(brs_folder_create(lib, "РОБОТА", note), BRS_ERR_CONFLICT);
	CHECK_EQ_INT(brs_folder_rename(lib, "", "x"), BRS_ERR_INVALID);
	CHECK_OK(brs_note_create(lib, work, "# Список покупок\nмолоко, хліб #дім\n- [ ] кава\n- [x] чай", note));

	struct folders_t fs = {0};
	CHECK_OK(brs_folders(lib, list_folder, &fs));
	CHECK_EQ_INT(fs.n, 2);
	CHECK_EQ_STR(fs.ids[0], "");
	CHECK_EQ_STR(fs.ids[1], work);
	CHECK_EQ_STR(fs.names[1], "Робота");
	CHECK_EQ_INT((int)fs.notes[1], 1);

	struct brs_note_t n = {0};
	CHECK_OK(brs_note_get(lib, note, copy_note, &n));
	CHECK_EQ_STR(n.title, "Список покупок");
	CHECK_EQ_INT((int)n.tasks_total, 2);
	CHECK_EQ_INT((int)n.tasks_done, 1);
	CHECK(!n.pinned && !n.trashed);
	CHECK_EQ_U64((uint64_t)n.created, now_ms);

	int count							 = 0;
	const struct brs_note_query_t by_tag = {.tag = "ДІМ"};
	CHECK_OK(brs_notes(lib, &by_tag, count_note, &count));
	CHECK_EQ_INT(count, 1);

	// search: a prefix of a word in the body, the snippet marks it
	CHECK_OK(brs_search(lib, "хлі", 10, copy_note, &n));
	CHECK(strstr(n.snippet, "\x02хліб\x03") != NULL);
	count = 0;
	CHECK_OK(brs_search(lib, "   ", 10, count_note, &count));
	CHECK_EQ_INT(count, 0);

	// the trash: deleting the folder sends its notes there
	CHECK_OK(brs_folder_delete(lib, work));
	const struct brs_note_query_t trash = {.trash = true};
	count								= 0;
	CHECK_OK(brs_notes(lib, &trash, count_note, &count));
	CHECK_EQ_INT(count, 1);
	CHECK_OK(brs_note_get(lib, note, copy_note, &n));
	CHECK(n.trashed);
	CHECK_EQ_U64((uint64_t)n.trashed_at, now_ms);
	CHECK_OK(brs_note_restore(lib, note));
	CHECK_OK(brs_note_get(lib, note, copy_note, &n));
	CHECK(!n.trashed);

	// purged 30 days after it went to the trash
	CHECK_OK(brs_note_trash(lib, note));
	now_ms += 29ull * 86400 * 1000;
	CHECK_OK(brs_lib_maintain(lib));
	CHECK_OK(brs_note_get(lib, note, copy_note, &n));
	now_ms += 2ull * 86400 * 1000;
	CHECK_OK(brs_lib_maintain(lib));
	CHECK_EQ_INT(brs_note_get(lib, note, copy_note, &n), BRS_ERR_NOTFOUND);

	free((char *)n.title);
	free((char *)n.snippet);
	brs_lib_close(lib);
}


// a list as the UI shows it: titles in order, and what each note says of itself
struct titles_t {
	char text[512]; // "title|title|..."
	char tags[128]; // the tags of the last note: "a,b"
	char image[BRS_ID_LEN + 1];
	int64_t updated, changed;
};

static int list_titles(void *arg, const struct brs_note_t *n) {
	struct titles_t *t = arg;
	const size_t len   = strlen(t->text);
	snprintf(t->text + len, sizeof t->text - len, "%s%s", len ? "|" : "", *n->title ? n->title : "-");
	t->tags[0] = 0;
	for (uint32_t i = 0; i < n->n_tags; i++) {
		const size_t l = strlen(t->tags);
		snprintf(t->tags + l, sizeof t->tags - l, "%s%s", i ? "," : "", n->tags[i]);
	}
	snprintf(t->image, sizeof t->image, "%s", n->first_image ? n->first_image : "");
	t->updated = n->updated;
	t->changed = n->changed;
	return 0;
}

static const char *titles(brs_lib_t *lib, struct brs_note_query_t q, struct titles_t *t) {
	memset(t, 0, sizeof *t);
	const int rc = brs_notes(lib, &q, list_titles, t);
	if (rc < 0)
		snprintf(t->text, sizeof t->text, "error %d", rc);
	return t->text;
}

// what the change callback saw, and what it could do there
struct changes_t {
	brs_lib_t *lib;
	char seen[1024];
	int editor_rc, pin_rc;
	const char *pin; // a note to pin from inside the callback, once
};

static void on_change_log(void *arg, enum brs_change_t change, const char *id) {
	struct changes_t *c = arg;
	const size_t len	= strlen(c->seen);
	if (change == BRS_CHANGE_FOLDER)
		snprintf(c->seen + len, sizeof c->seen - len, "F%s;", id ? id : "?");
	if (c->pin) {
		const char *pin = c->pin;
		c->pin			= NULL;
		brs_editor_t *ed;
		c->editor_rc = brs_editor_open(c->lib, pin, BRS_UNIT_UTF16, &ed);
		c->pin_rc	 = brs_note_pin(c->lib, pin, true);
	}
}

TEST(note_lists) {
	brs_lib_t *lib = open_lib("lists");
	CHECK(lib);
	char work[BRS_ID_LEN + 1], ids[5][BRS_ID_LEN + 1];
	CHECK_OK(brs_folder_create(lib, "Робота", work));
	const char *texts[5] = {"Банан", "ґанок\n#дім", "Гриб\n#Дім #робота", "\n\n", "Абрикос"};
	for (int i = 0; i < 5; i++) {
		now_ms += 1000;
		CHECK_OK(brs_note_create(lib, i < 3 ? work : NULL, texts[i], ids[i]));
	}
	struct titles_t t;
	// the last edited first; the order by title is Ukrainian (ґ after г), untitled last
	CHECK_EQ_STR(titles(lib, (struct brs_note_query_t){0}, &t), "Абрикос|-|Гриб|ґанок|Банан");
	CHECK_EQ_STR(titles(lib, (struct brs_note_query_t){.order = BRS_ORDER_TITLE}, &t), "Абрикос|Банан|Гриб|ґанок|-");
	CHECK_EQ_STR(titles(lib, (struct brs_note_query_t){.order = BRS_ORDER_TITLE, .offset = 1, .limit = 2}, &t), "Банан|Гриб");
	CHECK_EQ_STR(titles(lib, (struct brs_note_query_t){.order = BRS_ORDER_TITLE, .folder = work}, &t), "Банан|Гриб|ґанок");
	CHECK_EQ_STR(titles(lib, (struct brs_note_query_t){.order = (enum brs_note_order_t)7}, &t), "error -2");
	uint32_t count = 0;
	CHECK_OK(brs_note_count(lib, NULL, &count));
	CHECK_EQ_INT((int)count, 5);
	CHECK_OK(brs_note_count(lib, &(struct brs_note_query_t){.folder = work, .limit = 1, .offset = 1}, &count));
	CHECK_EQ_INT((int)count, 3);
	CHECK_OK(brs_note_count(lib, &(struct brs_note_query_t){.tag = "ДІМ"}, &count));
	CHECK_EQ_INT((int)count, 2);
	CHECK_OK(brs_note_count(lib, &(struct brs_note_query_t){.trash = true}, &count));
	CHECK_EQ_INT((int)count, 0);
	// tags as written
	CHECK_OK(brs_note_get(lib, ids[2], list_titles, &t));
	CHECK_EQ_STR(t.tags, "Дім,робота");
	CHECK_EQ_STR(t.image, "");

	// pinning and moving change the note, not its text: the list keeps its order by edits
	const uint64_t made = now_ms - 4000; // the first one
	now_ms += 1000;
	struct changes_t c = {.lib = lib};
	brs_lib_on_change(lib, on_change_log, &c);
	CHECK_OK(brs_note_move(lib, ids[0], NULL));
	CHECK(strstr(c.seen, "F;") != NULL);
	CHECK(strstr(c.seen, work) != NULL);
	CHECK_OK(brs_note_get(lib, ids[0], list_titles, &t));
	CHECK_EQ_U64((uint64_t)t.updated, made);
	CHECK_EQ_U64((uint64_t)t.changed, now_ms);
	CHECK_EQ_STR(titles(lib, (struct brs_note_query_t){.order = BRS_ORDER_CREATED}, &t), "Абрикос|-|Гриб|ґанок|Банан");

	// the change callback may change notes, not edit them
	c.pin = ids[0];
	CHECK_OK(brs_note_create(lib, NULL, "Нова", ids[4]));
	CHECK_EQ_INT(c.editor_rc, BRS_ERR_STATE);
	CHECK_EQ_INT(c.pin_rc, BRS_OK);
	CHECK_EQ_STR(titles(lib, (struct brs_note_query_t){0}, &t), "Банан|Нова|Абрикос|-|Гриб|ґанок");
	brs_lib_on_change(lib, NULL, NULL);
	brs_lib_close(lib);
}


/* =========================================================
 * the editor
 * ========================================================= */

struct remote_t {
	brs_buf_t ui; // the text as the UI keeps it, changed only through the callback (UTF-8, but
				  // positions arrive in the editor's unit)
	enum brs_unit_t unit;
	int calls;
	size_t pos, del, len; // the last change
};

// apply a change given in UTF-16 or code points to a UTF-8 string
static void apply_units(brs_buf_t *b, enum brs_unit_t unit, size_t pos, size_t del, const char *ins, size_t len) {
	const char *s = b->len ? (const char *)b->data : "";
	size_t b0, b1;
	if (unit == BRS_UNIT_UTF16) {
		b0 = brs_utf8_offset(s, b->len, brs_utf16_to_cp(s, b->len, pos));
		b1 = brs_utf8_offset(s, b->len, brs_utf16_to_cp(s, b->len, pos + del));
	} else {
		b0 = brs_utf8_offset(s, b->len, pos);
		b1 = brs_utf8_offset(s, b->len, pos + del);
	}
	brs_buf_t out = BRS_BUF_INIT;
	brs_buf_append(&out, s, b0);
	brs_buf_append(&out, ins, len);
	brs_buf_append(&out, s + b1, b->len - b1);
	brs_buf_cstr(&out);
	brs_buf_free(b);
	*b = out;
}

static void on_remote(void *arg, size_t pos, size_t del, const char *ins, size_t len) {
	struct remote_t *r = arg;
	apply_units(&r->ui, r->unit, pos, del, ins, len);
	r->calls++;
	r->pos = pos;
	r->del = del;
	r->len = len;
}

static void check_ui(brs_editor_t *ed, struct remote_t *r) {
	const char *text;
	size_t len;
	CHECK_OK(brs_editor_text(ed, &text, &len));
	CHECK_EQ_INT((int)len, (int)r->ui.len);
	CHECK(len == r->ui.len && !memcmp(text, r->ui.data, len));
}

TEST(editor_units) {
	brs_lib_t *lib = open_lib("units");
	CHECK(lib);
	char note[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(lib, NULL, "a😀b", note));
	brs_editor_t *ed;
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_UTF16, &ed));
	CHECK_EQ_INT((int)brs_editor_length(ed), 4);
	// the 'b' is at UTF-16 offset 3
	CHECK_OK(brs_editor_replace(ed, 3, 1, "в", strlen("в")));
	const char *text;
	CHECK_OK(brs_editor_text(ed, &text, NULL));
	CHECK_EQ_STR(text, "a😀в");
	CHECK_EQ_INT(brs_editor_replace(ed, 5, 0, "x", 1), BRS_ERR_RANGE);
	// delete the emoji: two UTF-16 units
	CHECK_OK(brs_editor_replace(ed, 1, 2, NULL, 0));
	CHECK_OK(brs_editor_text(ed, &text, NULL));
	CHECK_EQ_STR(text, "aв");
	brs_editor_close(ed);

	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_CODEPOINT, &ed));
	CHECK_EQ_INT((int)brs_editor_length(ed), 2);
	brs_editor_close(ed);
	brs_lib_close(lib);
}

// an editor and the view it keeps in step (its text changes only through the callback, or as
// the user's typing)
struct pane_t {
	brs_editor_t *ed;
	struct remote_t r;
};

static void pane_open(brs_lib_t *lib, const char *note, enum brs_unit_t unit, struct pane_t *p) {
	p->r = (struct remote_t){.ui = BRS_BUF_INIT, .unit = unit};
	CHECK_OK(brs_editor_open(lib, note, unit, &p->ed));
	const char *t;
	size_t len;
	CHECK_OK(brs_editor_text(p->ed, &t, &len));
	brs_buf_append(&p->r.ui, t, len);
	brs_buf_cstr(&p->r.ui);
	brs_editor_on_remote_edit(p->ed, on_remote, &p->r);
}

static void pane_type(struct pane_t *p, size_t pos, size_t del, const char *ins) {
	apply_units(&p->r.ui, p->r.unit, pos, del, ins, strlen(ins));
	CHECK_OK(brs_editor_replace(p->ed, pos, del, ins, strlen(ins)));
}

static void pane_close(struct pane_t *p) {
	brs_editor_close(p->ed);
	brs_buf_free(&p->r.ui);
}

// where needle starts in s, in unit
static size_t unit_of(const char *s, enum brs_unit_t unit, const char *needle) {
	const char *at = strstr(s, needle);
	if (!at)
		return SIZE_MAX; // the calls with it fail
	const size_t b = (size_t)(at - s);
	return unit == BRS_UNIT_UTF16 ? brs_utf16_len(s, b) : brs_utf8_count(s, b);
}

// s[start, end) in unit
static const char *slice(const char *s, enum brs_unit_t unit, size_t start, size_t end, char *out, size_t cap) {
	const size_t len = strlen(s);
	if (unit == BRS_UNIT_UTF16) {
		start = brs_utf16_to_cp(s, len, start);
		end	  = brs_utf16_to_cp(s, len, end);
	}
	const size_t b0 = brs_utf8_offset(s, len, start), b1 = brs_utf8_offset(s, len, end);
	snprintf(out, cap, "%.*s", (int)(b1 - b0), s + b0);
	return out;
}

static const char *text_of(brs_editor_t *ed) {
	const char *t;
	return brs_editor_text(ed, &t, NULL) < 0 ? "(error)" : t;
}

// Return, Tab, formats: made by the core, both views follow, a step of undo each
TEST(editor_commands) {
	brs_lib_t *lib = open_lib("commands");
	CHECK(lib);
	for (int u = 0; u < 2; u++) {
		const enum brs_unit_t unit = u ? BRS_UNIT_CODEPOINT : BRS_UNIT_UTF16, other = u ? BRS_UNIT_UTF16 : BRS_UNIT_CODEPOINT;
		printf("  %s\n", u ? "code points" : "UTF-16");
		char note[BRS_ID_LEN + 1], buf[256];
		struct pane_t a, b;
		size_t caret, s, e;

		// Return in a task list: a new task, then on the empty one the list ends
		CHECK_OK(brs_note_create(lib, NULL, "- [ ] купити 🍞", note));
		pane_open(lib, note, unit, &a);
		pane_open(lib, note, other, &b);
		caret = brs_editor_length(a.ed);
		CHECK_OK(brs_editor_newline(a.ed, caret, &caret));
		CHECK_EQ_STR(text_of(a.ed), "- [ ] купити 🍞\n- [ ] ");
		CHECK_EQ_INT((int)caret, (int)brs_editor_length(a.ed));
		CHECK_EQ_INT(a.r.calls, 1);
		CHECK_EQ_INT(b.r.calls, 1);
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		CHECK_OK(brs_editor_newline(a.ed, caret, &caret));
		CHECK(strstr(text_of(a.ed), "\n- [ ]") == NULL);
		CHECK_EQ_INT((int)caret, (int)brs_editor_length(a.ed));
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_EQ_STR(text_of(a.ed), "- [ ] купити 🍞\n- [ ] ");
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		pane_close(&a);
		pane_close(&b);

		// a plain line is the view's; formats wrap and unwrap
		CHECK_OK(brs_note_create(lib, NULL, "Привіт 👋 світ", note));
		pane_open(lib, note, unit, &a);
		pane_open(lib, note, other, &b);
		caret = brs_editor_length(a.ed);
		CHECK_EQ_INT(brs_editor_newline(a.ed, caret, &caret), BRS_DONE);
		CHECK_EQ_INT((int)caret, (int)brs_editor_length(a.ed));
		CHECK_EQ_INT(a.r.calls, 0);
		s = unit_of(text_of(a.ed), unit, "👋");
		e = s + (unit == BRS_UNIT_UTF16 ? 2 : 1);
		if (unit == BRS_UNIT_UTF16)
			CHECK_EQ_INT(brs_editor_format(a.ed, s + 1, e, BRS_FORMAT_BOLD, NULL, NULL), BRS_ERR_RANGE);
		CHECK_EQ_INT(brs_editor_format(a.ed, e, s, BRS_FORMAT_BOLD, NULL, NULL), BRS_ERR_RANGE);
		CHECK_EQ_INT(brs_editor_format(a.ed, s, e, (enum brs_format_t)42, NULL, NULL), BRS_ERR_INVALID);
		CHECK_OK(brs_editor_format(a.ed, s, e, BRS_FORMAT_BOLD, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), "Привіт **👋** світ");
		CHECK_EQ_STR(slice(text_of(a.ed), unit, s, e, buf, sizeof buf), "👋");
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		CHECK_OK(brs_editor_format(a.ed, s, e, BRS_FORMAT_BOLD, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), "Привіт 👋 світ");
		CHECK_EQ_STR(slice(text_of(a.ed), unit, s, e, buf, sizeof buf), "👋");
		// typing, then a heading: undo takes back the heading only
		brs_editor_break_undo(a.ed);
		pane_type(&a, brs_editor_length(a.ed), 0, "!");
		CHECK_OK(brs_editor_format(a.ed, 0, 0, BRS_FORMAT_HEADING, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), "# Привіт 👋 світ!");
		check_ui(b.ed, &b.r);
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_EQ_STR(text_of(a.ed), "Привіт 👋 світ!");
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		CHECK_EQ_INT(brs_editor_indent(a.ed, 0, 0, NULL, NULL), BRS_DONE);
		pane_close(&a);
		pane_close(&b);

		// Tab and Shift-Tab in a numbered list
		const char *list = "1. один\n2. два 🎉\n3. три";
		CHECK_OK(brs_note_create(lib, NULL, list, note));
		pane_open(lib, note, unit, &a);
		pane_open(lib, note, other, &b);
		s = e = unit_of(list, unit, "два");
		CHECK_OK(brs_editor_indent(a.ed, s, e, &s, &e));
		CHECK(strcmp(text_of(a.ed), list) != 0);
		CHECK(!strncmp(slice(text_of(a.ed), unit, s, brs_editor_length(a.ed), buf, sizeof buf), "два 🎉", strlen("два 🎉")));
		CHECK(s == e);
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		CHECK_OK(brs_editor_outdent(a.ed, s, e, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), list);
		CHECK_EQ_INT((int)s, (int)unit_of(list, unit, "два"));
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		// the first item cannot go deeper: no change, no tab either
		const int calls = a.r.calls;
		CHECK_OK(brs_editor_indent(a.ed, 3, 3, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), list);
		CHECK_EQ_INT(a.r.calls, calls);
		CHECK_EQ_INT((int)s, 3);
		pane_close(&a);
		pane_close(&b);

		// attachment links in each editor's unit
		const char *with = "Фото 🐱 ![кіт](blob:00112233445566778899aabbccddeeff) і [звіт.pdf](blob:ffeeddccbbaa99887766554433221100)";
		CHECK_OK(brs_note_create(lib, NULL, with, note));
		pane_open(lib, note, unit, &a);
		pane_open(lib, note, other, &b);
		const struct brs_attachment_ref_t *refs;
		size_t n;
		CHECK_OK(brs_editor_attachments(a.ed, &refs, &n));
		CHECK_EQ_INT((int)n, 2);
		if (n == 2) {
			CHECK(refs[0].image && !refs[1].image);
			CHECK_EQ_STR(refs[0].id, "00112233445566778899aabbccddeeff");
			CHECK_EQ_STR(slice(with, unit, refs[0].start, refs[0].end, buf, sizeof buf), "![кіт](blob:00112233445566778899aabbccddeeff)");
			CHECK_EQ_STR(slice(with, unit, refs[1].start, refs[1].end, buf, sizeof buf),
					"[звіт.pdf](blob:ffeeddccbbaa99887766554433221100)");
		}
		const size_t first = n ? refs[0].start : 0;
		pane_type(&a, 0, 0, "😀");
		CHECK_OK(brs_editor_attachments(b.ed, &refs, &n));
		CHECK_EQ_INT((int)n, 2);
		if (n == 2) {
			CHECK_EQ_STR(slice(text_of(b.ed), other, refs[1].start, refs[1].end, buf, sizeof buf),
					"[звіт.pdf](blob:ffeeddccbbaa99887766554433221100)");
			CHECK_EQ_STR(refs[1].id, "ffeeddccbbaa99887766554433221100");
		}
		CHECK_OK(brs_editor_attachments(a.ed, &refs, &n));
		CHECK_EQ_INT((int)(n ? refs[0].start : 0), (int)(first + (unit == BRS_UNIT_UTF16 ? 2 : 1)));
		pane_close(&a);
		pane_close(&b);
	}
	brs_lib_close(lib);
}

// the commands of Notes' shortcuts: each a step of undo, both views in step, positions in units
TEST(editor_notes_commands) {
	brs_lib_t *lib = open_lib("notes_commands");
	CHECK(lib);
	for (int u = 0; u < 2; u++) {
		const enum brs_unit_t unit = u ? BRS_UNIT_CODEPOINT : BRS_UNIT_UTF16, other = u ? BRS_UNIT_UTF16 : BRS_UNIT_CODEPOINT;
		printf("  %s\n", u ? "code points" : "UTF-16");
		char note[BRS_ID_LEN + 1], buf[256];
		struct pane_t a, b;
		size_t s, e;
		int calls;

		// Title, Body, a code block
		const char *item = "- пункт 🙂\n- другий";
		CHECK_OK(brs_note_create(lib, NULL, item, note));
		pane_open(lib, note, unit, &a);
		pane_open(lib, note, other, &b);
		s = e = unit_of(item, unit, "\n");
		CHECK_OK(brs_editor_format(a.ed, s, e, BRS_FORMAT_TITLE, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), "# пункт 🙂\n- другий");
		CHECK(s == e && s == unit_of(text_of(a.ed), unit, "\n"));
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		calls = a.r.calls;
		CHECK_OK(brs_editor_format(a.ed, s, e, BRS_FORMAT_TITLE, &s, &e));
		CHECK_EQ_INT(a.r.calls, calls);
		CHECK_OK(brs_editor_format(a.ed, 0, 0, BRS_FORMAT_BODY, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), "пункт 🙂\n- другий");
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_EQ_STR(text_of(a.ed), item);
		s = 0;
		e = brs_editor_length(a.ed);
		CHECK_OK(brs_editor_format(a.ed, s, e, BRS_FORMAT_CODE_BLOCK, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), "```\n- пункт 🙂\n- другий\n```");
		CHECK_EQ_STR(slice(text_of(a.ed), unit, s, e, buf, sizeof buf), item);
		check_ui(b.ed, &b.r);
		CHECK_OK(brs_editor_format(a.ed, s, e, BRS_FORMAT_CODE_BLOCK, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), item);
		CHECK_EQ_STR(slice(text_of(a.ed), unit, s, e, buf, sizeof buf), item);
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_EQ_STR(text_of(a.ed), item);
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		pane_close(&a);
		pane_close(&b);

		// Shift-Return in a quote; outside one the view's
		const char *quote = "> цитата 🙂";
		CHECK_OK(brs_note_create(lib, NULL, quote, note));
		pane_open(lib, note, unit, &a);
		pane_open(lib, note, other, &b);
		s = brs_editor_length(a.ed);
		CHECK_OK(brs_editor_line_break(a.ed, s, &s));
		CHECK_EQ_STR(text_of(a.ed), "> цитата 🙂\n> ");
		CHECK_EQ_INT((int)s, (int)brs_editor_length(a.ed));
		check_ui(b.ed, &b.r);
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_EQ_STR(text_of(a.ed), quote);
		check_ui(a.ed, &a.r);
		CHECK_EQ_INT(brs_editor_line_break(a.ed, 0, &s), BRS_DONE);
		CHECK_EQ_INT((int)s, 0);
		pane_close(&a);
		pane_close(&b);

		// Control-Cmd-Up and Down
		const char *list = "1. один\n2. два 🎉\n3. три";
		CHECK_OK(brs_note_create(lib, NULL, list, note));
		pane_open(lib, note, unit, &a);
		pane_open(lib, note, other, &b);
		s = e = unit_of(list, unit, "🎉");
		CHECK_OK(brs_editor_move_item(a.ed, s, e, false, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), "1. два 🎉\n2. один\n3. три");
		CHECK(s == e && s == unit_of(text_of(a.ed), unit, "🎉"));
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		calls = a.r.calls;
		CHECK_OK(brs_editor_move_item(a.ed, s, e, false, &s, &e));
		CHECK_EQ_INT(a.r.calls, calls);
		CHECK_OK(brs_editor_move_item(a.ed, s, e, true, &s, &e));
		CHECK_OK(brs_editor_move_item(a.ed, s, e, true, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), "1. один\n2. три\n3. два 🎉");
		CHECK(s == unit_of(text_of(a.ed), unit, "🎉"));
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_EQ_STR(text_of(a.ed), list);
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		CHECK_EQ_INT(brs_editor_move_item(a.ed, 0, 0, true, NULL, NULL), BRS_OK);
		CHECK_EQ_STR(text_of(a.ed), "1. два 🎉\n2. один\n3. три");
		pane_close(&a);
		pane_close(&b);
		CHECK_OK(brs_note_create(lib, NULL, "текст", note));
		pane_open(lib, note, unit, &a);
		CHECK_EQ_INT(brs_editor_move_item(a.ed, 0, 0, true, NULL, NULL), BRS_DONE);
		pane_close(&a);

		// a rule and a table
		const char *para = "текст 🙂";
		CHECK_OK(brs_note_create(lib, NULL, para, note));
		pane_open(lib, note, unit, &a);
		pane_open(lib, note, other, &b);
		s = unit_of(para, unit, "🙂");
		CHECK_OK(brs_editor_insert_rule(a.ed, s, &s));
		CHECK_EQ_STR(text_of(a.ed), "текст 🙂\n\n---\n");
		CHECK_EQ_INT((int)s, (int)brs_editor_length(a.ed));
		check_ui(b.ed, &b.r);
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_EQ_STR(text_of(a.ed), para);
		CHECK_EQ_INT(brs_editor_insert_table(a.ed, 0, 0, 1, &s, &e), BRS_ERR_INVALID);
		CHECK_EQ_INT(brs_editor_insert_table(a.ed, 0, 65, 1, &s, &e), BRS_ERR_INVALID);
		CHECK_OK(brs_editor_insert_table(a.ed, brs_editor_length(a.ed), 2, 1, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), "текст 🙂\n\n|     |     |\n| --- | --- |\n|     |     |\n");
		CHECK(s == e && s == unit_of(text_of(a.ed), unit, "|     |") + 2);
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_EQ_STR(text_of(a.ed), para);
		check_ui(b.ed, &b.r);
		pane_close(&a);
		pane_close(&b);

		// links
		const char *text = "Привіт 🌍 світ https://x.y";
		CHECK_OK(brs_note_create(lib, NULL, text, note));
		pane_open(lib, note, unit, &a);
		pane_open(lib, note, other, &b);
		s = unit_of(text, unit, "світ");
		e = unit_of(text, unit, " https");
		CHECK_OK(brs_editor_link(a.ed, s, e, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), "Привіт 🌍 [світ]() https://x.y");
		CHECK(s == e && s == unit_of(text_of(a.ed), unit, "()") + 1);
		check_ui(b.ed, &b.r);
		calls = a.r.calls;
		CHECK_OK(brs_editor_link(a.ed, s, e, &s, &e));
		CHECK_EQ_INT(a.r.calls, calls);
		CHECK(s == e && s == unit_of(text_of(a.ed), unit, "()") + 1);
		s = unit_of(text_of(a.ed), unit, "https");
		e = brs_editor_length(a.ed);
		CHECK_OK(brs_editor_link(a.ed, s, e, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), "Привіт 🌍 [світ]() [](https://x.y)");
		CHECK(s == e && s == unit_of(text_of(a.ed), unit, "[](") + 1);
		CHECK_OK(brs_editor_link(a.ed, s, e, &s, &e));
		CHECK_EQ_STR(slice(text_of(a.ed), unit, s, e, buf, sizeof buf), "https://x.y");
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_EQ_STR(text_of(a.ed), "Привіт 🌍 [світ]() https://x.y");
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_EQ_STR(text_of(a.ed), text);
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		CHECK_EQ_INT(brs_editor_link(a.ed, 0, brs_editor_length(a.ed) + 1, &s, &e), BRS_ERR_RANGE);
		pane_close(&a);
		pane_close(&b);
		CHECK_OK(brs_note_create(lib, NULL, "a\nb", note));
		pane_open(lib, note, unit, &a);
		CHECK_EQ_INT(brs_editor_link(a.ed, 0, 3, &s, &e), BRS_DONE);
		pane_close(&a);
	}
	brs_lib_close(lib);
}

// table commands: the cells in the editor's unit, a step of undo each, the replacement only what
// changed
TEST(editor_table) {
	brs_lib_t *lib = open_lib("table");
	CHECK(lib);
	for (int u = 0; u < 2; u++) {
		const enum brs_unit_t unit = u ? BRS_UNIT_CODEPOINT : BRS_UNIT_UTF16, other = u ? BRS_UNIT_UTF16 : BRS_UNIT_CODEPOINT;
		printf("  %s\n", u ? "code points" : "UTF-16");
		char note[BRS_ID_LEN + 1], buf[256];
		struct pane_t a, b;
		size_t s, e;
		int calls;
		const char *tbl		= "| Хто | 🙂 |\n|---|:-:|\n| а | б |";
		const char *aligned = "| Хто | 🙂    |\n| --- | :---: |\n| а   | б     |";
		CHECK_OK(brs_note_create(lib, NULL, tbl, note));
		pane_open(lib, note, unit, &a);
		pane_open(lib, note, other, &b);

		// Tab: the next cell, the table aligned; one undo gives the text back
		s = e = unit_of(tbl, unit, " |");
		CHECK_OK(brs_editor_table(a.ed, s, e, BRS_TABLE_NEXT_CELL, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), aligned);
		CHECK(s == e && s == unit_of(aligned, unit, "🙂") + (unit == BRS_UNIT_UTF16 ? 2 : 1));
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_EQ_STR(text_of(a.ed), tbl);
		check_ui(b.ed, &b.r);
		CHECK_OK(brs_editor_redo(a.ed, NULL, NULL));
		CHECK_EQ_STR(text_of(a.ed), aligned);
		check_ui(b.ed, &b.r);

		// Tab in the last cell: a new row, the change only that
		const size_t len = brs_editor_length(b.ed);
		s = e = brs_editor_length(a.ed);
		CHECK_OK(brs_editor_table(a.ed, s, e, BRS_TABLE_NEXT_CELL, &s, &e));
		snprintf(buf, sizeof buf, "%s\n|     |       |", aligned);
		CHECK_EQ_STR(text_of(a.ed), buf);
		CHECK(s == e && s == unit_of(buf, unit, "\n|     |") + 3);
		CHECK(b.r.pos == len && b.r.del == 0 && b.r.len == strlen("\n|     |       |"));
		check_ui(b.ed, &b.r);

		// typed into a cell, still as wide as its column: aligning changes that row only
		pane_type(&a, s, 0, "x");
		s = e			 = s + 1;
		const size_t row = unit_of(text_of(b.ed), other, "\n| x") + 1;
		calls			 = b.r.calls;
		CHECK_OK(brs_editor_table(a.ed, s, e, BRS_TABLE_ALIGN, &s, &e));
		snprintf(buf, sizeof buf, "%s\n| x   |       |", aligned);
		CHECK_EQ_STR(text_of(a.ed), buf);
		CHECK(s == e && s == unit_of(buf, unit, "x   |") + 1);
		CHECK_EQ_INT(b.r.calls, calls + 1);
		CHECK(b.r.pos >= row && b.r.del == 1 && b.r.len == 0);
		check_ui(a.ed, &a.r);
		check_ui(b.ed, &b.r);
		// aligned already: no change
		calls = b.r.calls;
		CHECK_OK(brs_editor_table(a.ed, s, e, BRS_TABLE_ALIGN, &s, &e));
		CHECK_EQ_INT(b.r.calls, calls);

		// Cmd-A: the cell, the table, then the view's
		s = e = unit_of(buf, unit, "Хто") + 1;
		CHECK_OK(brs_editor_table(a.ed, s, e, BRS_TABLE_SELECT, &s, &e));
		CHECK_EQ_STR(slice(text_of(a.ed), unit, s, e, buf, sizeof buf), "Хто");
		CHECK_OK(brs_editor_table(a.ed, s, e, BRS_TABLE_SELECT, &s, &e));
		CHECK(s == 0 && e == brs_editor_length(a.ed));
		CHECK_EQ_INT(brs_editor_table(a.ed, s, e, BRS_TABLE_SELECT, &s, &e), BRS_DONE);
		CHECK(s == 0 && e == brs_editor_length(a.ed));
		CHECK_EQ_INT(b.r.calls, calls);

		// Option-Return, then an empty column
		s = e = unit_of(text_of(a.ed), unit, "🙂");
		CHECK_OK(brs_editor_table(a.ed, s, e, BRS_TABLE_LINE_BREAK, &s, &e));
		CHECK(s == e && s == unit_of(text_of(a.ed), unit, "<br>") + 4);
		CHECK_OK(brs_editor_table(a.ed, s, e, BRS_TABLE_ADD_COLUMN_LEFT, &s, &e));
		CHECK_EQ_STR(text_of(a.ed), "| Хто |     | <br>🙂 |\n| --- | --- | :----: |\n| а   |     | б      |\n| x   |     |        |");
		CHECK(s == e && s == unit_of(text_of(a.ed), unit, "|     |") + 2);
		check_ui(b.ed, &b.r);
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		CHECK_OK(brs_editor_undo(a.ed, NULL, NULL));
		snprintf(buf, sizeof buf, "%s\n| x   |       |", aligned);
		CHECK_EQ_STR(text_of(a.ed), buf);
		check_ui(b.ed, &b.r);

		// errors, outside a table
		if (unit == BRS_UNIT_UTF16)
			CHECK_EQ_INT(brs_editor_table(a.ed, 9, 9, BRS_TABLE_ALIGN, &s, &e), BRS_ERR_RANGE); // inside the emoji
		CHECK_EQ_INT(brs_editor_table(a.ed, 0, brs_editor_length(a.ed) + 1, BRS_TABLE_ALIGN, &s, &e), BRS_ERR_RANGE);
		CHECK_EQ_INT(brs_editor_table(a.ed, 0, 0, (enum brs_table_op_t)0, &s, &e), BRS_ERR_INVALID);
		CHECK_EQ_INT(brs_editor_table(a.ed, 0, 0, (enum brs_table_op_t)(BRS_TABLE_ALIGN + 1), &s, &e), BRS_ERR_INVALID);
		pane_close(&a);
		pane_close(&b);
		CHECK_OK(brs_note_create(lib, NULL, "просто текст", note));
		pane_open(lib, note, unit, &a);
		s = 3;
		e = 5;
		CHECK_EQ_INT(brs_editor_table(a.ed, s, e, BRS_TABLE_NEXT_CELL, &s, &e), BRS_DONE);
		CHECK(s == 3 && e == 5);
		CHECK_EQ_STR(text_of(a.ed), "просто текст");
		pane_close(&a);
	}
	brs_lib_close(lib);
}

TEST(editor_undo_and_spans) {
	brs_lib_t *lib = open_lib("undo");
	CHECK(lib);
	char note[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(lib, NULL, "", note));
	brs_editor_t *ed;
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_UTF16, &ed));
	struct remote_t r = {.ui = BRS_BUF_INIT, .unit = BRS_UNIT_UTF16};
	brs_editor_on_remote_edit(ed, on_remote, &r);

	// typed by the UI: the UI's own text follows it, as a text view does
	const char *typed[] = {"# ", "Ну", "мо", "\n", "- [ ] 🍎 яблука"};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(typed); i++) {
		const size_t at = brs_editor_length(ed);
		CHECK_OK(brs_editor_replace(ed, at, 0, typed[i], strlen(typed[i])));
		apply_units(&r.ui, BRS_UNIT_UTF16, at, 0, typed[i], strlen(typed[i]));
	}
	brs_editor_break_undo(ed);
	check_ui(ed, &r);

	const struct brs_span_t *spans;
	size_t n;
	CHECK_OK(brs_editor_spans(ed, &spans, &n));
	bool heading = false, task = false;
	for (size_t i = 0; i < n; i++) {
		heading |= spans[i].style == BRS_STYLE_HEADING && spans[i].start == 0 && spans[i].end == 6;
		// "- [ ]" starts at UTF-16 offset 7: the checkbox is "[ ]" at 9..12
		task |= spans[i].style == BRS_STYLE_TASK && spans[i].start == 9 && spans[i].end == 12;
	}
	CHECK(heading);
	CHECK(task);

	// ticking the task comes back as a change the UI did not type
	CHECK_OK(brs_editor_toggle_task(ed, 10));
	CHECK_EQ_INT(r.calls, 1);
	check_ui(ed, &r);
	const char *text;
	CHECK_OK(brs_editor_text(ed, &text, NULL));
	CHECK(strstr(text, "- [x] 🍎") != NULL);

	// undo takes back the tick (the 'x' at 10 becomes ' ' again: selected), then the typing
	size_t start, end;
	CHECK_OK(brs_editor_undo(ed, &start, &end));
	check_ui(ed, &r);
	CHECK(strstr(text = r.ui.data ? (const char *)r.ui.data : "", "- [ ] 🍎") != NULL);
	CHECK_EQ_INT((int)start, 10);
	CHECK_EQ_INT((int)end, 11);
	while (brs_editor_can_undo(ed))
		CHECK_OK(brs_editor_undo(ed, &start, &end));
	check_ui(ed, &r);
	CHECK_EQ_INT((int)r.ui.len, 0);
	CHECK_EQ_INT((int)start, 0);
	CHECK_EQ_INT((int)end, 0);
	CHECK_EQ_INT(brs_editor_undo(ed, &start, &end), BRS_DONE);
	CHECK(brs_editor_can_redo(ed));
	CHECK_OK(brs_editor_redo(ed, NULL, NULL));
	check_ui(ed, &r);

	brs_editor_close(ed);
	brs_buf_free(&r.ui);
	brs_lib_close(lib);
}

// another device edits the note while it is open here: the UI gets UTF-16 deltas that keep its
// text equal to the note's, and the cursor follows
TEST(editor_formatted) {
	brs_lib_t *lib = open_lib("formatted");
	CHECK(lib);
	char note[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(lib, NULL, "", note));
	brs_editor_t *ed;
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_UTF16, &ed));
	struct remote_t r = {.ui = BRS_BUF_INIT, .unit = BRS_UNIT_UTF16};
	brs_editor_on_remote_edit(ed, on_remote, &r);
	// "🍎" is two UTF-16 units: the ranges and positions are in the editor's unit
	const char *init = "# 🍎 **bold**\n* item";
	CHECK_OK(brs_editor_replace(ed, 0, 0, init, strlen(init)));
	apply_units(&r.ui, BRS_UNIT_UTF16, 0, 0, init, strlen(init));
	brs_editor_break_undo(ed);

	const struct brs_concealed_t *h;
	size_t n;
	CHECK_OK(brs_editor_concealed(ed, &h, &n));
	// each '*' of "**" is a range of its own: the UI hides the union
	char shown[32] = {0};
	for (size_t i = 0; i < n; i++)
		for (size_t k = h[i].start; k < h[i].end && k < sizeof shown - 1; k++)
			shown[k] = h[i].kind == BRS_CONCEAL_HIDE ? 'h' : 'b';
	for (size_t k = 0; k < 16; k++)
		if (!shown[k])
			shown[k] = '.';
	CHECK_EQ_STR(shown, "hh...hh....hh.bb"); // "🍎 " is three units

	size_t p;
	CHECK_OK(brs_editor_insert_point(ed, 0, &p));
	CHECK_EQ_INT((int)p, 2);
	CHECK_OK(brs_editor_insert_point(ed, 13, &p));
	CHECK_EQ_INT((int)p, 11); // inside the bold

	// deleting "bold" takes its markers; the UI hears of the edit and puts the caret at 5
	size_t caret;
	r.calls = 0;
	CHECK_OK(brs_editor_type(ed, 7, 11, "", 0, &caret));
	CHECK_EQ_INT(r.calls, 1);
	CHECK_EQ_INT((int)caret, 5);
	check_ui(ed, &r);
	const char *text;
	CHECK_OK(brs_editor_text(ed, &text, NULL));
	CHECK_EQ_STR(text, "# 🍎 \n* item");

	// Backspace at the item's text: the bullet goes; then before the line break
	CHECK_OK(brs_editor_backspace(ed, 8, &caret));
	CHECK_EQ_INT((int)caret, 6);
	check_ui(ed, &r);
	CHECK_OK(brs_editor_text(ed, &text, NULL));
	CHECK_EQ_STR(text, "# 🍎 \nitem");
	CHECK_EQ_INT(brs_editor_backspace(ed, 6, &caret), BRS_DONE);
	CHECK_EQ_INT((int)caret, 6);
	// undo brings the bullet back
	CHECK_OK(brs_editor_undo(ed, NULL, NULL));
	check_ui(ed, &r);
	CHECK_OK(brs_editor_text(ed, &text, NULL));
	CHECK_EQ_STR(text, "# 🍎 \n* item");
	CHECK_EQ_INT(brs_editor_type(ed, 1, 1, "", 0, NULL), BRS_DONE);
	CHECK_EQ_INT(brs_editor_type(ed, 3, 2, "", 0, NULL), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_editor_type(ed, 1, 1, "\xff", 1, NULL), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_editor_insert_point(ed, 3, &p), BRS_ERR_RANGE); // inside the surrogate pair
	brs_buf_free(&r.ui);
	brs_editor_close(ed);
	brs_lib_close(lib);
}

TEST(editor_remote) {
	brs_lib_t *a = open_lib("remote-a");
	brs_lib_t *b = open_lib("remote-b");
	CHECK(a && b);
	uint64_t a_sent = 0, b_sent = 0;
	char note[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(a, NULL, "😀 привіт 👋 світ", note));
	transfer(a, b, &a_sent);

	brs_editor_t *ea, *eb;
	CHECK_OK(brs_editor_open(a, note, BRS_UNIT_CODEPOINT, &ea));
	CHECK_OK(brs_editor_open(b, note, BRS_UNIT_UTF16, &eb));
	struct remote_t r = {.ui = BRS_BUF_INIT, .unit = BRS_UNIT_UTF16};
	const char *text;
	size_t len;
	CHECK_OK(brs_editor_text(eb, &text, &len));
	brs_buf_append(&r.ui, text, len);
	brs_buf_cstr(&r.ui);
	brs_editor_on_remote_edit(eb, on_remote, &r);

	// the cursor of b sits before "світ": UTF-16 offset 12 ("😀 привіт 👋 " is 2+1+6+1+2+1)
	brs_cursor_t cur;
	CHECK_OK(brs_editor_cursor_save(eb, 12, &cur));

	// a deletes "👋 " (code points 9..10) and inserts "🌍" at the start
	CHECK_OK(brs_editor_replace(ea, 9, 2, NULL, 0));
	CHECK_OK(brs_editor_replace(ea, 0, 0, "🌍", strlen("🌍")));
	brs_lib_flush(a);
	transfer(a, b, &a_sent);
	CHECK(r.calls >= 2);
	check_ui(eb, &r);
	CHECK_EQ_STR((const char *)r.ui.data, "🌍😀 привіт світ");
	size_t pos;
	CHECK_OK(brs_editor_cursor_pos(eb, &cur, &pos));
	CHECK_EQ_INT((int)pos, 2 + 2 + 1 + 6 + 1);

	// b types too, and the two converge
	CHECK_OK(brs_editor_replace(eb, pos, 0, "новий ", strlen("новий ")));
	transfer(b, a, &b_sent);
	const char *ta;
	CHECK_OK(brs_editor_text(ea, &ta, NULL));
	CHECK_EQ_STR(ta, "🌍😀 привіт новий світ");

	brs_editor_close(ea);
	brs_editor_close(eb);
	brs_buf_free(&r.ui);
	brs_lib_close(a);
	brs_lib_close(b);
}

/* =========================================================
 * the editor's failures, as a text view sees them
 * ========================================================= */

// a text view as an array of units: UTF-16 code units as NSString keeps it (half a surrogate pair
// included), or code points as GTK counts them
struct view_t {
	enum brs_unit_t unit;
	uint32_t *u;
	size_t n, cap;
	int calls;
};

static size_t to_units(enum brs_unit_t unit, const char *s, size_t len, uint32_t *out) {
	size_t n = 0;
	for (size_t i = 0; i < len;) {
		uint32_t c;
		const size_t k = brs_utf8_decode((const uint8_t *)s + i, len - i, &c);
		i += k ? k : 1;
		if (c >= 0x10000 && unit == BRS_UNIT_UTF16) {
			if (out) {
				out[n]	   = 0xd800 | ((c - 0x10000) >> 10);
				out[n + 1] = 0xdc00 | ((c - 0x10000) & 0x3ff);
			}
			n += 2;
		} else {
			if (out)
				out[n] = c;
			n++;
		}
	}
	return n;
}

static void view_replace(struct view_t *v, size_t pos, size_t del, const char *ins, size_t len) {
	const size_t k = to_units(v->unit, ins, len, NULL);
	if (pos > v->n || del > v->n - pos) {
		fprintf(stderr, "  view_replace(%zu, %zu) past the end %zu\n", pos, del, v->n);
		CHECK(false);
		return;
	}
	if (v->n - del + k > v->cap) {
		v->cap = (v->n - del + k) * 2 + 16;
		v->u   = realloc(v->u, v->cap * sizeof *v->u);
	}
	memmove(v->u + pos + k, v->u + pos + del, (v->n - pos - del) * sizeof *v->u);
	to_units(v->unit, ins, len, v->u + pos);
	v->n = v->n - del + k;
}

static void view_set(struct view_t *v, enum brs_unit_t unit, const char *s) {
	v->unit = unit;
	v->n	= 0;
	view_replace(v, 0, 0, s, strlen(s));
}

static void on_view(void *arg, size_t pos, size_t del, const char *ins, size_t len) {
	struct view_t *v = arg;
	v->calls++;
	view_replace(v, pos, del, ins, len);
}

// the view and the core have the same text
static bool view_same(brs_editor_t *ed, const struct view_t *v) {
	const char *text;
	size_t len;
	if (brs_editor_text(ed, &text, &len) < 0)
		return false;
	uint32_t *u		= malloc((len + 1) * sizeof *u);
	const size_t n	= to_units(v->unit, text, len, u);
	const bool same = n == v->n && brs_editor_length(ed) == n && !memcmp(u, v->u, n * sizeof *u);
	free(u);
	return same;
}

// NSString can delete or insert between the halves of a surrogate pair: the core refuses and
// puts the view back
TEST(editor_surrogates) {
	brs_lib_t *lib = open_lib("surrogates");
	CHECK(lib);
	char note[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(lib, NULL, "a😀b", note));
	brs_editor_t *ed;
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_UTF16, &ed));
	struct view_t v = {0};
	view_set(&v, BRS_UNIT_UTF16, "a😀b");
	brs_editor_on_remote_edit(ed, on_view, &v);

	view_replace(&v, 2, 1, "", 0); // the low half
	CHECK_EQ_INT(brs_editor_replace(ed, 2, 1, NULL, 0), BRS_ERR_RANGE);
	CHECK_EQ_INT(v.calls, 1);
	CHECK(view_same(ed, &v));
	view_replace(&v, 2, 0, "x", 1);
	CHECK_EQ_INT(brs_editor_replace(ed, 2, 0, "x", 1), BRS_ERR_RANGE);
	CHECK_EQ_INT(v.calls, 2);
	CHECK(view_same(ed, &v));
	view_replace(&v, 1, 1, "y", 1); // the high half
	CHECK_EQ_INT(brs_editor_replace(ed, 1, 1, "y", 1), BRS_ERR_RANGE);
	CHECK(view_same(ed, &v));
	brs_cursor_t cur;
	CHECK_EQ_INT(brs_editor_cursor_save(ed, 2, &cur), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_editor_toggle_task(ed, 2), BRS_ERR_RANGE);
	// past the end: the arguments do not describe the view, nothing comes back
	const int calls = v.calls;
	CHECK_EQ_INT(brs_editor_replace(ed, 5, 0, "x", 1), BRS_ERR_RANGE);
	CHECK_EQ_INT(brs_editor_replace(ed, 0, 0, "\xff", 1), BRS_ERR_INVALID);
	CHECK_EQ_INT(v.calls, calls);
	// the whole pair is fine
	view_replace(&v, 1, 2, "", 0);
	CHECK_OK(brs_editor_replace(ed, 1, 2, NULL, 0));
	CHECK(view_same(ed, &v));
	brs_editor_close(ed);
	free(v.u);
	brs_lib_close(lib);
}

static void undo_seen(void *arg, bool can_undo, bool can_redo) {
	int *st = arg;
	st[0]	= can_undo;
	st[1]	= can_redo;
	st[2]++;
}

// the UI typed into its view, then the core could not store the edit: the view gets the core's
// text back in one change, and the two stay in step
static void failed_edit(brs_lib_t *lib, enum brs_unit_t unit, const char *what, void (*arm)(brs_lib_t *), void (*disarm)(brs_lib_t *)) {
	fprintf(stderr, "  %s, %s\n", what, unit == BRS_UNIT_UTF16 ? "UTF-16" : "code points");
	char note[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(lib, NULL, "😀 start", note));
	brs_editor_t *ed;
	CHECK_OK(brs_editor_open(lib, note, unit, &ed));
	struct view_t v = {0};
	view_set(&v, unit, "😀 start");
	brs_editor_on_remote_edit(ed, on_view, &v);
	int undo[3] = {0};
	brs_editor_on_undo_state(ed, undo_seen, undo);
	// something to undo first: the failure inside a transaction clears the history
	const size_t at = brs_editor_length(ed);
	view_replace(&v, at, 0, "!", 1);
	CHECK_OK(brs_editor_replace(ed, at, 0, "!", 1));
	CHECK_EQ_INT(undo[0], 1);
	CHECK(view_same(ed, &v));

	static char big[20000];
	memset(big, 'q', sizeof big - 1);
	const char *pastes[] = {"😀😀", big};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(pastes); i++) {
		const size_t end = v.n;
		view_replace(&v, v.n, 0, pastes[i], strlen(pastes[i]));
		arm(lib);
		const int calls = v.calls;
		const int rc	= brs_editor_replace(ed, end, 0, pastes[i], strlen(pastes[i]));
		disarm(lib);
		CHECK(rc < 0);
		CHECK_EQ_INT(v.calls, calls + 1);
		CHECK(view_same(ed, &v));
		const char *text;
		CHECK_OK(brs_editor_text(ed, &text, NULL));
		CHECK_EQ_STR(text, "😀 start!");
	}
	// typing goes on as before
	const size_t end = brs_editor_length(ed);
	view_replace(&v, end, 0, "x", 1);
	CHECK_OK(brs_editor_replace(ed, end, 0, "x", 1));
	view_replace(&v, 2, 0, "y", 1);
	CHECK_OK(brs_editor_replace(ed, 2, 0, "y", 1));
	CHECK(view_same(ed, &v));
	const struct brs_span_t *spans;
	size_t n;
	CHECK_OK(brs_editor_spans(ed, &spans, &n));
	CHECK(undo[2] >= 1);
	CHECK_EQ_INT(undo[0], (int)brs_editor_can_undo(ed));
	brs_editor_close(ed);
	free(v.u);
}

// BEGIN fails (the database is read-only): the store reports nothing
static void read_only(brs_lib_t *lib) { sqlite3_exec(brs_store_db(lib->store), "PRAGMA query_only = 1", NULL, NULL, NULL); }
static void writable(brs_lib_t *lib) { sqlite3_exec(brs_store_db(lib->store), "PRAGMA query_only = 0", NULL, NULL, NULL); }

// a write inside the transaction fails: the store reloads the text and reports it
static void ops_fail(brs_lib_t *lib) {
	CHECK_EQ_INT(sqlite3_exec(brs_store_db(lib->store),
						 "CREATE TEMP TRIGGER fail BEFORE INSERT ON main.ops BEGIN SELECT RAISE(ABORT, 'test'); END", NULL, NULL, NULL),
			SQLITE_OK);
}
static void ops_work(brs_lib_t *lib) { sqlite3_exec(brs_store_db(lib->store), "DROP TRIGGER temp.fail", NULL, NULL, NULL); }

TEST(editor_failed_edit) {
	brs_lib_t *lib = open_lib("failed");
	CHECK(lib);
	for (int unit = BRS_UNIT_UTF16; unit <= BRS_UNIT_CODEPOINT; unit++) {
		failed_edit(lib, unit, "read-only database", read_only, writable);
		failed_edit(lib, unit, "write fails in the transaction", ops_fail, ops_work);
	}

	// purged under the editor: BRS_ERR_STATE, the view is put back too
	char note[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(lib, NULL, "gone", note));
	brs_editor_t *ed;
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_UTF16, &ed));
	struct view_t v = {0};
	view_set(&v, BRS_UNIT_UTF16, "gone");
	brs_editor_on_remote_edit(ed, on_view, &v);
	CHECK_OK(brs_note_trash(lib, note));
	CHECK_OK(brs_note_purge(lib, note));
	view_replace(&v, 4, 0, "?", 1);
	CHECK_EQ_INT(brs_editor_replace(ed, 4, 0, "?", 1), BRS_ERR_STATE);
	CHECK(view_same(ed, &v));
	brs_editor_close(ed);
	free(v.u);
	brs_lib_close(lib);
}

// Swift frees objects in no set order: the library may go before its editors
TEST(editor_outlives_library) {
	brs_lib_t *lib = open_lib("order");
	CHECK(lib);
	char note[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(lib, NULL, "x", note));
	brs_editor_t *ed, *ed2;
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_UTF16, &ed));
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_CODEPOINT, &ed2));
	CHECK_OK(brs_editor_replace(ed, 1, 0, "y", 1));
	brs_lib_close(lib);
	const char *text;
	CHECK_EQ_INT(brs_editor_text(ed, &text, NULL), BRS_ERR_STATE);
	CHECK_EQ_INT(brs_editor_replace(ed, 0, 0, "z", 1), BRS_ERR_STATE);
	size_t start, end;
	CHECK_EQ_INT(brs_editor_undo(ed, &start, &end), BRS_ERR_STATE);
	CHECK(!brs_editor_can_undo(ed));
	CHECK_EQ_INT((int)brs_editor_length(ed), 0);
	brs_editor_break_undo(ed);
	brs_editor_close(ed);
	brs_editor_close(ed2);

	// the edit was saved when the library closed
	lib = open_lib("order");
	CHECK(lib);
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_UTF16, &ed));
	CHECK_OK(brs_editor_text(ed, &text, NULL));
	CHECK_EQ_STR(text, "xy");
	brs_editor_close(ed);
	brs_lib_close(lib);
}


/* =========================================================
 * two editors of one note, undo for the menu
 * ========================================================= */

// a second window on the same note: each sees the other's typing as remote edits in its own unit
TEST(editor_shared) {
	brs_lib_t *lib = open_lib("shared");
	CHECK(lib);
	char note[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(lib, NULL, "😀 спільна", note));
	brs_editor_t *a, *b;
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_UTF16, &a));
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_CODEPOINT, &b));
	struct view_t va = {0};
	view_set(&va, BRS_UNIT_UTF16, "😀 спільна");
	brs_editor_on_remote_edit(a, on_view, &va);
	struct remote_t rb = {.ui = BRS_BUF_INIT, .unit = BRS_UNIT_CODEPOINT};
	brs_buf_append(&rb.ui, "😀 спільна", strlen("😀 спільна"));
	brs_buf_cstr(&rb.ui);
	brs_editor_on_remote_edit(b, on_remote, &rb);
	int ua[3] = {0}, ub[3] = {0};
	brs_editor_on_undo_state(a, undo_seen, ua);
	brs_editor_on_undo_state(b, undo_seen, ub);

	// a types after the emoji (UTF-16 offset 2): b hears it at code point 1
	view_replace(&va, 2, 0, "👋", strlen("👋"));
	CHECK_OK(brs_editor_replace(a, 2, 0, "👋", strlen("👋")));
	CHECK_EQ_INT(va.calls, 0);
	CHECK_EQ_INT(rb.calls, 1);
	CHECK(view_same(a, &va));
	check_ui(b, &rb);
	CHECK(ua[0] && ub[0] && ua[2] == 1 && ub[2] == 1);

	// b types at its end, a hears it
	const size_t end = brs_editor_length(b);
	apply_units(&rb.ui, BRS_UNIT_CODEPOINT, end, 0, " нотатка", strlen(" нотатка"));
	CHECK_OK(brs_editor_replace(b, end, 0, " нотатка", strlen(" нотатка")));
	CHECK_EQ_INT(va.calls, 1);
	CHECK(view_same(a, &va));
	check_ui(b, &rb);

	// undo is the note's: undone from a, both see it
	brs_editor_break_undo(a);
	size_t start, stop;
	CHECK_OK(brs_editor_undo(a, &start, &stop));
	CHECK(view_same(a, &va));
	check_ui(b, &rb);
	const char *text;
	CHECK_OK(brs_editor_text(b, &text, NULL));
	CHECK_EQ_STR(text, "😀 спільна");
	CHECK(!ua[0] && ua[1] && !ub[0] && ub[1]);
	CHECK_OK(brs_editor_redo(b, &start, &stop));
	CHECK(view_same(a, &va));
	check_ui(b, &rb);
	CHECK_EQ_INT((int)start, 1);
	CHECK_EQ_INT((int)stop, (int)brs_editor_length(b));

	// spans and cursors of each are in its own unit
	const struct brs_span_t *sa, *sb;
	size_t na, nb;
	CHECK_OK(brs_editor_spans(a, &sa, &na));
	CHECK_OK(brs_editor_spans(b, &sb, &nb));
	CHECK_EQ_INT((int)na, (int)nb);

	// an attachment through b: both get the link
	char file[512];
	snprintf(file, sizeof file, "%s/shared.txt", tmp_dir);
	FILE *f = fopen(file, "w");
	fputs("hello", f);
	fclose(f);
	CHECK_OK(brs_editor_attach(b, 0, file, "a.txt", "text/plain", NULL, 0, 0, 0));
	CHECK(view_same(a, &va));
	check_ui(b, &rb);

	// a closes: b goes on alone; a fresh editor joins with the current text
	brs_editor_close(a);
	CHECK_OK(brs_editor_replace(b, 0, 0, "#", 1));
	apply_units(&rb.ui, BRS_UNIT_CODEPOINT, 0, 0, "#", 1);
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_UTF16, &a));
	const char *ta;
	CHECK_OK(brs_editor_text(a, &ta, NULL));
	CHECK_OK(brs_editor_text(b, &text, NULL));
	CHECK_EQ_STR(ta, (const char *)rb.ui.data);
	brs_editor_close(a);
	brs_editor_close(b);
	free(va.u);
	brs_buf_free(&rb.ui);
	brs_lib_close(lib);
}

// a callback that asks for the spans mid-batch is refused; text and length are fine there
struct midbatch_t {
	brs_editor_t *ed;
	struct view_t v;
	int refused, same;
};

static void on_midbatch(void *arg, size_t pos, size_t del, const char *ins, size_t len) {
	struct midbatch_t *m = arg;
	m->v.calls++;
	view_replace(&m->v, pos, del, ins, len);
	const struct brs_span_t *spans;
	size_t n;
	m->refused += brs_editor_spans(m->ed, &spans, &n) == BRS_ERR_STATE;
	m->same += view_same(m->ed, &m->v);
}

// the selection after undo: what came back is selected, what went away leaves the caret there
TEST(editor_undo_range) {
	brs_lib_t *lib = open_lib("undorange");
	CHECK(lib);
	char note[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(lib, NULL, "", note));
	brs_editor_t *ed;
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_UTF16, &ed));
	struct midbatch_t m = {.ed = ed, .v = {.unit = BRS_UNIT_UTF16}};
	brs_editor_on_remote_edit(ed, on_midbatch, &m);
	const char *typed = "😀 one two three";
	view_replace(&m.v, 0, 0, typed, strlen(typed));
	CHECK_OK(brs_editor_replace(ed, 0, 0, typed, strlen(typed)));
	brs_editor_break_undo(ed);
	// delete "two " (UTF-16 7..11)
	view_replace(&m.v, 7, 4, "", 0);
	CHECK_OK(brs_editor_replace(ed, 7, 4, NULL, 0));
	brs_editor_break_undo(ed);
	// type "X" at the end
	view_replace(&m.v, m.v.n, 0, "X", 1);
	CHECK_OK(brs_editor_replace(ed, m.v.n - 1, 0, "X", 1));
	brs_editor_break_undo(ed);

	size_t start, end;
	CHECK_OK(brs_editor_undo(ed, &start, &end)); // "X" goes: the caret where it was
	CHECK_EQ_INT((int)start, 12);
	CHECK_EQ_INT((int)end, 12);
	CHECK_OK(brs_editor_undo(ed, &start, &end)); // "two " comes back: selected
	CHECK_EQ_INT((int)start, 7);
	CHECK_EQ_INT((int)end, 11);
	CHECK(view_same(ed, &m.v));
	CHECK_OK(brs_editor_redo(ed, &start, &end)); // and goes again
	CHECK_EQ_INT((int)start, 7);
	CHECK_EQ_INT((int)end, 7);
	CHECK(m.refused >= 3);
	CHECK_EQ_INT(m.same, m.v.calls);
	CHECK(view_same(ed, &m.v));
	brs_editor_close(ed);
	free(m.v.u);
	brs_lib_close(lib);
}


struct attachment_t {
	char name[64], mime[64], path[512];
	uint64_t size;
	uint32_t width;
	bool has_thumb, local, cached;
};

static void copy_attachment(void *arg, const struct brs_attachment_t *a) {
	struct attachment_t *got = arg;
	snprintf(got->name, sizeof got->name, "%s", a->name);
	snprintf(got->mime, sizeof got->mime, "%s", a->mime);
	snprintf(got->path, sizeof got->path, "%s", a->path ? a->path : "");
	got->size	   = a->size;
	got->width	   = a->width;
	got->has_thumb = a->thumb != NULL;
	got->local	   = a->local;
	got->cached	   = a->cached;
}

static void copy_path(void *arg, const char *path) { snprintf(arg, 512, "%s", path); }

static int thumb_of(void *arg, const struct brs_blob_info_t *b) {
	*(brs_id_t *)arg = b->thumb;
	return 0;
}

static int name_of(void *arg, const struct brs_blob_info_t *b) {
	snprintf(arg, 64, "%s", b->name);
	return 0;
}

TEST(attach) {
	brs_lib_t *lib = open_lib("attach");
	CHECK(lib);
	char file[512];
	snprintf(file, sizeof file, "%s/photo.jpg", tmp_dir);
	FILE *f = fopen(file, "wb");
	for (int i = 0; i < 100000; i++)
		fputc(i * 7, f);
	fclose(f);

	char note[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(lib, NULL, "Фото:", note));
	brs_editor_t *ed;
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_UTF16, &ed));
	struct remote_t r = {.ui = BRS_BUF_INIT, .unit = BRS_UNIT_UTF16};
	brs_buf_append(&r.ui, "Фото:", strlen("Фото:"));
	brs_editor_on_remote_edit(ed, on_remote, &r);
	const uint8_t thumb[] = {0x89, 'P', 'N', 'G', 1, 2, 3};
	CHECK_OK(brs_editor_attach(ed, 5, file, "photo [1].jpg", "image/jpeg", thumb, sizeof thumb, 640, 480));
	CHECK_EQ_INT(r.calls, 1);
	check_ui(ed, &r);
	const char *text;
	CHECK_OK(brs_editor_text(ed, &text, NULL));
	const char *link = strstr(text, "![photo \\[1\\].jpg](blob:");
	CHECK(link != NULL);
	// the text belongs to the editor: take the id before closing it
	char id[BRS_ID_LEN + 1] = {0};
	if (link)
		memcpy(id, strstr(link, "blob:") + 5, BRS_ID_LEN);
	brs_editor_close(ed);
	struct attachment_t got = {0};
	CHECK_OK(brs_attachment_get(lib, id, copy_attachment, &got));
	CHECK_EQ_STR(got.name, "photo [1].jpg");
	CHECK_EQ_STR(got.mime, "image/jpeg");
	CHECK_EQ_U64(got.size, 100000);
	CHECK_EQ_INT((int)got.width, 640);
	CHECK(got.has_thumb);
	// the thumbnail has a name of its own
	brs_id_t bid, tid;
	CHECK_OK(brs_id_from_hex(&bid, id));
	CHECK_OK(brs_store_blob_get(lib->store, &bid, thumb_of, &tid));
	char thumb_name[64] = "";
	CHECK_OK(brs_store_blob_get(lib->store, &tid, name_of, thumb_name));
	CHECK_EQ_STR(thumb_name, "photo [1].jpg.thumb.png");
	// the list shows it
	struct titles_t t;
	CHECK_OK(brs_note_get(lib, note, list_titles, &t));
	CHECK_EQ_STR(t.image, id);
	// get never decrypts the file: open does, once
	CHECK(got.local);
	if (got.cached)
		CHECK_OK(brs_lib_cache_trim(lib, 0));
	CHECK_OK(brs_attachment_get(lib, id, copy_attachment, &got));
	CHECK(got.local && !got.cached && !got.path[0] && got.has_thumb);
	char path[512] = "";
	CHECK_OK(brs_attachment_open(lib, id, copy_path, path));
	CHECK_OK(brs_attachment_get(lib, id, copy_attachment, &got));
	CHECK(got.cached);
	CHECK_EQ_STR(got.path, path);
	CHECK_EQ_INT(brs_attachment_open(lib, "00112233445566778899aabbccddeeff", copy_path, path), BRS_ERR_NOTFOUND);
	// a cache of 1 MB keeps it, of 1 byte does not
	CHECK_OK(brs_lib_cache_trim(lib, 1 << 20));
	CHECK_EQ_INT(access(path, F_OK), 0);
	CHECK_OK(brs_lib_cache_trim(lib, 1));
	CHECK(access(path, F_OK) != 0);
	CHECK_OK(brs_attachment_open(lib, id, copy_path, path));
	// the decrypted copy is the file
	FILE *in = path[0] ? fopen(path, "rb") : NULL;
	CHECK(in != NULL);
	if (in) {
		int i = 0, c;
		while ((c = fgetc(in)) != EOF && c == ((i * 7) & 0xff))
			i++;
		CHECK_EQ_INT(i, 100000);
		fclose(in);
	}
	// a small image is its own thumbnail: one blob, under the file's name and size
	const uint8_t small[] = {0x89, 'P', 'N', 'G', 9, 8, 7, 6};
	snprintf(file, sizeof file, "%s/dot.png", tmp_dir);
	f = fopen(file, "wb");
	fwrite(small, 1, sizeof small, f);
	fclose(f);
	CHECK_OK(brs_editor_open(lib, note, BRS_UNIT_UTF16, &ed));
	CHECK_OK(brs_editor_attach(ed, 0, file, "dot.png", "image/png", small, sizeof small, 1, 1));
	CHECK_OK(brs_editor_text(ed, &text, NULL));
	link = strstr(text, "![dot.png](blob:");
	CHECK(link != NULL);
	if (link)
		memcpy(id, link + strlen("![dot.png](blob:"), BRS_ID_LEN);
	brs_editor_close(ed);
	CHECK_OK(brs_attachment_get(lib, id, copy_attachment, &got));
	CHECK_EQ_STR(got.name, "dot.png");
	CHECK_EQ_U64(got.size, sizeof small);
	CHECK(got.has_thumb);
	CHECK_OK(brs_id_from_hex(&bid, id));
	CHECK_OK(brs_store_blob_get(lib->store, &bid, thumb_of, &tid));
	CHECK(brs_id_eq(&tid, &bid));
	brs_buf_free(&r.ui);
	brs_lib_close(lib);
}


// append ins to the text of note through an editor, as the user would type it
static int append_edit(brs_lib_t *lib, const char *note, const char *ins) {
	brs_editor_t *ed;
	BRS_TRY(brs_editor_open(lib, note, BRS_UNIT_UTF16, &ed));
	const int rc = brs_editor_replace(ed, brs_editor_length(ed), 0, ins, strlen(ins));
	brs_editor_close(ed);
	return rc;
}

// rich text: the Markdown once through cb; BRS_DONE and nothing, or the plain text when asked
static void html_text(void *arg, const char *md, size_t len) {
	brs_buf_t *b = arg;
	brs_buf_append(b, md, len);
	brs_buf_cstr(b);
}

static int html_image(void *arg, const struct brs_html_image_t *im) {
	int *n = arg;
	(*n)++;
	return im->len == 3 && !strcmp(im->mime, "image/png") && strstr(im->placeholder, "END") ? BRS_OK : BRS_ERR_INVALID;
}

TEST(md_from_html) {
	brs_buf_t b		 = BRS_BUF_INIT;
	const char *html = "<p>a <b>b</b></p><img src=\"data:image/png;base64,QUJD\">";
	int n			 = 0;
	CHECK_EQ_INT(brs_md_from_html(html, strlen(html), 0, html_image, &n, html_text, &b), BRS_OK);
	CHECK_EQ_STR((const char *)b.data, "a **b**\nBRSIMAGE0END\n");
	CHECK_EQ_INT(n, 1);
	brs_buf_reset(&b);
	CHECK_EQ_INT(brs_md_from_html("<p>x</p>", 8, 0, NULL, NULL, html_text, &b), BRS_DONE);
	CHECK_EQ_INT(b.len, 0);
	CHECK_EQ_INT(brs_md_from_html("<p>x</p>", 8, BRS_HTML_PLAIN, NULL, NULL, html_text, &b), BRS_DONE);
	CHECK_EQ_STR((const char *)b.data, "x\n");
	CHECK_EQ_INT(brs_md_from_html("", 0, 4, NULL, NULL, html_text, &b), BRS_ERR_INVALID);
	brs_buf_free(&b);
}

TEST(note_dates) {
	brs_lib_t *a = open_lib("dates_a"), *b = open_lib("dates_b");
	CHECK(a && b);
	char file[512];
	snprintf(file, sizeof file, "%s/dates.png", tmp_dir);
	FILE *f = fopen(file, "wb");
	fputs("not quite a png", f);
	fclose(f);
	const int64_t c1 = 1262304000000, u1 = 1420070400000; // 2010, 2015

	// the importer: a note, its text and an attachment through an editor, then its dates
	char n1[BRS_ID_LEN + 1], n2[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(a, NULL, "Імпорт", n1));
	brs_editor_t *ed;
	CHECK_OK(brs_editor_open(a, n1, BRS_UNIT_UTF16, &ed));
	CHECK_OK(brs_editor_replace(ed, brs_editor_length(ed), 0, "\nрядок ", strlen("\nрядок ")));
	CHECK_OK(brs_editor_attach(ed, brs_editor_length(ed), file, "dates.png", "image/png", NULL, 0, 1, 1));
	CHECK_OK(brs_note_set_dates(a, n1, c1, u1));
	brs_editor_close(ed);
	const int64_t imported = (int64_t)now_ms;
	now_ms += 1000;
	CHECK_OK(brs_note_create(a, NULL, "Нова", n2));
	struct brs_note_t n = {0};
	CHECK_OK(brs_note_get(a, n1, copy_note, &n));
	CHECK_EQ_U64((uint64_t)n.created, (uint64_t)c1);
	CHECK_EQ_U64((uint64_t)n.updated, (uint64_t)u1);
	CHECK_EQ_U64((uint64_t)n.changed, (uint64_t)imported); // any change: the real time
	CHECK_EQ_INT((int)n.attachments, 1);
	struct titles_t t;
	const struct brs_note_query_t by_updated = {.order = BRS_ORDER_UPDATED}, by_created = {.order = BRS_ORDER_CREATED};
	CHECK_EQ_STR(titles(a, by_updated, &t), "Нова|Імпорт");
	CHECK_EQ_STR(titles(a, by_created, &t), "Нова|Імпорт");
	CHECK_EQ_U64((uint64_t)t.updated, (uint64_t)u1); // the list's date
	// created earlier, updated later than the other: the two orders part
	CHECK_OK(brs_note_set_dates(a, n2, c1 - 1000, u1 + 1000));
	CHECK_EQ_STR(titles(a, by_updated, &t), "Нова|Імпорт");
	CHECK_EQ_STR(titles(a, by_created, &t), "Імпорт|Нова");
	// an edit afterwards shows its own time; a later call wins again
	now_ms += 1000;
	CHECK_OK(append_edit(a, n1, "!"));
	CHECK_OK(brs_note_get(a, n1, copy_note, &n));
	CHECK_EQ_U64((uint64_t)n.updated, now_ms);
	CHECK_EQ_U64((uint64_t)n.created, (uint64_t)c1);
	CHECK_EQ_STR(titles(a, by_updated, &t), "Імпорт|Нова");
	CHECK_OK(brs_note_set_dates(a, n1, c1, u1));
	CHECK_EQ_STR(titles(a, by_updated, &t), "Нова|Імпорт");
	CHECK_OK(brs_note_get(a, n1, copy_note, &n));
	CHECK_EQ_U64((uint64_t)n.updated, (uint64_t)u1);

	// arguments
	CHECK_EQ_INT(brs_note_set_dates(a, n1, 0, u1), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_note_set_dates(a, n1, -5, u1), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_note_set_dates(a, n1, c1, c1 - 1), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_note_set_dates(a, n1, c1, -1), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_note_set_dates(a, "zz", c1, u1), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_note_set_dates(a, "00112233445566778899aabbccddeeff", c1, u1), BRS_ERR_NOTFOUND);
	CHECK_OK(brs_note_set_dates(a, n1, c1, c1)); // the same instant is fine
	CHECK_OK(brs_note_set_dates(a, n1, c1, u1));
	// a trashed note (an import of "Recently Deleted") takes them too
	CHECK_OK(brs_note_trash(a, n2));
	CHECK_OK(brs_note_set_dates(a, n2, c1 - 2000, c1 - 2000));
	CHECK_OK(brs_note_get(a, n2, copy_note, &n));
	CHECK(n.trashed);
	CHECK_EQ_U64((uint64_t)n.updated, (uint64_t)(c1 - 2000));
	CHECK_OK(brs_note_restore(a, n2));
	CHECK_EQ_STR(titles(a, by_updated, &t), "Імпорт|Нова");

	// another device gets them
	uint64_t ab = 0, ba = 0;
	transfer(a, b, &ab);
	CHECK_OK(brs_note_get(b, n1, copy_note, &n));
	CHECK_EQ_U64((uint64_t)n.created, (uint64_t)c1);
	CHECK_EQ_U64((uint64_t)n.updated, (uint64_t)u1);
	CHECK_EQ_STR(titles(b, by_created, &t), "Імпорт|Нова");
	// a sets dates while b edits: the later one shows on both, whichever comes first
	now_ms += 1000;
	CHECK_OK(brs_note_set_dates(a, n1, c1, u1 + 5));
	now_ms += 1000;
	CHECK_OK(append_edit(b, n1, " b"));
	transfer(a, b, &ab);
	transfer(b, a, &ba);
	for (int k = 0; k < 2; k++) {
		CHECK_OK(brs_note_get(k ? b : a, n1, copy_note, &n));
		CHECK_EQ_U64((uint64_t)n.updated, now_ms);
		CHECK_EQ_U64((uint64_t)n.created, (uint64_t)c1);
	}
	now_ms += 1000;
	CHECK_OK(append_edit(b, n1, " ще"));
	now_ms += 1000;
	CHECK_OK(brs_note_set_dates(a, n1, c1, u1 + 6));
	transfer(b, a, &ba);
	transfer(a, b, &ab);
	for (int k = 0; k < 2; k++) {
		CHECK_OK(brs_note_get(k ? b : a, n1, copy_note, &n));
		CHECK_EQ_U64((uint64_t)n.updated, (uint64_t)(u1 + 6));
		CHECK_EQ_STR(titles(k ? b : a, by_updated, &t), "Імпорт|Нова");
	}

	free((char *)n.title);
	free((char *)n.snippet);
	brs_lib_close(a);
	brs_lib_close(b);
}


/* =========================================================
 * sync
 * ========================================================= */

// the UI's main loop as far as the worker sees it: wake() is all it may call there
struct loop_t {
	pthread_mutex_t mu;
	pthread_cond_t cv;
	int wakes;
};

static void wake(void *arg) {
	struct loop_t *l = arg;
	pthread_mutex_lock(&l->mu);
	l->wakes++;
	pthread_cond_signal(&l->cv);
	pthread_mutex_unlock(&l->mu);
}

// a round of the worker driven as a GTK main loop would: pump after each wake
static int worker_round(brs_lib_t *lib, brs_storage_t *st, unsigned flags, int *pumps) {
	struct loop_t l = {.wakes = 0};
	pthread_mutex_init(&l.mu, NULL);
	pthread_cond_init(&l.cv, NULL);
	int rc = brs_lib_sync_start(lib, st, flags, wake, &l), seen = 0;
	while (rc == BRS_WAIT) {
		// next requests cannot be taken meanwhile: they are the worker's
		struct brs_req_t req;
		if (brs_lib_sync_next(lib, &req) != BRS_ERR_STATE) {
			brs_lib_sync_cancel(lib);
			rc = BRS_ERR_INVALID;
			break;
		}
		pthread_mutex_lock(&l.mu);
		while (l.wakes == seen)
			pthread_cond_wait(&l.cv, &l.mu);
		seen = l.wakes;
		pthread_mutex_unlock(&l.mu);
		rc = brs_lib_sync_pump(lib);
		(*pumps)++;
	}
	pthread_cond_destroy(&l.cv);
	pthread_mutex_destroy(&l.mu);
	return rc;
}

TEST(sync_worker) {
	brs_lib_t *a = open_lib("worker-a"), *b = open_lib("worker-b");
	CHECK(a && b);
	char uri[600];
	snprintf(uri, sizeof uri, "dir:%s/worker-storage", tmp_dir);
	brs_storage_t *sa, *sb;
	CHECK_OK(brs_storage_open(uri, NULL, &sa));
	CHECK_OK(brs_storage_open(uri, NULL, &sb));
	char note[BRS_ID_LEN + 1];
	CHECK_OK(brs_note_create(a, NULL, "з робочого потоку", note));

	int pumps		 = 0;
	const unsigned f = BRS_SYNC_PULL | BRS_SYNC_PUSH | BRS_SYNC_BLOBS;
	CHECK_EQ_INT(worker_round(a, sa, f, &pumps), BRS_DONE);
	struct brs_sync_stats_t stats;
	CHECK_OK(brs_lib_sync_result(a, &stats));
	CHECK(stats.ops_sent > 0);
	CHECK(pumps > 0);
	CHECK_EQ_INT(worker_round(b, sb, f, &pumps), BRS_DONE);
	CHECK_OK(brs_lib_sync_result(b, &stats));
	struct brs_note_t n = {0};
	CHECK_OK(brs_note_get(b, note, copy_note, &n));
	CHECK_EQ_STR(n.title, "з робочого потоку");

	// an editor open on b hears a's next edit from brs_lib_sync_pump()
	brs_editor_t *eb, *ea;
	CHECK_OK(brs_editor_open(b, note, BRS_UNIT_UTF16, &eb));
	struct view_t v = {0};
	view_set(&v, BRS_UNIT_UTF16, "з робочого потоку");
	brs_editor_on_remote_edit(eb, on_view, &v);
	CHECK_OK(brs_editor_open(a, note, BRS_UNIT_CODEPOINT, &ea));
	CHECK_OK(brs_editor_replace(ea, 0, 0, "Текст ", strlen("Текст ")));
	brs_editor_close(ea);
	CHECK_EQ_INT(worker_round(a, sa, f, &pumps), BRS_DONE);
	CHECK_EQ_INT(worker_round(b, sb, f, &pumps), BRS_DONE);
	CHECK_EQ_INT(v.calls, 1);
	CHECK(view_same(eb, &v));
	brs_editor_close(eb);
	free(v.u);

	// one round at a time, of either kind
	struct loop_t l = {.wakes = 0};
	pthread_mutex_init(&l.mu, NULL);
	pthread_cond_init(&l.cv, NULL);
	int rc = brs_lib_sync_start(b, sb, f, wake, &l);
	CHECK(rc == BRS_WAIT);
	CHECK_EQ_INT(brs_lib_sync_begin(b, f), BRS_ERR_STATE);
	CHECK_EQ_INT(brs_lib_sync_start(b, sb, f, wake, &l), BRS_ERR_STATE);
	CHECK_EQ_INT(brs_lib_sync(b, uri, f, NULL), BRS_ERR_STATE);
	// cancel waits for the worker; the next pump finds nothing running
	brs_lib_sync_cancel(b);
	CHECK_EQ_INT(brs_lib_sync_pump(b), BRS_DONE);
	// and the library can close in the middle of a round
	CHECK_EQ_INT(brs_lib_sync_start(b, sb, f, wake, &l), BRS_WAIT);
	brs_lib_close(b);
	pthread_cond_destroy(&l.cv);
	pthread_mutex_destroy(&l.mu);

	// Apple's loop: next says BRS_WAIT (a positive status) while a response is due
	CHECK_OK(brs_lib_sync_begin(a, f));
	struct brs_req_t req;
	CHECK_OK(brs_lib_sync_next(a, &req));
	struct brs_req_t again;
	CHECK_EQ_INT(brs_lib_sync_next(a, &again), BRS_WAIT);
	struct brs_resp_t resp;
	CHECK_OK(brs_storage_exec(sa, &req, &resp));
	CHECK_OK(brs_lib_sync_complete(a, req.id, &resp));
	for (;;) {
		rc = brs_lib_sync_next(a, &req);
		if (rc != BRS_OK)
			break;
		CHECK_OK(brs_storage_exec(sa, &req, &resp));
		CHECK(brs_lib_sync_complete(a, req.id, &resp) >= 0);
	}
	CHECK_EQ_INT(rc, BRS_DONE);
	CHECK_OK(brs_lib_sync_result(a, NULL));

	free((char *)n.title);
	free((char *)n.snippet);
	brs_storage_free(sa);
	brs_storage_free(sb);
	brs_lib_close(a);
}


/* =========================================================
 * a device restored from a backup
 * ========================================================= */

// Apple's loop with the responses out of order: all that next hands out is taken, the last
// one is answered first
static int apple_round(brs_lib_t *lib, brs_storage_t *st, unsigned flags) {
	int rc = brs_lib_sync_begin(lib, flags), final = 0;
	if (rc < 0)
		return rc;
	struct brs_req_t reqs[32];
	size_t n = 0;
	for (;;) {
		if (!final) {
			while (n < 32 && (rc = brs_lib_sync_next(lib, &reqs[n])) == BRS_OK)
				n++;
			if (rc != BRS_OK && rc != BRS_WAIT)
				final = rc; // over; the requests still out are completed all the same
		}
		if (!n)
			break;
		const struct brs_req_t *r = &reqs[--n];
		struct brs_resp_t resp;
		const int erc = brs_storage_exec(st, r, &resp);
		if (erc < 0 && resp.status)
			resp = (struct brs_resp_t){.err = erc};
		brs_lib_sync_complete(lib, r->id, &resp);
	}
	if (!final)
		return BRS_ERR_STATE; // waiting with nothing out: it would hang
	return final == BRS_DONE ? brs_lib_sync_result(lib, NULL) : final;
}

static int any_round(int mode, brs_lib_t *lib, brs_storage_t *st, const char *uri) {
	const unsigned f = BRS_SYNC_PULL | BRS_SYNC_PUSH | BRS_SYNC_BLOBS;
	int pumps		 = 0;
	switch (mode) {
	case 0:
		return apple_round(lib, st, f);
	case 1: {
		const int rc = worker_round(lib, st, f, &pumps);
		return rc == BRS_DONE ? brs_lib_sync_result(lib, NULL) : rc;
	}
	default:
		return brs_lib_sync(lib, uri, f, NULL);
	}
}

static int copy_file(const char *from, const char *to) {
	FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
	int rc = in && out ? BRS_OK : BRS_ERR_IO;
	char buf[8192];
	size_t got;
	while (rc >= 0 && (got = fread(buf, 1, sizeof buf, in)) > 0)
		if (fwrite(buf, 1, got, out) != got)
			rc = BRS_ERR_IO;
	if (in)
		fclose(in);
	if (out && fclose(out))
		rc = BRS_ERR_IO;
	return rc;
}

// a database file with its WAL, as a backup takes it
static int backup(const char *from_name, const char *to_name) {
	char from[512], to[512];
	snprintf(from, sizeof from, "%s/%s.db", tmp_dir, from_name);
	snprintf(to, sizeof to, "%s/%s.db", tmp_dir, to_name);
	BRS_TRY(copy_file(from, to));
	strcat(from, "-wal");
	strcat(to, "-wal");
	return access(from, F_OK) == 0 ? copy_file(from, to) : BRS_OK;
}

static void append_text(void *arg, const char *text, size_t len) { brs_buf_append(arg, text, len); }

// a note's text, NUL-terminated, in out
static int note_text(brs_lib_t *lib, const char *id, brs_buf_t *out) {
	brs_buf_reset(out);
	BRS_TRY(brs_note_text(lib, id, append_text, out));
	return brs_buf_cstr(out);
}

// the view of an editor that notes when it got the whole text at once, and the Edit menu
struct watch_t {
	struct view_t v;
	bool whole;
	int undo_calls;
	bool can_undo;
};

static void on_watch(void *arg, size_t pos, size_t del, const char *ins, size_t len) {
	struct watch_t *w = arg;
	if (pos == 0 && del && del == w->v.n)
		w->whole = true;
	on_view(&w->v, pos, del, ins, len);
}

static void on_watch_undo(void *arg, bool can_undo, bool can_redo) {
	struct watch_t *w = arg;
	w->undo_calls++;
	w->can_undo = can_undo;
}

// A syncs, a backup of it is taken, A goes on and syncs, then A is lost; the backup comes back,
// writes before it syncs (the storage has other ops under those seqs), and syncs: the round
// moves it to a new device id and every edit of both lives stays
TEST(sync_restore) {
	static const char *const modes[] = {"Apple loop", "worker", "blocking"};
	for (int mode = 0; mode < 3; mode++) {
		printf("  %s\n", modes[mode]);
		char na[32], nr[32], nb[32], uri[600], note[BRS_ID_LEN + 1], lost[BRS_ID_LEN + 1], later[BRS_ID_LEN + 1];
		snprintf(na, sizeof na, "restore%d-a", mode);
		snprintf(nr, sizeof nr, "restore%d-a-backup", mode);
		snprintf(nb, sizeof nb, "restore%d-b", mode);
		snprintf(uri, sizeof uri, "dir:%s/restore%d-storage", tmp_dir, mode);
		brs_lib_t *a = open_lib(na), *b = open_lib(nb);
		brs_storage_t *st;
		CHECK_OK(brs_storage_open(uri, NULL, &st));
		CHECK(a && b);
		if (!a || !b)
			return;
		CHECK_OK(brs_note_create(a, NULL, "Спільна нотатка 📝", note));
		CHECK_OK(any_round(mode, a, st, uri));
		CHECK_OK(any_round(mode, b, st, uri));

		// the backup
		brs_lib_close(a);
		CHECK_OK(backup(na, nr));
		a = open_lib(na);
		brs_editor_t *ed;
		CHECK_OK(brs_editor_open(a, note, BRS_UNIT_CODEPOINT, &ed));
		CHECK_OK(brs_editor_replace(ed, brs_editor_length(ed), 0, "\nз майбутнього", strlen("\nз майбутнього")));
		brs_editor_close(ed);
		CHECK_OK(brs_note_create(a, NULL, "Втрачене майбутнє", lost));
		CHECK_OK(any_round(mode, a, st, uri));
		brs_lib_close(a);
		// segments of b to fetch beside a's: requests are out when the fork shows
		for (int i = 0; i < 3; i++) {
			char id[BRS_ID_LEN + 1];
			CHECK_OK(brs_note_create(b, NULL, "Від b", id));
			CHECK_OK(any_round(mode, b, st, uri));
		}

		// restored, it writes before it syncs; an editor stays open
		brs_lib_t *r = open_lib(nr);
		CHECK(r);
		if (!r)
			return;
		char tag[BRS_SYNC_TAG_LEN + 1], tag2[BRS_SYNC_TAG_LEN + 1];
		brs_lib_sync_tag(r, tag);
		CHECK_OK(brs_note_create(r, NULL, "Після відновлення", later));
		CHECK_OK(brs_editor_open(r, note, BRS_UNIT_UTF16, &ed));
		struct watch_t w = {0};
		view_set(&w.v, BRS_UNIT_UTF16, "Спільна нотатка 📝");
		brs_editor_on_remote_edit(ed, on_watch, &w);
		brs_editor_on_undo_state(ed, on_watch_undo, &w);
		const char *typed = "\nі відновлена";
		view_replace(&w.v, w.v.n, 0, typed, strlen(typed));
		CHECK_OK(brs_editor_replace(ed, brs_editor_length(ed), 0, typed, strlen(typed)));
		CHECK(w.can_undo);
		CHECK_OK(any_round(mode, r, st, uri));
		// the open note came again as a whole, with the lost future in it; its undo went
		CHECK(w.whole);
		CHECK(view_same(ed, &w.v));
		CHECK(!w.can_undo && !brs_editor_can_undo(ed));
		// a new device id: a new tag for the relay's pokes
		brs_lib_sync_tag(r, tag2);
		CHECK(strcmp(tag, tag2) != 0);
		CHECK_OK(any_round(mode, r, st, uri));
		CHECK_OK(any_round(mode, b, st, uri));

		// both lives of A everywhere
		brs_buf_t tr = BRS_BUF_INIT, tb = BRS_BUF_INIT;
		CHECK_OK(note_text(r, note, &tr));
		CHECK_OK(note_text(b, note, &tb));
		CHECK_EQ_STR((const char *)tr.data, (const char *)tb.data);
		CHECK(strstr((const char *)tb.data, "з майбутнього") && strstr((const char *)tb.data, "і відновлена"));
		const char *ids[2] = {lost, later};
		for (int i = 0; i < 2; i++) {
			CHECK_OK(note_text(r, ids[i], &tr));
			CHECK_OK(note_text(b, ids[i], &tb));
			CHECK_EQ_STR((const char *)tr.data, (const char *)tb.data);
		}
		uint32_t nr_notes = 0, nb_notes = 0;
		CHECK_OK(brs_note_count(r, NULL, &nr_notes));
		CHECK_OK(brs_note_count(b, NULL, &nb_notes));
		CHECK_EQ_INT((int)nr_notes, 6);
		CHECK_EQ_INT((int)nb_notes, 6);
		brs_buf_free(&tr);
		brs_buf_free(&tb);
		free(w.v.u);
		brs_editor_close(ed);
		brs_lib_close(r);
		brs_lib_close(b);
		brs_storage_free(st);
	}
}


/* =========================================================
 * main
 * ========================================================= */

int main(void) {
	snprintf(tmp_dir, sizeof tmp_dir, "%s/brs-api-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	if (!mkdtemp(tmp_dir)) {
		perror("mkdtemp");
		return 1;
	}
	brs_key_generate(key);
	RUN(keys);
	RUN(pairing);
	RUN(wrong_key);
	RUN(folders_and_notes);
	RUN(note_lists);
	RUN(editor_units);
	RUN(editor_commands);
	RUN(editor_notes_commands);
	RUN(editor_table);
	RUN(editor_undo_and_spans);
	RUN(editor_formatted);
	RUN(editor_remote);
	RUN(editor_surrogates);
	RUN(editor_failed_edit);
	RUN(editor_outlives_library);
	RUN(editor_shared);
	RUN(editor_undo_range);
	RUN(attach);
	RUN(md_from_html);
	RUN(note_dates);
	RUN(sync_worker);
	RUN(sync_restore);
	char cmd[512];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", tmp_dir);
	if (system(cmd) != 0)
		fprintf(stderr, "could not remove %s\n", tmp_dir);
	return test_summary();
}
