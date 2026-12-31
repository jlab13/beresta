#include "sync/sync.h"

#include <string.h>

#include "core/errors.h"
#include "sync/status.h"

// how long the "is any window active" answer must hold: focus moving between two of the app's
// windows passes through "none"
#define ACTIVE_SETTLE_MS 200


/* ==== the wake of the worker ==== */

// the context of a round's wake: the worker thread holds it, never the controller, so a controller
// that goes away leaves no dangling pointer. The controller keeps a reference while its round
// runs, each pump queued on the main loop one more
typedef struct {
	GWeakRef sync;
	gint queued; // a pump is queued on the main loop
} Wake;

static void wake_clear(gpointer p) { g_weak_ref_clear(&((Wake *)p)->sync); }

static void wake_unref(gpointer p) { g_atomic_rc_box_release_full(p, wake_clear); }

static gboolean wake_idle(gpointer data);

// on the worker thread
static void wake_cb(void *arg) {
	Wake *w = arg;
	if (g_atomic_int_compare_and_exchange(&w->queued, 0, 1))
		g_idle_add_full(G_PRIORITY_DEFAULT, wake_idle, g_atomic_rc_box_acquire(w), wake_unref);
}


/* ==== the relay listener ==== */

// the listener's thread and its pokes hold it; the controller too until it stops it
typedef struct {
	GWeakRef sync;
	volatile int stop;
	brs_storage_t *storage; // the listener's own: the rounds' belongs to their worker
} Listener;

typedef struct {
	Listener *listener;
	char *from; // NULL: (re)connected
} Poke;

static void listener_clear(gpointer p) {
	Listener *l = p;
	g_weak_ref_clear(&l->sync);
	brs_storage_free(l->storage);
}

static void listener_unref(gpointer p) { g_atomic_rc_box_release_full(p, listener_clear); }

static void poke_free(gpointer p) {
	Poke *poke = p;
	listener_unref(poke->listener);
	g_free(poke->from);
	g_free(poke);
}


/* ==== the controller ==== */

struct _BerestaSync {
	GObject parent_instance;
	BerestaLibrary *library;
	GSettings *settings;
	BerestaSyncSchedule schedule;
	BerestaStorageSettings *storage_settings; // in use; NULL until started
	brs_storage_t *storage;					  // the rounds': the worker's while one runs
	Listener *listener;
	GThread *listener_thread;
	GPtrArray *old_threads; // listeners told to stop: joined at shutdown
	char tag[BRS_SYNC_TAG_LEN + 1];
	guint edit_timer, poll_timer, retry_timer, active_timer;
	guint retry_ms;			 // the last pause before a retry (0: none yet)
	unsigned retry_flags;	 // what the retry asks for
	gboolean started, shut;	 //
	gboolean running;		 // a round of brs_lib_sync_start
	Wake *wake;				 // its wake, held
	unsigned flags, pending; // its flags; a round asked for while it ran
	gboolean blocked;		 // the last error waits for the user: no automatic rounds
	gboolean active;		 // a window of the app is active
	BerestaSyncState status;
	gboolean can_sync_now;
	GError *error;
	gint64 last_sync;	   // ms since 1970
	gint64 last_round_end; // monotonic ms
	guint rounds;
};

G_DEFINE_FINAL_TYPE(BerestaSync, beresta_sync, G_TYPE_OBJECT)
G_DEFINE_ENUM_TYPE(BerestaSyncState, beresta_sync_state, G_DEFINE_ENUM_VALUE(BERESTA_SYNC_OFF, "off"),
		G_DEFINE_ENUM_VALUE(BERESTA_SYNC_IDLE, "idle"), G_DEFINE_ENUM_VALUE(BERESTA_SYNC_RUNNING, "running"),
		G_DEFINE_ENUM_VALUE(BERESTA_SYNC_FAILED, "failed"))

enum { PROP_0, PROP_CAN_SYNC_NOW, PROP_STATUS, PROP_MESSAGE, N_PROPS };
static GParamSpec *props[N_PROPS];
enum { SIGNAL_CHANGED, N_SIGNALS };
static guint signals[N_SIGNALS];

static void request_round(BerestaSync *self, unsigned flags, gboolean automatic);

static brs_lib_t *lib_of(BerestaSync *self) { return beresta_library_get_handle(self->library); }

