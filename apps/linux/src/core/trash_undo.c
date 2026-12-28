#include "core/trash_undo.h"

typedef struct {
	guint number;
	char **notes;
} Step;

struct _BerestaTrashUndo {
	GObject parent_instance;
	BerestaLibrary *library;
	GPtrArray *undo, *redo; // Step, the latest last
	guint last_number;
	GSimpleActionGroup *actions;
	// what "changed" told last
	guint told_step;
	gboolean told_redo;
};

G_DEFINE_FINAL_TYPE(BerestaTrashUndo, beresta_trash_undo, G_TYPE_OBJECT)

enum { SIGNAL_CHANGED, SIGNAL_TRASHED, SIGNAL_RESTORED, SIGNAL_FAILED, N_SIGNALS };
static guint signals[N_SIGNALS];

static void step_free(gpointer data) {
	Step *step = data;
	g_strfreev(step->notes);
	g_free(step);
}

// takes notes
static void push(BerestaTrashUndo *self, GPtrArray *steps, char **notes) {
	Step *step	 = g_new0(Step, 1);
	step->number = ++self->last_number;
	step->notes	 = notes;
	g_ptr_array_add(steps, step);
}


/* ==== the notes ==== */

static char **notes_trashed(BerestaTrashUndo *self, const char *const *ids, gboolean trashed) {
	g_autoptr(GStrvBuilder) out = g_strv_builder_new();
	for (const char *const *id = ids; id && *id; id++) {
		g_autoptr(BerestaNote) note = beresta_library_note(self->library, *id);
		if (note && note->trashed == trashed)
			g_strv_builder_add(out, *id);
	}
	return g_strv_builder_end(out);
}

// moves the notes in or out of the trash; the ones moved, the first error kept
static char **move(BerestaTrashUndo *self, const char *const *ids, gboolean trash, GError **error) {
	g_auto(GStrv) notes			= notes_trashed(self, ids, !trash);
	g_autoptr(GStrvBuilder) out = g_strv_builder_new();
	g_autoptr(GError) first		= NULL;
	for (char **id = notes; *id; id++) {
		GError **e = first ? NULL : &first;
		if (trash ? beresta_library_trash_note(self->library, *id, e) : beresta_library_restore_note(self->library, *id, e))
			g_strv_builder_add(out, *id);
	}
	if (first)
		g_propagate_error(error, g_steal_pointer(&first));
	return g_strv_builder_end(out);
}

// the latest step that still has something to do; the stale ones above it are dropped
static Step *top(BerestaTrashUndo *self, GPtrArray *steps, gboolean trashed, guint *n_notes) {
	while (steps->len) {
		Step *step			= steps->pdata[steps->len - 1];
		g_auto(GStrv) notes = notes_trashed(self, (const char *const *)step->notes, trashed);
		if (*notes) {
			if (n_notes)
				*n_notes = g_strv_length(notes);
			return step;
		}
		g_ptr_array_remove_index(steps, steps->len - 1);
	}
	if (n_notes)
		*n_notes = 0;
	return NULL;
}


/* ==== the state ==== */

guint beresta_trash_undo_get_step(BerestaTrashUndo *self, guint *n_notes) {
	Step *step = top(self, self->undo, TRUE, n_notes);
	return step ? step->number : 0;
}

gboolean beresta_trash_undo_can_undo(BerestaTrashUndo *self) { return beresta_trash_undo_get_step(self, NULL) != 0; }

gboolean beresta_trash_undo_can_redo(BerestaTrashUndo *self) { return top(self, self->redo, FALSE, NULL) != NULL; }

static void enable(BerestaTrashUndo *self, const char *name, gboolean on) {
	g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(self->actions), name)), on);
}

static void update(BerestaTrashUndo *self) {
	const guint step	= beresta_trash_undo_get_step(self, NULL);
	const gboolean redo = beresta_trash_undo_can_redo(self);
	if (step == self->told_step && redo == self->told_redo)
		return;
	self->told_step = step;
	self->told_redo = redo;
	enable(self, "undo", step != 0);
	enable(self, "redo", redo);
	g_signal_emit(self, signals[SIGNAL_CHANGED], 0);
}

// a note recovered or purged elsewhere may leave a step with nothing to do
static void on_library_changed(BerestaLibrary *library, const BerestaChanges *changes, BerestaTrashUndo *self) {
	if ((self->undo->len || self->redo->len) && (g_hash_table_size(changes->notes) || g_hash_table_size(changes->gone)))
		update(self);
}


/* ==== deleting, undo, redo ==== */

