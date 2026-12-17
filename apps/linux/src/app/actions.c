#include "app/actions.h"

static char *data_key(const char *prefix) { return g_strconcat("beresta-actions-", prefix, NULL); }

void beresta_actions_register_lookup(GtkWidget *owner, const char *prefix, GActionGroup *group) {
	g_autofree char *key = data_key(prefix);
	g_object_set_data_full(G_OBJECT(owner), key, g_object_ref(group), g_object_unref);
}

void beresta_actions_register(GtkWidget *owner, const char *prefix, GActionGroup *group) {
	beresta_actions_register_lookup(owner, prefix, group);
	gtk_widget_insert_action_group(owner, prefix, group);
}

GActionGroup *beresta_actions_lookup(GtkWidget *widget, const char *prefix) {
	g_autofree char *key = data_key(prefix);
	for (; widget; widget = gtk_widget_get_parent(widget)) {
		GActionGroup *group = g_object_get_data(G_OBJECT(widget), key);
		if (group)
			return group;
	}
	return NULL;
}


/* ==== the router ==== */

struct _BerestaActionRouter {
	GObject parent_instance;
	GtkWindow *window; // weak
	char *prefix;
	GActionGroup *fallback;
	GActionGroup *target;
	gulong target_handlers[4];
	gulong focus_handler;
};

static void group_iface_init(GActionGroupInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(BerestaActionRouter, beresta_action_router, G_TYPE_OBJECT,
		G_IMPLEMENT_INTERFACE(G_TYPE_ACTION_GROUP, group_iface_init))

static void on_added(GActionGroup *g, const char *name, gpointer self) { g_action_group_action_added(self, name); }
static void on_removed(GActionGroup *g, const char *name, gpointer self) { g_action_group_action_removed(self, name); }
static void on_enabled(GActionGroup *g, const char *name, gboolean enabled, gpointer self) {
	g_action_group_action_enabled_changed(self, name, enabled);
}
static void on_state(GActionGroup *g, const char *name, GVariant *state, gpointer self) {
	g_action_group_action_state_changed(self, name, state);
}

static void set_target(BerestaActionRouter *self, GActionGroup *target) {
	if (target == self->target)
		return;
	GActionGroup *old = self->target;
	if (old) {
		for (guint i = 0; i < G_N_ELEMENTS(self->target_handlers); i++)
			g_clear_signal_handler(&self->target_handlers[i], old);
	}
	self->target = target ? g_object_ref(target) : NULL;
	if (target) {
		self->target_handlers[0] = g_signal_connect(target, "action-added", G_CALLBACK(on_added), self);
		self->target_handlers[1] = g_signal_connect(target, "action-removed", G_CALLBACK(on_removed), self);
		self->target_handlers[2] = g_signal_connect(target, "action-enabled-changed", G_CALLBACK(on_enabled), self);
		self->target_handlers[3] = g_signal_connect(target, "action-state-changed", G_CALLBACK(on_state), self);
	}

	// tell the window's muxer what differs between the two
	g_auto(GStrv) before = old ? g_action_group_list_actions(old) : NULL;
	g_auto(GStrv) after	 = target ? g_action_group_list_actions(target) : NULL;
	for (char **n = before; n && *n; n++)
		if (!after || !g_strv_contains((const char *const *)after, *n))
			g_action_group_action_removed(G_ACTION_GROUP(self), *n);
	for (char **n = after; n && *n; n++) {
		if (!before || !g_strv_contains((const char *const *)before, *n)) {
			g_action_group_action_added(G_ACTION_GROUP(self), *n);
			continue;
		}
		gboolean was = g_action_group_get_action_enabled(old, *n), is = g_action_group_get_action_enabled(target, *n);
		if (was != is)
			g_action_group_action_enabled_changed(G_ACTION_GROUP(self), *n, is);
		g_autoptr(GVariant) s0 = g_action_group_get_action_state(old, *n);
		g_autoptr(GVariant) s1 = g_action_group_get_action_state(target, *n);
		if (s1 && (!s0 || !g_variant_equal(s0, s1)))
			g_action_group_action_state_changed(G_ACTION_GROUP(self), *n, s1);
	}
	g_clear_object(&old);
}

void beresta_action_router_update(BerestaActionRouter *self) {
	if (!self->window)
		return;
	GtkWidget *focus	= gtk_root_get_focus(GTK_ROOT(self->window));
	GActionGroup *group = focus ? beresta_actions_lookup(focus, self->prefix) : NULL;
	set_target(self, group ? group : self->fallback);
}

static void on_focus(GtkWindow *window, GParamSpec *pspec, gpointer self) { beresta_action_router_update(self); }

static void beresta_action_router_dispose(GObject *obj) {
	BerestaActionRouter *self = BERESTA_ACTION_ROUTER(obj);
	if (self->window) {
		g_clear_signal_handler(&self->focus_handler, self->window);
		g_object_remove_weak_pointer(G_OBJECT(self->window), (gpointer *)&self->window);
		self->window = NULL;
	}
	set_target(self, NULL);
	g_clear_object(&self->fallback);
	G_OBJECT_CLASS(beresta_action_router_parent_class)->dispose(obj);
}

static void beresta_action_router_finalize(GObject *obj) {
	g_free(BERESTA_ACTION_ROUTER(obj)->prefix);
	G_OBJECT_CLASS(beresta_action_router_parent_class)->finalize(obj);
}

static void beresta_action_router_class_init(BerestaActionRouterClass *klass) {
	G_OBJECT_CLASS(klass)->dispose	= beresta_action_router_dispose;
	G_OBJECT_CLASS(klass)->finalize = beresta_action_router_finalize;
}

static void beresta_action_router_init(BerestaActionRouter *self) {}

BerestaActionRouter *beresta_action_router_new(GtkWindow *window, const char *prefix, GActionGroup *fallback) {
	BerestaActionRouter *self = g_object_new(BERESTA_TYPE_ACTION_ROUTER, NULL);
	self->window			  = window;
	g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&self->window);
	self->prefix		= g_strdup(prefix);
	self->fallback		= fallback ? g_object_ref(fallback) : NULL;
	self->focus_handler = g_signal_connect(window, "notify::focus-widget", G_CALLBACK(on_focus), self);
	gtk_widget_insert_action_group(GTK_WIDGET(window), prefix, G_ACTION_GROUP(self));
	beresta_action_router_update(self);
	return self;
}


