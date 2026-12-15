#include "mock.h"
#include "suite.h"


/* =========================================================
 * the S3 storage against `rclone serve s3` (skipped without rclone), and against a mock for
 * what rclone does not show: a storage without conditional PUTs, virtual hosts, the signing
 * headers, a server that pages forever
 *
 * rclone 1.76 does support If-None-Match: * on PUT (412), and 304 on GET.
 * ========================================================= */

#define ACCESS "ACCESS"
#define SECRET "SECRET"

static char *g_dir; // rclone's data: buckets are its directories
static int g_port;


/* =========================================================
 * against rclone
 * ========================================================= */

static int s3_open(brs_transport_t **t, const char *bucket, const char *prefix, const char *secret) {
	char ep[64];
	snprintf(ep, sizeof ep, "http://127.0.0.1:%d", g_port);
	const struct brs_s3_cfg_t cfg = {
			.endpoint	= ep,
			.region		= "us-east-1",
			.bucket		= bucket,
			.prefix		= prefix,
			.access_key = ACCESS,
			.secret_key = secret,
	};
	return brs_transport_s3(t, &cfg);
}

TEST(s3_prefix_is_where_objects_go) {
	char path[2048];
	snprintf(path, sizeof path, "%s/bkt/pre/fix/pg/a/b/obj", g_dir);
	size_t len	  = 0;
	uint8_t *data = read_file(path, &len);
	CHECK(data != NULL);
	CHECK_EQ_MEM(data, len, "hello");
	free(data);
	// written beside the storage: not ours, not listed
	snprintf(path, sizeof path, "%s/bkt/pre/fix/ls/Upper.txt", g_dir);
	CHECK(write_file(path, "u", 1) == 0);
	struct brs_resp_t resp;
	CHECK_OK(list_dir("ls/", &resp));
	CHECK_EQ_INT(resp.n_entries, 1);
	CHECK_EQ_STR(resp.entries[0].name, "v1/");
}

TEST(s3_list_continues) {
	struct brs_resp_t resp;
	char name[32];
	for (int i = 0; i < 7; i++) {
		snprintf(name, sizeof name, "many/o%d", i);
		CHECK_OK(put_str(name, "x", false, &resp));
		snprintf(name, sizeof name, "many/d%d/x", i % 3);
		CHECK_OK(put_str(name, "x", false, &resp));
	}
	brs_transport_set_page_size(g_t, 2);
	CHECK_OK(list_dir("many/", &resp));
	brs_transport_set_page_size(g_t, 0);
	CHECK_EQ_INT(resp.n_entries, 10);
	CHECK_EQ_STR(resp.entries[0].name, "d0/");
	CHECK_EQ_STR(resp.entries[2].name, "d2/");
	CHECK_EQ_STR(resp.entries[3].name, "o0");
	CHECK_EQ_STR(resp.entries[9].name, "o6");
}

TEST(s3_large_bodies) {
	// past libcurl's threshold for Expect: 100-continue, in memory and from a file
	const size_t n = 3 * 1024 * 1024 + 5;
	uint8_t *data  = malloc(n);
	CHECK(data != NULL);
	uint64_t seed = 7;
	for (size_t i = 0; i < n; i++)
		data[i] = (uint8_t)test_rand(&seed);
	struct brs_resp_t resp;
	struct brs_req_t r = rq(BRS_REQ_PUT, "big/mem");
	r.body			   = data;
	r.body_len		   = n;
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_OK(get_obj("big/mem", NULL, &resp));
	CHECK(resp.body_len == n && memcmp(resp.body, data, n) == 0);
	const char *up = tmp_path("big.bin");
	CHECK(write_file(up, data, n) == 0);
	r			= rq(BRS_REQ_PUT, "big/file");
	r.body_path = up;
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_OK(get_obj("big/file", NULL, &resp));
	CHECK(resp.body_len == n && memcmp(resp.body, data, n) == 0);
	free(data);
}

