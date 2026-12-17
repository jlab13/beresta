/* =========================================================
 * beresta: the command line client of the core, for development, tests and scripts
 *
 *   beresta [-l <library.db>] <command> [arguments]
 *
 * The library defaults to $BERESTA_LIBRARY or ./beresta.db. Its key is read from the recovery
 * key text in $BERESTA_KEY, else from <library.db>.key (made by `init`, mode 0600): a key file
 * next to the database is fine for a development tool, not for the apps (they use the Keychain
 * and libsecret).
 * ========================================================= */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <beresta/beresta.h>


static const char USAGE[] = "usage: beresta [-l library.db] <command> [arguments]\n"
							"\n"
							"library\n"
							"  init                       create the library and its key file, print the recovery key\n"
							"  key                        print the recovery key\n"
							"  pair [uri]                 print the pairing text (QR code) of the key and the storage uri\n"
							"  join <text>                create the library of a pairing text or recovery key, print its uri\n"
							"  maintain                   purge what has been in the trash for 30 days\n"
							"folders\n"
							"  folders                    list the folders\n"
							"  folder-add <name>          create a folder, print its id\n"
							"  folder-rename <id> <name>\n"
							"  folder-rm <id>             delete a folder, its notes go to the trash\n"
							"notes\n"
							"  ls [-f folder] [-t tag] [-T] [-s updated|created|title]   list notes (-T: the trash)\n"
							"  new [-f folder] [text]     create a note from text or stdin, print its id\n"
							"  cat <id>                   print the note's Markdown\n"
							"  append <id> <text>         add a line at the end\n"
							"  replace <id> <pos> <del> <text>  edit in code points\n"
							"  edit <id>                  edit in $EDITOR\n"
							"  spans <id>                 print the style spans\n"
							"  toggle <id> <pos>          tick or untick the task at pos\n"
							"  mv <id> <folder>           move (\"\" = the default folder)\n"
							"  pin <id> | unpin <id> | trash <id> | restore <id> | purge <id>\n"
							"  attach <id> <file> [mime]  attach a file at the end of the note\n"
							"  attachment <id>            name, type, size and the decrypted file of an attachment\n"
							"  cache-trim [MB]            drop decrypted attachments beyond MB (none: all)\n"
							"  tags                       list the tags\n"
							"  import <dir>               <dir>/*.md into Notes, <dir>/<folder>/*.md into folders,\n"
							"                             dated as the files\n"
							"  export <dir>               every note as <dir>/<folder>/<title>.md\n"
							"  search <query>             full-text search\n"
							"sync\n"
							"  sync <uri> [pull|push|blobs|compact|all]   one round (default all but compact)\n"
							"      dir:/path  s3://bucket/prefix?endpoint=https://...&region=auto\n"
							"      webdav(s)://host/path  relay(s)://host   credentials: see docs/design.md\n"
							"  listen <relay uri>         pull whenever another device pokes the relay\n"
							"  relay-secret               print the relay secret of this library (for deploying the relay)\n";

static const char *lib_path = NULL;


/* =========================================================
 * helpers
 * ========================================================= */

static int fail(const char *what, int rc) {
	fprintf(stderr, "beresta: %s: %s\n", what, brs_strerror(rc));
	return 1;
}

static char *key_path(void) {
	static char path[4096];
	snprintf(path, sizeof path, "%s.key", lib_path);
	return path;
}

// the whole of a file (or stdin for "-") into a NUL-terminated buffer
static char *slurp(FILE *f, size_t *len) {
	size_t cap = 4096, n = 0;
	char *buf = malloc(cap);
	while (buf) {
		const size_t got = fread(buf + n, 1, cap - n - 1, f);
		n += got;
		if (got == 0)
			break;
		if (cap - n - 1 == 0) {
			char *more = realloc(buf, cap * 2);
			if (!more) {
				free(buf);
				return NULL;
			}
			buf = more;
			cap *= 2;
		}
	}
	if (buf) {
		buf[n] = 0;
		*len   = n;
	}
	return buf;
}

static int read_key(uint8_t key[BRS_KEY_LEN]) {
	const char *env = getenv("BERESTA_KEY");
	if (env && *env)
		return brs_key_from_recovery(env, key);
	FILE *f = fopen(key_path(), "r");
	if (!f) {
		fprintf(stderr, "beresta: no key: set BERESTA_KEY or run `beresta init` (%s)\n", key_path());
		return BRS_ERR_NOTFOUND;
	}
	size_t len;
	char *text = slurp(f, &len);
	fclose(f);
	if (!text)
		return BRS_ERR_NOMEM;
	const int rc = brs_key_from_recovery(text, key);
	free(text);
	return rc;
}