static gint64 now_ms(void) { return g_get_real_time() / 1000; }

static gint64 mono_ms(void) { return g_get_monotonic_time() / 1000; }

// tells the property watchers and the windows
static void changed(BerestaSync *self, BerestaSyncState status) {
	const gboolean status_changed = status != self->status;
	self->status				  = status;
	const gboolean can			  = self->started && self->storage && !self->running;
	if (can != self->can_sync_now) {
		self->can_sync_now = can;
		g_object_notify_by_pspec(G_OBJECT(self), props[PROP_CAN_SYNC_NOW]);
	}
	if (status_changed)
		g_object_notify_by_pspec(G_OBJECT(self), props[PROP_STATUS]);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_MESSAGE]);
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0);
}

static void set_error(BerestaSync *self, int rc) {
	g_clear_error(&self->error);
	if (rc < 0)
		self->error = beresta_sync_error_new(rc);
}


/* ==== planning ==== */

static gboolean poll_fire(gpointer data) {
	request_round(data, BERESTA_SYNC_ROUND_FLAGS, TRUE);
	return G_SOURCE_CONTINUE;
}

static void schedule_polling(BerestaSync *self) {
	g_clear_handle_id(&self->poll_timer, g_source_remove);
	if (!self->started || !self->storage)
		return;
	self->poll_timer = g_timeout_add(beresta_sync_poll_ms(&self->schedule, self->active), poll_fire, self);
}

static gboolean edit_fire(gpointer data) {
	BerestaSync *self = data;
	self->edit_timer  = 0;
	request_round(self, BERESTA_SYNC_ROUND_FLAGS, TRUE);
	return G_SOURCE_REMOVE;
}

static void on_edited(BerestaLibrary *library, BerestaSync *self) {
	if (!self->started || !self->storage)
		return;
	// debounced: a round a while after typing stops
	g_clear_handle_id(&self->edit_timer, g_source_remove);
	self->edit_timer = g_timeout_add(self->schedule.edit, edit_fire, self);
}

static gboolean any_window_active(void) {
	GListModel *tops = gtk_window_get_toplevels();
	const guint n	 = g_list_model_get_n_items(tops);
	for (guint i = 0; i < n; i++) {
		g_autoptr(GtkWindow) w = g_list_model_get_item(tops, i);
		if (gtk_window_is_active(w))
			return TRUE;
	}
	return FALSE;
}

static gboolean active_settle(gpointer data) {
	BerestaSync *self	  = data;
	self->active_timer	  = 0;
	const gboolean active = any_window_active();
	if (active == self->active)
		return G_SOURCE_REMOVE;
	self->active = active;
	schedule_polling(self);
	// back in front after a while: catch up at once
	if (active && beresta_sync_catch_up_due(&self->schedule, self->last_round_end, mono_ms()))
		request_round(self, BERESTA_SYNC_ROUND_FLAGS, TRUE);
	return G_SOURCE_REMOVE;
}

static void on_window_active(GObject *window, GParamSpec *pspec, BerestaSync *self) {
	if (self->shut)
		return;
	g_clear_handle_id(&self->active_timer, g_source_remove);
	self->active_timer = g_timeout_add(ACTIVE_SETTLE_MS, active_settle, self);
}

static void watch_windows(BerestaSync *self, GListModel *tops, guint from, guint n) {
	static GQuark watched;
	if (!watched)
		watched = g_quark_from_static_string("beresta-sync-watched");
	for (guint i = from; i < from + n; i++) {
		g_autoptr(GObject) w = g_list_model_get_item(tops, i);
		if (g_object_get_qdata(w, watched) == self)
			continue;
		g_object_set_qdata(w, watched, self);
		g_signal_connect_object(w, "notify::is-active", G_CALLBACK(on_window_active), self, 0);
	}
}

static void on_toplevels_changed(GListModel *tops, guint pos, guint removed, guint added, BerestaSync *self) {
	watch_windows(self, tops, pos, added);
	on_window_active(NULL, NULL, self);
}


/* ==== the relay ==== */

static void relay_connected(BerestaSync *self) {
	// pokes may have been missed while it was away
	unsigned flags = BERESTA_SYNC_PULL_FLAGS;
	// the network is back: no need to wait for the retry, and what it was to ask for is asked now
	// (the push of the round that failed: the edits made offline)
	if (self->retry_timer) {
		g_clear_handle_id(&self->retry_timer, g_source_remove);
		self->retry_ms = 0;
		flags |= self->retry_flags;
	}
	request_round(self, flags, TRUE);
}

