#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "transport/transport_int.h"


/* =========================================================
 * dir: a storage in a local directory
 *
 * Writes go to a temporary file in the target's directory that is then renamed into place, so
 * readers (and Syncthing, Dropbox) never see half an object. create_only links the temporary
 * file to the final name instead: link() fails with EEXIST when the name is taken, atomically.
 * ========================================================= */

struct brs_dir_t {
	brs_transport_t base;
	char *root;
	brs_buf_t path; // scratch: the full path of the request
	brs_buf_t tmp;	// scratch: the temporary file
};

#define COPY_CHUNK (64 * 1024)
#define TMP_PREFIX ".brs-tmp-"


// root + '/' + rel, with a NUL
static int full_path(struct brs_dir_t *d, const char *rel) {
	brs_buf_reset(&d->path);
	BRS_TRY(brs_buf_printf(&d->path, "%s/%s", d->root, rel));
	return brs_buf_cstr(&d->path);
}

static int errno_rc(int e) { return e == ENOMEM ? BRS_ERR_NOMEM : BRS_ERR_IO; }

static int64_t mtime_ns(const struct stat *st) {
#ifdef __APPLE__
	return (int64_t)st->st_mtimespec.tv_sec * 1000000000 + st->st_mtimespec.tv_nsec;
#else
	return (int64_t)st->st_mtim.tv_sec * 1000000000 + st->st_mtim.tv_nsec;
#endif
}

// the ETag of a file: its mtime alone may not change within the clock's granularity, and its
// size may not change at all; the inode changes with every rename into place
static void dir_etag(const struct stat *st, char out[64]) {
	snprintf(out, 64, "%llx-%llx-%llx", (unsigned long long)mtime_ns(st), (unsigned long long)st->st_size, (unsigned long long)st->st_ino);
}

static int write_all(int fd, const uint8_t *p, size_t len) {
	while (len) {
		const ssize_t n = write(fd, p, len);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return errno_rc(errno);
		}
		p += n;
		len -= (size_t)n;
	}
	return BRS_OK;
}

static int copy_fd(int in, int out) {
	uint8_t *buf = malloc(COPY_CHUNK);
	if (!buf)
		return BRS_ERR_NOMEM;
	int rc = BRS_OK;
	for (;;) {
		const ssize_t n = read(in, buf, COPY_CHUNK);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			rc = errno_rc(errno);
			break;
		}
		if (n == 0)
			break;
		rc = write_all(out, buf, (size_t)n);
		if (rc < 0)
			break;
	}
	free(buf);
	return rc;
}

static int read_all(int fd, brs_buf_t *out, size_t hint) {
	// room for the whole file and a little more, so its end shows without a reallocation
	BRS_TRY(brs_buf_reserve(out, hint + 4096));
	for (;;) {
		if (out->cap - out->len <= 1)
			BRS_TRY(brs_buf_reserve(out, out->len + 4096));
		const ssize_t n = read(fd, out->data + out->len, out->cap - out->len - 1);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return errno_rc(errno);
		}
		if (n == 0)
			return BRS_OK;
		out->len += (size_t)n;
	}
}

// create the directories of path (a full path) below the root, as `mkdir -p` of its parent
static int make_parents(struct brs_dir_t *d, char *path) {
	const size_t root_len = strlen(d->root);
	for (char *p = path + root_len + 1; (p = strchr(p, '/')); p++) {
		*p	  = 0;
		int r = mkdir(path, 0777);
		*p	  = '/';
		if (r < 0 && errno != EEXIST)
			return errno_rc(errno);
	}
	return BRS_OK;
}


/* =========================================================
 * requests
 * ========================================================= */