static int open_lib(brs_lib_t **lib) {
	uint8_t key[BRS_KEY_LEN];
	int rc = read_key(key);
	if (rc < 0)
		return rc;
	char host[256] = "cli";
	gethostname(host, sizeof host);
	const struct brs_lib_cfg_t cfg = {.path = lib_path, .key = key, .device_name = host};
	rc							   = brs_lib_open(&cfg, lib);
	memset(key, 0, sizeof key);
	return rc;
}

static void print_time(int64_t ms) {
	const time_t t = (time_t)(ms / 1000);
	struct tm tm;
	localtime_r(&t, &tm);
	char buf[32];
	strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tm);
	fputs(buf, stdout);
}


/* =========================================================
 * library
 * ========================================================= */

// a new library of key, its recovery key in the key file (printed if print)
static int make_library(const uint8_t key[BRS_KEY_LEN], bool print) {
	if (access(key_path(), F_OK) == 0 || access(lib_path, F_OK) == 0) {
		fprintf(stderr, "beresta: %s or its key exists already\n", lib_path);
		return 1;
	}
	char text[BRS_RECOVERY_LEN + 1];
	int rc = brs_key_to_recovery(key, text, sizeof text);
	if (rc < 0)
		return fail("recovery key", rc);
	const int fd = open(key_path(), O_WRONLY | O_CREAT | O_EXCL, 0600);
	if (fd < 0 || dprintf(fd, "%s\n", text) < 0) {
		fprintf(stderr, "beresta: %s: %s\n", key_path(), strerror(errno));
		return 1;
	}
	close(fd);
	brs_lib_t *lib;
	const struct brs_lib_cfg_t cfg = {.path = lib_path, .key = key};
	rc							   = brs_lib_open(&cfg, &lib);
	if (rc < 0)
		return fail("open", rc);
	brs_lib_close(lib);
	if (print)
		printf("%s\n", text);
	memset(text, 0, sizeof text);
	fprintf(stderr, "beresta: library %s, key in %s%s\n", lib_path, key_path(), print ? "; keep the recovery key above safe" : "");
	return 0;
}

static int cmd_init(void) {
	uint8_t key[BRS_KEY_LEN];
	brs_key_generate(key);
	const int ret = make_library(key, true);
	memset(key, 0, sizeof key);
	return ret;
}

// another device of a library: from its pairing text (the QR code) or its recovery key
static int cmd_join(const char *text) {
	uint8_t key[BRS_KEY_LEN];
	char uri[4096];
	int rc = brs_pairing_decode(text, key, uri, sizeof uri);
	if (rc == BRS_ERR_INVALID && strncasecmp(text, "beresta:", 8)) {
		uri[0] = 0;
		rc	   = brs_key_from_recovery(text, key);
	}
	if (rc < 0)
		return fail("join", rc);
	const int ret = make_library(key, false);
	memset(key, 0, sizeof key);
	// the storage to sync with, for the caller
	if (!ret && *uri)
		printf("%s\n", uri);
	return ret;
}

// the pairing text of this library (for a QR code), with the storage to sync with
static int cmd_pair(const char *uri) {
	uint8_t key[BRS_KEY_LEN];
	int rc = read_key(key);
	if (rc < 0)
		return fail("key", rc);
	const size_t cap = 67 + 3 * (uri ? strlen(uri) : 0);
	char *text		 = malloc(cap);
	rc				 = text ? brs_pairing_encode(key, uri, text, cap) : BRS_ERR_NOMEM;
	memset(key, 0, sizeof key);
	if (rc >= 0)
		printf("%s\n", text);
	free(text);
	return rc < 0 ? fail("pair", rc) : 0;
}

static int cmd_key(void) {
	uint8_t key[BRS_KEY_LEN];
	int rc = read_key(key);
	if (rc < 0)
		return fail("key", rc);
	char text[80];
	rc = brs_key_to_recovery(key, text, sizeof text);
	memset(key, 0, sizeof key);
	if (rc < 0)
		return fail("recovery key", rc);
	printf("%s\n", text);
	return 0;
}


