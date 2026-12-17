#include "sync/status.h"

#include "core/errors.h"
#include "core/i18n.h"

const BerestaSyncSchedule beresta_sync_default_schedule = {
		.edit		 = 2000,
		.active		 = 45000,
		.background	 = 300000,
		.first_retry = 5000,
		.max_retry	 = 300000,
};


/* ==== the schedule ==== */

guint beresta_sync_poll_ms(const BerestaSyncSchedule *s, gboolean active) {
	// the app in front polls often; behind it only now and then (the relay pokes anyway)
	return active ? s->active : s->background;
}

guint beresta_sync_next_retry_ms(const BerestaSyncSchedule *s, guint retry_ms) {
	if (!retry_ms)
		return s->first_retry;
	return retry_ms >= s->max_retry / 2 ? s->max_retry : retry_ms * 2;
}

unsigned beresta_sync_round_flags(unsigned asked, gint64 last_compact_ms, gint64 now_ms) {
	// the daily round is a whole one (BRS_SYNC_ALL): it also compacts; a clock set back counts as due
	const gboolean due = !last_compact_ms || now_ms - last_compact_ms >= BERESTA_SYNC_COMPACT_EVERY_MS || now_ms < last_compact_ms;
	return (asked & BRS_SYNC_PUSH) && due ? asked | BRS_SYNC_COMPACT : asked;
}

gboolean beresta_sync_catch_up_due(const BerestaSyncSchedule *s, gint64 last_round_end_ms, gint64 now_ms) {
	return !last_round_end_ms || now_ms - last_round_end_ms > s->active / 3;
}

BerestaSyncErrorAction beresta_sync_error_action(int rc) {
	switch (rc) {
	case BRS_ERR_NET:
	case BRS_ERR_CONFLICT:
	case BRS_ERR_BUSY:
		return BERESTA_SYNC_ERROR_RETRY;
	case BRS_ERR_AUTH:
	case BRS_ERR_CRYPTO:
	case BRS_ERR_VERSION:
	case BRS_ERR_INVALID:
		return BERESTA_SYNC_ERROR_WAIT_USER;
	default:
		return BERESTA_SYNC_ERROR_KEEP;
	}
}


/* ==== words ==== */

GError *beresta_sync_error_new(int rc) {
	const char *msg = NULL;
	switch (rc) {
	case BRS_ERR_CRYPTO:
		msg = C_("Sync", "This storage belongs to another library: its notes were encrypted with another key.");
		break;
	case BRS_ERR_AUTH:
		msg = C_("Sync", "The storage refused the credentials. Check them in Preferences.");
		break;
	case BRS_ERR_NET:
		msg = C_("Sync", "The storage cannot be reached. Beresta will try again.");
		break;
	case BRS_ERR_CONFLICT:
		msg = C_("Sync", "The history of this computer forked while syncing. Beresta will try again later.");
		break;
	case BRS_ERR_CORRUPT:
		msg = C_("Sync", "A note restored from a backup could not be rebuilt. Nothing was changed.");
		break;
	case BRS_ERR_VERSION:
		msg = C_("Sync", "The storage was written by a newer version of Beresta. Update the app.");
		break;
	case BRS_ERR_INVALID:
		msg = C_("Sync", "The storage settings are not valid.");
		break;
	default:
		return beresta_error_new(rc);
	}
	return g_error_new_literal(BERESTA_ERROR, rc, msg);
}

char *beresta_sync_relative_date(gint64 then_ms, gint64 now_ms) {
	const gint64 s = (now_ms - then_ms) / 1000;
	if (s < 60)
		return g_strdup(C_("Sync", "just now"));
	if (s < 3600)
		return g_strdup_printf(C_("Sync", "%d min ago"), (int)(s / 60));
	if (s < 24 * 3600)
		return g_strdup_printf(C_("Sync", "%d hr ago"), (int)(s / 3600));
	const unsigned long days = (unsigned long)(s / (24 * 3600));
	return g_strdup_printf(NPC_("Sync", "%lu day ago", "%lu days ago", days), days);
}