static int dir_get(struct brs_dir_t *d, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(full_path(d, req->path));
	const int fd = open((const char *)d->path.data, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		if (errno == ENOENT || errno == ENOTDIR) {
			resp->status = 404;
			return BRS_OK;
		}
		return errno_rc(errno);
	}
	int rc = BRS_OK;
	struct stat st;
	if (fstat(fd, &st) < 0) {
		rc = errno_rc(errno);
		goto out;
	}
	if (!S_ISREG(st.st_mode)) {
		resp->status = 404;
		goto out;
	}
	char etag[64];
	dir_etag(&st, etag);
	if ((rc = brs_tr_etag(&d->base, etag, strlen(etag))) < 0)
		goto out;
	if (req->if_none_match && brs_etag_match(req->if_none_match, etag)) {
		resp->status = 304;
		goto out;
	}
	if (req->save_path) {
		const int out = open(req->save_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		if (out < 0) {
			rc = errno_rc(errno);
			goto out;
		}
		rc = copy_fd(fd, out);
		if (close(out) < 0 && rc == BRS_OK)
			rc = errno_rc(errno);
		if (rc < 0) {
			unlink(req->save_path);
			goto out;
		}
	} else if ((rc = read_all(fd, &d->base.body, (size_t)st.st_size)) < 0)
		goto out;
	resp->status = 200;
out:
	close(fd);
	return rc;
}

// a new temporary file next to the full path in d->path, its name in d->tmp
static int make_temp(struct brs_dir_t *d, int *fd) {
	char *path		  = (char *)d->path.data;
	const char *slash = strrchr(path, '/');
	for (int attempt = 0;; attempt++) {
		brs_buf_reset(&d->tmp);
		BRS_TRY(brs_buf_printf(&d->tmp, "%.*s/" TMP_PREFIX "XXXXXX", (int)(slash - path), path));
		BRS_TRY(brs_buf_cstr(&d->tmp));
		*fd = mkstemp((char *)d->tmp.data);
		if (*fd >= 0)
			break;
		// a missing directory is made once; it may vanish again if someone prunes empty
		// directories at the same moment, so try twice
		if (errno != ENOENT || attempt == 2)
			return errno_rc(errno);
		BRS_TRY(make_parents(d, path));
	}
	// mkstemp leaves O_CLOEXEC unset
	fcntl(*fd, F_SETFD, FD_CLOEXEC);
	return BRS_OK;
}

static int fill_temp(int fd, const struct brs_req_t *req) {
	if (req->body_path) {
		const int in = open(req->body_path, O_RDONLY | O_CLOEXEC);
		if (in < 0)
			return errno_rc(errno);
		const int rc = copy_fd(in, fd);
		close(in);
		BRS_TRY(rc);
	} else
		BRS_TRY(write_all(fd, req->body, req->body_len));
	// the data must reach the disk before the rename does, or a crash leaves an empty object
	if (fsync(fd) < 0)
		return errno_rc(errno);
	return BRS_OK;
}

// put the temporary file in place without replacing an existing object: link() is atomic;
// filesystems without hard links (FAT, some network ones) get a check and a rename
static int place_exclusive(struct brs_dir_t *d, const char *tmp, const char *path, struct brs_resp_t *resp) {
	if (link(tmp, path) == 0) {
		unlink(tmp);
		resp->status = 200;
		return BRS_OK;
	}
	const int e = errno;
	if (e == EEXIST) {
		unlink(tmp);
		resp->status = 412;
		return BRS_OK;
	}
	if (e != EPERM && e != ENOTSUP && e != EOPNOTSUPP && e != EMLINK && e != ENOSYS && e != EXDEV)
		return errno_rc(e);
	struct stat st;
	if (lstat(path, &st) == 0) {
		unlink(tmp);
		resp->status = 412;
		return BRS_OK;
	}
	if (errno != ENOENT)
		return errno_rc(errno);
	if (rename(tmp, path) < 0)
		return errno_rc(errno);
	(void)d;
	resp->status = 200;
	return BRS_OK;
}

static int dir_put(struct brs_dir_t *d, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(full_path(d, req->path));
	int fd;
	BRS_TRY(make_temp(d, &fd));
	const char *tmp	 = (const char *)d->tmp.data;
	const char *path = (const char *)d->path.data;
	int rc			 = fill_temp(fd, req);
	struct stat st;
	if (rc == BRS_OK && fstat(fd, &st) < 0)
		rc = errno_rc(errno);
	if (close(fd) < 0 && rc == BRS_OK)
		rc = errno_rc(errno);
	if (rc == BRS_OK) {
		if (req->create_only)
			rc = place_exclusive(d, tmp, path, resp);
		else if (rename(tmp, path) < 0)
			rc = errno_rc(errno);
		else
			resp->status = 200;
	}
	if (rc < 0) {
		unlink(tmp);
		return rc;
	}
	if (resp->status == 200) {
		// the inode and mtime of the temporary file are those of the object now
		char etag[64];
		dir_etag(&st, etag);
		BRS_TRY(brs_tr_etag(&d->base, etag, strlen(etag)));
	}
	return BRS_OK;
}

static int dir_delete(struct brs_dir_t *d, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(full_path(d, req->path));
	if (unlink((const char *)d->path.data) < 0 && errno != ENOENT && errno != ENOTDIR)
		return errno_rc(errno);
	resp->status = 204;
	return BRS_OK;
}

static int dir_list(struct brs_dir_t *d, const struct brs_req_t *req, struct brs_resp_t *resp) {
	BRS_TRY(full_path(d, req->path));
	DIR *dir = opendir((const char *)d->path.data);
	if (!dir) {
		if (errno == ENOENT || errno == ENOTDIR) {
			resp->status = 200;
			return BRS_OK;
		}
		return errno_rc(errno);
	}
	const int dfd = dirfd(dir);
	int rc		  = BRS_OK;
	for (;;) {
		errno				   = 0;
		const struct dirent *e = readdir(dir);
		if (!e) {
			if (errno)
				rc = errno_rc(errno);
			break;
		}
		const size_t len = strlen(e->d_name);
		// hidden and foreign names (our temporary files among them) are not objects
		if (!brs_seg_valid(e->d_name, len))
			continue;
		struct stat st;
		if (fstatat(dfd, e->d_name, &st, 0) < 0) {
			if (errno == ENOENT)
				continue; // deleted meanwhile
			rc = errno_rc(errno);
			break;
		}
		if (S_ISDIR(st.st_mode))
			rc = brs_tr_list_add(&d->base, e->d_name, len, true, 0, NULL, 0);
		else if (S_ISREG(st.st_mode)) {
			char etag[64];
			dir_etag(&st, etag);
			rc = brs_tr_list_add(&d->base, e->d_name, len, false, (uint64_t)st.st_size, etag, strlen(etag));
		}
		if (rc < 0)
			break;
	}
	closedir(dir);
	if (rc == BRS_OK)
		resp->status = 200;
	return rc;
}

static int dir_exec(brs_transport_t *t, const struct brs_req_t *req, struct brs_resp_t *resp) {
	struct brs_dir_t *d = (struct brs_dir_t *)t;
	switch (req->kind) {
	case BRS_REQ_GET:
		return dir_get(d, req, resp);
	case BRS_REQ_PUT:
		return dir_put(d, req, resp);
	case BRS_REQ_DELETE:
		return dir_delete(d, req, resp);
	case BRS_REQ_LIST:
		return dir_list(d, req, resp);
	case BRS_REQ_NOTIFY:
		resp->status = 204;
		return BRS_OK;
	}
	return BRS_ERR_INVALID;
}

static void dir_free(brs_transport_t *t) {
	struct brs_dir_t *d = (struct brs_dir_t *)t;
	free(d->root);
	brs_buf_free(&d->path);
	brs_buf_free(&d->tmp);
	brs_tr_release(t);
	free(d);
}

static const struct brs_transport_ops_t dir_ops = {.exec = dir_exec, .free = dir_free};

int brs_transport_dir(brs_transport_t **t, const char *root) {
	if (!t || !root || !*root)
		return BRS_ERR_INVALID;
	*t = NULL;
	if (mkdir(root, 0777) < 0 && errno != EEXIST)
		return errno == ENOENT ? BRS_ERR_NOTFOUND : errno_rc(errno);
	struct stat st;
	if (stat(root, &st) < 0)
		return errno_rc(errno);
	if (!S_ISDIR(st.st_mode))
		return BRS_ERR_INVALID;
	struct brs_dir_t *d = calloc(1, sizeof *d);
	if (!d)
		return BRS_ERR_NOMEM;
	brs_tr_init(&d->base, &dir_ops);
	// absolute, so a later chdir() of the process does not move the storage
	d->root = realpath(root, NULL);
	if (!d->root) {
		const int rc = errno_rc(errno);
		dir_free(&d->base);
		return rc;
	}
	*t = &d->base;
	return BRS_OK;
}