/* =========================================================
 * listing callbacks
 * ========================================================= */

static int print_folder(void *arg, const struct brs_folder_t *f) {
	printf("%-32s  %4u  %s\n", *f->id ? f->id : "-", f->notes, *f->id ? f->name : "(Нотатки)");
	return 0;
}

static int print_note(void *arg, const struct brs_note_t *n) {
	printf("%s  ", n->id);
	print_time(n->updated);
	printf("  %s%s", n->pinned ? "📌 " : "", *n->title ? n->title : "(без назви)");
	if (n->tasks_total)
		printf("  [%u/%u]", n->tasks_done, n->tasks_total);
	for (uint32_t i = 0; i < n->n_tags; i++)
		printf("  #%s", n->tags[i]);
	if (arg && n->snippet && *n->snippet) {
		// search: show the snippet with the matches in brackets
		fputs("\n    ", stdout);
		for (const char *p = n->snippet; *p; p++)
			putchar(*p == '\x02' ? '[' : *p == '\x03' ? ']' : *p);
	}
	putchar('\n');
	return 0;
}

static int print_tag(void *arg, const struct brs_tag_t *t) {
	printf("#%s  %u\n", t->name, t->notes);
	return 0;
}

static void print_text(void *arg, const char *text, size_t len) { fwrite(text, 1, len, stdout); }

static void print_attachment(void *arg, const struct brs_attachment_t *a) {
	printf("%s\t%s\t%llu\t%ux%u\t", a->name, a->mime, (unsigned long long)a->size, a->width, a->height);
	*(bool *)arg = a->local;
}

static void print_path(void *arg, const char *path) { printf("%s\n", path); }

// its metadata and the decrypted file (made now if it is not in the cache)
static int cmd_attachment(brs_lib_t *lib, const char *id) {
	bool local = false;
	int rc	   = brs_attachment_get(lib, id, print_attachment, &local);
	if (rc >= 0 && !local)
		puts("(not downloaded)");
	else if (rc >= 0)
		rc = brs_attachment_open(lib, id, print_path, NULL);
	return rc < 0 ? fail("attachment", rc) : 0;
}


/* =========================================================
 * editing
 * ========================================================= */

// replace the whole text of a note by new_text with the smallest single edit: the common prefix
// and suffix stay, so the CRDT sees what really changed (and merges with other devices' edits)
static int set_text(brs_editor_t *ed, const char *new_text, size_t new_len) {
	const char *old;
	size_t old_len;
	int rc = brs_editor_text(ed, &old, &old_len);
	if (rc < 0)
		return rc;
	size_t pre = 0;
	while (pre < old_len && pre < new_len && old[pre] == new_text[pre])
		pre++;
	// back to a code point boundary
	while (pre > 0 && ((unsigned char)old[pre] & 0xc0) == 0x80)
		pre--;
	size_t suf = 0;
	while (suf < old_len - pre && suf < new_len - pre && old[old_len - 1 - suf] == new_text[new_len - 1 - suf])
		suf++;
	while (suf > 0 && ((unsigned char)old[old_len - suf] & 0xc0) == 0x80)
		suf--;
	// byte offsets to code points
	size_t pos = 0, del = 0;
	for (size_t i = 0; i < pre; i++)
		pos += ((unsigned char)old[i] & 0xc0) != 0x80;
	for (size_t i = pre; i < old_len - suf; i++)
		del += ((unsigned char)old[i] & 0xc0) != 0x80;
	return brs_editor_replace(ed, pos, del, new_text + pre, new_len - suf - pre);
}

static int with_editor(brs_lib_t *lib, const char *id, brs_editor_t **ed) {
	const int rc = brs_editor_open(lib, id, BRS_UNIT_CODEPOINT, ed);
	return rc < 0 ? fail(id, rc) : 0;
}

