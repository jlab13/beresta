#include "core/model.h"

#include <string.h>


/* ==== a note ==== */

G_DEFINE_FINAL_TYPE(BerestaNote, beresta_note, G_TYPE_OBJECT)

static void beresta_note_finalize(GObject *obj) {
	BerestaNote *self = BERESTA_NOTE(obj);
	g_free(self->id);
	g_free(self->folder);
	g_free(self->title);
	g_free(self->snippet);
	g_strfreev(self->tags);
	g_free(self->first_image);
	G_OBJECT_CLASS(beresta_note_parent_class)->finalize(obj);
}

static void beresta_note_class_init(BerestaNoteClass *klass) { G_OBJECT_CLASS(klass)->finalize = beresta_note_finalize; }

static void beresta_note_init(BerestaNote *self) {}

BerestaNote *beresta_note_new(const struct brs_note_t *n) {
	BerestaNote *self = g_object_new(BERESTA_TYPE_NOTE, NULL);
	self->id		  = g_strdup(n->id);
	self->folder	  = g_strdup(n->folder ? n->folder : "");
	self->title		  = g_strdup(n->title ? n->title : "");
	self->snippet	  = g_strdup(n->snippet ? n->snippet : "");
	self->created	  = n->created;
	self->updated	  = n->updated;
	self->changed	  = n->changed;
	self->trashed_at  = n->trashed_at;
	self->pinned	  = n->pinned;
	self->trashed	  = n->trashed;
	self->tasks_total = n->tasks_total;
	self->tasks_done  = n->tasks_done;
	self->attachments = n->attachments;
	self->tags		  = g_new0(char *, n->n_tags + 1);
	for (uint32_t i = 0; i < n->n_tags; i++)
		self->tags[i] = g_strdup(n->tags[i]);
	self->first_image = g_strdup(n->first_image);
	return self;
}

void beresta_note_assign(BerestaNote *self, const BerestaNote *from) {
	if (self == from)
		return;
	g_set_str(&self->folder, from->folder);
	g_set_str(&self->title, from->title);
	g_set_str(&self->snippet, from->snippet);
	self->created	  = from->created;
	self->updated	  = from->updated;
	self->changed	  = from->changed;
	self->trashed_at  = from->trashed_at;
	self->pinned	  = from->pinned;
	self->trashed	  = from->trashed;
	self->tasks_total = from->tasks_total;
	self->tasks_done  = from->tasks_done;
	self->attachments = from->attachments;
	char **tags		  = g_strdupv(from->tags);
	g_strfreev(self->tags);
	self->tags = tags;
	g_set_str(&self->first_image, from->first_image);
}


/* ==== a folder ==== */

G_DEFINE_FINAL_TYPE(BerestaFolder, beresta_folder, G_TYPE_OBJECT)

static void beresta_folder_finalize(GObject *obj) {
	BerestaFolder *self = BERESTA_FOLDER(obj);
	g_free(self->id);
	g_free(self->name);
	G_OBJECT_CLASS(beresta_folder_parent_class)->finalize(obj);
}

static void beresta_folder_class_init(BerestaFolderClass *klass) { G_OBJECT_CLASS(klass)->finalize = beresta_folder_finalize; }

static void beresta_folder_init(BerestaFolder *self) {}

BerestaFolder *beresta_folder_new(const struct brs_folder_t *f) {
	BerestaFolder *self = g_object_new(BERESTA_TYPE_FOLDER, NULL);
	self->id			= g_strdup(f->id);
	self->name			= g_strdup(f->name ? f->name : "");
	self->notes			= f->notes;
	return self;
}

gboolean beresta_folder_is_default(BerestaFolder *self) { return !*self->id; }


/* ==== a tag ==== */

G_DEFINE_FINAL_TYPE(BerestaTag, beresta_tag, G_TYPE_OBJECT)

static void beresta_tag_finalize(GObject *obj) {
	g_free(BERESTA_TAG(obj)->name);
	G_OBJECT_CLASS(beresta_tag_parent_class)->finalize(obj);
}

static void beresta_tag_class_init(BerestaTagClass *klass) { G_OBJECT_CLASS(klass)->finalize = beresta_tag_finalize; }

static void beresta_tag_init(BerestaTag *self) {}

BerestaTag *beresta_tag_new(const struct brs_tag_t *t) {
	BerestaTag *self = g_object_new(BERESTA_TYPE_TAG, NULL);
	self->name		 = g_strdup(t->name);
	self->notes		 = t->notes;
	return self;
}


/* ==== an attachment ==== */

G_DEFINE_BOXED_TYPE(BerestaAttachment, beresta_attachment, beresta_attachment_copy, beresta_attachment_free)

