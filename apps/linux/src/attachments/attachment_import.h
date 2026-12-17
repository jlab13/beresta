#ifndef BERESTA_ATTACHMENTS_ATTACHMENT_IMPORT_H
#define BERESTA_ATTACHMENTS_ATTACHMENT_IMPORT_H

/* =========================================================
 * what a new attachment needs before brs_editor_attach() (docs/ui.md §5.8–5.10): the files of a
 * clipboard or a drop (an image given as data is written to a temporary file), their MIME types,
 * the size and thumbnail of an image
 * ========================================================= */

#include <gtk/gtk.h>

G_BEGIN_DECLS

// a file to attach
typedef struct {
	char *path;
	char *name; // shown and kept as the link's text
	char *mime;
	gboolean temporary; // written from pasted data: its directory goes once attached
} BerestaAttachmentFile;

BerestaAttachmentFile *beresta_attachment_file_new(const char *path, const char *name, const char *mime, gboolean temporary);
// a chosen or dropped file: the name and the MIME type from the path
BerestaAttachmentFile *beresta_attachment_file_new_for_path(const char *path);
void beresta_attachment_file_free(BerestaAttachmentFile *f);
// removes the file's temporary directory (if temporary)
void beresta_attachment_file_remove_temporary(BerestaAttachmentFile *f);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(BerestaAttachmentFile, beresta_attachment_file_free)

// the MIME type by the name's extension; "application/octet-stream" if unknown
char *beresta_mime_type_for_name(const char *name);


/* ==== images ==== */

// the longest side of a thumbnail
#define BERESTA_THUMBNAIL_MAX_PIXELS 400

typedef struct {
	guint width; // pixels, upright (the EXIF orientation applied)
	guint height;
	GBytes *thumbnail; // JPEG (quality 0.8), PNG if it has transparency; NULL if none could be made
} BerestaImageInfo;

// FALSE if the file is not an image gdk-pixbuf reads
gboolean beresta_image_info_for_file(const char *path, BerestaImageInfo *info);
void beresta_image_info_clear(BerestaImageInfo *info);


/* ==== clipboards and drops ==== */

// files offered (a file manager's copy, a drag of files, our own copy of an attachment); not a
// browser's address
gboolean beresta_formats_have_files(GdkContentFormats *formats);
// an image offered without text (Office apps put a picture of the copied text beside it: then it
// is text)
gboolean beresta_formats_have_image(GdkContentFormats *formats);
gboolean beresta_formats_have_text(GdkContentFormats *formats);
// the MIME type to read an image as (kept as is), or NULL: read it as a texture and make PNG
const char *beresta_formats_image_mime(GdkContentFormats *formats);

// the files of a list of GFile (BerestaAttachmentFile); folders and files without a local path
// are left out and counted
GPtrArray *beresta_attachment_files_from_list(GSList *files, guint *folders, guint *remote);
// data written as "<name>" in a directory of its own under "Beresta Paste" (temporary)
BerestaAttachmentFile *beresta_attachment_file_from_bytes(GBytes *data, const char *name, GError **error);

G_END_DECLS

#endif // BERESTA_ATTACHMENTS_ATTACHMENT_IMPORT_H