static int cmd_edit(brs_lib_t *lib, const char *id) {
	brs_editor_t *ed;
	if (with_editor(lib, id, &ed))
		return 1;
	const char *text;
	size_t len;
	brs_editor_text(ed, &text, &len);
	char tmp[]	 = "/tmp/beresta-XXXXXX.md";
	const int fd = mkstemps(tmp, 3);
	if (fd < 0 || write(fd, text, len) != (ssize_t)len) {
		brs_editor_close(ed);
		fprintf(stderr, "beresta: %s: %s\n", tmp, strerror(errno));
		return 1;
	}
	close(fd);
	const char *editor = getenv("EDITOR");
	char cmd[4200];
	snprintf(cmd, sizeof cmd, "%s '%s'", editor && *editor ? editor : "vi", tmp);
	int rc		   = system(cmd);
	FILE *f		   = fopen(tmp, "r");
	size_t new_len = 0;
	char *new_text = f ? slurp(f, &new_len) : NULL;
	if (f)
		fclose(f);
	unlink(tmp);
	if (rc != 0 || !new_text) {
		free(new_text);
		brs_editor_close(ed);
		fprintf(stderr, "beresta: the editor failed, nothing changed\n");
		return 1;
	}
	rc = set_text(ed, new_text, new_len);
	free(new_text);
	brs_editor_close(ed);
	return rc < 0 ? fail("edit", rc) : 0;
}

static int cmd_spans(brs_lib_t *lib, const char *id) {
	brs_editor_t *ed;
	if (with_editor(lib, id, &ed))
		return 1;
	const struct brs_span_t *spans;
	size_t n;
	int rc = brs_editor_spans(ed, &spans, &n);
	for (size_t i = 0; rc >= 0 && i < n; i++)
		printf("%zu %zu %d %u\n", spans[i].start, spans[i].end, spans[i].style, spans[i].level);
	brs_editor_close(ed);
	return rc < 0 ? fail("spans", rc) : 0;
}

static int cmd_replace(brs_lib_t *lib, const char *id, const char *pos, const char *del, const char *text) {
	brs_editor_t *ed;
	if (with_editor(lib, id, &ed))
		return 1;
	const int rc = brs_editor_replace(ed, strtoul(pos, NULL, 10), strtoul(del, NULL, 10), text, strlen(text));
	brs_editor_close(ed);
	return rc < 0 ? fail("replace", rc) : 0;
}

static int cmd_append(brs_lib_t *lib, const char *id, const char *line) {
	brs_editor_t *ed;
	if (with_editor(lib, id, &ed))
		return 1;
	const size_t end = brs_editor_length(ed);
	int rc			 = 0;
	if (end > 0)
		rc = brs_editor_replace(ed, end, 0, "\n", 1);
	if (rc >= 0)
		rc = brs_editor_replace(ed, brs_editor_length(ed), 0, line, strlen(line));
	brs_editor_close(ed);
	return rc < 0 ? fail("append", rc) : 0;
}

static int cmd_toggle(brs_lib_t *lib, const char *id, const char *pos) {
	brs_editor_t *ed;
	if (with_editor(lib, id, &ed))
		return 1;
	const int rc = brs_editor_toggle_task(ed, strtoul(pos, NULL, 10));
	brs_editor_close(ed);
	return rc < 0 ? fail("toggle", rc) : 0;
}

static int cmd_attach(brs_lib_t *lib, const char *id, const char *file, const char *mime) {
	brs_editor_t *ed;
	if (with_editor(lib, id, &ed))
		return 1;
	const char *name = strrchr(file, '/') ? strrchr(file, '/') + 1 : file;
	const size_t end = brs_editor_length(ed);
	int rc			 = end > 0 ? brs_editor_replace(ed, end, 0, "\n", 1) : 0;
	if (rc >= 0)
		rc = brs_editor_attach(ed, brs_editor_length(ed), file, name, mime ? mime : "application/octet-stream", NULL, 0, 0, 0);
	brs_editor_close(ed);
	return rc < 0 ? fail("attach", rc) : 0;
}


/* =========================================================
 * import and export of plain Markdown files
 * ========================================================= */

static bool is_note_file(const char *name) {
	const char *dot = strrchr(name, '.');
	return name[0] != '.' && dot && (!strcmp(dot, ".md") || !strcmp(dot, ".markdown") || !strcmp(dot, ".txt"));
}

struct find_folder {
	const char *name;
	char id[BRS_ID_LEN + 1];
	bool found;
};

static int match_folder(void *arg, const struct brs_folder_t *f) {
	struct find_folder *ff = arg;
	if (*f->id && !strcmp(f->name, ff->name)) {
		snprintf(ff->id, sizeof ff->id, "%s", f->id);
		ff->found = true;
		return 1;
	}
	return 0;
}