BerestaAttachment *beresta_attachment_new(const struct brs_attachment_t *a) {
	BerestaAttachment *self = g_new0(BerestaAttachment, 1);
	self->id				= g_strdup(a->id);
	self->name				= g_strdup(a->name ? a->name : "");
	self->mime				= g_strdup(a->mime ? a->mime : "application/octet-stream");
	self->size				= a->size;
	self->width				= a->width;
	self->height			= a->height;
	self->thumb				= g_strdup(a->thumb);
	self->path				= g_strdup(a->path);
	self->local				= a->local;
	self->cached			= a->cached;
	return self;
}

BerestaAttachment *beresta_attachment_copy(const BerestaAttachment *a) {
	BerestaAttachment *self = g_memdup2(a, sizeof *a);
	self->id				= g_strdup(a->id);
	self->name				= g_strdup(a->name);
	self->mime				= g_strdup(a->mime);
	self->thumb				= g_strdup(a->thumb);
	self->path				= g_strdup(a->path);
	return self;
}

void beresta_attachment_free(BerestaAttachment *a) {
	if (!a)
		return;
	g_free(a->id);
	g_free(a->name);
	g_free(a->mime);
	g_free(a->thumb);
	g_free(a->path);
	g_free(a);
}


/* ==== what the sidebar selects ==== */

G_DEFINE_BOXED_TYPE(BerestaSource, beresta_source, beresta_source_copy, beresta_source_free)

GType beresta_note_ids_get_type(void) {
	static gsize type;
	if (g_once_init_enter(&type))
		g_once_init_leave(&type, g_boxed_type_register_static(g_intern_static_string("BerestaNoteIds"), (GBoxedCopyFunc)g_strdupv,
										 (GBoxedFreeFunc)g_strfreev));
	return type;
}

BerestaSource *beresta_source_new(BerestaSourceKind kind, const char *value) {
	BerestaSource *src = g_new0(BerestaSource, 1);
	src->kind		   = kind;
	if (kind == BERESTA_SOURCE_FOLDER || kind == BERESTA_SOURCE_TAG)
		src->value = g_strdup(value ? value : "");
	return src;
}

BerestaSource *beresta_source_copy(const BerestaSource *src) { return beresta_source_new(src->kind, src->value); }

void beresta_source_free(BerestaSource *src) {
	if (!src)
		return;
	g_free(src->value);
	g_free(src);
}

gboolean beresta_source_equal(const BerestaSource *a, const BerestaSource *b) {
	if (!a || !b)
		return a == b;
	if (a->kind != b->kind)
		return FALSE;
	switch (a->kind) {
	case BERESTA_SOURCE_FOLDER:
		return g_strcmp0(a->value, b->value) == 0;
	case BERESTA_SOURCE_TAG: {
		g_autofree char *x = g_utf8_casefold(a->value, -1);
		g_autofree char *y = g_utf8_casefold(b->value, -1);
		return strcmp(x, y) == 0;
	}
	default:
		return TRUE;
	}
}

struct brs_note_query_t beresta_source_query(const BerestaSource *src, enum brs_note_order_t order) {
	struct brs_note_query_t q = {.order = order};
	switch (src->kind) {
	case BERESTA_SOURCE_FOLDER:
		q.folder = src->value;
		break;
	case BERESTA_SOURCE_TAG:
		q.tag = src->value;
		break;
	case BERESTA_SOURCE_TRASH:
		q.trash = true;
		break;
	case BERESTA_SOURCE_ALL:
		break;
	}
	return q;
}

const char *beresta_source_folder_for_new_note(const BerestaSource *src) { return src->kind == BERESTA_SOURCE_FOLDER ? src->value : ""; }

char *beresta_source_to_string(const BerestaSource *src) {
	switch (src->kind) {
	case BERESTA_SOURCE_FOLDER:
		return g_strconcat("folder:", src->value, NULL);
	case BERESTA_SOURCE_TAG:
		return g_strconcat("tag:", src->value, NULL);
	case BERESTA_SOURCE_TRASH:
		return g_strdup("trash");
	default:
		return g_strdup("all");
	}
}

BerestaSource *beresta_source_parse(const char *text) {
	if (text && g_str_has_prefix(text, "folder:"))
		return beresta_source_new(BERESTA_SOURCE_FOLDER, text + 7);
	if (text && g_str_has_prefix(text, "tag:") && text[4])
		return beresta_source_new(BERESTA_SOURCE_TAG, text + 4);
	if (g_strcmp0(text, "trash") == 0)
		return beresta_source_new(BERESTA_SOURCE_TRASH, NULL);
	return beresta_source_new(BERESTA_SOURCE_ALL, NULL);
}