char *beresta_sync_status_text(BerestaSyncState state, int error, gint64 last_sync_ms, gint64 now_ms) {
	switch (state) {
	case BERESTA_SYNC_OFF:
		break;
	case BERESTA_SYNC_RUNNING:
		return g_strdup(C_("Sync", "Syncing…"));
	case BERESTA_SYNC_IDLE: {
		if (!last_sync_ms)
			return g_strdup(C_("Sync", "Synced"));
		g_autofree char *when = beresta_sync_relative_date(last_sync_ms, now_ms);
		return g_strdup_printf(C_("Sync", "Synced %s"), when);
	}
	case BERESTA_SYNC_FAILED:
		switch (error) {
		case BRS_ERR_NET:
			return g_strdup(C_("Sync", "Offline"));
		case BRS_ERR_AUTH:
			return g_strdup(C_("Sync", "Credentials Refused"));
		case BRS_ERR_CRYPTO:
			return g_strdup(C_("Sync", "Another Library's Storage"));
		case BRS_ERR_VERSION:
			return g_strdup(C_("Sync", "Update Beresta"));
		default:
			return g_strdup(C_("Sync", "Sync Failed"));
		}
	}
	return g_strdup(C_("Sync", "Sync Off"));
}

const char *beresta_sync_status_icon(BerestaSyncState state, int error, gboolean *warning) {
	*warning = FALSE;
	switch (state) {
	case BERESTA_SYNC_OFF:
		break;
	case BERESTA_SYNC_RUNNING:
		return "view-refresh-symbolic";
	case BERESTA_SYNC_IDLE:
		return "beresta-sync-ok-symbolic";
	case BERESTA_SYNC_FAILED:
		// a network that comes and goes is no alarm: it is retried by itself
		if (error == BRS_ERR_NET)
			return "network-offline-symbolic";
		*warning = TRUE;
		return "dialog-warning-symbolic";
	}
	return "beresta-sync-off-symbolic";
}

char *beresta_sync_detail_text(BerestaSyncState state, const GError *error, const char *problem, gboolean checking, const char *summary,
		gint64 last_sync_ms, gint64 now_ms, const char **icon, BerestaSyncTone *tone) {
	gboolean warning = FALSE;
	*icon			 = beresta_sync_status_icon(state, error ? error->code : 0, &warning);
	*tone			 = warning ? BERESTA_SYNC_TONE_WARNING : BERESTA_SYNC_TONE_DIM;
	if (problem) {
		*icon = "dialog-warning-symbolic";
		*tone = BERESTA_SYNC_TONE_WARNING;
		return g_strdup(problem);
	}
	switch (state) {
	case BERESTA_SYNC_OFF:
		break;
	case BERESTA_SYNC_RUNNING:
		*icon = NULL;
		return g_strdup_printf(checking ? C_("Sync", "Checking %s…") : C_("Sync", "Syncing with %s…"), summary);
	case BERESTA_SYNC_IDLE: {
		*tone = BERESTA_SYNC_TONE_SUCCESS;
		if (!last_sync_ms)
			return g_strdup(summary);
		g_autofree char *when = beresta_sync_relative_date(last_sync_ms, now_ms);
		return g_strdup_printf(C_("Sync", "%s. Synced %s."), summary, when);
	}
	case BERESTA_SYNC_FAILED: {
		const char *msg = error && error->message && *error->message ? error->message : C_("Sync", "Sync failed.");
		if (error && error->code == BRS_ERR_NET && last_sync_ms) {
			g_autofree char *when = beresta_sync_relative_date(last_sync_ms, now_ms);
			g_autofree char *last = g_strdup_printf(C_("Sync", "Last synced %s."), when);
			return g_strconcat(msg, " ", last, NULL);
		}
		return g_strdup(msg);
	}
	}
	return g_strdup(C_("Sync", "Sync is off: the notes are on this computer only."));
}