static int64_t file_mtime_ms(const struct stat *st) {
#ifdef __APPLE__
	return (int64_t)st->st_mtimespec.tv_sec * 1000 + st->st_mtimespec.tv_nsec / 1000000;
#else
	return (int64_t)st->st_mtim.tv_sec * 1000 + st->st_mtim.tv_nsec / 1000000;
#endif
}

// the files of dir (one level) into folder, with their dates; returns how many failed
static int import_files(brs_lib_t *lib, const char *dir, const char *folder, int *count) {
	DIR *d = opendir(dir);
	if (!d) {
		fprintf(stderr, "beresta: %s: %s\n", dir, strerror(errno));
		return 1;
	}
	int failed = 0;
	struct dirent *e;
	while ((e = readdir(d))) {
		char path[4096];
		snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
		struct stat st;
		if (!is_note_file(e->d_name) || stat(path, &st) || !S_ISREG(st.st_mode))
			continue;
		FILE *f = fopen(path, "r");
		size_t len;
		char *text = f ? slurp(f, &len) : NULL;
		if (f)
			fclose(f);
		char id[BRS_ID_LEN + 1];
		int rc = text ? brs_note_create(lib, folder, text, id) : BRS_ERR_IO;
		free(text);
		// the note keeps the file's date (a file has no portable creation time: both)
		const int64_t ms = file_mtime_ms(&st);
		if (rc >= 0 && ms > 0)
			rc = brs_note_set_dates(lib, id, ms, ms);
		if (rc < 0) {
			fprintf(stderr, "beresta: %s: %s\n", path, brs_strerror(rc));
			failed++;
		} else
			(*count)++;
	}
	closedir(d);
	return failed;
}

// <dir>/*.md into the default folder, <dir>/<sub>/*.md into the folder <sub>
static int cmd_import(brs_lib_t *lib, const char *dir) {
	int count = 0, failed = import_files(lib, dir, NULL, &count);
	DIR *d = opendir(dir);
	if (!d)
		return fail(dir, BRS_ERR_IO);
	struct dirent *e;
	while ((e = readdir(d))) {
		char path[4096];
		snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
		struct stat st;
		if (e->d_name[0] == '.' || stat(path, &st) || !S_ISDIR(st.st_mode))
			continue;
		struct find_folder ff = {.name = e->d_name};
		int rc				  = brs_folder_create(lib, e->d_name, ff.id);
		if (rc == BRS_ERR_CONFLICT) {
			brs_folders(lib, match_folder, &ff);
			rc = ff.found ? BRS_OK : rc;
		}
		if (rc < 0) {
			fprintf(stderr, "beresta: folder %s: %s\n", e->d_name, brs_strerror(rc));
			failed++;
			continue;
		}
		failed += import_files(lib, path, ff.id, &count);
	}
	closedir(d);
	fprintf(stderr, "beresta: imported %d notes%s\n", count, failed ? ", some failed" : "");
	return failed ? 1 : 0;
}

struct export_ctx {
	brs_lib_t *lib;
	const char *dir;
	char folders[256][BRS_ID_LEN + 1];
	char names[256][256];
	int n_folders;
	int count, failed;
};

static int collect_folder(void *arg, const struct brs_folder_t *f) {
	struct export_ctx *c = arg;
	if (c->n_folders < 256) {
		snprintf(c->folders[c->n_folders], sizeof c->folders[0], "%s", f->id);
		snprintf(c->names[c->n_folders], sizeof c->names[0], "%s", *f->id ? f->name : "");
		c->n_folders++;
	}
	return 0;
}

// a file name from a title: no '/', no leading dot, not empty, at most ~120 bytes of whole
// characters
static void file_name(const char *title, char *out, size_t cap) {
	size_t n = 0;
	for (const unsigned char *p = (const unsigned char *)title; *p;) {
		size_t len = *p < 0x80 ? 1 : *p >= 0xf0 ? 4 : *p >= 0xe0 ? 3 : 2;
		if (n + len >= cap || n + len > 120)
			break;
		for (size_t i = 0; i < len && p[i]; i++)
			out[n++] = p[i] == '/' || p[i] == '\\' || p[i] == ':' ? '-' : (char)p[i];
		p += len;
	}
	out[n] = 0;
	if (!n || out[0] == '.')
		snprintf(out, cap, "%s", "Без назви");
}

static void write_text(void *arg, const char *text, size_t len) {
	if (fwrite(text, 1, len, arg) != len)
		fputs("beresta: short write\n", stderr);
}

