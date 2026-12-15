#ifndef BRS_TESTS_TRANSPORT_HELPERS_H
#define BRS_TESTS_TRANSPORT_HELPERS_H

/* =========================================================
 * test helpers of the storages: temporary directories, files, child processes (rclone)
 * ========================================================= */

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "transport/transport_int.h"


static inline void sleep_ms(long ms) {
	struct timespec ts = {ms / 1000, (ms % 1000) * 1000000};
	nanosleep(&ts, NULL);
}

static inline double now_sec(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

// a new empty directory under $TMPDIR; the caller frees the string
static inline char *temp_dir(const char *tag) {
	const char *base = getenv("TMPDIR");
	char *path		 = malloc(1024);
	if (!path)
		return NULL;
	snprintf(path, 1024, "%s/brs-%s-XXXXXX", base && *base ? base : "/tmp", tag);
	// TMPDIR on macOS ends in '/'
	for (char *p = path; (p = strstr(p, "//"));)
		memmove(p, p + 1, strlen(p));
	if (!mkdtemp(path)) {
		free(path);
		return NULL;
	}
	return path;
}

static inline int rm_one(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
	(void)st;
	(void)flag;
	(void)ftw;
	return remove(path);
}

static inline void rm_rf(const char *path) {
	if (path)
		nftw(path, rm_one, 16, FTW_DEPTH | FTW_PHYS);
}

static inline int write_file(const char *path, const void *data, size_t len) {
	FILE *f = fopen(path, "wb");
	if (!f)
		return -1;
	const size_t n = fwrite(data, 1, len, f);
	return fclose(f) == 0 && n == len ? 0 : -1;
}

// the whole file (NUL-terminated, the length in *len), NULL if it cannot be read
static inline uint8_t *read_file(const char *path, size_t *len) {
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	brs_buf_t b = BRS_BUF_INIT;
	char chunk[8192];
	size_t n;
	while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
		if (brs_buf_append(&b, chunk, n) < 0)
			break;
	fclose(f);
	if (brs_buf_cstr(&b) < 0) {
		brs_buf_free(&b);
		return NULL;
	}
	*len = b.len;
	return b.data;
}

static inline bool file_exists(const char *path) {
	struct stat st;
	return stat(path, &st) == 0;
}


/* =========================================================
 * child processes and ports
 * ========================================================= */

static inline bool in_path(const char *prog) {
	const char *path = getenv("PATH");
	if (!path)
		return false;
	char buf[4096];
	for (const char *p = path; *p;) {
		const size_t n = strcspn(p, ":");
		snprintf(buf, sizeof buf, "%.*s/%s", (int)n, p, prog);
		if (access(buf, X_OK) == 0)
			return true;
		p += n;
		if (*p == ':')
			p++;
	}
	return false;
}

// a port that was free a moment ago
static inline int free_port(void) {
	const int fd		 = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	socklen_t al		 = sizeof a;
	int port			 = -1;
	if (fd >= 0 && bind(fd, (struct sockaddr *)&a, sizeof a) == 0 && getsockname(fd, (struct sockaddr *)&a, &al) == 0)
		port = ntohs(a.sin_port);
	if (fd >= 0)
		close(fd);
	return port;
}

static inline bool port_open(int port) {
	const int fd		 = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	const bool ok		 = fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof a) == 0;
	if (fd >= 0)
		close(fd);
	return ok;
}

// start argv[0] from PATH with its output into log (or /dev/null)
static inline pid_t spawn(char *const argv[], const char *log) {
	const pid_t pid = fork();
	if (pid == 0) {
		const int fd = open(log ? log : "/dev/null", O_WRONLY | O_CREAT | O_TRUNC, 0600);
		if (fd >= 0) {
			dup2(fd, 1);
			dup2(fd, 2);
			close(fd);
		}
		execvp(argv[0], argv);
		_exit(127);
	}
	return pid;
}

// wait for a child to listen on port; false if it died or took too long
static inline bool wait_listening(pid_t pid, int port, double timeout_s) {
	const double end = now_sec() + timeout_s;
	while (now_sec() < end) {
		if (port_open(port))
			return true;
		int st;
		if (waitpid(pid, &st, WNOHANG) == pid)
			return false;
		sleep_ms(50);
	}
	return false;
}

static inline void stop_child(pid_t pid) {
	if (pid <= 0)
		return;
	kill(pid, SIGTERM);
	for (int i = 0; i < 100; i++) {
		int st;
		if (waitpid(pid, &st, WNOHANG) == pid)
			return;
		sleep_ms(50);
	}
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
}

#endif // BRS_TESTS_TRANSPORT_HELPERS_H
