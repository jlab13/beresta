#include "helpers.h"
#include "test.h"


/* =========================================================
 * brs_transport_sync against a stand-in for the sync engine
 *
 * The test defines the brs_sync_* functions the round loop calls, so the static brs_sync
 * library is not linked in: the loop is tested on its own, with a scripted engine.
 * ========================================================= */

struct step_t {
	struct brs_req_t req;
	int want_status; // of the response
	const char *want_body;
};

struct brs_sync_t {
	const struct step_t *steps;
	size_t n_steps;
	size_t next; // the next step to hand out
	size_t done; // completed steps
	unsigned inflight, max_inflight;
	bool running;
	int busy_seen;
	int cancels;
	int fail_next_at;	  // brs_sync_next returns BRS_ERR_CORRUPT when this step is next (1-based)
	int fail_complete_at; // brs_sync_complete returns BRS_ERR_CRYPTO for this step (1-based)
	bool stuck;			  // BUSY forever
	int mismatches;
};

int brs_sync_begin(brs_sync_t *s, unsigned flags) {
	(void)flags;
	if (s->running)
		return BRS_ERR_STATE;
	s->running = true;
	s->next = s->done = s->inflight = 0;
	return BRS_OK;
}

int brs_sync_next(brs_sync_t *s, struct brs_req_t *req) {
	if (!s->running)
		return BRS_ERR_STATE;
	if (s->stuck)
		return BRS_ERR_BUSY;
	if (s->fail_next_at && s->next + 1 == (size_t)s->fail_next_at) {
		s->running = false;
		return BRS_ERR_CORRUPT;
	}
	if (s->done == s->n_steps) {
		s->running = false;
		return BRS_DONE;
	}
	if (s->next == s->n_steps || s->inflight == s->max_inflight) {
		s->busy_seen++;
		return BRS_ERR_BUSY;
	}
	*req	= s->steps[s->next].req;
	req->id = (uint32_t)(100 + s->next);
	s->next++;
	s->inflight++;
	return BRS_OK;
}

int brs_sync_complete(brs_sync_t *s, uint32_t id, const struct brs_resp_t *resp) {
	const size_t i = id - 100;
	if (i >= s->n_steps || i != s->done)
		return BRS_ERR_STATE; // out of order or unknown
	const struct step_t *st = &s->steps[i];
	if (resp->status != st->want_status)
		s->mismatches++;
	if (st->want_body && (resp->body_len != strlen(st->want_body) || memcmp(resp->body, st->want_body, resp->body_len) != 0))
		s->mismatches++;
	s->done++;
	s->inflight--;
	if (s->fail_complete_at && (size_t)s->fail_complete_at == i + 1)
		return BRS_ERR_CRYPTO;
	return BRS_OK;
}

int brs_sync_result(const brs_sync_t *s, struct brs_sync_stats_t *stats) {
	memset(stats, 0, sizeof *stats);
	stats->requests = (uint32_t)s->done;
	return s->mismatches ? BRS_ERR_CORRUPT : BRS_OK;
}

void brs_sync_cancel(brs_sync_t *s) {
	s->running = false;
	s->cancels++;
}

static char *g_root;
static brs_transport_t *g_t;

#define PUT_STEP(p, b, co, st)                                                                                                             \
	{                                                                                                                                      \
			{.kind = BRS_REQ_PUT, .path = (p), .body = (const uint8_t *)(b), .body_len = sizeof(b) - 1, .create_only = (co)}, \
			 (st), NULL \
}

static const struct step_t round_steps[] = {
		PUT_STEP("v1/keycheck", "kc", true, 200),
		PUT_STEP("v1/keycheck", "other", true, 412),
		{{.kind = BRS_REQ_LIST, .path = "v1/"},																 200, NULL},
		{{.kind = BRS_REQ_GET, .path = "v1/keycheck"},														 200, "kc"},
		PUT_STEP("v1/d/aa/manifest", "m1", false, 200),
		{{.kind = BRS_REQ_GET, .path = "v1/missing"},														 404, NULL},
		{{.kind = BRS_REQ_DELETE, .path = "v1/d/aa/manifest"},												 204, NULL},
		{{.kind = BRS_REQ_NOTIFY, .path = "", .body = (const uint8_t *)"{\"from\":\"aa\"}", .body_len = 13}, 204, NULL},
		// a request the engine got wrong still completes, with the error in the response
		{{.kind = BRS_REQ_GET, .path = "../x"},																 0,	  NULL},
};