gboolean beresta_trash_undo_trash(BerestaTrashUndo *self, const char *const *ids, GError **error) {
	g_autoptr(GError) first = NULL;
	char **trashed			= move(self, ids, TRUE, &first);
	if (*trashed) {
		push(self, self->undo, trashed);
		g_ptr_array_set_size(self->redo, 0);
		update(self);
		g_signal_emit(self, signals[SIGNAL_TRASHED], 0);
	} else
		g_strfreev(trashed);
	if (!first)
		return TRUE;
	g_propagate_error(error, g_steal_pointer(&first));
	return FALSE;
}

static void take_step(BerestaTrashUndo *self, gboolean redo) {
	GPtrArray *from = redo ? self->redo : self->undo;
	if (!top(self, from, !redo, NULL))
		return;
	// the handlers of the signals may let go of the window
	g_autoptr(BerestaTrashUndo) keep = g_object_ref(self);
	Step *step						 = g_ptr_array_steal_index(from, from->len - 1);
	g_autoptr(GError) error			 = NULL;
	g_auto(GStrv) moved				 = move(self, (const char *const *)step->notes, redo, &error);
	step_free(step);
	if (*moved)
		push(self, redo ? self->undo : self->redo, g_strdupv(moved));
	update(self);
	if (*moved && redo)
		g_signal_emit(self, signals[SIGNAL_TRASHED], 0);
	else if (*moved)
		g_signal_emit(self, signals[SIGNAL_RESTORED], 0, moved);
	if (error)
		g_signal_emit(self, signals[SIGNAL_FAILED], 0, error);
}

void beresta_trash_undo_undo(BerestaTrashUndo *self) { take_step(self, FALSE); }

void beresta_trash_undo_redo(BerestaTrashUndo *self) { take_step(self, TRUE); }


/* ==== the object ==== */

static void act_undo(GSimpleAction *a, GVariant *p, gpointer self) { take_step(self, FALSE); }

static void act_redo(GSimpleAction *a, GVariant *p, gpointer self) { take_step(self, TRUE); }

static const GActionEntry entries[] = {
		{.name = "undo", .activate = act_undo},
		{.name = "redo", .activate = act_redo},
};

GActionGroup *beresta_trash_undo_get_actions(BerestaTrashUndo *self) { return G_ACTION_GROUP(self->actions); }

static void beresta_trash_undo_dispose(GObject *obj) {
	BerestaTrashUndo *self = BERESTA_TRASH_UNDO(obj);
	if (self->library)
		g_signal_handlers_disconnect_by_data(self->library, self);
	// a router may hold the group a little longer
	for (guint i = 0; i < G_N_ELEMENTS(entries); i++)
		g_action_map_remove_action(G_ACTION_MAP(self->actions), entries[i].name);
	g_clear_object(&self->library);
	G_OBJECT_CLASS(beresta_trash_undo_parent_class)->dispose(obj);
}

static void beresta_trash_undo_finalize(GObject *obj) {
	BerestaTrashUndo *self = BERESTA_TRASH_UNDO(obj);
	g_ptr_array_unref(self->undo);
	g_ptr_array_unref(self->redo);
	g_object_unref(self->actions);
	G_OBJECT_CLASS(beresta_trash_undo_parent_class)->finalize(obj);
}

static void beresta_trash_undo_class_init(BerestaTrashUndoClass *klass) {
	const GType type				= G_TYPE_FROM_CLASS(klass);
	G_OBJECT_CLASS(klass)->dispose	= beresta_trash_undo_dispose;
	G_OBJECT_CLASS(klass)->finalize = beresta_trash_undo_finalize;
	signals[SIGNAL_CHANGED]			= g_signal_new("changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_TRASHED]			= g_signal_new("trashed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_RESTORED]		= g_signal_new("restored", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRV);
	signals[SIGNAL_FAILED]			= g_signal_new("failed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_ERROR);
}

static void beresta_trash_undo_init(BerestaTrashUndo *self) {
	self->undo	  = g_ptr_array_new_with_free_func(step_free);
	self->redo	  = g_ptr_array_new_with_free_func(step_free);
	self->actions = g_simple_action_group_new();
	g_action_map_add_action_entries(G_ACTION_MAP(self->actions), entries, G_N_ELEMENTS(entries), self);
	enable(self, "undo", FALSE);
	enable(self, "redo", FALSE);
}

BerestaTrashUndo *beresta_trash_undo_new(BerestaLibrary *library) {
	BerestaTrashUndo *self = g_object_new(BERESTA_TYPE_TRASH_UNDO, NULL);
	self->library		   = g_object_ref(library);
	g_signal_connect(library, "changed", G_CALLBACK(on_library_changed), self);
	return self;
}