static int export_note(void *arg, const struct brs_note_t *n) {
	struct export_ctx *c = arg;
	const char *sub		 = "";
	for (int i = 0; i < c->n_folders; i++)
		if (!strcmp(c->folders[i], n->folder))
			sub = c->names[i];
	char dir[4096], name[512], path[sizeof dir + sizeof name + 32];
	snprintf(dir, sizeof dir, "%s%s%s", c->dir, *sub ? "/" : "", sub);
	mkdir(dir, 0755);
	file_name(n->title, name, sizeof name);
	snprintf(path, sizeof path, "%s/%s.md", dir, name);
	for (int i = 2; access(path, F_OK) == 0; i++)
		snprintf(path, sizeof path, "%s/%s (%d).md", dir, name, i);
	FILE *f = fopen(path, "w");
	if (!f || brs_note_text(c->lib, n->id, write_text, f) < 0) {
		fprintf(stderr, "beresta: %s: %s\n", path, strerror(errno));
		c->failed++;
	} else
		c->count++;
	if (f)
		fclose(f);
	return 0;
}

// every live note as <dir>/<folder>/<title>.md (the default folder at the top)
static int cmd_export(brs_lib_t *lib, const char *dir) {
	if (mkdir(dir, 0755) && errno != EEXIST)
		return fail(dir, BRS_ERR_IO);
	struct export_ctx *c = calloc(1, sizeof *c);
	if (!c)
		return fail("export", BRS_ERR_NOMEM);
	c->lib = lib;
	c->dir = dir;
	int rc = brs_folders(lib, collect_folder, c);
	if (rc >= 0)
		rc = brs_notes(lib, NULL, export_note, c);
	fprintf(stderr, "beresta: exported %d notes to %s%s\n", c->count, dir, c->failed ? ", some failed" : "");
	const int ret = rc < 0 ? fail("export", rc) : c->failed ? 1 : 0;
	free(c);
	return ret;
}


/* =========================================================
 * sync
 * ========================================================= */

static int cmd_sync(brs_lib_t *lib, const char *uri, const char *mode) {
	unsigned flags = BRS_SYNC_PULL | BRS_SYNC_PUSH | BRS_SYNC_BLOBS;
	if (mode) {
		if (!strcmp(mode, "pull"))
			flags = BRS_SYNC_PULL;
		else if (!strcmp(mode, "push"))
			flags = BRS_SYNC_PUSH;
		else if (!strcmp(mode, "blobs"))
			flags = BRS_SYNC_BLOBS;
		else if (!strcmp(mode, "compact"))
			flags = BRS_SYNC_COMPACT;
		else if (!strcmp(mode, "all"))
			flags = BRS_SYNC_ALL;
		else {
			fputs(USAGE, stderr);
			return 2;
		}
	}
	struct brs_sync_stats_t st = {0};
	const int rc			   = brs_lib_sync(lib, uri, flags, &st);
	if (rc < 0)
		return fail("sync", rc);
	printf("sent %llu ops, applied %llu, up %llu B, down %llu B, %u requests, %u other devices, %u pending, %u skipped\n",
			(unsigned long long)st.ops_sent, (unsigned long long)st.ops_applied, (unsigned long long)st.bytes_up,
			(unsigned long long)st.bytes_down, st.requests, st.devices, st.pending, st.skipped);
	return 0;
}

struct listen_ctx {
	brs_lib_t *lib;
	const char *uri;
	char tag[BRS_SYNC_TAG_LEN + 1];
};

static int on_poke(void *arg, const char *from) {
	struct listen_ctx *c = arg;
	// NULL: (re)connected, pokes may have been missed meanwhile
	if (from && !strcmp(from, c->tag))
		return 0;
	fprintf(stderr, "beresta: %s%s\n", from ? "poke from " : "connected", from ? from : "");
	struct brs_sync_stats_t st;
	const int rc = brs_lib_sync(c->lib, c->uri, BRS_SYNC_PULL | BRS_SYNC_BLOBS, &st);
	if (rc < 0)
		fprintf(stderr, "beresta: sync: %s\n", brs_strerror(rc));
	else
		fprintf(stderr, "beresta: applied %llu ops\n", (unsigned long long)st.ops_applied);
	return 0;
}

