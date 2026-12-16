#ifndef BRS_TESTS_TRANSPORT_SUITE_H
#define BRS_TESTS_TRANSPORT_SUITE_H

/* =========================================================
 * the behavior every storage shares (transport.h), run against each of them
 *
 * Set g_t (an empty storage) and g_tmp (a local scratch directory), then suite_run().
 * ========================================================= */

#include "helpers.h"
#include "test.h"

static brs_transport_t *g_t;
static const char *g_tmp;

static inline struct brs_req_t rq(enum brs_req_kind_t kind, const char *path) {
	struct brs_req_t r = {.id = 1, .kind = kind, .path = path};
	return r;
}

static inline int put_str(const char *path, const char *body, bool create_only, struct brs_resp_t *resp) {
	struct brs_req_t r = rq(BRS_REQ_PUT, path);
	r.body			   = (const uint8_t *)body;
	r.body_len		   = strlen(body);
	r.create_only	   = create_only;
	return brs_transport_exec(g_t, &r, resp);
}

static inline int get_obj(const char *path, const char *inm, struct brs_resp_t *resp) {
	struct brs_req_t r = rq(BRS_REQ_GET, path);
	r.if_none_match	   = inm;
	return brs_transport_exec(g_t, &r, resp);
}

static inline int list_dir(const char *path, struct brs_resp_t *resp) {
	struct brs_req_t r = rq(BRS_REQ_LIST, path);
	return brs_transport_exec(g_t, &r, resp);
}

static inline const struct brs_list_entry_t *find_entry(const struct brs_resp_t *resp, const char *name) {
	for (size_t i = 0; i < resp->n_entries; i++)
		if (strcmp(resp->entries[i].name, name) == 0)
			return &resp->entries[i];
	return NULL;
}

static inline char *tmp_path(const char *name) {
	static char buf[4][1024];
	static int i;
	char *p = buf[i++ % 4];
	snprintf(p, 1024, "%s/%s", g_tmp, name);
	return p;
}

