#ifndef BRS_TESTS_TRANSPORT_MOCK_H
#define BRS_TESTS_TRANSPORT_MOCK_H

/* =========================================================
 * a small HTTP/1.1 server for the tests: a thread that accepts on 127.0.0.1 and a thread per
 * connection, one request per connection (Connection: close); WebSocket helpers for the relay
 * ========================================================= */

#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sodium.h>
#include <strings.h>

#include "helpers.h"

#define MOCK_HDRS 32
#define MOCK_CONNS 128

struct mock_req_t {
	char method[16];
	char path[2048]; // without the query
	char query[2048];
	struct {
		char name[64];
		char value[1024];
	} hdr[MOCK_HDRS];
	int n_hdr;
	uint8_t *body;
	size_t body_len;
	bool has_length;
};

struct mock_t;
// answer one request on fd (mock_reply), or keep the connection (WebSocket) until it returns
typedef void (*mock_handler)(struct mock_t *m, int fd, const struct mock_req_t *rq);

struct mock_t {
	int lfd, port;
	pthread_t accept_th;
	volatile int stop;
	mock_handler fn;
	void *arg;
	pthread_mutex_t mu;
	pthread_t conns[MOCK_CONNS];
	int n_conns;
	int n_requests;
};

static inline const char *mock_hdr(const struct mock_req_t *rq, const char *name) {
	for (int i = 0; i < rq->n_hdr; i++)
		if (strcasecmp(rq->hdr[i].name, name) == 0)
			return rq->hdr[i].value;
	return NULL;
}

static inline bool send_all(int fd, const void *p, size_t len) {
	const uint8_t *b = p;
	while (len) {
		const ssize_t n = send(fd, b, len, 0);
		if (n <= 0) {
			if (n < 0 && errno == EINTR)
				continue;
			return false;
		}
		b += n;
		len -= (size_t)n;
	}
	return true;
}

// a response; extra: more header lines, each ending in \r\n. head: Content-Length of len but no body
static inline void mock_reply_ex(int fd, int status, const char *extra, const void *body, size_t len, bool head) {
	char h[4096];
	const int n =
			snprintf(h, sizeof h, "HTTP/1.1 %d X\r\nContent-Length: %zu\r\nConnection: close\r\n%s\r\n", status, len, extra ? extra : "");
	send_all(fd, h, (size_t)n);
	if (!head && len)
		send_all(fd, body, len);
}

static inline void mock_reply(int fd, int status, const char *extra, const char *body) {
	mock_reply_ex(fd, status, extra, body, body ? strlen(body) : 0, false);
}

// read with a stop check; 0 at the end, -1 on an error or stop
static inline ssize_t mock_read(struct mock_t *m, int fd, void *buf, size_t len) {
	for (;;) {
		if (m->stop)
			return -1;
		struct pollfd p = {.fd = fd, .events = POLLIN};
		const int r		= poll(&p, 1, 100);
		if (r < 0 && errno != EINTR)
			return -1;
		if (r > 0)
			return recv(fd, buf, len, 0);
	}
}

static inline bool mock_read_full(struct mock_t *m, int fd, void *buf, size_t len) {
	uint8_t *b = buf;
	while (len) {
		const ssize_t n = mock_read(m, fd, b, len);
		if (n <= 0)
			return false;
		b += n;
		len -= (size_t)n;
	}
	return true;
}