static gboolean poke_idle(gpointer data) {
	Poke *poke					= data;
	g_autoptr(BerestaSync) self = g_weak_ref_get(&poke->listener->sync);
	if (!self || self->listener != poke->listener)
		return G_SOURCE_REMOVE;
	if (!poke->from)
		relay_connected(self);
	else if (!g_str_equal(poke->from, self->tag)) // not our own
		beresta_sync_poked(self);
	return G_SOURCE_REMOVE;
}

// on the listener's thread
static int on_poke(void *arg, const char *from) {
	Listener *l = arg;
	if (g_atomic_int_get(&l->stop))
		return 0;
	Poke *poke	   = g_new0(Poke, 1);
	poke->listener = g_atomic_rc_box_acquire(l);
	poke->from	   = g_strdup(from);
	g_idle_add_full(G_PRIORITY_DEFAULT, poke_idle, poke, poke_free);
	return 0;
}

static gpointer listener_main(gpointer data) {
	Listener *l = data;
	// BRS_ERR_STATE: libcurl without WebSocket; the rounds poll anyway
	brs_storage_listen(l->storage, on_poke, l, &l->stop);
	listener_unref(l);
	return NULL;
}

static void listen_to(BerestaSync *self, const char *uri, const char *secret) {
	brs_storage_t *st = NULL;
	if (brs_storage_open(uri, secret, &st) < 0)
		return;
	Listener *l = g_atomic_rc_box_new0(Listener);
	g_weak_ref_init(&l->sync, self);
	l->storage			  = st;
	self->listener		  = l;
	self->listener_thread = g_thread_new("beresta-relay", listener_main, g_atomic_rc_box_acquire(l));
}

// it notices within half a second, or after a connection attempt (the transport's timeout):
// waited for at shutdown only
static void listener_stop(BerestaSync *self, gboolean wait) {
	if (!self->listener)
		return;
	g_atomic_int_set(&self->listener->stop, 1);
	if (wait)
		g_thread_join(self->listener_thread);
	else
		g_ptr_array_add(self->old_threads, self->listener_thread);
	self->listener_thread = NULL;
	g_clear_pointer(&self->listener, listener_unref);
}


/* ==== a round ==== */

static void release_wake(BerestaSync *self) {
	if (self->wake)
		wake_unref(self->wake);
	self->wake = NULL;
}

static gboolean pending_fire(gpointer data) {
	BerestaSync *self = data;
	const unsigned f  = self->pending;
	self->pending	  = 0;
	if (f)
		request_round(self, f, TRUE);
	return G_SOURCE_REMOVE;
}

static gboolean retry_fire(gpointer data) {
	BerestaSync *self = data;
	self->retry_timer = 0;
	request_round(self, self->retry_flags, TRUE);
	return G_SOURCE_REMOVE;
}

static void retry(BerestaSync *self, unsigned flags) {
	g_clear_handle_id(&self->retry_timer, g_source_remove);
	self->retry_ms	  = beresta_sync_next_retry_ms(&self->schedule, self->retry_ms);
	self->retry_flags = flags;
	self->retry_timer = g_timeout_add(self->retry_ms, retry_fire, self);
}

static void round_ended(BerestaSync *self, int rc) {
	release_wake(self);
	self->running		 = FALSE;
	self->last_round_end = mono_ms();
	self->rounds++;
	brs_lib_t *lib = lib_of(self);
	int result	   = rc;
	if (rc == BRS_DONE && lib)
		result = brs_lib_sync_result(lib, NULL);
	// a restored backup moves the library to a new device id: its pokes have a new tag
	if (lib)
		brs_lib_sync_tag(lib, self->tag);

	BerestaSyncState status;
	if (result >= 0) {
		self->last_sync = now_ms();
		set_error(self, BRS_OK);
		self->blocked  = FALSE;
		self->retry_ms = 0;
		g_settings_set_int64(self->settings, "last-sync", self->last_sync);
		if ((self->flags & BRS_SYNC_COMPACT) == BRS_SYNC_COMPACT)
			g_settings_set_int64(self->settings, "last-compact", self->last_sync);
		status = BERESTA_SYNC_IDLE;
	} else {
		set_error(self, result);
		switch (beresta_sync_error_action(result)) {
		case BERESTA_SYNC_ERROR_RETRY:
			retry(self, self->flags | self->pending);
			self->pending = 0;
			break;
		case BERESTA_SYNC_ERROR_WAIT_USER:
			self->blocked = TRUE;
			self->pending = 0;
			break;
		case BERESTA_SYNC_ERROR_KEEP:
			break;
		}
		status = BERESTA_SYNC_FAILED;
	}
	// one more round with what was asked for meanwhile
	if (self->pending && self->started && !self->blocked)
		g_idle_add_full(G_PRIORITY_DEFAULT, pending_fire, g_object_ref(self), g_object_unref);
	changed(self, status);
}