TEST(s3_credentials_and_buckets) {
	brs_transport_t *t = NULL;
	struct brs_resp_t resp;
	struct brs_req_t r = rq(BRS_REQ_GET, "pg/a/b/obj");
	CHECK_OK(s3_open(&t, "bkt", "pre/fix", "WRONG"));
	CHECK_EQ_INT(brs_transport_exec(t, &r, &resp), BRS_ERR_AUTH);
	CHECK_EQ_INT(resp.status, 0);
	CHECK_EQ_INT(resp.err, BRS_ERR_AUTH);
	brs_transport_free(t);

	// a bucket that is not there: a LIST says so instead of listing nothing
	CHECK_OK(s3_open(&t, "nobkt", "", SECRET));
	r = rq(BRS_REQ_LIST, "");
	CHECK_EQ_INT(brs_transport_exec(t, &r, &resp), BRS_ERR_NOTFOUND);
	brs_transport_free(t);

	// the prefix is optional
	CHECK_OK(s3_open(&t, "bkt", NULL, SECRET));
	r = rq(BRS_REQ_GET, "pre/fix/pg/a/b/obj");
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	brs_transport_free(t);

	static const char *const bad_prefixes[] = {"/a", "a/", "a//b", "a b", "a?b", NULL};
	for (size_t i = 0; bad_prefixes[i]; i++)
		CHECK_EQ_INT(s3_open(&t, "bkt", bad_prefixes[i], SECRET), BRS_ERR_INVALID);
	CHECK_EQ_INT(s3_open(&t, "b/kt", "", SECRET), BRS_ERR_INVALID);
	CHECK_EQ_INT(s3_open(&t, "bkt", "", ""), BRS_ERR_INVALID);
}

TEST(s3_open_uris) {
	char uri[512];
	brs_transport_t *t = NULL;
	struct brs_resp_t resp;
	struct brs_req_t r = rq(BRS_REQ_GET, "pg/a/b/obj");

	snprintf(uri, sizeof uri, "s3://" ACCESS ":" SECRET "@bkt/pre/fix/?endpoint=http%%3A%%2F%%2F127.0.0.1%%3A%d&region=us-east-1", g_port);
	CHECK_OK(brs_transport_open(&t, uri));
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	brs_transport_free(t);

	setenv("BERESTA_S3_ACCESS_KEY", ACCESS, 1);
	setenv("BERESTA_S3_SECRET_KEY", SECRET, 1);
	snprintf(uri, sizeof uri, "s3://bkt/pre/fix?endpoint=http://127.0.0.1:%d&style=path", g_port);
	CHECK_OK(brs_transport_open(&t, uri));
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	brs_transport_free(t);

	// AWS by default; built, not contacted
	CHECK_OK(brs_transport_open(&t, "s3://bkt/x?region=eu-central-1"));
	brs_transport_free(t);
	CHECK_EQ_INT(brs_transport_open(&t, "s3://bkt/x?style=sideways"), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_transport_open(&t, "s3:///x"), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_transport_open(&t, "s3://bkt?endpoint=ftp://x"), BRS_ERR_INVALID);
	unsetenv("BERESTA_S3_ACCESS_KEY");
	unsetenv("BERESTA_S3_SECRET_KEY");
	CHECK_EQ_INT(brs_transport_open(&t, "s3://bkt/x"), BRS_ERR_INVALID); // no keys
}

static void with_rclone(const char *tmp) {
	if (!in_path("rclone")) {
		fprintf(stderr, "skip: rclone is not installed, the S3 storage is tested against the mock only\n");
		return;
	}
	char data[1024], bkt[1100], conf[1100], log[1100], addr[64], key[64];
	snprintf(data, sizeof data, "%s/data", tmp);
	snprintf(bkt, sizeof bkt, "%s/bkt", data);
	snprintf(conf, sizeof conf, "%s/rclone.conf", tmp);
	snprintf(log, sizeof log, "%s/rclone.log", tmp);
	if (mkdir(data, 0700) != 0 || mkdir(bkt, 0700) != 0) {
		test_failed_++;
		return;
	}
	g_dir  = data;
	g_port = free_port();
	snprintf(addr, sizeof addr, "127.0.0.1:%d", g_port);
	snprintf(key, sizeof key, "%s,%s", ACCESS, SECRET);
	char *const argv[] = {"rclone", "serve", "s3", "--config", conf, "--auth-key", key, "--addr", addr, data, NULL};
	const pid_t pid	   = spawn(argv, log);
	if (!wait_listening(pid, g_port, 20)) {
		fprintf(stderr, "rclone serve s3 did not start (log: %s)\n", log);
		stop_child(pid);
		test_failed_++;
		return;
	}
	if (s3_open(&g_t, "bkt", "pre/fix", SECRET) != BRS_OK) {
		stop_child(pid);
		test_failed_++;
		return;
	}
	suite_run();
	RUN(s3_prefix_is_where_objects_go);
	RUN(s3_list_continues);
	RUN(s3_large_bodies);
	RUN(s3_credentials_and_buckets);
	RUN(s3_open_uris);
	brs_transport_free(g_t);
	g_t = NULL;
	stop_child(pid);
}


/* =========================================================
 * against a mock
 * ========================================================= */