TEST(suite_put_get) {
	struct brs_resp_t resp;
	CHECK_OK(put_str("pg/a/b/obj", "hello", false, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK(resp.etag != NULL);
	CHECK(strchr(resp.etag, '"') == NULL);
	char etag[256];
	snprintf(etag, sizeof etag, "%s", resp.etag);

	CHECK_OK(get_obj("pg/a/b/obj", NULL, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_EQ_MEM(resp.body, resp.body_len, "hello");
	CHECK_EQ_STR(resp.etag, etag);
	CHECK_EQ_INT(resp.err, 0);
}

TEST(suite_get_missing) {
	struct brs_resp_t resp;
	CHECK_OK(get_obj("pg/missing", NULL, &resp));
	CHECK_EQ_INT(resp.status, 404);
	CHECK(resp.body == NULL);
	CHECK(resp.etag == NULL);
	CHECK_OK(get_obj("nodir/x/y", "abc", &resp));
	CHECK_EQ_INT(resp.status, 404);
}

TEST(suite_conditional_get) {
	struct brs_resp_t resp;
	CHECK_OK(put_str("cg/obj", "v1", false, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_OK(get_obj("cg/obj", NULL, &resp));
	CHECK_EQ_INT(resp.status, 200);
	char e1[256], quoted[260];
	snprintf(e1, sizeof e1, "%s", resp.etag);
	snprintf(quoted, sizeof quoted, "\"%s\"", e1);

	CHECK_OK(get_obj("cg/obj", e1, &resp));
	CHECK_EQ_INT(resp.status, 304);
	CHECK(resp.body == NULL && resp.body_len == 0);
	// the raw HTTP form is taken as well
	CHECK_OK(get_obj("cg/obj", quoted, &resp));
	CHECK_EQ_INT(resp.status, 304);
	CHECK_OK(get_obj("cg/obj", "stale", &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_EQ_MEM(resp.body, resp.body_len, "v1");

	CHECK_OK(put_str("cg/obj", "v2-longer", false, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK(resp.etag && strcmp(resp.etag, e1) != 0);
	CHECK_OK(get_obj("cg/obj", e1, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_EQ_MEM(resp.body, resp.body_len, "v2-longer");
}

TEST(suite_create_only) {
	struct brs_resp_t resp;
	CHECK_OK(put_str("co/obj", "first", true, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_OK(put_str("co/obj", "second", true, &resp));
	CHECK_EQ_INT(resp.status, 412);
	CHECK_OK(get_obj("co/obj", NULL, &resp));
	CHECK_EQ_MEM(resp.body, resp.body_len, "first");
	// into directories that do not exist yet
	CHECK_OK(put_str("co/deep/er/obj", "x", true, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_OK(put_str("co/deep/er/obj", "y", true, &resp));
	CHECK_EQ_INT(resp.status, 412);
	// a plain PUT still overwrites
	CHECK_OK(put_str("co/obj", "third", false, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_OK(get_obj("co/obj", NULL, &resp));
	CHECK_EQ_MEM(resp.body, resp.body_len, "third");
}

TEST(suite_delete) {
	struct brs_resp_t resp;
	CHECK_OK(put_str("del/obj", "x", false, &resp));
	struct brs_req_t r = rq(BRS_REQ_DELETE, "del/obj");
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 204);
	CHECK_OK(get_obj("del/obj", NULL, &resp));
	CHECK_EQ_INT(resp.status, 404);
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 204);
	r = rq(BRS_REQ_DELETE, "del/never/there");
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 204);
}

TEST(suite_list) {
	struct brs_resp_t resp;
	CHECK_OK(put_str("ls/v1/keycheck", "kc!", false, &resp));
	CHECK_OK(put_str("ls/v1/d/aa/manifest", "12345", false, &resp));
	CHECK_OK(put_str("ls/v1/d/aa/s/1", "seg", false, &resp));
	CHECK_OK(put_str("ls/v1/d/bb/manifest", "m", false, &resp));
	CHECK_OK(put_str("ls/v1/b/0123", "blob", false, &resp));
	CHECK_OK(get_obj("ls/v1/keycheck", NULL, &resp));
	char kc_etag[256];
	snprintf(kc_etag, sizeof kc_etag, "%s", resp.etag ? resp.etag : "");

	CHECK_OK(list_dir("ls/", &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_EQ_INT(resp.n_entries, 1);
	CHECK_EQ_STR(resp.entries[0].name, "v1/");
	CHECK_EQ_U64(resp.entries[0].size, 0);
	CHECK(resp.entries[0].etag == NULL);

	CHECK_OK(list_dir("ls/v1/", &resp));
	CHECK_EQ_INT(resp.n_entries, 3);
	CHECK_EQ_STR(resp.entries[0].name, "b/");
	CHECK_EQ_STR(resp.entries[1].name, "d/");
	CHECK_EQ_STR(resp.entries[2].name, "keycheck");
	CHECK_EQ_U64(resp.entries[2].size, 3);
	CHECK_EQ_STR(resp.entries[2].etag, kc_etag);

	CHECK_OK(list_dir("ls/v1/d/", &resp));
	CHECK_EQ_INT(resp.n_entries, 2);
	CHECK_EQ_STR(resp.entries[0].name, "aa/");
	CHECK_EQ_STR(resp.entries[1].name, "bb/");

	CHECK_OK(list_dir("ls/v1/d/aa/", &resp));
	CHECK_EQ_INT(resp.n_entries, 2);
	CHECK_EQ_STR(resp.entries[0].name, "manifest");
	CHECK_EQ_U64(resp.entries[0].size, 5);
	CHECK(resp.entries[0].etag != NULL);
	CHECK_EQ_STR(resp.entries[1].name, "s/");

	CHECK_OK(list_dir("ls/none/", &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_EQ_INT(resp.n_entries, 0);
	CHECK(resp.entries == NULL);

	CHECK_OK(list_dir("", &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK(find_entry(&resp, "ls/") != NULL);
	CHECK(find_entry(&resp, "pg/") != NULL);
}

TEST(suite_stream) {
	// a body larger than any buffer on the way
	const size_t n = 300 * 1000 + 7;
	uint8_t *data  = malloc(n);
	CHECK(data != NULL);
	uint64_t seed = 42;
	for (size_t i = 0; i < n; i++)
		data[i] = (uint8_t)test_rand(&seed);
	const char *up = tmp_path("up.bin"), *down = tmp_path("down.bin"), *none = tmp_path("none.bin");
	CHECK(write_file(up, data, n) == 0);

	struct brs_resp_t resp;
	struct brs_req_t r = rq(BRS_REQ_PUT, "st/blob");
	r.body_path		   = up;
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);

	r			= rq(BRS_REQ_GET, "st/blob");
	r.save_path = down;
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK(resp.body == NULL);
	char etag[256];
	snprintf(etag, sizeof etag, "%s", resp.etag ? resp.etag : "");
	size_t got_len = 0;
	uint8_t *got   = read_file(down, &got_len);
	CHECK(got != NULL);
	CHECK(got_len == n && memcmp(got, data, n) == 0);
	free(got);

	// in memory too
	CHECK_OK(get_obj("st/blob", NULL, &resp));
	CHECK(resp.body_len == n && memcmp(resp.body, data, n) == 0);
	free(data);

	// no file but after a 200, even one that was there before
	CHECK(write_file(none, "stale", 5) == 0);
	r			= rq(BRS_REQ_GET, "st/missing");
	r.save_path = none;
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 404);
	CHECK(!file_exists(none));
	CHECK(write_file(none, "stale", 5) == 0);
	r				= rq(BRS_REQ_GET, "st/blob");
	r.save_path		= none;
	r.if_none_match = etag;
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 304);
	CHECK(!file_exists(none));

	// a body file that is not there
	r			= rq(BRS_REQ_PUT, "st/other");
	r.body_path = none;
	CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_IO);
	CHECK_EQ_INT(resp.status, 0);
	CHECK_EQ_INT(resp.err, BRS_ERR_IO);
}

TEST(suite_empty) {
	struct brs_resp_t resp;
	struct brs_req_t r = rq(BRS_REQ_PUT, "em/obj");
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_OK(get_obj("em/obj", NULL, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK(resp.body != NULL);
	CHECK_EQ_INT(resp.body_len, 0);
	const char *down = tmp_path("empty.bin");
	r				 = rq(BRS_REQ_GET, "em/obj");
	r.save_path		 = down;
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	struct stat st;
	CHECK(stat(down, &st) == 0 && st.st_size == 0);
}

TEST(suite_invalid) {
	static const char *const bad_files[] = {"", "/a", "a/", "../a", "a/../b", "a/./b", "a//b", ".a", "a/.b", "A", "a b", "a\\b", "\xc3\xbc",
			"a?b", "a%2fb", NULL};
	struct brs_resp_t resp;
	for (size_t i = 0; bad_files[i]; i++) {
		struct brs_req_t r = rq(BRS_REQ_GET, bad_files[i]);
		CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
		CHECK_EQ_INT(resp.status, 0);
		CHECK_EQ_INT(resp.err, BRS_ERR_INVALID);
		r.kind = BRS_REQ_PUT;
		CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
		r.kind = BRS_REQ_DELETE;
		CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
	}
	// segments of 50, so no file system balks at a name
	char long_path[BRS_PATH_MAX + 2];
	for (size_t i = 0; i < sizeof long_path - 1; i++)
		long_path[i] = i % 51 == 50 ? '/' : 'a';
	long_path[sizeof long_path - 1] = 0;
	struct brs_req_t r				= rq(BRS_REQ_GET, long_path);
	CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
	long_path[BRS_PATH_MAX] = 0;
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 404);

	static const char *const bad_dirs[] = {"a", "/", "a//", "../", "./", "A/", NULL};
	for (size_t i = 0; bad_dirs[i]; i++) {
		r = rq(BRS_REQ_LIST, bad_dirs[i]);
		CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
	}
	r = rq(BRS_REQ_GET, NULL);
	CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
	r		   = rq(BRS_REQ_PUT, "x");
	r.body_len = 5; // without a body
	CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
	r = rq((enum brs_req_kind_t)99, "x");
	CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_transport_exec(g_t, NULL, &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_transport_exec(g_t, &r, NULL), BRS_ERR_INVALID);
}

// a NOTIFY as the engine makes it (req.h)
static inline struct brs_req_t notify_req(const char *json) {
	struct brs_req_t r = rq(BRS_REQ_NOTIFY, "");
	r.body			   = (const uint8_t *)json;
	r.body_len		   = json ? strlen(json) : 0;
	return r;
}

TEST(suite_notify) {
	struct brs_resp_t resp;
	struct brs_req_t r = notify_req("{\"from\":\"0123456789abcdef\"}");
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 204);
	r.path = NULL;
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 204);
	// what the relay would refuse is refused everywhere
	r.path = "v1/d/0123456789abcdef/";
	CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
	r = notify_req(NULL);
	CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
	char big[BRS_NOTIFY_MAX + 2];
	memset(big, ' ', sizeof big - 1);
	big[sizeof big - 1] = 0;
	r					= notify_req(big);
	CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
	r.body_path = tmp_path("up.bin");
	r.body_len	= 2;
	CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_INVALID);
}

// what the storage sends is bounded by max_len and the list limits; error answers are not
TEST(suite_limits) {
	struct brs_resp_t resp;
	static uint8_t big[1000];
	memset(big, 'L', sizeof big);
	struct brs_req_t put = rq(BRS_REQ_PUT, "lim/big");
	put.body			 = big;
	put.body_len		 = sizeof big;
	CHECK_OK(brs_transport_exec(g_t, &put, &resp));
	CHECK_EQ_INT(resp.status, 200);
	char etag[256];
	snprintf(etag, sizeof etag, "%s", resp.etag ? resp.etag : "");
	CHECK_OK(put_str("lim/small", "s", false, &resp));

	struct brs_req_t get = rq(BRS_REQ_GET, "lim/big");
	get.max_len			 = sizeof big;
	CHECK_OK(brs_transport_exec(g_t, &get, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_EQ_INT(resp.body_len, sizeof big);
	get.max_len = sizeof big - 1;
	CHECK_EQ_INT(brs_transport_exec(g_t, &get, &resp), BRS_ERR_RANGE);
	CHECK_EQ_INT(resp.status, 0);
	CHECK_EQ_INT(resp.err, BRS_ERR_RANGE);
	CHECK(resp.body == NULL);
	// into a file: nothing is left of it
	get.save_path = tmp_path("lim.bin");
	CHECK(write_file(get.save_path, "stale", 5) == 0);
	CHECK_EQ_INT(brs_transport_exec(g_t, &get, &resp), BRS_ERR_RANGE);
	CHECK(!file_exists(get.save_path));
	get.max_len = sizeof big;
	CHECK_OK(brs_transport_exec(g_t, &get, &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK(file_exists(get.save_path));
	unlink(get.save_path);
	get.save_path = NULL;
	// a 304 and a 404 carry no object
	get.max_len		  = 1;
	get.if_none_match = etag;
	CHECK_OK(brs_transport_exec(g_t, &get, &resp));
	CHECK_EQ_INT(resp.status, 304);
	struct brs_req_t miss = rq(BRS_REQ_GET, "lim/none");
	miss.max_len		  = 1;
	CHECK_OK(brs_transport_exec(g_t, &miss, &resp));
	CHECK_EQ_INT(resp.status, 404);

	struct brs_req_t ls = rq(BRS_REQ_LIST, "lim/");
	ls.max_len			= 10;
	CHECK_EQ_INT(brs_transport_exec(g_t, &ls, &resp), BRS_ERR_RANGE);
	CHECK_EQ_INT(resp.status, 0);
	CHECK_EQ_INT(resp.n_entries, 0);
	ls.max_len = 1 << 20;
	CHECK_OK(brs_transport_exec(g_t, &ls, &resp));
	CHECK_EQ_INT(resp.n_entries, 2);
	brs_transport_set_list_max(g_t, 1);
	CHECK_EQ_INT(brs_transport_exec(g_t, &ls, &resp), BRS_ERR_RANGE);
	brs_transport_set_list_max(g_t, 2);
	CHECK_OK(brs_transport_exec(g_t, &ls, &resp));
	CHECK_EQ_INT(resp.n_entries, 2);
	brs_transport_set_list_max(g_t, BRS_LIST_ENTRIES_MAX);
}

static inline void suite_run(void) {
	RUN(suite_put_get);
	RUN(suite_get_missing);
	RUN(suite_conditional_get);
	RUN(suite_create_only);
	RUN(suite_delete);
	RUN(suite_list);
	RUN(suite_stream);
	RUN(suite_empty);
	RUN(suite_invalid);
	RUN(suite_notify);
	RUN(suite_limits);
}

#endif // BRS_TESTS_TRANSPORT_SUITE_H
