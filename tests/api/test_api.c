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

static void get_text(void *arg, const char *text, size_t len) {
	brs_buf_t *b = arg;
	brs_buf_reset(b);
	brs_buf_append(b, text, len);
	brs_buf_cstr(b);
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
	CHECK_EQ_INT((int)strlen(text), 65);
	CHECK_OK(brs_key_from_recovery(text, back));
	CHECK(!memcmp(back, k, sizeof k));
	char small[64];
	CHECK_EQ_INT(brs_key_to_recovery(k, small, sizeof small), BRS_ERR_RANGE);
	text[3] = text[3] == '0' ? '1' : '0';
	CHECK_EQ_INT(brs_key_from_recovery(text, back), BRS_ERR_INVALID);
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


/* =========================================================
 * the editor
 * ========================================================= */

struct remote_t {
	brs_buf_t ui; // the text as the UI keeps it, changed only through the callback (UTF-8, but
				  // positions arrive in the editor's unit)
	enum brs_unit_t unit;
	int calls;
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
	brs_editor_t *again;
	CHECK_EQ_INT(brs_editor_open(lib, note, BRS_UNIT_CODEPOINT, &again), BRS_ERR_BUSY);
	brs_editor_close(ed);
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

	// undo takes back the tick, then the typing
	size_t pos;
	CHECK_OK(brs_editor_undo(ed, &pos));
	check_ui(ed, &r);
	CHECK(strstr(text = r.ui.data ? (const char *)r.ui.data : "", "- [ ] 🍎") != NULL);
	while (brs_editor_can_undo(ed))
		CHECK_OK(brs_editor_undo(ed, &pos));
	check_ui(ed, &r);
	CHECK_EQ_INT((int)r.ui.len, 0);
	CHECK_EQ_INT(brs_editor_undo(ed, &pos), BRS_DONE);
	CHECK(brs_editor_can_redo(ed));
	CHECK_OK(brs_editor_redo(ed, &pos));
	check_ui(ed, &r);

	brs_editor_close(ed);
	brs_buf_free(&r.ui);
	brs_lib_close(lib);
}

// another device edits the note while it is open here: the UI gets UTF-16 deltas that keep its
// text equal to the note's, and the cursor follows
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

struct attachment_t {
	char name[64], mime[64], path[512];
	uint64_t size;
	uint32_t width;
	bool has_thumb;
};

static void copy_attachment(void *arg, const struct brs_attachment_t *a) {
	struct attachment_t *got = arg;
	snprintf(got->name, sizeof got->name, "%s", a->name);
	snprintf(got->mime, sizeof got->mime, "%s", a->mime);
	snprintf(got->path, sizeof got->path, "%s", a->path ? a->path : "");
	got->size	   = a->size;
	got->width	   = a->width;
	got->has_thumb = a->thumb != NULL;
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
	brs_editor_close(ed);

	char id[BRS_ID_LEN + 1] = {0};
	if (link)
		memcpy(id, strstr(link, "blob:") + 5, BRS_ID_LEN);
	struct attachment_t got = {0};
	CHECK_OK(brs_attachment_get(lib, id, copy_attachment, &got));
	CHECK_EQ_STR(got.name, "photo [1].jpg");
	CHECK_EQ_STR(got.mime, "image/jpeg");
	CHECK_EQ_U64(got.size, 100000);
	CHECK_EQ_INT((int)got.width, 640);
	CHECK(got.has_thumb);
	// the decrypted copy is the file
	FILE *in = got.path[0] ? fopen(got.path, "rb") : NULL;
	CHECK(in != NULL);
	if (in) {
		int i = 0, c;
		while ((c = fgetc(in)) != EOF && c == ((i * 7) & 0xff))
			i++;
		CHECK_EQ_INT(i, 100000);
		fclose(in);
	}
	brs_buf_free(&r.ui);
	brs_lib_close(lib);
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
	RUN(wrong_key);
	RUN(folders_and_notes);
	RUN(editor_units);
	RUN(editor_undo_and_spans);
	RUN(editor_remote);
	RUN(attach);
	char cmd[512];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", tmp_dir);
	if (system(cmd) != 0)
		fprintf(stderr, "could not remove %s\n", tmp_dir);
	return test_summary();
}
