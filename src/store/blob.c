#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "blob/blob.h"
#include "store/internal.h"
#include "util/utf8.h"


/* =========================================================
 * files
 *
 * <blob_dir>/<hex>          the encrypted blob (what the storage has under v1/b/)
 * <blob_dir>/cache/<hex>.e  the decrypted file, with the extension of its name; its mtime is
 *                           when it was last opened (brs_store_blob_cache_trim())
 * <blob_dir>/tmp/           downloads and adds in progress, emptied at open
 * ========================================================= */

static int dir_needed(brs_store_t *s) { return s->blob_dir ? BRS_OK : BRS_ERR_STATE; }

static int enc_path(brs_store_t *s, const brs_id_t *id, brs_buf_t *out) {
	char hex[BRS_ID_HEX_LEN + 1];
	brs_id_hex(id, hex);
	BRS_TRY(brs_buf_printf(out, "%s/%s", s->blob_dir, hex));
	return brs_buf_cstr(out);
}

static bool file_exists(const char *path) {
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// a fresh name in the tmp directory
static int tmp_path(brs_store_t *s, const char *what, brs_buf_t *out) {
	uint8_t rnd[8];
	char hex[2 * sizeof rnd + 1];
	brs_random(rnd, sizeof rnd);
	brs_hex(rnd, sizeof rnd, hex);
	BRS_TRY(brs_buf_printf(out, "%s/%s-%s", s->tmp_dir, what, hex));
	return brs_buf_cstr(out);
}

// the extension of a file name, for the decrypted copy (viewers go by it): ".jpg", or ""
static void extension(const char *name, char out[12]) {
	out[0]			= 0;
	const char *dot = name ? strrchr(name, '.') : NULL;
	if (!dot || dot == name || strlen(dot) > 10)
		return;
	for (const char *p = dot + 1; *p; p++)
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9')))
			return;
	if (dot[1])
		strcpy(out, dot);
}

void store_blob_cleanup(brs_store_t *s) {
	if (!s->blob_dir)
		return;
	// a crash may leave half-written files: "<hex>.tmp.XXXXXX" of the blob module, our tmp/
	const char *dirs[] = {s->tmp_dir, s->blob_dir, s->cache_dir};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(dirs); i++) {
		DIR *dir = opendir(dirs[i]);
		if (!dir)
			continue;
		struct dirent *e;
		brs_buf_t path = BRS_BUF_INIT;
		while ((e = readdir(dir)) != NULL) {
			if (e->d_name[0] == '.' || (i > 0 && !strstr(e->d_name, ".tmp.")))
				continue;
			brs_buf_reset(&path);
			if (brs_buf_printf(&path, "%s/%s", dirs[i], e->d_name) >= 0 && brs_buf_cstr(&path) >= 0 && file_exists((char *)path.data))
				unlink((char *)path.data);
		}
		brs_buf_free(&path);
		closedir(dir);
	}
}


/* =========================================================
 * adding
 * ========================================================= */

// record a blob whose encrypted file is now at enc (moved to its place): a BLOB_ADD op unless
// the blob is known; BRS_DONE then
static int add_encrypted(brs_store_t *s, const brs_id_t *id, uint64_t size, const char *enc, const char *mime, const char *name,
		const brs_id_t *thumb, uint32_t width, uint32_t height) {
	brs_buf_t final = BRS_BUF_INIT;
	int rc			= enc_path(s, id, &final);
	if (rc >= 0 && rename(enc, (char *) final.data) != 0)
		rc = BRS_ERR_IO;
	brs_buf_free(&final);
	if (rc < 0) {
		unlink(enc);
		return rc;
	}
	BRS_TRY(store_txn_begin(s));
	sqlite3_stmt *st;
	bool known = false;
	rc		   = store_sql(s, "SELECT hlc FROM blobs WHERE id = ?", &st);
	if (rc >= 0) {
		store_bind_id(st, 1, id);
		known = sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int64(st, 0) != 0;
		sqlite3_reset(st);
	}
	if (rc >= 0 && !known) {
		struct brs_opdata_t op = {
				.kind	  = BRS_OP_BLOB_ADD,
				.id		  = *id,
				.size	  = size,
				.str	  = mime ? mime : "",
				.str_len  = mime ? strlen(mime) : 0,
				.name	  = name ? name : "",
				.name_len = name ? strlen(name) : 0,
				.width	  = width,
				.height	  = height,
		};
		if (thumb)
			op.thumb = *thumb;
		rc = store_op_local(s, &op, store_next_seq(s), 1, NULL);
	}
	if (rc >= 0)
		rc = store_sql(s, "UPDATE blobs SET local = 1 WHERE id = ?", &st);
	if (rc >= 0) {
		store_bind_id(st, 1, id);
		rc = store_exec_step(s, st);
	}
	if (rc >= 0)
		rc = store_event(s, BRS_OBJ_BLOB, id);
	rc = store_txn_end(s, rc);
	return rc < 0 ? rc : known ? BRS_DONE : BRS_OK;
}