static inline bool mock_parse(struct mock_t *m, int fd, struct mock_req_t *rq) {
	static const size_t max = 64 * 1024;
	char *buf				= malloc(max + 1);
	if (!buf)
		return false;
	size_t len = 0;
	char *end  = NULL;
	while (!end) {
		if (len == max) {
			free(buf);
			return false;
		}
		const ssize_t n = mock_read(m, fd, buf + len, max - len);
		if (n <= 0) {
			free(buf);
			return false;
		}
		len += (size_t)n;
		buf[len] = 0;
		end		 = strstr(buf, "\r\n\r\n");
	}
	*end	   = 0;
	char *line = buf;
	char *nl   = strstr(line, "\r\n");
	if (nl)
		*nl = 0;
	char target[4096] = "";
	sscanf(line, "%15s %4095s", rq->method, target);
	char *q = strchr(target, '?');
	if (q) {
		*q = 0;
		snprintf(rq->query, sizeof rq->query, "%s", q + 1);
	}
	// longer targets than the mock keeps are cut (the tests never send them)
	snprintf(rq->path, sizeof rq->path, "%.*s", (int)sizeof rq->path - 1, target);
	for (line = nl ? nl + 2 : end; line < end && rq->n_hdr < MOCK_HDRS; line = nl + 2) {
		nl = strstr(line, "\r\n");
		if (nl)
			*nl = 0;
		char *colon = strchr(line, ':');
		if (colon) {
			*colon		  = 0;
			const char *v = colon + 1;
			while (*v == ' ')
				v++;
			snprintf(rq->hdr[rq->n_hdr].name, sizeof rq->hdr[0].name, "%s", line);
			snprintf(rq->hdr[rq->n_hdr].value, sizeof rq->hdr[0].value, "%s", v);
			rq->n_hdr++;
		}
		if (!nl)
			break;
	}
	const char *cl	  = mock_hdr(rq, "Content-Length");
	rq->has_length	  = cl != NULL;
	rq->body_len	  = cl ? strtoull(cl, NULL, 10) : 0;
	rq->body		  = malloc(rq->body_len + 1);
	const size_t have = len - (size_t)(end + 4 - buf);
	const size_t take = MIN(have, rq->body_len);
	memcpy(rq->body, end + 4, take);
	const bool ok		   = mock_read_full(m, fd, rq->body + take, rq->body_len - take);
	rq->body[rq->body_len] = 0;
	free(buf);
	return ok;
}

struct mock_conn_t {
	struct mock_t *m;
	int fd;
};

static inline void *mock_conn(void *arg) {
	struct mock_conn_t *c = arg;
	struct mock_req_t *rq = calloc(1, sizeof *rq);
	if (rq && mock_parse(c->m, c->fd, rq)) {
		pthread_mutex_lock(&c->m->mu);
		c->m->n_requests++;
		pthread_mutex_unlock(&c->m->mu);
		c->m->fn(c->m, c->fd, rq);
	}
	if (rq)
		free(rq->body);
	free(rq);
	close(c->fd);
	free(c);
	return NULL;
}

static inline void *mock_accept(void *arg) {
	struct mock_t *m = arg;
	while (!m->stop) {
		struct pollfd p = {.fd = m->lfd, .events = POLLIN};
		if (poll(&p, 1, 100) <= 0)
			continue;
		const int fd = accept(m->lfd, NULL, NULL);
		if (fd < 0)
			continue;
		struct mock_conn_t *c = malloc(sizeof *c);
		c->m				  = m;
		c->fd				  = fd;
		pthread_mutex_lock(&m->mu);
		if (m->n_conns < MOCK_CONNS && pthread_create(&m->conns[m->n_conns], NULL, mock_conn, c) == 0)
			m->n_conns++;
		else {
			pthread_mutex_unlock(&m->mu);
			mock_conn(c);
			continue;
		}
		pthread_mutex_unlock(&m->mu);
	}
	return NULL;
}

static inline int mock_start(struct mock_t *m, mock_handler fn, void *arg) {
	// a client that gives up on a trickling answer must not kill the test with SIGPIPE
	signal(SIGPIPE, SIG_IGN);
	memset(m, 0, sizeof *m);
	m->fn  = fn;
	m->arg = arg;
	pthread_mutex_init(&m->mu, NULL);
	m->lfd				 = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	socklen_t al		 = sizeof a;
	if (m->lfd < 0 || bind(m->lfd, (struct sockaddr *)&a, sizeof a) != 0 || listen(m->lfd, 64) != 0 ||
			getsockname(m->lfd, (struct sockaddr *)&a, &al) != 0)
		return -1;
	m->port = ntohs(a.sin_port);
	return pthread_create(&m->accept_th, NULL, mock_accept, m) == 0 ? 0 : -1;
}

static inline void mock_stop(struct mock_t *m) {
	m->stop = 1;
	pthread_join(m->accept_th, NULL);
	for (int i = 0; i < m->n_conns; i++)
		pthread_join(m->conns[i], NULL);
	close(m->lfd);
	pthread_mutex_destroy(&m->mu);
}

static inline int mock_requests(struct mock_t *m) {
	pthread_mutex_lock(&m->mu);
	const int n = m->n_requests;
	pthread_mutex_unlock(&m->mu);
	return n;
}


/* =========================================================
 * WebSocket (RFC 6455), the server side
 * ========================================================= */

