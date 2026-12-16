#include "suite.h"


/* =========================================================
 * the WebDAV storage against `rclone serve webdav` (skipped without rclone)
 *
 * rclone 1.76 (golang.org/x/net/webdav) ignores If-None-Match: * on PUT and overwrites: the
 * storage's HEAD before a create_only PUT is what gives 412 there. It answers MKCOL of an
 * existing collection with 201, a PUT into a missing one with 409, a DELETE or PROPFIND of a
 * missing path with 404.
 * ========================================================= */

static char *g_dir;
static int g_port;

static int dav_open(brs_transport_t **t, const char *path, const char *user, const char *pass) {
	char url[256];
	snprintf(url, sizeof url, "http://127.0.0.1:%d%s", g_port, path);
	const struct brs_webdav_cfg_t cfg = {.url = url, .user = user, .password = pass};
	return brs_transport_webdav(t, &cfg);
}

TEST(dav_files_are_where_they_should_be) {
	char path[2048];
	snprintf(path, sizeof path, "%s/root/pg/a/b/obj", g_dir);
	size_t len	  = 0;
	uint8_t *data = read_file(path, &len);
	CHECK(data != NULL);
	CHECK_EQ_MEM(data, len, "hello");
	free(data);
}

TEST(dav_wrong_password) {
	brs_transport_t *t = NULL;
	CHECK_OK(dav_open(&t, "/root", "u", "wrong"));
	struct brs_resp_t resp;
	struct brs_req_t r = rq(BRS_REQ_LIST, "");
	CHECK_EQ_INT(brs_transport_exec(t, &r, &resp), BRS_ERR_AUTH);
	CHECK_EQ_INT(resp.err, BRS_ERR_AUTH);
	brs_transport_free(t);
	CHECK_OK(dav_open(&t, "/root", NULL, NULL));
	r = rq(BRS_REQ_GET, "pg/a/b/obj");
	CHECK_EQ_INT(brs_transport_exec(t, &r, &resp), BRS_ERR_AUTH);
	brs_transport_free(t);
}

TEST(dav_root_made_and_encoded) {
	// a root that does not exist yet, with a name that needs escaping in the URL
	brs_transport_t *t = NULL;
	CHECK_OK(dav_open(&t, "/My%20Notes", "u", "p"));
	struct brs_resp_t resp;
	struct brs_req_t r = rq(BRS_REQ_LIST, "");
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.n_entries, 0);
	r			  = rq(BRS_REQ_PUT, "keycheck");
	r.body		  = (const uint8_t *)"k";
	r.body_len	  = 1;
	r.create_only = true;
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	r.path = "v1/d/aa/manifest";
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	r = rq(BRS_REQ_LIST, "");
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.n_entries, 2);
	CHECK_EQ_STR(resp.entries[0].name, "keycheck");
	CHECK_EQ_STR(resp.entries[1].name, "v1/");
	// a directory named like its parent is not taken for it
	r		   = rq(BRS_REQ_PUT, "v1/v1/x");
	r.body	   = (const uint8_t *)"x";
	r.body_len = 1;
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	r = rq(BRS_REQ_LIST, "v1/");
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.n_entries, 2);
	CHECK_EQ_STR(resp.entries[0].name, "d/");
	CHECK_EQ_STR(resp.entries[1].name, "v1/");
	brs_transport_free(t);
	char path[2048];
	snprintf(path, sizeof path, "%s/My Notes/v1/d/aa/manifest", g_dir);
	CHECK(file_exists(path));
	// a root whose parent is missing as well is not made
	CHECK_OK(dav_open(&t, "/no/such/parent", "u", "p"));
	r		   = rq(BRS_REQ_PUT, "a/b");
	r.body	   = (const uint8_t *)"x";
	r.body_len = 1;
	CHECK_EQ_INT(brs_transport_exec(t, &r, &resp), BRS_ERR_NET);
	brs_transport_free(t);
}

TEST(dav_foreign_files_hidden) {
	char path[2048];
	snprintf(path, sizeof path, "%s/root/ls/v1/.DS_Store", g_dir);
	CHECK(write_file(path, "x", 1) == 0);
	snprintf(path, sizeof path, "%s/root/ls/v1/Notes.txt", g_dir);
	CHECK(write_file(path, "x", 1) == 0);
	struct brs_resp_t resp;
	CHECK_OK(list_dir("ls/v1/", &resp));
	CHECK_EQ_INT(resp.n_entries, 3);
}

