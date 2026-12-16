#include <dirent.h>

#include "suite.h"

static char *g_root;


TEST(dir_hidden_and_foreign_names) {
	// what a synced folder collects besides our objects
	static const char *const junk[] = {".brs-tmp-AbC123", ".DS_Store", ".syncthing.manifest.tmp", "Upper", "a b", "x~", NULL};
	char path[2048];
	snprintf(path, sizeof path, "%s/hid", g_root);
	CHECK(mkdir(path, 0700) == 0);
	for (size_t i = 0; junk[i]; i++) {
		snprintf(path, sizeof path, "%s/hid/%s", g_root, junk[i]);
		CHECK(write_file(path, "j", 1) == 0);
	}
	snprintf(path, sizeof path, "%s/hid/.hidden-dir", g_root);
	CHECK(mkdir(path, 0700) == 0);
	struct brs_resp_t resp;
	CHECK_OK(put_str("hid/ok", "v", false, &resp));
	CHECK_OK(list_dir("hid/", &resp));
	CHECK_EQ_INT(resp.n_entries, 1);
	CHECK_EQ_STR(resp.entries[0].name, "ok");
}

// every temporary file is gone after the writes (hid/ has one planted)
static int count_temps(const char *dir) {
	DIR *d = opendir(dir);
	if (!d)
		return 0;
	int n = 0;
	struct dirent *e;
	char sub[2048];
	while ((e = readdir(d))) {
		if (strncmp(e->d_name, ".brs-tmp-", 9) == 0)
			n++;
		else if (e->d_name[0] != '.' && e->d_type == DT_DIR && strcmp(e->d_name, "hid") != 0) {
			snprintf(sub, sizeof sub, "%s/%s", dir, e->d_name);
			n += count_temps(sub);
		}
	}
	closedir(d);
	return n;
}

TEST(dir_no_temp_files_left) {
	struct brs_resp_t resp;
	CHECK_OK(put_str("tmpq/a", "1", false, &resp));
	CHECK_OK(put_str("tmpq/a", "2", true, &resp));
	CHECK_EQ_INT(resp.status, 412);
	struct brs_req_t r = rq(BRS_REQ_PUT, "tmpq/b");
	r.body_path		   = tmp_path("does-not-exist");
	CHECK_EQ_INT(brs_transport_exec(g_t, &r, &resp), BRS_ERR_IO);
	CHECK_EQ_INT(count_temps(g_root), 0);
}

TEST(dir_etag_changes_on_rewrite) {
	// the same bytes again: a new inode, so a new ETag even within one mtime tick
	struct brs_resp_t resp;
	CHECK_OK(put_str("et/a", "same", false, &resp));
	char e1[128];
	snprintf(e1, sizeof e1, "%s", resp.etag);
	CHECK_OK(put_str("et/a", "same", false, &resp));
	CHECK(strcmp(e1, resp.etag) != 0);
	CHECK_OK(get_obj("et/a", e1, &resp));
	CHECK_EQ_INT(resp.status, 200);
}

TEST(dir_file_where_a_directory_is) {
	struct brs_resp_t resp;
	CHECK_OK(put_str("fd/x", "file", false, &resp));
	// a path through a file: not found, not an error
	CHECK_OK(get_obj("fd/x/y", NULL, &resp));
	CHECK_EQ_INT(resp.status, 404);
	CHECK_OK(list_dir("fd/x/", &resp));
	CHECK_EQ_INT(resp.status, 200);
	CHECK_EQ_INT(resp.n_entries, 0);
	struct brs_req_t r = rq(BRS_REQ_DELETE, "fd/x/y");
	CHECK_OK(brs_transport_exec(g_t, &r, &resp));
	CHECK_EQ_INT(resp.status, 204);
	// a directory where an object is asked for
	CHECK_OK(get_obj("fd", NULL, &resp));
	CHECK_EQ_INT(resp.status, 404);
	// writing through a file is a local error
	CHECK_EQ_INT(put_str("fd/x/y", "z", false, &resp), BRS_ERR_IO);
	CHECK_EQ_INT(resp.err, BRS_ERR_IO);
}