// wait for pokes of a relay and pull after each (single-threaded: the library is used from
// the listener's callback only)
static int cmd_listen(brs_lib_t *lib, const char *uri) {
	struct listen_ctx c = {lib, uri, ""};
	brs_lib_sync_tag(lib, c.tag);
	char secret[BRS_RELAY_SECRET_LEN + 1];
	brs_lib_relay_secret(lib, secret);
	brs_storage_t *st;
	int rc = brs_storage_open(uri, secret, &st);
	memset(secret, 0, sizeof secret);
	if (rc < 0)
		return fail(uri, rc);
	static volatile int stop = 0;
	rc						 = brs_storage_listen(st, on_poke, &c, &stop);
	brs_storage_free(st);
	return rc < 0 ? fail("listen", rc) : 0;
}

static int cmd_relay_secret(brs_lib_t *lib) {
	char secret[BRS_RELAY_SECRET_LEN + 1];
	brs_lib_relay_secret(lib, secret);
	printf("%s\n", secret);
	memset(secret, 0, sizeof secret);
	return 0;
}


/* =========================================================
 * main
 * ========================================================= */

int main(int argc, char **argv) {
	lib_path = getenv("BERESTA_LIBRARY");
	if (!lib_path || !*lib_path)
		lib_path = "beresta.db";
	// options before the command only: the rest belongs to the command
	int opt;
	while ((opt = getopt(argc, argv, "+l:h")) != -1) {
		switch (opt) {
		case 'l':
			lib_path = optarg;
			break;
		case 'h':
			fputs(USAGE, stdout);
			return 0;
		default:
			fputs(USAGE, stderr);
			return 2;
		}
	}
	argc -= optind;
	argv += optind;
	if (argc < 1) {
		fputs(USAGE, stderr);
		return 2;
	}
	const char *cmd = argv[0];
	if (!strcmp(cmd, "init"))
		return cmd_init();
	if (!strcmp(cmd, "key"))
		return cmd_key();
	if (!strcmp(cmd, "pair"))
		return cmd_pair(argc > 1 ? argv[1] : NULL);
	if (!strcmp(cmd, "join")) {
		if (argc < 2) {
			fputs(USAGE, stderr);
			return 2;
		}
		return cmd_join(argv[1]);
	}

	brs_lib_t *lib;
	int rc = open_lib(&lib);
	if (rc < 0)
		return fail(lib_path, rc);
	int ret = 0;
#define NEED(n)                                                                                                                            \
	if (argc < (n) + 1) {                                                                                                                  \
		fputs(USAGE, stderr);                                                                                                              \
		ret = 2;                                                                                                                           \
		goto out;                                                                                                                          \
	}
#define CHECK_RC(what)                                                                                                                     \
	if (rc < 0)                                                                                                                            \
	ret = fail(what, rc)

	if (!strcmp(cmd, "maintain")) {
		rc = brs_lib_maintain(lib);
		CHECK_RC("maintain");
	} else if (!strcmp(cmd, "folders")) {
		rc = brs_folders(lib, print_folder, NULL);
		CHECK_RC("folders");
	} else if (!strcmp(cmd, "folder-add")) {
		NEED(1);
		char id[BRS_ID_LEN + 1];
		rc = brs_folder_create(lib, argv[1], id);
		if (rc >= 0)
			printf("%s\n", id);
		CHECK_RC("folder-add");
	} else if (!strcmp(cmd, "folder-rename")) {
		NEED(2);
		rc = brs_folder_rename(lib, argv[1], argv[2]);
		CHECK_RC("folder-rename");
	} else if (!strcmp(cmd, "folder-rm")) {
		NEED(1);
		rc = brs_folder_delete(lib, argv[1]);
		CHECK_RC("folder-rm");
	} else if (!strcmp(cmd, "ls")) {
		struct brs_note_query_t q = {0};
		optind					  = 1;
		while ((opt = getopt(argc, argv, "f:t:Ts:")) != -1) {
			if (opt == 's') {
				// in the order of enum brs_note_order_t
				static const char *const orders[] = {"updated", "created", "title"};
				size_t i						  = 0;
				while (i < sizeof orders / sizeof *orders && strcmp(optarg, orders[i]))
					i++;
				if (i == sizeof orders / sizeof *orders) {
					ret = 2;
					goto out;
				}
				q.order = (enum brs_note_order_t)i;
			} else if (opt == 'f')
				q.folder = optarg;
			else if (opt == 't')
				q.tag = optarg[0] == '#' ? optarg + 1 : optarg;
			else if (opt == 'T')
				q.trash = true;
			else {
				ret = 2;
				goto out;
			}
		}
		rc = brs_notes(lib, &q, print_note, NULL);
		CHECK_RC("ls");
	} else if (!strcmp(cmd, "new")) {
		const char *folder = NULL;
		optind			   = 1;
		while ((opt = getopt(argc, argv, "f:")) != -1) {
			if (opt == 'f')
				folder = optarg;
			else {
				ret = 2;
				goto out;
			}
		}
		char *text = NULL;
		size_t len = 0;
		if (optind < argc)
			text = strdup(argv[optind]);
		else
			text = slurp(stdin, &len);
		char id[BRS_ID_LEN + 1];
		rc = text ? brs_note_create(lib, folder, text, id) : BRS_ERR_NOMEM;
		free(text);
		if (rc >= 0)
			printf("%s\n", id);
		CHECK_RC("new");
	} else if (!strcmp(cmd, "cat")) {
		NEED(1);
		rc = brs_note_text(lib, argv[1], print_text, NULL);
		CHECK_RC(argv[1]);
	} else if (!strcmp(cmd, "append")) {
		NEED(2);
		ret = cmd_append(lib, argv[1], argv[2]);
	} else if (!strcmp(cmd, "replace")) {
		NEED(4);
		ret = cmd_replace(lib, argv[1], argv[2], argv[3], argv[4]);
	} else if (!strcmp(cmd, "edit")) {
		NEED(1);
		ret = cmd_edit(lib, argv[1]);
	} else if (!strcmp(cmd, "spans")) {
		NEED(1);
		ret = cmd_spans(lib, argv[1]);
	} else if (!strcmp(cmd, "toggle")) {
		NEED(2);
		ret = cmd_toggle(lib, argv[1], argv[2]);
	} else if (!strcmp(cmd, "mv")) {
		NEED(2);
		rc = brs_note_move(lib, argv[1], argv[2]);
		CHECK_RC("mv");
	} else if (!strcmp(cmd, "pin") || !strcmp(cmd, "unpin")) {
		NEED(1);
		rc = brs_note_pin(lib, argv[1], cmd[0] == 'p');
		CHECK_RC(cmd);
	} else if (!strcmp(cmd, "trash")) {
		NEED(1);
		rc = brs_note_trash(lib, argv[1]);
		CHECK_RC("trash");
	} else if (!strcmp(cmd, "restore")) {
		NEED(1);
		rc = brs_note_restore(lib, argv[1]);
		CHECK_RC("restore");
	} else if (!strcmp(cmd, "purge")) {
		NEED(1);
		rc = brs_note_purge(lib, argv[1]);
		CHECK_RC("purge");
	} else if (!strcmp(cmd, "attach")) {
		NEED(2);
		ret = cmd_attach(lib, argv[1], argv[2], argc > 3 ? argv[3] : NULL);
	} else if (!strcmp(cmd, "attachment")) {
		NEED(1);
		ret = cmd_attachment(lib, argv[1]);
	} else if (!strcmp(cmd, "import")) {
		NEED(1);
		ret = cmd_import(lib, argv[1]);
	} else if (!strcmp(cmd, "export")) {
		NEED(1);
		ret = cmd_export(lib, argv[1]);
	} else if (!strcmp(cmd, "tags")) {
		rc = brs_tags(lib, print_tag, NULL);
		CHECK_RC("tags");
	} else if (!strcmp(cmd, "cache-trim")) {
		rc = brs_lib_cache_trim(lib, argc > 1 ? strtoull(argv[1], NULL, 10) << 20 : 0);
		CHECK_RC("cache-trim");
	} else if (!strcmp(cmd, "search")) {
		NEED(1);
		rc = brs_search(lib, argv[1], 50, print_note, (void *)1);
		CHECK_RC("search");
	} else if (!strcmp(cmd, "sync")) {
		NEED(1);
		ret = cmd_sync(lib, argv[1], argc > 2 ? argv[2] : NULL);
	} else if (!strcmp(cmd, "listen")) {
		NEED(1);
		ret = cmd_listen(lib, argv[1]);
	} else if (!strcmp(cmd, "relay-secret")) {
		ret = cmd_relay_secret(lib);
	} else {
		fputs(USAGE, stderr);
		ret = 2;
	}
out:
	brs_lib_close(lib);
	return ret;
}