struct s3_mock_t {
	pthread_mutex_t mu;
	struct {
		char key[600];
		char data[64];
		size_t len;
	} objs[64];
	int n;
	int cond_puts, heads, puts;
	bool endless; // a list that is always truncated with the same token
	char host[256], path[1024], auth[1024], sha[128];
};

static struct s3_mock_t g_s3;

static void s3_handler(struct mock_t *m, int fd, const struct mock_req_t *rq) {
	struct s3_mock_t *s = m->arg;
	pthread_mutex_lock(&s->mu);
	const char *host = mock_hdr(rq, "Host"), *auth = mock_hdr(rq, "Authorization"), *sha = mock_hdr(rq, "x-amz-content-sha256");
	snprintf(s->host, sizeof s->host, "%s", host ? host : "");
	snprintf(s->path, sizeof s->path, "%.*s", (int)sizeof s->path - 1, rq->path);
	snprintf(s->auth, sizeof s->auth, "%s", auth ? auth : "");
	snprintf(s->sha, sizeof s->sha, "%s", sha ? sha : "");
	// the key, by either addressing style
	const char *key = strncmp(s->host, "bkt.", 4) == 0 ? rq->path + 1 : strncmp(rq->path, "/bkt/", 5) == 0 ? rq->path + 5 : "";
	int found		= -1;
	for (int i = 0; i < s->n; i++)
		if (strcmp(s->objs[i].key, key) == 0)
			found = i;
	if (strstr(rq->query, "list-type=2")) {
		if (s->endless)
			mock_reply(fd, 200, NULL,
					"<ListBucketResult><IsTruncated>true</IsTruncated><NextContinuationToken>same</NextContinuationToken></"
					"ListBucketResult>");
		else
			mock_reply(fd, 200, NULL,
					"<ListBucketResult><IsTruncated>false</IsTruncated>"
					"<Contents><Key>pre/a&amp;b</Key><Size>1</Size></Contents>" // not a name of ours
					"<Contents><Key>pre/</Key><Size>0</Size></Contents>"		// the folder marker
					"<Contents><Key>pre/ok</Key><Size>2</Size><ETag>&quot;e&quot;</ETag></Contents>"
					"<CommonPrefixes><Prefix>pre/sub/</Prefix></CommonPrefixes>"
					"<Contents><Key>pre/sub/</Key><Size>0</Size></Contents>" // listed twice by some
					"</ListBucketResult>");
	} else if (strcmp(rq->method, "PUT") == 0 && mock_hdr(rq, "If-None-Match")) {
		s->cond_puts++;
		mock_reply(fd, 501, NULL, "<Error><Code>NotImplemented</Code></Error>");
	} else if (strcmp(rq->method, "PUT") == 0) {
		s->puts++;
		if (found < 0) {
			found = s->n++;
			snprintf(s->objs[found].key, sizeof s->objs[0].key, "%s", key);
		}
		s->objs[found].len = MIN(rq->body_len, sizeof s->objs[0].data);
		memcpy(s->objs[found].data, rq->body, s->objs[found].len);
		mock_reply(fd, 200, "ETag: \"abc\"\r\n", NULL);
	} else if (strcmp(rq->method, "HEAD") == 0) {
		s->heads++;
		if (found < 0)
			mock_reply(fd, 404, NULL, NULL);
		else
			mock_reply_ex(fd, 200, "ETag: \"abc\"\r\n", s->objs[found].data, s->objs[found].len, true);
	} else if (strcmp(rq->method, "GET") == 0) {
		if (found < 0)
			mock_reply(fd, 404, NULL, "<Error><Code>NoSuchKey</Code></Error>");
		else
			mock_reply_ex(fd, 200, "ETag: \"abc\"\r\n", s->objs[found].data, s->objs[found].len, false);
	} else
		mock_reply(fd, 405, NULL, NULL);
	pthread_mutex_unlock(&s->mu);
}

static struct mock_t g_s3m;

static int mock_open(brs_transport_t **t, bool virtual_host) {
	char ep[64];
	snprintf(ep, sizeof ep, "http://%s:%d/", virtual_host ? "localhost" : "127.0.0.1", g_s3m.port);
	const struct brs_s3_cfg_t cfg = {
			.endpoint	  = ep,
			.region		  = "auto",
			.bucket		  = "bkt",
			.prefix		  = "pre",
			.access_key	  = ACCESS,
			.secret_key	  = SECRET,
			.virtual_host = virtual_host,
	};
	return brs_transport_s3(t, &cfg);
}