static void pump(BerestaSync *self) {
	brs_lib_t *lib = lib_of(self);
	if (!lib) {
		// the library closed under the round: its worker is gone
		release_wake(self);
		self->running = FALSE;
		changed(self, self->status);
		return;
	}
	const int rc = brs_lib_sync_pump(lib);
	// open editors ask for their styles and attachments again
	beresta_library_remote_changes_applied(self->library);
	if (rc == BRS_WAIT)
		return;
	round_ended(self, rc);
}

static gboolean wake_idle(gpointer data) {
	Wake *w = data;
	g_atomic_int_set(&w->queued, 0);
	g_autoptr(BerestaSync) self = g_weak_ref_get(&w->sync);
	// a wake of a round that is over (cancelled) says nothing
	if (self && self->running && self->wake == w)
		pump(self);
	return G_SOURCE_REMOVE;
}

static void begin_round(BerestaSync *self, unsigned flags) {
	brs_lib_t *lib = lib_of(self);
	if (!lib)
		return;
	g_clear_handle_id(&self->retry_timer, g_source_remove);
	// a round that pushes takes the edits along; one that only pulls (a poke) leaves their round
	// to come, or they would wait for the next poll
	if (flags & BRS_SYNC_PUSH)
		g_clear_handle_id(&self->edit_timer, g_source_remove);
	flags	= beresta_sync_round_flags(flags, g_settings_get_int64(self->settings, "last-compact"), now_ms());
	Wake *w = g_atomic_rc_box_new0(Wake);
	g_weak_ref_init(&w->sync, self);
	self->wake	  = w;
	self->running = TRUE;
	self->flags	  = flags;
	changed(self, BERESTA_SYNC_RUNNING);
	const int rc = brs_lib_sync_start(lib, self->storage, flags, wake_cb, w);
	if (rc != BRS_WAIT)
		round_ended(self, rc);
}

static void request_round(BerestaSync *self, unsigned flags, gboolean automatic) {
	// automatic rounds wait while an error waits for the user, or for the retry after a failure
	if (!self->started || !self->storage || (automatic && self->blocked))
		return;
	if (automatic && self->retry_timer) {
		// the retry asks for it too (a retry of a poke's round would not push an edit)
		self->retry_flags |= flags;
		return;
	}
	if (self->running) {
		// one more round after this one, with what both asked for
		self->pending |= flags;
		return;
	}
	begin_round(self, flags);
}


/* ==== start and stop ==== */

static void start(BerestaSync *self) {
	if (self->started || self->shut)
		return;
	self->started  = TRUE;
	self->retry_ms = 0;
	g_clear_pointer(&self->storage_settings, beresta_storage_settings_free);
	self->storage_settings = beresta_storage_settings_load(self->settings);
	self->last_sync		   = g_settings_get_int64(self->settings, "last-sync");
	brs_lib_t *lib		   = lib_of(self);
	if (self->storage_settings->kind == BERESTA_STORAGE_NONE || !lib) {
		changed(self, BERESTA_SYNC_OFF);
		return;
	}
	g_autofree char *uri = beresta_storage_settings_uri(self->storage_settings, TRUE);
	char secret[BRS_RELAY_SECRET_LEN + 1];
	brs_lib_relay_secret(lib, secret);
	const int rc = uri ? brs_storage_open(uri, secret, &self->storage) : BRS_ERR_INVALID;
	if (rc >= 0 && self->storage_settings->kind == BERESTA_STORAGE_RELAY)
		listen_to(self, uri, secret);
	explicit_bzero(secret, sizeof secret);
	if (uri)
		explicit_bzero(uri, strlen(uri));
	if (rc < 0) {
		self->storage = NULL;
		set_error(self, rc);
		changed(self, BERESTA_SYNC_FAILED);
		return;
	}
	brs_lib_sync_tag(lib, self->tag);
	self->active = any_window_active();
	schedule_polling(self);
	self->status = BERESTA_SYNC_IDLE;
	request_round(self, BERESTA_SYNC_ROUND_FLAGS, FALSE);
	if (!self->running)
		changed(self, self->status);
}