TEST(round_runs_to_the_end) {
	brs_sync_t s = {.steps = round_steps, .n_steps = BRS_ARRAY_SIZE(round_steps), .max_inflight = 3};
	CHECK_OK(brs_transport_sync(g_t, &s, BRS_SYNC_ALL));
	CHECK_EQ_INT(s.done, BRS_ARRAY_SIZE(round_steps));
	CHECK_EQ_INT(s.mismatches, 0);
	CHECK(s.busy_seen > 0); // it took batches, not one request at a time
	CHECK_EQ_INT(s.cancels, 0);
	CHECK(!s.running);
	// one at a time works the same
	brs_sync_t one = {.steps = round_steps + 2, .n_steps = 2, .max_inflight = 1};
	CHECK_OK(brs_transport_sync(g_t, &one, BRS_SYNC_PULL));
	CHECK_EQ_INT(one.done, 2);
	CHECK_EQ_INT(one.mismatches, 0);
}

TEST(round_reports_the_result) {
	// a response the engine did not expect: the round's result is the engine's verdict
	static const struct step_t steps[] = {
			{{.kind = BRS_REQ_GET, .path = "v1/missing"}, 200, NULL}
	};
	brs_sync_t s = {.steps = steps, .n_steps = 1, .max_inflight = 4};
	CHECK_EQ_INT(brs_transport_sync(g_t, &s, BRS_SYNC_ALL), BRS_ERR_CORRUPT);
}

TEST(round_ends_on_engine_errors) {
	brs_sync_t s = {.steps = round_steps, .n_steps = BRS_ARRAY_SIZE(round_steps), .max_inflight = 2, .fail_next_at = 4};
	CHECK_EQ_INT(brs_transport_sync(g_t, &s, BRS_SYNC_ALL), BRS_ERR_CORRUPT);
	// the request handed out before the failure is forgotten with the round
	CHECK_EQ_INT(s.done, 2);

	brs_sync_t c = {.steps = round_steps, .n_steps = BRS_ARRAY_SIZE(round_steps), .max_inflight = 4, .fail_complete_at = 2};
	CHECK_EQ_INT(brs_transport_sync(g_t, &c, BRS_SYNC_ALL), BRS_ERR_CRYPTO);
	CHECK_EQ_INT(c.done, 2);
	CHECK_EQ_INT(c.cancels, 1);

	// busy with nothing in flight would wait forever
	brs_sync_t b = {.steps = round_steps, .n_steps = BRS_ARRAY_SIZE(round_steps), .max_inflight = 4, .stuck = true};
	CHECK_EQ_INT(brs_transport_sync(g_t, &b, BRS_SYNC_ALL), BRS_ERR_STATE);
	CHECK_EQ_INT(b.cancels, 1);

	// a round already running
	brs_sync_t r = {.steps = round_steps, .n_steps = 1, .max_inflight = 1, .running = true};
	CHECK_EQ_INT(brs_transport_sync(g_t, &r, BRS_SYNC_ALL), BRS_ERR_STATE);
	CHECK_EQ_INT(brs_transport_sync(NULL, &r, BRS_SYNC_ALL), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_transport_sync(g_t, NULL, BRS_SYNC_ALL), BRS_ERR_INVALID);
}

TEST(empty_round) {
	brs_sync_t s = {.steps = NULL, .n_steps = 0, .max_inflight = 4};
	CHECK_OK(brs_transport_sync(g_t, &s, BRS_SYNC_ALL));
	CHECK_EQ_INT(s.busy_seen, 0);
}

int main(void) {
	g_root = temp_dir("sync");
	if (!g_root || brs_transport_dir(&g_t, g_root) != BRS_OK) {
		fprintf(stderr, "cannot make the test storage\n");
		return EXIT_FAILURE;
	}
	RUN(round_runs_to_the_end);
	RUN(round_reports_the_result);
	RUN(round_ends_on_engine_errors);
	RUN(empty_round);
	brs_transport_free(g_t);
	rm_rf(g_root);
	free(g_root);
	return test_summary();
}
