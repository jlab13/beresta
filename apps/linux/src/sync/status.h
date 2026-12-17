#ifndef BERESTA_SYNC_STATUS_H
#define BERESTA_SYNC_STATUS_H

/* =========================================================
 * the rules of sync as pure functions (tested on their own): the schedule of rounds, what an
 * error does to it, and the words and icons of a state (docs/ui.md §2.6, §2.7; design.md §11)
 * ========================================================= */

#include <glib.h>

#include "sync/sync.h"

G_BEGIN_DECLS

// a round of every day: pull, push, blobs; compaction is added once a day (docs/api.md §10)
#define BERESTA_SYNC_ROUND_FLAGS (BRS_SYNC_PULL | BRS_SYNC_PUSH | BRS_SYNC_BLOBS)
// what a poke or a new relay connection asks for: another device wrote
#define BERESTA_SYNC_PULL_FLAGS (BRS_SYNC_PULL | BRS_SYNC_BLOBS)
#define BERESTA_SYNC_COMPACT_EVERY_MS (24ll * 3600 * 1000)

extern const BerestaSyncSchedule beresta_sync_default_schedule;


/* ==== the schedule ==== */

// how often to poll: while a window of the app is active, or not
guint beresta_sync_poll_ms(const BerestaSyncSchedule *s, gboolean active);
// the pause before the next retry, after one of retry_ms (0: the first)
guint beresta_sync_next_retry_ms(const BerestaSyncSchedule *s, guint retry_ms);
// the flags of a round that was asked for: one that pushes compacts too once a day
unsigned beresta_sync_round_flags(unsigned asked, gint64 last_compact_ms, gint64 now_ms);
// a window became active: a round at once if the last one ended a while ago (ms, monotonic;
// 0 if none ran)
gboolean beresta_sync_catch_up_due(const BerestaSyncSchedule *s, gint64 last_round_end_ms, gint64 now_ms);

typedef enum {
	BERESTA_SYNC_ERROR_KEEP,	  // as usual: the next round comes on schedule
	BERESTA_SYNC_ERROR_RETRY,	  // passing trouble (NET, CONFLICT, BUSY): again by itself, the pause grows
	BERESTA_SYNC_ERROR_WAIT_USER, // only the user can mend it (AUTH, CRYPTO, VERSION, INVALID)
} BerestaSyncErrorAction;
BerestaSyncErrorAction beresta_sync_error_action(int rc);


/* ==== words ==== */

// a GError for the result of a round, with a message about sync for the user (domain BERESTA_ERROR)
GError *beresta_sync_error_new(int rc);
// "just now", "5 min ago", "2 hr ago", "3 days ago"
char *beresta_sync_relative_date(gint64 then_ms, gint64 now_ms);
// the sidebar's text (docs/ui.md §2.7); error: the code of the failed round
char *beresta_sync_status_text(BerestaSyncState state, int error, gint64 last_sync_ms, gint64 now_ms);
// its icon; *warning: tinted as a warning
const char *beresta_sync_status_icon(BerestaSyncState state, int error, gboolean *warning);

typedef enum {
	BERESTA_SYNC_TONE_DIM,
	BERESTA_SYNC_TONE_SUCCESS,
	BERESTA_SYNC_TONE_WARNING,
} BerestaSyncTone;

// the status line of Preferences (docs/ui.md §2.6): problem (the form's) wins; checking: the
// round after Check and Save. *icon NULL while a round runs (a spinner)
char *beresta_sync_detail_text(BerestaSyncState state, const GError *error, const char *problem, gboolean checking, const char *summary,
		gint64 last_sync_ms, gint64 now_ms, const char **icon, BerestaSyncTone *tone);

G_END_DECLS

#endif // BERESTA_SYNC_STATUS_H