TEST(dav_open_uris) {
	char uri[256];
	brs_transport_t *t = NULL;
	struct brs_resp_t resp;
	struct brs_req_t r = rq(BRS_REQ_GET, "pg/a/b/obj");
	snprintf(uri, sizeof uri, "webdav://u:p@127.0.0.1:%d/root/", g_port);
	CHECK_OK(brs_transport_open(&t, uri));
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	brs_transport_free(t);

	setenv("BERESTA_WEBDAV_USER", "u", 1);
	setenv("BERESTA_WEBDAV_PASSWORD", "p", 1);
	snprintf(uri, sizeof uri, "webdav://127.0.0.1:%d/root", g_port);
	CHECK_OK(brs_transport_open(&t, uri));
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	brs_transport_free(t);
	unsetenv("BERESTA_WEBDAV_USER");
	unsetenv("BERESTA_WEBDAV_PASSWORD");

	CHECK_OK(brs_transport_open(&t, "webdavs://cloud.example/remote.php/dav/files/u/Beresta"));
	brs_transport_free(t);
	CHECK_EQ_INT(brs_transport_open(&t, "webdav://"), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_transport_open(&t, "webdav://u:%zz@host/"), BRS_ERR_INVALID);
	const struct brs_webdav_cfg_t q = {.url = "http://host/a?b"};
	CHECK_EQ_INT(brs_transport_webdav(&t, &q), BRS_ERR_INVALID);

	// a password in the clear: to a loopback host, or when asked for
	CHECK_EQ_INT(brs_transport_open(&t, "webdav://u:p@nas.lan/dav"), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_transport_open(&t, "webdav://u:p@nas.lan/dav?x=1"), BRS_ERR_INVALID);
	CHECK_OK(brs_transport_open(&t, "webdav://u:p@nas.lan/dav?insecure=1"));
	brs_transport_free(t);
	const struct brs_webdav_cfg_t lan = {.url = "http://nas.lan/dav", .user = "u", .password = "p"};
	CHECK_EQ_INT(brs_transport_webdav(&t, &lan), BRS_ERR_INVALID);
	const struct brs_webdav_cfg_t lan_ok = {.url = "http://nas.lan/dav", .user = "u", .password = "p", .insecure = true};
	CHECK_OK(brs_transport_webdav(&t, &lan_ok));
	brs_transport_free(t);
	snprintf(uri, sizeof uri, "webdav://u:p@127.0.0.1:%d/root?insecure=1", g_port);
	CHECK_OK(brs_transport_open(&t, uri));
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	brs_transport_free(t);
}

int main(void) {
	if (!in_path("rclone")) {
		fprintf(stderr, "skip: rclone is not installed, the WebDAV storage is not tested\n");
		return EXIT_SUCCESS;
	}
	char *tmp = temp_dir("dav");
	if (!tmp)
		return EXIT_FAILURE;
	char data[1024], local[1024], root[1100], conf[1100], log[1100], addr[64];
	snprintf(data, sizeof data, "%s/data", tmp);
	snprintf(local, sizeof local, "%s/local", tmp);
	snprintf(root, sizeof root, "%s/root", data);
	snprintf(conf, sizeof conf, "%s/rclone.conf", tmp);
	snprintf(log, sizeof log, "%s/rclone.log", tmp);
	if (mkdir(data, 0700) != 0 || mkdir(root, 0700) != 0 || mkdir(local, 0700) != 0)
		return EXIT_FAILURE;
	g_dir  = data;
	g_tmp  = local;
	g_port = free_port();
	snprintf(addr, sizeof addr, "127.0.0.1:%d", g_port);
	char *const argv[] = {"rclone", "serve", "webdav", "--config", conf, "--user", "u", "--pass", "p", "--addr", addr, data, NULL};
	const pid_t pid	   = spawn(argv, log);
	if (!wait_listening(pid, g_port, 20)) {
		fprintf(stderr, "rclone serve webdav did not start (log: %s)\n", log);
		stop_child(pid);
		return EXIT_FAILURE;
	}
	if (dav_open(&g_t, "/root", "u", "p") != BRS_OK) {
		stop_child(pid);
		return EXIT_FAILURE;
	}
	suite_run();
	RUN(dav_files_are_where_they_should_be);
	RUN(dav_wrong_password);
	RUN(dav_root_made_and_encoded);
	RUN(dav_foreign_files_hidden);
	RUN(dav_open_uris);
	brs_transport_free(g_t);
	stop_child(pid);
	rm_rf(tmp);
	free(tmp);
	return test_summary();
}