// what another device of a shared folder (or anyone writing to it) may plant: links out of it
TEST(dir_symlinked_directories) {
	char *outside = temp_dir("outside");
	CHECK(outside != NULL);
	char path[2048], link_[2048];
	snprintf(path, sizeof path, "%s/2", outside);
	CHECK(write_file(path, "keep", 4) == 0);
	snprintf(path, sizeof path, "%s/manifest", outside);
	CHECK(write_file(path, "keep", 4) == 0);
	struct brs_resp_t resp;
	CHECK_OK(put_str("sl/d/aa/p/1", "own", false, &resp));
	snprintf(link_, sizeof link_, "%s/sl/d/aa/s", g_root);
	CHECK(symlink(outside, link_) == 0);
	// every request through it is refused
	CHECK_EQ_INT(get_obj("sl/d/aa/s/2", NULL, &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(resp.status, 0);
	CHECK_EQ_INT(resp.err, BRS_ERR_INVALID);
	struct brs_req_t del = rq(BRS_REQ_DELETE, "sl/d/aa/s/2");
	CHECK_EQ_INT(brs_transport_exec(g_t, &del, &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(put_str("sl/d/aa/s/3", "x", false, &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(put_str("sl/d/aa/s/4", "x", true, &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(put_str("sl/d/aa/s/new/5", "x", false, &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(list_dir("sl/d/aa/s/", &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(resp.n_entries, 0);
	// and nothing outside changed
	snprintf(path, sizeof path, "%s/2", outside);
	CHECK(file_exists(path));
	snprintf(path, sizeof path, "%s/3", outside);
	CHECK(!file_exists(path));
	snprintf(path, sizeof path, "%s/new", outside);
	CHECK(!file_exists(path));
	CHECK_EQ_INT(count_temps(outside), 0);
	// a list leaves the link out
	CHECK_OK(list_dir("sl/d/aa/", &resp));
	CHECK_EQ_INT(resp.n_entries, 1);
	CHECK_EQ_STR(resp.entries[0].name, "p/");

	// a link higher up (a device's whole directory), and one to a directory of the storage
	snprintf(link_, sizeof link_, "%s/sl/d/bb", g_root);
	CHECK(symlink(outside, link_) == 0);
	CHECK_EQ_INT(get_obj("sl/d/bb/manifest", NULL, &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(put_str("sl/d/bb/manifest", "x", false, &resp), BRS_ERR_INVALID);
	snprintf(link_, sizeof link_, "%s/sl/d/cc", g_root);
	CHECK(symlink("aa", link_) == 0);
	CHECK_EQ_INT(get_obj("sl/d/cc/p/1", NULL, &resp), BRS_ERR_INVALID);
	CHECK_OK(list_dir("sl/d/", &resp));
	CHECK_EQ_INT(resp.n_entries, 1);
	CHECK_EQ_STR(resp.entries[0].name, "aa/");
	snprintf(path, sizeof path, "%s/manifest", outside);
	size_t len	  = 0;
	uint8_t *data = read_file(path, &len);
	CHECK(data && len == 4 && memcmp(data, "keep", 4) == 0);
	free(data);
	rm_rf(outside);
	free(outside);
}

TEST(dir_symlinked_files) {
	char *outside = temp_dir("outside");
	CHECK(outside != NULL);
	char secret[2048], link_[2048];
	snprintf(secret, sizeof secret, "%s/secret", outside);
	CHECK(write_file(secret, "secret", 6) == 0);
	snprintf(link_, sizeof link_, "%s/sf", g_root);
	CHECK(mkdir(link_, 0700) == 0);
	snprintf(link_, sizeof link_, "%s/sf/obj", g_root);
	CHECK(symlink(secret, link_) == 0);
	struct brs_resp_t resp;
	CHECK_EQ_INT(get_obj("sf/obj", NULL, &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(put_str("sf/obj", "overwritten", false, &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(put_str("sf/obj", "overwritten", true, &resp), BRS_ERR_INVALID);
	struct brs_req_t del = rq(BRS_REQ_DELETE, "sf/obj");
	CHECK_EQ_INT(brs_transport_exec(g_t, &del, &resp), BRS_ERR_INVALID);
	struct stat st;
	CHECK(lstat(link_, &st) == 0 && S_ISLNK(st.st_mode));
	size_t len	  = 0;
	uint8_t *data = read_file(secret, &len);
	CHECK(data && len == 6 && memcmp(data, "secret", 6) == 0);
	free(data);
	// a dangling link is no object either
	snprintf(link_, sizeof link_, "%s/sf/dangling", g_root);
	CHECK(symlink("/nonexistent/beresta", link_) == 0);
	CHECK_EQ_INT(get_obj("sf/dangling", NULL, &resp), BRS_ERR_INVALID);
	CHECK_OK(list_dir("sf/", &resp));
	CHECK_EQ_INT(resp.n_entries, 0);
	CHECK_EQ_INT(count_temps(g_root), 0);
	rm_rf(outside);
	free(outside);
}

TEST(dir_special_files) {
	char path[2048];
	snprintf(path, sizeof path, "%s/sp", g_root);
	CHECK(mkdir(path, 0700) == 0);
	snprintf(path, sizeof path, "%s/sp/pipe", g_root);
	CHECK(mkfifo(path, 0600) == 0);
	// a FIFO would block a plain open() for good: the test would hang, so give it an end
	alarm(30);
	struct brs_resp_t resp;
	CHECK_EQ_INT(get_obj("sp/pipe", NULL, &resp), BRS_ERR_INVALID);
	struct brs_req_t get = rq(BRS_REQ_GET, "sp/pipe");
	get.save_path		 = tmp_path("pipe.bin");
	CHECK_EQ_INT(brs_transport_exec(g_t, &get, &resp), BRS_ERR_INVALID);
	CHECK(!file_exists(get.save_path));
	struct brs_req_t del = rq(BRS_REQ_DELETE, "sp/pipe");
	CHECK_EQ_INT(brs_transport_exec(g_t, &del, &resp), BRS_ERR_INVALID);
	CHECK(file_exists(path));
	CHECK_EQ_INT(put_str("sp/pipe", "x", false, &resp), BRS_ERR_INVALID);
	CHECK_OK(list_dir("sp/", &resp));
	CHECK_EQ_INT(resp.n_entries, 0);
	// where a directory should be
	snprintf(path, sizeof path, "%s/sp/fdir", g_root);
	CHECK(mkfifo(path, 0600) == 0);
	CHECK_EQ_INT(get_obj("sp/fdir/x", NULL, &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(put_str("sp/fdir/x", "x", false, &resp), BRS_ERR_INVALID);
	CHECK_EQ_INT(list_dir("sp/fdir/", &resp), BRS_ERR_INVALID);
	del.path = "sp/fdir/x";
	CHECK_EQ_INT(brs_transport_exec(g_t, &del, &resp), BRS_ERR_INVALID);
	alarm(0);
}

TEST(dir_read_only) {
	if (geteuid() == 0)
		return; // root writes anyway
	char path[2048];
	struct brs_resp_t resp;
	CHECK_OK(put_str("ro/a", "1", false, &resp));
	snprintf(path, sizeof path, "%s/ro", g_root);
	CHECK(chmod(path, 0500) == 0);
	CHECK_EQ_INT(put_str("ro/b", "2", false, &resp), BRS_ERR_IO);
	CHECK_EQ_INT(resp.status, 0);
	CHECK_EQ_INT(resp.err, BRS_ERR_IO);
	CHECK_OK(get_obj("ro/a", NULL, &resp));
	CHECK_EQ_INT(resp.status, 200);
	chmod(path, 0700);
}

TEST(dir_open) {
	char *base = temp_dir("open");
	CHECK(base != NULL);
	char uri[2048], path[2048];
	brs_transport_t *t = NULL;

	// a missing root is made, but not its parents
	snprintf(uri, sizeof uri, "dir:%s/new", base);
	CHECK_OK(brs_transport_open(&t, uri));
	brs_transport_free(t);
	snprintf(path, sizeof path, "%s/new", base);
	CHECK(file_exists(path));
	snprintf(uri, sizeof uri, "dir://%s/new", base);
	CHECK_OK(brs_transport_open(&t, uri));
	brs_transport_free(t);
	snprintf(path, sizeof path, "%s/a/b", base);
	CHECK_EQ_INT(brs_transport_dir(&t, path), BRS_ERR_NOTFOUND);
	CHECK(t == NULL);
	snprintf(path, sizeof path, "%s/file", base);
	CHECK(write_file(path, "x", 1) == 0);
	CHECK_EQ_INT(brs_transport_dir(&t, path), BRS_ERR_INVALID);

	CHECK_EQ_INT(brs_transport_open(&t, "dir:"), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_transport_open(&t, "ftp://host/x"), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_transport_open(&t, "nonsense"), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_transport_open(NULL, "dir:/tmp"), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_transport_dir(&t, ""), BRS_ERR_INVALID);

	// a relative root stays where it was, whatever the process does later
	char cwd[2048];
	CHECK(getcwd(cwd, sizeof cwd) != NULL);
	CHECK(chdir(base) == 0);
	CHECK_OK(brs_transport_open(&t, "dir:rel"));
	CHECK(chdir(cwd) == 0);
	struct brs_resp_t resp;
	struct brs_req_t r = rq(BRS_REQ_PUT, "x");
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	brs_transport_free(t);
	snprintf(path, sizeof path, "%s/rel/x", base);
	CHECK(file_exists(path));

	// the root itself may be a link (the user's choice: ~/Dropbox/Beresta)
	char link_[1024];
	snprintf(link_, sizeof link_, "%s/link", base);
	snprintf(path, sizeof path, "%s/rel", base);
	CHECK(symlink(path, link_) == 0);
	snprintf(uri, sizeof uri, "dir:%s", link_);
	CHECK_OK(brs_transport_open(&t, uri));
	r = rq(BRS_REQ_GET, "x");
	CHECK_OK(brs_transport_exec(t, &r, &resp));
	CHECK_EQ_INT(resp.status, 200);
	brs_transport_free(t);
	rm_rf(base);
	free(base);
}

TEST(dir_listen_is_not_there) {
	volatile int stop = 1;
	CHECK_EQ_INT(brs_transport_listen(g_t, NULL, NULL, &stop), BRS_ERR_INVALID);
}

static int no_poke(void *arg, const char *from) {
	(void)arg;
	(void)from;
	return 0;
}

TEST(dir_listen_state) {
	volatile int stop = 0;
	CHECK_EQ_INT(brs_transport_listen(g_t, no_poke, NULL, &stop), BRS_ERR_STATE);
}

TEST(network_storages_without_curl) {
#ifndef BRS_TRANSPORT_CURL
	brs_transport_t *t = NULL;
	CHECK_EQ_INT(brs_transport_open(&t, "relays://secret-0123456789abcdef@relay.example"), BRS_ERR_STATE);
	CHECK_EQ_INT(brs_transport_open(&t, "webdavs://u:p@cloud.example/dav"), BRS_ERR_STATE);
	CHECK_EQ_INT(brs_transport_open(&t, "s3://a:b@bkt/x?endpoint=https://s3.example"), BRS_ERR_STATE);
	CHECK(t == NULL);
#endif
}

int main(void) {
	g_root	  = temp_dir("dir");
	char *tmp = temp_dir("dirtmp");
	g_tmp	  = tmp;
	if (!g_root || !tmp || brs_transport_dir(&g_t, g_root) != BRS_OK) {
		fprintf(stderr, "cannot make the test storage\n");
		return EXIT_FAILURE;
	}
	suite_run();
	RUN(dir_hidden_and_foreign_names);
	RUN(dir_no_temp_files_left);
	RUN(dir_etag_changes_on_rewrite);
	RUN(dir_file_where_a_directory_is);
	RUN(dir_symlinked_directories);
	RUN(dir_symlinked_files);
	RUN(dir_special_files);
	RUN(dir_read_only);
	RUN(dir_open);
	RUN(dir_listen_is_not_there);
	RUN(dir_listen_state);
	RUN(network_storages_without_curl);
	brs_transport_free(g_t);
	rm_rf(g_root);
	rm_rf(tmp);
	free(g_root);
	free(tmp);
	return test_summary();
}
