#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "transport/transport_int.h"


/* =========================================================
 * dir: a storage in a local directory
 *
 * Writes go to a temporary file in the target's directory that is then renamed into place, so
 * readers (and Syncthing, Dropbox) never see half an object. create_only links the temporary
 * file to the final name instead: linkat() fails with EEXIST when the name is taken, atomically.
 *
 * The directory is shared with other devices (Syncthing and the like), so whatever is in it is
 * someone else's input: a symlink planted as v1/d/<tag>/s would otherwise lead the engine's
 * deletes and writes anywhere on the disk. Every path is walked from the root opened once, one
 * segment at a time with O_NOFOLLOW, and the last step happens relative to the directory found
 * (openat, linkat, renameat, unlinkat): a symlink on the way is BRS_ERR_INVALID, and so is a
 * FIFO, socket or device where an object should be.
 * ========================================================= */

struct brs_dir_t {
	brs_transport_t base;
	int root;	  // the root directory, opened once
	uint64_t rng; // the names of temporary files
	char tmp[32]; // the name of the current temporary file
};

#define COPY_CHUNK (64 * 1024)
#define TMP_PREFIX ".brs-tmp-"
// a regular file where a directory of the path should be (positive: not an error by itself)
#define NOT_DIR 1
// what a list entry counts against max_len: its name and about what the relay sends besides
#define LIST_ENTRY_COST 64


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

// copy in to out; more than limit bytes (0: no limit) is BRS_ERR_RANGE
static int copy_fd(int in, int out, uint64_t limit) {
	uint8_t *buf = malloc(COPY_CHUNK);
	if (!buf)
		return BRS_ERR_NOMEM;
	int rc		   = BRS_OK;
	uint64_t total = 0;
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
		total += (uint64_t)n;
		if (limit && total > limit) {
			rc = BRS_ERR_RANGE;
			break;
		}
		rc = write_all(out, buf, (size_t)n);
		if (rc < 0)
			break;
	}
	free(buf);
	return rc;
}

// the file into out; more than limit bytes (0: no limit) is BRS_ERR_RANGE, as the file may
// grow after its size was checked
static int read_all(int fd, brs_buf_t *out, size_t hint, uint64_t limit) {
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
		if (limit && out->len > limit)
			return BRS_ERR_RANGE;
	}
}


/* =========================================================
 * walking a path without following links
 * ========================================================= */

