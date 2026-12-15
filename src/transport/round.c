#include <stdlib.h>

#include "transport/transport_int.h"


/* =========================================================
 * a sync round
 * ========================================================= */

// requests taken from the engine before they are performed; the engine stops at its
// max_inflight long before this
#define SYNC_BATCH_MAX 256

int brs_transport_sync(brs_transport_t *t, brs_sync_t *s, unsigned flags) {
	if (!t || !s)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_sync_begin(s, flags));
	struct brs_req_t *batch = NULL;
	size_t cap = 0, n = 0;
	int rc;
	for (;;) {
		// take what the engine hands out at once (it may come from parallel transfers one day)
		rc = BRS_OK;
		n  = 0;
		while (n < SYNC_BATCH_MAX) {
			if (n == cap) {
				const size_t ncap		 = cap ? cap * 2 : 8;
				struct brs_req_t *nbatch = realloc(batch, ncap * sizeof *nbatch);
				if (!nbatch) {
					rc = BRS_ERR_NOMEM;
					break;
				}
				batch = nbatch;
				cap	  = ncap;
			}
			rc = brs_sync_next(s, &batch[n]);
			if (rc != BRS_OK)
				break;
			n++;
		}
		if (rc == BRS_ERR_NOMEM) {
			brs_sync_cancel(s);
			break;
		}
		if (rc < 0 && rc != BRS_ERR_BUSY)
			break; // the engine ended the round
		if (n == 0) {
			if (rc == BRS_DONE) {
				struct brs_sync_stats_t stats;
				rc = brs_sync_result(s, &stats);
			} else {
				// busy with nothing outstanding: it waits for something we cannot give
				brs_sync_cancel(s);
				rc = BRS_ERR_STATE;
			}
			break;
		}
		// perform and complete one by one: a response lives until the next exec
		for (size_t i = 0; i < n; i++) {
			struct brs_resp_t resp;
			brs_transport_exec(t, &batch[i], &resp);
			rc = brs_sync_complete(s, batch[i].id, &resp);
			if (rc < 0)
				break;
		}
		if (rc < 0) {
			brs_sync_cancel(s);
			break;
		}
	}
	free(batch);
	return rc;
}