TEST(s3_without_conditional_puts) {
	brs_transport_t *t = NULL;
	CHECK_OK(mock_open(&t, false));
	g_t = t;
	struct brs_resp_t resp;
	CHECK(!brs_transport_s3_no_cond_put(t));
	CHECK_OK(put_str("obj", "first", true, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK(brs_transport_s3_no_cond_put(t));
	CHECK_EQ_INT(g_s3.cond_puts, 1);
	CHECK_EQ_INT(g_s3.heads, 1);
	CHECK_OK(put_str("obj", "second", true, &resp));
	CHECK_EQ_INT(resp.status, 412);
	// remembered: no conditional PUT is tried again
	CHECK_EQ_INT(g_s3.cond_puts, 1);
	CHECK_EQ_INT(g_s3.heads, 2);
	CHECK_EQ_INT(g_s3.puts, 1);
	CHECK_OK(get_obj("obj", NULL, &resp));
	CHECK_EQ_MEM(resp.body, resp.body_len, "first");
	brs_transport_free(t);
	g_t = NULL;
}

TEST(s3_signing_headers) {
	brs_transport_t *t = NULL;
	CHECK_OK(mock_open(&t, false));
	g_t = t;
	struct brs_resp_t resp;
	CHECK_OK(get_obj("obj", NULL, &resp));
	CHECK_EQ_STR(g_s3.path, "/bkt/pre/obj");
	CHECK(strncmp(g_s3.auth, "AWS4-HMAC-SHA256 Credential=" ACCESS "/", 28 + strlen(ACCESS) + 1) == 0);
	CHECK(strstr(g_s3.auth, "/auto/s3/aws4_request") != NULL);
	CHECK_EQ_STR(g_s3.sha, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	// a body in memory is hashed, one from a file is not
	CHECK_OK(put_str("hashed", "abc", false, &resp));
	CHECK_EQ_STR(g_s3.sha, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	// the empty Expect: that turns 100-continue off is not sent, so it must not be signed
	CHECK(strstr(g_s3.auth, "expect") == NULL);
	CHECK(strstr(g_s3.auth, "x-amz-content-sha256") != NULL);
	const char *up = tmp_path("s3up.bin");
	CHECK(write_file(up, "abc", 3) == 0);
	struct brs_req_t r = rq(BRS_REQ_PUT, "streamed");
	r.body_path		   = up;
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_STR(g_s3.sha, "UNSIGNED-PAYLOAD");
	brs_transport_free(t);
	g_t = NULL;
}

TEST(s3_virtual_host) {
	brs_transport_t *t = NULL;
	CHECK_OK(mock_open(&t, true));
	g_t = t;
	struct brs_resp_t resp;
	char want[64];
	snprintf(want, sizeof want, "bkt.localhost:%d", g_s3m.port);
	CHECK_OK(get_obj("obj", NULL, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_EQ_STR(g_s3.host, want);
	CHECK_EQ_STR(g_s3.path, "/pre/obj");
	CHECK_OK(list_dir("", &resp));
	CHECK_EQ_STR(g_s3.path, "/");
	brs_transport_free(t);
	g_t = NULL;
}

TEST(s3_list_from_a_server) {
	brs_transport_t *t = NULL;
	CHECK_OK(mock_open(&t, false));
	g_t = t;
	struct brs_resp_t resp;
	CHECK_OK(list_dir("", &resp));
	CHECK_EQ_STR(g_s3.path, "/bkt");
	CHECK_EQ_INT(resp.n_entries, 2);
	CHECK_EQ_STR(resp.entries[0].name, "ok");
	CHECK_EQ_U64(resp.entries[0].size, 2);
	CHECK_EQ_STR(resp.entries[0].etag, "e");
	CHECK_EQ_STR(resp.entries[1].name, "sub/");
	// a server that pages without end
	g_s3.endless = true;
	CHECK_EQ_INT(list_dir("", &resp), BRS_ERR_CORRUPT);
	g_s3.endless = false;
	brs_transport_free(t);
	g_t = NULL;
}

int main(void) {
	char *tmp = temp_dir("s3");
	g_tmp	  = tmp;
	pthread_mutex_init(&g_s3.mu, NULL);
	if (!tmp || mock_start(&g_s3m, s3_handler, &g_s3) != 0) {
		fprintf(stderr, "cannot start the mock\n");
		return EXIT_FAILURE;
	}
	RUN(s3_without_conditional_puts);
	RUN(s3_signing_headers);
	RUN(s3_virtual_host);
	RUN(s3_list_from_a_server);
	mock_stop(&g_s3m);
	pthread_mutex_destroy(&g_s3.mu);
	with_rclone(tmp);
	rm_rf(tmp);
	free(tmp);
	return test_summary();
}