// cancels the round, the timers and the listener; wait: for the listener's thread too
static void halt(BerestaSync *self, gboolean wait) {
	if (!self->started)
		return;
	self->started = FALSE;
	g_clear_handle_id(&self->edit_timer, g_source_remove);
	g_clear_handle_id(&self->poll_timer, g_source_remove);
	g_clear_handle_id(&self->retry_timer, g_source_remove);
	listener_stop(self, wait);
	if (self->running) {
		// waits for the request in flight (the transport's timeouts bound it)
		brs_lib_t *lib = lib_of(self);
		if (lib)
			brs_lib_sync_cancel(lib);
		release_wake(self);
		self->running = FALSE;
	}
	brs_storage_free(self->storage);
	self->storage = NULL;
	self->pending = 0;
	self->status  = BERESTA_SYNC_OFF;
}

// stops everything for good; FALSE: the object is going, nobody hears of it
static gboolean stop(BerestaSync *self) {
	if (self->shut)
		return FALSE;
	halt(self, TRUE);
	self->shut = TRUE;
	g_clear_handle_id(&self->active_timer, g_source_remove);
	for (guint i = 0; i < self->old_threads->len; i++)
		g_thread_join(self->old_threads->pdata[i]);
	g_ptr_array_set_size(self->old_threads, 0);
	g_signal_handlers_disconnect_by_data(self->library, self);
	return TRUE;
}

void beresta_sync_shutdown(BerestaSync *self) {
	if (stop(self))
		changed(self, BERESTA_SYNC_OFF);
}


/* ==== the object ==== */

static void beresta_sync_dispose(GObject *obj) {
	BerestaSync *self = BERESTA_SYNC(obj);
	if (self->library)
		stop(self);
	g_clear_object(&self->library);
	g_clear_object(&self->settings);
	G_OBJECT_CLASS(beresta_sync_parent_class)->dispose(obj);
}

static void beresta_sync_finalize(GObject *obj) {
	BerestaSync *self = BERESTA_SYNC(obj);
	g_clear_pointer(&self->storage_settings, beresta_storage_settings_free);
	g_clear_error(&self->error);
	g_ptr_array_unref(self->old_threads);
	G_OBJECT_CLASS(beresta_sync_parent_class)->finalize(obj);
}

static void beresta_sync_get_property(GObject *obj, guint id, GValue *value, GParamSpec *pspec) {
	BerestaSync *self = BERESTA_SYNC(obj);
	switch (id) {
	case PROP_CAN_SYNC_NOW:
		g_value_set_boolean(value, self->can_sync_now);
		break;
	case PROP_STATUS:
		g_value_set_enum(value, self->status);
		break;
	case PROP_MESSAGE:
		g_value_take_string(value, beresta_sync_get_message(self));
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
	}
}