static int check_meta(const char *mime, const char *name) {
	if ((mime && !brs_utf8_valid(mime, strlen(mime))) || (name && !brs_utf8_valid(name, strlen(name))))
		return BRS_ERR_INVALID;
	return BRS_OK;
}

int brs_store_blob_add(brs_store_t *s, const char *path, const char *mime, const char *name, const brs_id_t *thumb, uint32_t width,
		uint32_t height, brs_id_t *out) {
	BRS_TRY(dir_needed(s));
	if (!path)
		return BRS_ERR_INVALID;
	BRS_TRY(check_meta(mime, name));
	brs_buf_t tmp = BRS_BUF_INIT;
	brs_id_t id;
	uint64_t size;
	int rc = tmp_path(s, "add", &tmp);
	if (rc >= 0)
		rc = brs_blob_encrypt_file(s->key, path, (char *)tmp.data, &id, &size);
	if (rc >= 0)
		rc = add_encrypted(s, &id, size, (char *)tmp.data, mime, name, thumb, width, height);
	brs_buf_free(&tmp);
	if (rc >= 0 && out)
		*out = id;
	return rc;
}

int brs_store_blob_add_mem(brs_store_t *s, const void *data, size_t len, const char *mime, const char *name, const brs_id_t *thumb,
		uint32_t width, uint32_t height, brs_id_t *out) {
	BRS_TRY(dir_needed(s));
	if (!data && len)
		return BRS_ERR_INVALID;
	BRS_TRY(check_meta(mime, name));
	brs_buf_t tmp = BRS_BUF_INIT, enc = BRS_BUF_INIT;
	brs_id_t id;
	int rc = tmp_path(s, "add", &tmp);
	if (rc >= 0)
		rc = brs_blob_encrypt(s->key, data ? data : "", len, &id, &enc);
	if (rc >= 0) {
		FILE *f = fopen((char *)tmp.data, "wb");
		if (!f || fwrite(enc.data, 1, enc.len, f) != enc.len)
			rc = BRS_ERR_IO;
		if (f && fclose(f) != 0)
			rc = BRS_ERR_IO;
		if (rc < 0)
			unlink((char *)tmp.data);
	}
	if (rc >= 0)
		rc = add_encrypted(s, &id, len, (char *)tmp.data, mime, name, thumb, width, height);
	brs_buf_free(&tmp);
	brs_buf_free(&enc);
	if (rc >= 0 && out)
		*out = id;
	return rc;
}


/* =========================================================
 * reading
 * ========================================================= */

static int cache_path(brs_store_t *s, const brs_id_t *id, brs_buf_t *out);

int brs_store_blob_get(brs_store_t *s, const brs_id_t *id, brs_store_blob_cb cb, void *arg) {
	sqlite3_stmt *st;
	if (sqlite3_prepare_v2(s->db, "SELECT size, mime, name, thumb, width, height, local, uploaded FROM blobs WHERE id = ? AND hlc != 0", -1,
				&st, NULL) != SQLITE_OK)
		return BRS_ERR_DB;
	store_bind_id(st, 1, id);
	int rc = sqlite3_step(st);
	if (rc == SQLITE_ROW) {
		struct brs_blob_info_t b = {
				.id		  = *id,
				.size	  = store_col_u64(st, 0),
				.mime	  = (const char *)sqlite3_column_text(st, 1),
				.name	  = (const char *)sqlite3_column_text(st, 2),
				.width	  = (uint32_t)sqlite3_column_int64(st, 4),
				.height	  = (uint32_t)sqlite3_column_int64(st, 5),
				.local	  = sqlite3_column_int(st, 6) != 0,
				.uploaded = sqlite3_column_int(st, 7) != 0,
		};
		store_col_id(st, 3, &b.thumb);
		if (s->blob_dir) {
			brs_buf_t plain = BRS_BUF_INIT;
			rc				= cache_path(s, id, &plain);
			b.cached		= rc >= 0 && file_exists((const char *)plain.data);
			brs_buf_free(&plain);
		}
		rc = rc < 0 ? rc : cb(arg, &b);
	} else
		rc = rc == SQLITE_DONE ? BRS_ERR_NOTFOUND : BRS_ERR_DB;
	sqlite3_finalize(st);
	return rc;
}

static int blob_name(brs_store_t *s, const brs_id_t *id, char ext[12]) {
	ext[0] = 0;
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "SELECT name FROM blobs WHERE id = ?", &st));
	store_bind_id(st, 1, id);
	if (sqlite3_step(st) == SQLITE_ROW)
		extension((const char *)sqlite3_column_text(st, 0), ext);
	sqlite3_reset(st);
	return BRS_OK;
}