// open the directory name in at: BRS_OK, BRS_ERR_NOTFOUND (missing), NOT_DIR (a regular
// file), BRS_ERR_INVALID (a symlink or a special file) or another error
static int step(int at, const char *name, int *fd) {
	// O_NONBLOCK: a FIFO in the way must not block the open
	*fd = openat(at, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (*fd >= 0)
		return BRS_OK;
	const int e = errno;
	if (e == ENOENT)
		return BRS_ERR_NOTFOUND;
	if (e != ENOTDIR && e != ELOOP)
		return errno_rc(e);
	// Linux reports a symlink as ENOTDIR here, the BSDs as ELOOP: look at what it is
	struct stat st;
	if (fstatat(at, name, &st, AT_SYMLINK_NOFOLLOW) < 0)
		return errno == ENOENT ? BRS_ERR_NOTFOUND : errno_rc(errno);
	if (S_ISREG(st.st_mode))
		return NOT_DIR;
	if (S_ISDIR(st.st_mode))
		return BRS_ERR_IO; // replaced by a directory meanwhile: let the next round see it
	return BRS_ERR_INVALID;
}

// open the directory of the first n bytes of path ('/'-separated segments, already valid)
// from the root; create: make the missing ones. Returns BRS_OK with *out, or what step() does
// (NOT_DIR is BRS_ERR_IO when creating: an object is in the way of a write)
static int walk(struct brs_dir_t *d, const char *path, size_t n, bool create, int *out) {
	int fd = fcntl(d->root, F_DUPFD_CLOEXEC, 0);
	if (fd < 0)
		return errno_rc(errno);
	char name[BRS_PATH_MAX + 1];
	size_t i = 0;
	while (i < n) {
		size_t j = i;
		while (j < n && path[j] != '/')
			j++;
		memcpy(name, path + i, j - i);
		name[j - i] = 0;
		int next	= -1;
		int rc		= step(fd, name, &next);
		if (rc == BRS_ERR_NOTFOUND && create) {
			if (mkdirat(fd, name, 0777) < 0 && errno != EEXIST)
				rc = errno_rc(errno);
			else
				rc = step(fd, name, &next);
		}
		close(fd);
		if (rc == NOT_DIR && create)
			rc = BRS_ERR_IO;
		if (rc != BRS_OK)
			return rc;
		fd = next;
		i  = j + 1;
	}
	*out = fd;
	return BRS_OK;
}

// the directory of an object's path, and the object's name in it
static int walk_parent(struct brs_dir_t *d, const char *path, bool create, int *fd, const char **leaf) {
	const char *slash = strrchr(path, '/');
	*leaf			  = slash ? slash + 1 : path;
	return walk(d, path, slash ? (size_t)(slash - path) : 0, create, fd);
}

// what is at name in at, without following a link: BRS_OK with *st, BRS_ERR_NOTFOUND, or an error
static int look(int at, const char *name, struct stat *st) {
	if (fstatat(at, name, st, AT_SYMLINK_NOFOLLOW) == 0)
		return BRS_OK;
	return errno == ENOENT ? BRS_ERR_NOTFOUND : errno_rc(errno);
}


/* =========================================================
 * requests
 * ========================================================= */

static int get_open(struct brs_dir_t *d, const struct brs_req_t *req, struct brs_resp_t *resp, int *fd, struct stat *st) {
	*fd = -1;
	const char *leaf;
	int dfd;
	int rc = walk_parent(d, req->path, false, &dfd, &leaf);
	if (rc == BRS_ERR_NOTFOUND || rc == NOT_DIR) {
		resp->status = 404;
		return BRS_OK;
	}
	BRS_TRY(rc);
	// what it is before opening it: opening a device may do something
	rc = look(dfd, leaf, st);
	if (rc == BRS_OK && S_ISREG(st->st_mode)) {
		*fd = openat(dfd, leaf, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
		if (*fd < 0)
			rc = errno == ENOENT ? BRS_ERR_NOTFOUND : errno == ELOOP ? BRS_ERR_INVALID : errno_rc(errno);
		else if (fstat(*fd, st) < 0)
			rc = errno_rc(errno);
	}
	close(dfd);
	if (rc == BRS_OK && !S_ISREG(st->st_mode))
		rc = S_ISDIR(st->st_mode) ? BRS_ERR_NOTFOUND : BRS_ERR_INVALID;
	if (rc < 0 && *fd >= 0) {
		close(*fd);
		*fd = -1;
	}
	if (rc == BRS_ERR_NOTFOUND) {
		resp->status = 404;
		return BRS_OK;
	}
	return rc;
}

static int dir_get(struct brs_dir_t *d, const struct brs_req_t *req, struct brs_resp_t *resp) {
	int fd;
	struct stat st;
	BRS_TRY(get_open(d, req, resp, &fd, &st));
	if (fd < 0)
		return BRS_OK; // 404
	char etag[64];
	dir_etag(&st, etag);
	int rc = brs_tr_etag(&d->base, etag, strlen(etag));
	if (rc < 0)
		goto out;
	if (req->if_none_match && brs_etag_match(req->if_none_match, etag)) {
		resp->status = 304;
		goto out;
	}
	if (req->max_len && (uint64_t)st.st_size > req->max_len) {
		rc = BRS_ERR_RANGE;
		goto out;
	}
	if (req->save_path) {
		const int out = open(req->save_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		if (out < 0) {
			rc = errno_rc(errno);
			goto out;
		}
		rc = copy_fd(fd, out, req->max_len);
		if (close(out) < 0 && rc == BRS_OK)
			rc = errno_rc(errno);
		if (rc < 0) {
			unlink(req->save_path);
			goto out;
		}
	} else if ((rc = read_all(fd, &d->base.body, (size_t)st.st_size, req->max_len)) < 0)
		goto out;
	resp->status = 200;
out:
	close(fd);
	return rc;
}

static uint64_t next_rand(struct brs_dir_t *d) {
	// splitmix64: the names need to differ, not to be secret (O_EXCL settles a collision)
	uint64_t z = (d->rng += 0x9e3779b97f4a7c15ull);
	z		   = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
	z		   = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
	return z ^ (z >> 31);
}

// a new temporary file in dfd, its name in d->tmp; BRS_ERR_NOTFOUND if dfd was removed
static int make_temp(struct brs_dir_t *d, int dfd, int *fd) {
	for (int attempt = 0; attempt < 100; attempt++) {
		snprintf(d->tmp, sizeof d->tmp, TMP_PREFIX "%012llx", (unsigned long long)(next_rand(d) >> 16));
		*fd = openat(dfd, d->tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (*fd >= 0)
			return BRS_OK;
		if (errno == ENOENT)
			return BRS_ERR_NOTFOUND;
		if (errno != EEXIST)
			return errno_rc(errno);
	}
	return BRS_ERR_IO;
}

static int fill_temp(int fd, const struct brs_req_t *req) {
	if (req->body_path) {
		const int in = open(req->body_path, O_RDONLY | O_CLOEXEC);
		if (in < 0)
			return errno_rc(errno);
		const int rc = copy_fd(in, fd, 0);
		close(in);
		BRS_TRY(rc);
	} else
		BRS_TRY(write_all(fd, req->body, req->body_len));
	// the data must reach the disk before the rename does, or a crash leaves an empty object
	if (fsync(fd) < 0)
		return errno_rc(errno);
	return BRS_OK;
}

// put the temporary file in place without replacing an existing object: linkat() is atomic;
// filesystems without hard links (FAT, some network ones) get a check and a rename
static int place_exclusive(struct brs_dir_t *d, int dfd, const char *leaf, struct brs_resp_t *resp) {
	if (linkat(dfd, d->tmp, dfd, leaf, 0) == 0) {
		unlinkat(dfd, d->tmp, 0);
		resp->status = 200;
		return BRS_OK;
	}
	const int e = errno;
	if (e == EEXIST) {
		unlinkat(dfd, d->tmp, 0);
		resp->status = 412;
		return BRS_OK;
	}
	if (e != EPERM && e != ENOTSUP && e != EOPNOTSUPP && e != EMLINK && e != ENOSYS && e != EXDEV)
		return errno_rc(e);
	struct stat st;
	const int rc = look(dfd, leaf, &st);
	if (rc == BRS_OK) {
		unlinkat(dfd, d->tmp, 0);
		resp->status = 412;
		return BRS_OK;
	}
	if (rc != BRS_ERR_NOTFOUND)
		return rc;
	if (renameat(dfd, d->tmp, dfd, leaf) < 0)
		return errno_rc(errno);
	resp->status = 200;
	return BRS_OK;
}

static int dir_put(struct brs_dir_t *d, const struct brs_req_t *req, struct brs_resp_t *resp) {
	const char *leaf;
	int dfd = -1, fd = -1, rc;
	// the directory may vanish between the walk and the new file if someone prunes empty
	// directories at that moment: walk again, twice at most
	for (int attempt = 0;; attempt++) {
		BRS_TRY(walk_parent(d, req->path, true, &dfd, &leaf));
		rc = make_temp(d, dfd, &fd);
		if (rc != BRS_ERR_NOTFOUND || attempt == 2)
			break;
		close(dfd);
	}
	if (rc < 0) {
		close(dfd);
		return rc == BRS_ERR_NOTFOUND ? BRS_ERR_IO : rc;
	}
	rc = fill_temp(fd, req);
	struct stat st;
	if (rc == BRS_OK && fstat(fd, &st) < 0)
		rc = errno_rc(errno);
	if (close(fd) < 0 && rc == BRS_OK)
		rc = errno_rc(errno);
	if (rc == BRS_OK) {
		// a symlink where the object goes is not replaced either: refuse it as everywhere
		struct stat old;
		const int r = look(dfd, leaf, &old);
		if (r == BRS_OK && !S_ISREG(old.st_mode) && !S_ISDIR(old.st_mode))
			rc = BRS_ERR_INVALID;
		else if (r < 0 && r != BRS_ERR_NOTFOUND)
			rc = r;
	}
	if (rc == BRS_OK) {
		if (req->create_only)
			rc = place_exclusive(d, dfd, leaf, resp);
		else if (renameat(dfd, d->tmp, dfd, leaf) < 0)
			rc = errno_rc(errno);
		else
			resp->status = 200;
	}
	if (rc < 0)
		unlinkat(dfd, d->tmp, 0);
	close(dfd);
	BRS_TRY(rc);
	if (resp->status == 200) {
		// the inode and mtime of the temporary file are those of the object now
		char etag[64];
		dir_etag(&st, etag);
		BRS_TRY(brs_tr_etag(&d->base, etag, strlen(etag)));
	}
	return BRS_OK;
}

static int dir_delete(struct brs_dir_t *d, const struct brs_req_t *req, struct brs_resp_t *resp) {
	const char *leaf;
	int dfd;
	int rc = walk_parent(d, req->path, false, &dfd, &leaf);
	if (rc == BRS_ERR_NOTFOUND || rc == NOT_DIR) {
		resp->status = 204;
		return BRS_OK;
	}
	BRS_TRY(rc);
	struct stat st;
	rc = look(dfd, leaf, &st);
	if (rc == BRS_OK && !S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))
		rc = BRS_ERR_INVALID;
	// a directory fails here (EPERM or EISDIR): not an object to delete
	else if (rc == BRS_OK && unlinkat(dfd, leaf, 0) < 0 && errno != ENOENT)
		rc = errno_rc(errno);
	close(dfd);
	if (rc == BRS_ERR_NOTFOUND)
		rc = BRS_OK;
	BRS_TRY(rc);
	resp->status = 204;
	return BRS_OK;
}

static int dir_list(struct brs_dir_t *d, const struct brs_req_t *req, struct brs_resp_t *resp) {
	const size_t n = strlen(req->path);
	int dfd;
	int rc = walk(d, req->path, n ? n - 1 : 0, false, &dfd);
	if (rc == BRS_ERR_NOTFOUND || rc == NOT_DIR) {
		resp->status = 200;
		return BRS_OK;
	}
	BRS_TRY(rc);
	DIR *dir = fdopendir(dfd);
	if (!dir) {
		rc = errno_rc(errno);
		close(dfd);
		return rc;
	}
	uint64_t cost = 0;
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
		rc = look(dfd, e->d_name, &st);
		if (rc == BRS_ERR_NOTFOUND) {
			rc = BRS_OK; // deleted meanwhile
			continue;
		}
		if (rc < 0)
			break;
		// symlinks and special files are not objects either
		if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))
			continue;
		cost += len + LIST_ENTRY_COST;
		if (req->max_len && cost > req->max_len) {
			rc = BRS_ERR_RANGE;
			break;
		}
		if (S_ISDIR(st.st_mode))
			rc = brs_tr_list_add(&d->base, e->d_name, len, true, 0, NULL, 0);
		else {
			char etag[64];
			dir_etag(&st, etag);
			rc = brs_tr_list_add(&d->base, e->d_name, len, false, (uint64_t)st.st_size, etag, strlen(etag));
		}
		if (rc < 0)
			break;
	}
	closedir(dir);
	BRS_TRY(rc);
	resp->status = 200;
	return BRS_OK;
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
	if (d->root >= 0)
		close(d->root);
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
	// the root itself is the user's choice and may be a symlink (~/Dropbox/Beresta); opened
	// once, so a later chdir() of the process or a symlink swapped in for it moves nothing
	const int fd = open(root, O_RDONLY | O_DIRECTORY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return errno == ENOTDIR ? BRS_ERR_INVALID : errno_rc(errno);
	struct brs_dir_t *d = calloc(1, sizeof *d);
	if (!d) {
		close(fd);
		return BRS_ERR_NOMEM;
	}
	brs_tr_init(&d->base, &dir_ops);
	d->root = fd;
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	d->rng = ((uint64_t)ts.tv_sec << 32) ^ (uint64_t)ts.tv_nsec ^ ((uint64_t)getpid() << 16) ^ (uint64_t)(uintptr_t)d;
	*t	   = &d->base;
	return BRS_OK;
}