static void beresta_sync_class_init(BerestaSyncClass *klass) {
	GObjectClass *oc = G_OBJECT_CLASS(klass);
	oc->dispose		 = beresta_sync_dispose;
	oc->finalize	 = beresta_sync_finalize;
	oc->get_property = beresta_sync_get_property;
	props[PROP_CAN_SYNC_NOW] =
			g_param_spec_boolean("can-sync-now", NULL, NULL, FALSE, G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
	props[PROP_STATUS] = g_param_spec_enum("status", NULL, NULL, BERESTA_TYPE_SYNC_STATE, BERESTA_SYNC_OFF,
			G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
	props[PROP_MESSAGE] =
			g_param_spec_string("message", NULL, NULL, NULL, G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
	g_object_class_install_properties(oc, N_PROPS, props);
	signals[SIGNAL_CHANGED] = g_signal_new("changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void beresta_sync_init(BerestaSync *self) {
	self->old_threads = g_ptr_array_new();
	self->schedule	  = beresta_sync_default_schedule;
}

BerestaSync *beresta_sync_new_full(BerestaLibrary *library, GSettings *settings, const BerestaSyncSchedule *schedule) {
	BerestaSync *self = g_object_new(BERESTA_TYPE_SYNC, NULL);
	self->library	  = g_object_ref(library);
	self->settings	  = settings ? g_object_ref(settings) : beresta_storage_gsettings();
	if (schedule)
		self->schedule = *schedule;
	g_signal_connect(library, "edited", G_CALLBACK(on_edited), self);
	GListModel *tops = gtk_window_get_toplevels();
	watch_windows(self, tops, 0, g_list_model_get_n_items(tops));
	g_signal_connect_object(tops, "items-changed", G_CALLBACK(on_toplevels_changed), self, 0);
	start(self);
	return self;
}

BerestaSync *beresta_sync_new(BerestaLibrary *library) { return beresta_sync_new_full(library, NULL, NULL); }


/* ==== the API ==== */

void beresta_sync_poked(BerestaSync *self) { request_round(self, BERESTA_SYNC_PULL_FLAGS, TRUE); }

void beresta_sync_now(BerestaSync *self) {
	self->blocked  = FALSE;
	self->retry_ms = 0;
	request_round(self, BERESTA_SYNC_ROUND_FLAGS, FALSE);
}

gboolean beresta_sync_get_can_sync_now(BerestaSync *self) { return self->can_sync_now; }

BerestaSyncState beresta_sync_get_status(BerestaSync *self) { return self->status; }

const GError *beresta_sync_get_error(BerestaSync *self) { return self->status == BERESTA_SYNC_FAILED ? self->error : NULL; }

gint64 beresta_sync_get_last_sync(BerestaSync *self) { return self->last_sync; }

char *beresta_sync_get_message(BerestaSync *self) {
	return beresta_sync_status_text(self->status, self->error ? self->error->code : 0, self->last_sync, now_ms());
}

guint beresta_sync_get_round_count(BerestaSync *self) { return self->rounds; }

BerestaLibrary *beresta_sync_get_library(BerestaSync *self) { return self->library; }

BerestaStorageSettings *beresta_sync_get_settings(BerestaSync *self) {
	return self->storage_settings ? beresta_storage_settings_copy(self->storage_settings) : beresta_storage_settings_load(self->settings);
}

gboolean beresta_sync_apply_settings(BerestaSync *self, BerestaStorageSettings *settings, GError **error) {
	brs_lib_t *lib = lib_of(self);
	if (settings->kind != BERESTA_STORAGE_NONE) {
		// the core takes the URI (its syntax, the http rule) before anything is saved
		g_autofree char *uri = beresta_storage_settings_uri(settings, TRUE);
		int rc				 = BRS_ERR_INVALID;
		if (uri && lib) {
			char secret[BRS_RELAY_SECRET_LEN + 1];
			brs_lib_relay_secret(lib, secret);
			brs_storage_t *st = NULL;
			rc				  = brs_storage_open(uri, secret, &st);
			explicit_bzero(secret, sizeof secret);
			explicit_bzero(uri, strlen(uri));
			brs_storage_free(st);
		}
		if (rc < 0) {
			const char *problem = beresta_storage_settings_problem(settings);
			if (problem)
				g_set_error_literal(error, BERESTA_ERROR, BRS_ERR_INVALID, problem);
			else
				g_propagate_error(error, beresta_sync_error_new(rc));
			return FALSE;
		}
	}
	g_autoptr(BerestaStorageSettings) before = beresta_sync_get_settings(self);
	g_autofree char *before_uri = beresta_storage_settings_uri(before, FALSE), *after_uri = beresta_storage_settings_uri(settings, FALSE);
	if (!beresta_storage_settings_save(settings, self->settings, error))
		return FALSE;
	// another storage: what was synced with the old one says nothing
	if (g_strcmp0(before_uri, after_uri) != 0) {
		self->last_sync = 0;
		g_settings_set_int64(self->settings, "last-sync", 0);
	}
	const gboolean was = self->started;
	halt(self, FALSE);
	g_clear_error(&self->error);
	self->blocked = FALSE;
	if (was)
		start(self);
	else
		changed(self, self->status);
	return TRUE;
}