static int cache_path(brs_store_t *s, const brs_id_t *id, brs_buf_t *out) {
	char hex[BRS_ID_HEX_LEN + 1], ext[12];
	BRS_TRY(blob_name(s, id, ext));
	brs_id_hex(id, hex);
	BRS_TRY(brs_buf_printf(out, "%s/%s%s", s->cache_dir, hex, ext));
	return brs_buf_cstr(out);
}

// the copy was opened now (by the store's clock, which tests move)
static void touch(brs_store_t *s, const char *path) {
	const uint64_t ms		   = store_now_ms(s);
	const struct timeval tv[2] = {
			{.tv_sec = (time_t)(ms / 1000), .tv_usec = (suseconds_t)(ms % 1000 * 1000)},
			{.tv_sec = (time_t)(ms / 1000), .tv_usec = (suseconds_t)(ms % 1000 * 1000)},
	};
	utimes(path, tv); // the order of trimming only
}

int brs_store_blob_open(brs_store_t *s, const brs_id_t *id, brs_buf_t *path) {
	BRS_TRY(dir_needed(s));
	brs_buf_t enc = BRS_BUF_INIT, plain = BRS_BUF_INIT;
	int rc = enc_path(s, id, &enc);
	if (rc >= 0 && !file_exists((char *)enc.data))
		rc = BRS_ERR_MISSING;
	if (rc >= 0)
		rc = cache_path(s, id, &plain);
	if (rc >= 0 && !file_exists((char *)plain.data))
		rc = brs_blob_decrypt_file(s->key, id, (char *)enc.data, (char *)plain.data);
	if (rc >= 0)
		touch(s, (const char *)plain.data);
	if (rc >= 0)
		rc = brs_buf_append(path, plain.data, plain.len);
	if (rc >= 0)
		rc = brs_buf_cstr(path);
	brs_buf_free(&enc);
	brs_buf_free(&plain);
	return rc;
}

static int each_id(brs_store_t *s, const char *sql, brs_store_id_fn fn, void *arg) {
	sqlite3_stmt *st;
	if (sqlite3_prepare_v2(s->db, sql, -1, &st, NULL) != SQLITE_OK)
		return BRS_ERR_DB;
	int rc;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		brs_id_t id;
		store_col_id(st, 0, &id);
		fn(arg, &id);
	}
	sqlite3_finalize(st);
	return rc == SQLITE_DONE ? BRS_OK : BRS_ERR_DB;
}

int brs_store_blobs_wanted(brs_store_t *s, brs_store_id_fn fn, void *arg) {
	return each_id(s,
			"WITH linked (id) AS ("
			"  SELECT nb.blob FROM note_blobs nb JOIN notes n ON n.id = nb.note WHERE n.purged = 0 "
			"  UNION SELECT b.thumb FROM note_blobs nb JOIN notes n ON n.id = nb.note JOIN blobs b ON b.id = nb.blob "
			"    WHERE n.purged = 0 AND b.thumb != x'00000000000000000000000000000000') "
			"SELECT id FROM linked WHERE NOT EXISTS (SELECT 1 FROM blobs b WHERE b.id = linked.id AND b.local = 1) ORDER BY id",
			fn, arg);
}

int brs_store_blobs_to_upload(brs_store_t *s, brs_store_id_fn fn, void *arg) {
	return each_id(s, "SELECT id FROM blobs WHERE local = 1 AND uploaded = 0 ORDER BY id", fn, arg);
}

struct cached_t {
	char *name;
	uint64_t size;
	int64_t mtime_ns;
};

static int cached_cmp(const void *a, const void *b) {
	const struct cached_t *x = a, *y = b;
	if (x->mtime_ns != y->mtime_ns)
		return x->mtime_ns < y->mtime_ns ? -1 : 1;
	return strcmp(x->name, y->name);
}

static int64_t mtime_ns(const struct stat *st) {
#ifdef __APPLE__
	return (int64_t)st->st_mtimespec.tv_sec * 1000000000 + st->st_mtimespec.tv_nsec;
#else
	return (int64_t)st->st_mtim.tv_sec * 1000000000 + st->st_mtim.tv_nsec;
#endif
}

