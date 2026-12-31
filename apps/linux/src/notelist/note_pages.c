#include "notelist/note_pages.h"

#include <string.h>

struct _BerestaNotePages {
	GObject parent_instance;
	BerestaLibrary *library;
	BerestaSource *source;
	enum brs_note_order_t order;
	char *search;	  // NULL: the source's notes
	GPtrArray *items; // BerestaNote, NULL where not read yet: the items [0, read) are read
	guint read;
	// reload() is telling its splices: the model is half old, half new, so nothing is read
	gboolean splicing;
	// what an item not known yet reads as meanwhile (never shown: the last splice replaces it)
	BerestaNote *placeholder;
};

enum { SIGNAL_CHANGED_IN_PLACE, SIGNAL_READ_FAILED, N_SIGNALS };
static guint signals[N_SIGNALS];

static void list_iface_init(GListModelInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(BerestaNotePages, beresta_note_pages, G_TYPE_OBJECT,
		G_IMPLEMENT_INTERFACE(G_TYPE_LIST_MODEL, list_iface_init))


/* ==== reading ==== */

static void unref_note(gpointer note) {
	if (note)
		g_object_unref(note);
}

// a row with nothing in it (each its own object: the view tells its rows apart by their items)
static BerestaNote *empty_note(void) { return beresta_note_new(&(struct brs_note_t){.id = "", .folder = "", .title = "", .snippet = ""}); }

static struct brs_note_query_t query(BerestaNotePages *self) { return beresta_source_query(self->source, self->order); }

// reads the pages from the first one not read through the one of position
static void read_through(BerestaNotePages *self, guint position) {
	guint end = MIN(self->items->len, (position / BERESTA_NOTE_PAGE + 1) * BERESTA_NOTE_PAGE);
	if (self->search || position < self->read || end <= self->read)
		return;
	struct brs_note_query_t q = query(self);
	beresta_library_take_read_error(self->library);
	g_autoptr(GPtrArray) notes = beresta_library_notes(self->library, &q, end - self->read, self->read);
	// not read: the rows stay empty until the list is read again (reload() replaces them)
	if (beresta_library_take_read_error(self->library))
		g_signal_emit(self, signals[SIGNAL_READ_FAILED], 0);
	// fewer than counted: the library changed this turn, a reload comes before the frame
	for (guint i = 0; self->read + i < end; i++)
		self->items->pdata[self->read + i] = i < notes->len ? g_object_ref(notes->pdata[i]) : empty_note();
	self->read = end;
}

BerestaNote *beresta_note_pages_peek(BerestaNotePages *self, guint position) {
	if (position >= self->items->len)
		return NULL;
	if (!self->items->pdata[position]) {
		if (self->splicing || !self->library)
			return self->placeholder;
		read_through(self, position);
	}
	return self->items->pdata[position];
}

gint beresta_note_pages_find(BerestaNotePages *self, const char *id, gint hint) {
	if (!id || !*id)
		return -1;
	if (hint >= 0) {
		guint start = (guint)hint / BERESTA_NOTE_PAGE * BERESTA_NOTE_PAGE, end = MIN(self->read, start + BERESTA_NOTE_PAGE);
		for (guint i = start; i < end; i++)
			if (strcmp(((BerestaNote *)self->items->pdata[i])->id, id) == 0)
				return (gint)i;
	}
	for (guint i = 0; i < self->read; i++)
		if (strcmp(((BerestaNote *)self->items->pdata[i])->id, id) == 0)
			return (gint)i;
	return -1;
}

gboolean beresta_note_pages_includes(BerestaNotePages *self, const BerestaNote *note) {
	if (self->search)
		return FALSE; // all the results are read
	switch (self->source->kind) {
	case BERESTA_SOURCE_TRASH:
		return note->trashed;
	case BERESTA_SOURCE_FOLDER:
		return !note->trashed && g_strcmp0(note->folder, self->source->value) == 0;
	case BERESTA_SOURCE_TAG: {
		g_autofree char *want = g_utf8_casefold(self->source->value ? self->source->value : "", -1);
		for (char **tag = note->tags; !note->trashed && tag && *tag; tag++) {
			g_autofree char *have = g_utf8_casefold(*tag, -1);
			if (strcmp(have, want) == 0)
				return TRUE;
		}
		return FALSE;
	}
	case BERESTA_SOURCE_ALL:
		break;
	}
	return !note->trashed;
}

gint beresta_note_pages_locate(BerestaNotePages *self, const BerestaNote *note, gint hint) {
	gint found = beresta_note_pages_find(self, note->id, hint);
	if (found >= 0 || !beresta_note_pages_includes(self, note))
		return found;
	for (guint i = self->read; i < self->items->len; i++) {
		BerestaNote *n = beresta_note_pages_peek(self, i);
		if (n && strcmp(n->id, note->id) == 0)
			return (gint)i;
	}
	return -1;
}

guint beresta_note_pages_get_n_read(BerestaNotePages *self) { return self->read; }

gboolean beresta_note_pages_same_row(const BerestaNote *a, const BerestaNote *b) {
	return strcmp(a->id, b->id) == 0 && strcmp(a->title, b->title) == 0 && strcmp(a->snippet, b->snippet) == 0 &&
		   strcmp(a->folder, b->folder) == 0 && a->created == b->created && a->updated == b->updated && a->pinned == b->pinned &&
		   a->trashed == b->trashed && a->trashed_at == b->trashed_at && a->tasks_total == b->tasks_total &&
		   a->tasks_done == b->tasks_done && g_strcmp0(a->first_image, b->first_image) == 0;
}


/* ==== changes ==== */

// everything anew: told as all gone, then all there, so the view does not look for its rows
// among the new items (that would read every page)
static void reset(BerestaNotePages *self) {
	guint old = self->items->len;
	beresta_library_take_read_error(self->library);
	g_ptr_array_set_size(self->items, 0);
	self->read = 0;
	if (old)
		g_list_model_items_changed(G_LIST_MODEL(self), 0, old, 0);
	if (self->search) {
		g_autoptr(GPtrArray) found = beresta_library_search(self->library, self->search, BERESTA_SEARCH_LIMIT);
		for (guint i = 0; i < found->len; i++)
			g_ptr_array_add(self->items, g_object_ref(found->pdata[i]));
		self->read = found->len;
	} else {
		struct brs_note_query_t q = query(self);
		g_ptr_array_set_size(self->items, (gint)beresta_library_note_count(self->library, &q));
	}
	if (self->items->len)
		g_list_model_items_changed(G_LIST_MODEL(self), 0, 0, self->items->len);
	// not read: empty for now, read again by who shows it
	if (beresta_library_take_read_error(self->library))
		g_signal_emit(self, signals[SIGNAL_READ_FAILED], 0);
}

typedef struct {
	guint at; // in the old list
	guint removed;
	GPtrArray *added; // BerestaNote, or NULL for a row not read
} Splice;

static void splice_open(GArray *splices, gboolean *open, guint at) {
	if (*open)
		return;
	Splice s = {.at = at, .added = g_ptr_array_new_with_free_func(unref_note)};
	g_array_append_val(splices, s);
	*open = TRUE;
}

static Splice *splice_last(GArray *splices) { return &g_array_index(splices, Splice, splices->len - 1); }

static guint position_of(GHashTable *at, const char *id) { return GPOINTER_TO_UINT(g_hash_table_lookup(at, id)); }

void beresta_note_pages_reload(BerestaNotePages *self) {
	const guint n_old = self->items->len, known_old = self->read;
	g_autoptr(GPtrArray) fresh = NULL;
	guint n_new;
	beresta_library_take_read_error(self->library);
	if (self->search) {
		fresh = beresta_library_search(self->library, self->search, BERESTA_SEARCH_LIMIT);
		n_new = fresh->len;
	} else {
		// as many pages as were read before: what the view may have shown
		struct brs_note_query_t q = query(self);
		n_new					  = beresta_library_note_count(self->library, &q);
		guint pages				  = MAX(1, (known_old + BERESTA_NOTE_PAGE - 1) / BERESTA_NOTE_PAGE);
		guint want				  = MIN(n_new, pages * BERESTA_NOTE_PAGE);
		fresh = want ? beresta_library_notes(self->library, &q, want, 0) : g_ptr_array_new_with_free_func(g_object_unref);
		if (fresh->len < want)
			n_new = fresh->len;
	}
	// not read (the database held by another program, a disk error): what came is not the list.
	// The rows stay as they are, and who shows them reads again
	if (beresta_library_take_read_error(self->library)) {
		g_signal_emit(self, signals[SIGNAL_READ_FAILED], 0);
		return;
	}
	const guint known_new = fresh->len;

	// positions (+ 1) by id in both lists
	g_autoptr(GHashTable) old_at = g_hash_table_new(g_str_hash, g_str_equal);
	g_autoptr(GHashTable) new_at = g_hash_table_new(g_str_hash, g_str_equal);
	for (guint i = 0; i < known_old; i++) {
		BerestaNote *o = self->items->pdata[i];
		if (*o->id)
			g_hash_table_insert(old_at, o->id, GUINT_TO_POINTER(i + 1));
	}
	for (guint j = 0; j < known_new; j++)
		g_hash_table_insert(new_at, ((BerestaNote *)fresh->pdata[j])->id, GUINT_TO_POINTER(j + 1));

	// walk both: a note where both lists stand keeps its object, the rest is spliced
	g_autoptr(GArray) splices	= g_array_new(FALSE, FALSE, sizeof(Splice));
	g_autoptr(GPtrArray) stayed = g_ptr_array_new_with_free_func(g_object_unref); // old, fresh, old, fresh...
	gboolean open			  = FALSE;
	guint i = 0, j = 0;
	while (i < known_old || j < known_new) {
		BerestaNote *o = i < known_old ? self->items->pdata[i] : NULL;
		BerestaNote *f = j < known_new ? fresh->pdata[j] : NULL;
		if (o && f && strcmp(o->id, f->id) == 0) {
			// its object takes the new values below (the ids are the keys of old_at meanwhile).
			// Not a splice: the view would make the row anew and restyle every row after it, at
			// every key typed in the note
			g_ptr_array_add(stayed, g_object_ref(o));
			g_ptr_array_add(stayed, g_object_ref(f));
			open = FALSE;
			i++, j++;
			continue;
		}
		guint o_new = o ? position_of(new_at, o->id) : 0;
		if (o && (!o_new || o_new - 1 < j)) {
			// gone, or already added further up
			splice_open(splices, &open, i);
			splice_last(splices)->removed++;
			i++;
			continue;
		}
		guint f_old = f ? position_of(old_at, f->id) : 0;
		if (f && (!f_old || f_old - 1 < i)) {
			// new here, or already removed further up
			splice_open(splices, &open, i);
			g_ptr_array_add(splice_last(splices)->added, g_object_ref(f));
			j++;
			continue;
		}
		// both come later in the other list: one of them moved, the one that moved further (a note
		// pinned or edited jumps up; the rows in between keep theirs)
		splice_open(splices, &open, i);
		if (f_old - 1 - i > o_new - 1 - j) {
			g_ptr_array_add(splice_last(splices)->added, g_object_ref(f));
			j++;
		} else {
			splice_last(splices)->removed++;
			i++;
		}
	}
	// the rows never read are replaced as one, a splice of their own: no row the view tracks (focus,
	// selection, scroll) is among them, so it does not look at every row added
	if (n_old > known_old || n_new > known_new) {
		open = FALSE;
		splice_open(splices, &open, known_old);
		splice_last(splices)->removed += n_old - known_old;
		for (guint k = known_new; k < n_new; k++)
			g_ptr_array_add(splice_last(splices)->added, NULL);
	}

	g_autoptr(GPtrArray) changed = g_ptr_array_new();
	for (guint k = 0; k + 1 < stayed->len; k += 2) {
		BerestaNote *o = stayed->pdata[k], *f = stayed->pdata[k + 1];
		if (!beresta_note_pages_same_row(o, f))
			g_ptr_array_add(changed, o);
		beresta_note_assign(o, f);
	}

	// told in order, the model changing with each, so the view reads what it was told; until the
	// last one the rows not read are old ones, which the last splice replaces
	self->splicing = TRUE;
	gint shift	   = 0;
	for (guint k = 0; k < splices->len; k++) {
		Splice *s = &g_array_index(splices, Splice, k);
		guint pos = (guint)((gint)s->at + shift);
		g_ptr_array_remove_range(self->items, pos, s->removed);
		for (guint a = 0; a < s->added->len; a++) {
			BerestaNote *note = s->added->pdata[a];
			g_ptr_array_insert(self->items, (gint)(pos + a), note ? g_object_ref(note) : NULL);
		}
		shift += (gint)s->added->len - (gint)s->removed;
		if (k == splices->len - 1) {
			self->splicing = FALSE;
			self->read	   = known_new;
		}
		g_list_model_items_changed(G_LIST_MODEL(self), pos, s->removed, s->added->len);
		g_ptr_array_unref(s->added);
	}
	self->splicing = FALSE;
	self->read	   = known_new;
	for (guint k = 0; k < changed->len; k++)
		g_signal_emit(self, signals[SIGNAL_CHANGED_IN_PLACE], 0, changed->pdata[k]);
}

void beresta_note_pages_set_source(BerestaNotePages *self, const BerestaSource *src, enum brs_note_order_t order) {
	BerestaSource *copy = beresta_source_copy(src);
	beresta_source_free(self->source);
	self->source = copy;
	self->order	 = order;
	g_clear_pointer(&self->search, g_free);
	reset(self);
}

void beresta_note_pages_set_order(BerestaNotePages *self, enum brs_note_order_t order) {
	if (order == self->order)
		return;
	self->order = order;
	// a search keeps its order (the best first)
	if (!self->search)
		reset(self);
}

void beresta_note_pages_set_search(BerestaNotePages *self, const char *query) {
	const char *q = query && *query ? query : NULL;
	if (g_strcmp0(q, self->search) == 0)
		return;
	g_free(self->search);
	self->search = g_strdup(q);
	beresta_note_pages_reload(self);
}

const BerestaSource *beresta_note_pages_get_source(BerestaNotePages *self) { return self->source; }

enum brs_note_order_t beresta_note_pages_get_order(BerestaNotePages *self) { return self->order; }

const char *beresta_note_pages_get_search(BerestaNotePages *self) { return self->search; }


/* ==== the object ==== */

static GType get_item_type(GListModel *model) { return BERESTA_TYPE_NOTE; }

static guint get_n_items(GListModel *model) { return BERESTA_NOTE_PAGES(model)->items->len; }

static gpointer get_item(GListModel *model, guint position) {
	BerestaNotePages *self = BERESTA_NOTE_PAGES(model);
	// an old row not read, asked for in the middle of a reload: one of its own (the view tells
	// its rows apart by their items), replaced by the last splice
	if (self->splicing && position < self->items->len && !self->items->pdata[position])
		return empty_note();
	BerestaNote *note = beresta_note_pages_peek(self, position);
	return note ? g_object_ref(note) : NULL;
}

static void list_iface_init(GListModelInterface *iface) {
	iface->get_item_type = get_item_type;
	iface->get_n_items	 = get_n_items;
	iface->get_item		 = get_item;
}

static void beresta_note_pages_dispose(GObject *obj) {
	BerestaNotePages *self = BERESTA_NOTE_PAGES(obj);
	g_clear_object(&self->library);
	G_OBJECT_CLASS(beresta_note_pages_parent_class)->dispose(obj);
}

static void beresta_note_pages_finalize(GObject *obj) {
	BerestaNotePages *self = BERESTA_NOTE_PAGES(obj);
	g_ptr_array_unref(self->items);
	g_object_unref(self->placeholder);
	beresta_source_free(self->source);
	g_free(self->search);
	G_OBJECT_CLASS(beresta_note_pages_parent_class)->finalize(obj);
}

static void beresta_note_pages_class_init(BerestaNotePagesClass *klass) {
	G_OBJECT_CLASS(klass)->dispose	= beresta_note_pages_dispose;
	G_OBJECT_CLASS(klass)->finalize = beresta_note_pages_finalize;
	signals[SIGNAL_READ_FAILED] =
			g_signal_new("read-failed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_CHANGED_IN_PLACE] = g_signal_new("changed-in-place", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
			G_TYPE_NONE, 1, BERESTA_TYPE_NOTE);
}

static void beresta_note_pages_init(BerestaNotePages *self) {
	self->items		  = g_ptr_array_new_with_free_func(unref_note);
	self->source	  = beresta_source_new(BERESTA_SOURCE_ALL, NULL);
	self->placeholder = empty_note();
}

BerestaNotePages *beresta_note_pages_new(BerestaLibrary *library) {
	BerestaNotePages *self = g_object_new(BERESTA_TYPE_NOTE_PAGES, NULL);
	self->library		   = g_object_ref(library);
	return self;
}