// SHA-1, only for Sec-WebSocket-Accept
static inline void sha1(const uint8_t *data, size_t len, uint8_t out[20]) {
	uint32_t h[5]	   = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
	const size_t total = ((len + 8) / 64 + 1) * 64;
	uint8_t *msg	   = calloc(1, total);
	memcpy(msg, data, len);
	msg[len]			= 0x80;
	const uint64_t bits = (uint64_t)len * 8;
	for (int i = 0; i < 8; i++)
		msg[total - 1 - i] = (uint8_t)(bits >> (8 * i));
	for (size_t off = 0; off < total; off += 64) {
		uint32_t w[80];
		for (int i = 0; i < 16; i++)
			w[i] = (uint32_t)msg[off + 4 * i] << 24 | (uint32_t)msg[off + 4 * i + 1] << 16 | (uint32_t)msg[off + 4 * i + 2] << 8 |
				   msg[off + 4 * i + 3];
		for (int i = 16; i < 80; i++) {
			const uint32_t x = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
			w[i]			 = x << 1 | x >> 31;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
		for (int i = 0; i < 80; i++) {
			uint32_t f, k;
			if (i < 20) {
				f = (b & c) | (~b & d);
				k = 0x5A827999;
			} else if (i < 40) {
				f = b ^ c ^ d;
				k = 0x6ED9EBA1;
			} else if (i < 60) {
				f = (b & c) | (b & d) | (c & d);
				k = 0x8F1BBCDC;
			} else {
				f = b ^ c ^ d;
				k = 0xCA62C1D6;
			}
			const uint32_t t = (a << 5 | a >> 27) + f + e + k + w[i];
			e				 = d;
			d				 = c;
			c				 = b << 30 | b >> 2;
			b				 = a;
			a				 = t;
		}
		h[0] += a;
		h[1] += b;
		h[2] += c;
		h[3] += d;
		h[4] += e;
	}
	free(msg);
	for (int i = 0; i < 20; i++)
		out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}

// answer an upgrade request with 101; false if it is not one
static inline bool ws_accept(int fd, const struct mock_req_t *rq) {
	const char *key = mock_hdr(rq, "Sec-WebSocket-Key");
	const char *up	= mock_hdr(rq, "Upgrade");
	if (!key || !up || strcasecmp(up, "websocket") != 0)
		return false;
	char cat[256];
	snprintf(cat, sizeof cat, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
	uint8_t digest[20];
	sha1((const uint8_t *)cat, strlen(cat), digest);
	char b64[64];
	sodium_bin2base64(b64, sizeof b64, digest, sizeof digest, sodium_base64_VARIANT_ORIGINAL);
	char h[512];
	const int n = snprintf(h, sizeof h,
			"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", b64);
	return send_all(fd, h, (size_t)n);
}

// a server frame (unmasked)
static inline bool ws_send(int fd, int opcode, const void *data, size_t len) {
	uint8_t h[4] = {(uint8_t)(0x80 | opcode)};
	size_t hl	 = 2;
	if (len < 126)
		h[1] = (uint8_t)len;
	else {
		h[1] = 126;
		h[2] = (uint8_t)(len >> 8);
		h[3] = (uint8_t)len;
		hl	 = 4;
	}
	return send_all(fd, h, hl) && (!len || send_all(fd, data, len));
}

// a client frame (masked): its opcode, or -1 at the end of the connection
static inline int ws_recv(struct mock_t *m, int fd, char *buf, size_t cap, size_t *len) {
	uint8_t h[2];
	if (!mock_read_full(m, fd, h, 2))
		return -1;
	uint64_t n = h[1] & 0x7f;
	if (n == 126) {
		uint8_t e[2];
		if (!mock_read_full(m, fd, e, 2))
			return -1;
		n = (uint64_t)e[0] << 8 | e[1];
	} else if (n == 127)
		return -1; // nothing of ours is that long
	uint8_t mask[4] = {0};
	if ((h[1] & 0x80) && !mock_read_full(m, fd, mask, 4))
		return -1;
	if (n > cap)
		return -1;
	if (!mock_read_full(m, fd, buf, (size_t)n))
		return -1;
	for (uint64_t i = 0; i < n; i++)
		buf[i] ^= (char)mask[i % 4];
	*len = (size_t)n;
	return h[0] & 0x0f;
}

#endif // BRS_TESTS_TRANSPORT_MOCK_H