/* ==== GActionGroup: everything goes to the target ==== */

static char **list_actions(GActionGroup *group) {
	BerestaActionRouter *self = BERESTA_ACTION_ROUTER(group);
	return self->target ? g_action_group_list_actions(self->target) : g_new0(char *, 1);
}

static gboolean query_action(GActionGroup *group, const char *name, gboolean *enabled, const GVariantType **param_type,
		const GVariantType **state_type, GVariant **state_hint, GVariant **state) {
	BerestaActionRouter *self = BERESTA_ACTION_ROUTER(group);
	if (!self->target)
		return FALSE;
	return g_action_group_query_action(self->target, name, enabled, param_type, state_type, state_hint, state);
}

static void activate_action(GActionGroup *group, const char *name, GVariant *param) {
	BerestaActionRouter *self = BERESTA_ACTION_ROUTER(group);
	if (self->target)
		g_action_group_activate_action(self->target, name, param);
	else if (param)
		g_variant_unref(g_variant_ref_sink(param));
}

static void change_action_state(GActionGroup *group, const char *name, GVariant *value) {
	BerestaActionRouter *self = BERESTA_ACTION_ROUTER(group);
	if (self->target)
		g_action_group_change_action_state(self->target, name, value);
	else
		g_variant_unref(g_variant_ref_sink(value));
}

static void group_iface_init(GActionGroupInterface *iface) {
	iface->list_actions		   = list_actions;
	iface->query_action		   = query_action;
	iface->activate_action	   = activate_action;
	iface->change_action_state = change_action_state;
}
