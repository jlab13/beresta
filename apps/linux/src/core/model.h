#ifndef BERESTA_CORE_MODEL_H
#define BERESTA_CORE_MODEL_H

/* =========================================================
 * value objects copied out of the core's callbacks (its strings live during the callback only)
 *
 * Notes, folders and tags are GObjects, so they go into a GListStore for a GtkListView; their
 * fields are public and read-only. The source the sidebar selects and an attachment are boxed
 * structs.
 * ========================================================= */

#include <glib-object.h>

#include <beresta/beresta.h>

G_BEGIN_DECLS


/* ==== a note ==== */

#define BERESTA_TYPE_NOTE (beresta_note_get_type())
G_DECLARE_FINAL_TYPE(BerestaNote, beresta_note, BERESTA, NOTE, GObject)

struct _BerestaNote {
	GObject parent_instance;
	char *id;
	char *folder;  // "" the default folder
	char *title;   // may be "": the UI shows "New Note"
	char *snippet; // search results: the matches between U+0002 and U+0003
	gint64 created;
	gint64 updated; // the last edit of the text: the date a list shows
	gint64 changed;
	gint64 trashed_at; // 0 unless trashed
	gboolean pinned;
	gboolean trashed;
	guint tasks_total;
	guint tasks_done;
	guint attachments;
	char **tags;	   // without '#', NULL-terminated (never NULL)
	char *first_image; // the attachment id of the list's thumbnail, NULL if none
};

BerestaNote *beresta_note_new(const struct brs_note_t *note);
// the note as another reading of it has it (the same id): a list keeps the object, and so its row
void beresta_note_assign(BerestaNote *self, const BerestaNote *from);


/* ==== a folder ==== */

#define BERESTA_TYPE_FOLDER (beresta_folder_get_type())
G_DECLARE_FINAL_TYPE(BerestaFolder, beresta_folder, BERESTA, FOLDER, GObject)

struct _BerestaFolder {
	GObject parent_instance;
	char *id; // "" the default folder ("Notes")
	char *name;
	guint notes;
};

BerestaFolder *beresta_folder_new(const struct brs_folder_t *folder);
gboolean beresta_folder_is_default(BerestaFolder *self);


/* ==== a tag ==== */

#define BERESTA_TYPE_TAG (beresta_tag_get_type())
G_DECLARE_FINAL_TYPE(BerestaTag, beresta_tag, BERESTA, TAG, GObject)

struct _BerestaTag {
	GObject parent_instance;
	char *name; // without '#'
	guint notes;
};

BerestaTag *beresta_tag_new(const struct brs_tag_t *tag);


/* ==== an attachment ==== */

typedef struct {
	char *id;
	char *name;
	char *mime;
	guint64 size;
	guint width; // images: as attached, else 0
	guint height;
	char *thumb;	 // a decrypted thumbnail file, NULL if none
	char *path;		 // the decrypted file if cached, else NULL
	gboolean local;	 // FALSE: it comes with sync (an attachment change event)
	gboolean cached; // a decrypted copy is ready: path is set
} BerestaAttachment;

#define BERESTA_TYPE_ATTACHMENT (beresta_attachment_get_type())
GType beresta_attachment_get_type(void);
BerestaAttachment *beresta_attachment_new(const struct brs_attachment_t *a);
BerestaAttachment *beresta_attachment_copy(const BerestaAttachment *a);
void beresta_attachment_free(BerestaAttachment *a);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(BerestaAttachment, beresta_attachment_free)


/* ==== what the sidebar selects ==== */

typedef enum {
	BERESTA_SOURCE_ALL,	   // every live note
	BERESTA_SOURCE_FOLDER, // value: the folder id ("" the default one)
	BERESTA_SOURCE_TAG,	   // value: the tag
	BERESTA_SOURCE_TRASH,  // "Recently Deleted"
} BerestaSourceKind;

typedef struct {
	BerestaSourceKind kind;
	char *value; // NULL for ALL and TRASH
} BerestaSource;

#define BERESTA_TYPE_SOURCE (beresta_source_get_type())
GType beresta_source_get_type(void);
BerestaSource *beresta_source_new(BerestaSourceKind kind, const char *value);
BerestaSource *beresta_source_copy(const BerestaSource *src);
void beresta_source_free(BerestaSource *src);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(BerestaSource, beresta_source_free)
// tags compare case-insensitively
gboolean beresta_source_equal(const BerestaSource *a, const BerestaSource *b);
// the query of the source in an order; its strings are the source's
struct brs_note_query_t beresta_source_query(const BerestaSource *src, enum brs_note_order_t order);
// the folder a new note made while the source is shown goes to: "" (the default one) unless a folder
const char *beresta_source_folder_for_new_note(const BerestaSource *src);
// "all", "trash", "folder:<id>", "tag:<name>" (the settings key "source"); parse gives ALL for junk
char *beresta_source_to_string(const BerestaSource *src);
BerestaSource *beresta_source_parse(const char *text);


/* ==== notes dragged and copied ==== */

// the notes of a drag or a copy from the list inside the app (docs/ui.md §3.4, §4.9): their ids
// as a GStrv of a type of its own, so a drop target (the sidebar's folders and trash) takes only
// these. The list offers them together with their Markdown as text/plain for other apps
#define BERESTA_TYPE_NOTE_IDS (beresta_note_ids_get_type())
GType beresta_note_ids_get_type(void);


G_END_DECLS

#endif // BERESTA_CORE_MODEL_H