// the copies in the cache (not the ones being written: *.tmp.*)
static int cache_list(brs_store_t *s, brs_buf_t *path, struct cached_t **out, size_t *n) {
	*out	 = NULL;
	*n		 = 0;
	DIR *dir = opendir(s->cache_dir);
	if (!dir)
		return BRS_ERR_IO;
	size_t cap = 0;
	int rc	   = BRS_OK;
	struct dirent *e;
	while ((e = readdir(dir)) != NULL) {
		if (e->d_name[0] == '.' || strstr(e->d_name, ".tmp."))
			continue;
		brs_buf_reset(path);
		struct stat st;
		if ((rc = brs_buf_printf(path, "%s/%s", s->cache_dir, e->d_name)) < 0 || (rc = brs_buf_cstr(path)) < 0)
			break;
		if (stat((const char *)path->data, &st) != 0 || !S_ISREG(st.st_mode))
			continue;
		if (*n == cap) {
			cap				   = cap ? cap * 2 : 16;
			struct cached_t *p = realloc(*out, cap * sizeof *p);
			if (!p) {
				rc = BRS_ERR_NOMEM;
				break;
			}
			*out = p;
		}
		char *name = strdup(e->d_name);
		if (!name) {
			rc = BRS_ERR_NOMEM;
			break;
		}
		(*out)[(*n)++] = (struct cached_t){name, (uint64_t)st.st_size, mtime_ns(&st)};
	}
	closedir(dir);
	return rc;
}

int brs_store_blob_cache_trim(brs_store_t *s, uint64_t max_bytes) {
	BRS_TRY(dir_needed(s));
	brs_buf_t path		   = BRS_BUF_INIT;
	struct cached_t *files = NULL;
	size_t n			   = 0;
	int rc				   = cache_list(s, &path, &files, &n);
	uint64_t total		   = 0;
	for (size_t i = 0; i < n; i++)
		total += files[i].size;
	// 0: all, empty files too
	if (rc >= 0 && (total > max_bytes || max_bytes == 0)) {
		qsort(files, n, sizeof *files, cached_cmp);
		for (size_t i = 0; rc >= 0 && i < n && (total > max_bytes || max_bytes == 0); i++) {
			brs_buf_reset(&path);
			if ((rc = brs_buf_printf(&path, "%s/%s", s->cache_dir, files[i].name)) < 0 || (rc = brs_buf_cstr(&path)) < 0)
				break;
			if (unlink((const char *)path.data) != 0 && errno != ENOENT)
				rc = BRS_ERR_IO;
			else
				total -= files[i].size;
		}
	}
	for (size_t i = 0; i < n; i++)
		free(files[i].name);
	free(files);
	brs_buf_free(&path);
	return rc;
}

int brs_store_blob_cache_clear(brs_store_t *s) { return brs_store_blob_cache_trim(s, 0); }


/* =========================================================
 * the sync host's side
 * ========================================================= */

int store_blob_path(brs_store_t *s, const brs_id_t *id, brs_buf_t *path) {
	BRS_TRY(dir_needed(s));
	return enc_path(s, id, path);
}

int store_blob_uploaded(brs_store_t *s, const brs_id_t *id) {
	sqlite3_stmt *st;
	BRS_TRY(store_sql(s, "UPDATE blobs SET uploaded = 1 WHERE id = ?", &st));
	store_bind_id(st, 1, id);
	return store_exec_step(s, st);
}

int store_blob_downloaded(brs_store_t *s, const brs_id_t *id, const char *path) {
	BRS_TRY(dir_needed(s));
	// decrypting checks it (key, id, every chunk) and fills the cache for the first look
	brs_buf_t plain = BRS_BUF_INIT, enc = BRS_BUF_INIT;
	int rc = cache_path(s, id, &plain);
	if (rc >= 0)
		rc = brs_blob_decrypt_file(s->key, id, path, (char *)plain.data);
	if (rc >= 0)
		rc = enc_path(s, id, &enc);
	if (rc >= 0 && rename(path, (char *)enc.data) != 0)
		rc = BRS_ERR_IO;
	if (rc < 0)
		unlink(path);
	brs_buf_free(&plain);
	brs_buf_free(&enc);
	BRS_TRY(rc);
	BRS_TRY(store_txn_begin(s));
	sqlite3_stmt *st;
	// a blob linked from a note whose BLOB_ADD has not come: a row without a description
	rc = store_sql(s,
			"INSERT OR IGNORE INTO blobs (id, size, mime, name, thumb, width, height, hlc, dev) "
			"VALUES (?, 0, '', '', x'00000000000000000000000000000000', 0, 0, 0, 0)",
			&st);
	if (rc >= 0) {
		store_bind_id(st, 1, id);
		rc = store_exec_step(s, st);
	}
	if (rc >= 0)
		rc = store_sql(s, "UPDATE blobs SET local = 1, uploaded = 1 WHERE id = ?", &st);
	if (rc >= 0) {
		store_bind_id(st, 1, id);
		rc = store_exec_step(s, st);
	}
	if (rc >= 0)
		rc = store_event(s, BRS_OBJ_BLOB, id);
	return store_txn_end(s, rc);
}

int store_temp_path(brs_store_t *s, brs_buf_t *path) {
	BRS_TRY(dir_needed(s));
	return tmp_path(s, "dl", path);
}
