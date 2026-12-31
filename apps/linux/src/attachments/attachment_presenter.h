#ifndef BERESTA_ATTACHMENTS_ATTACHMENT_PRESENTER_H
#define BERESTA_ATTACHMENTS_ATTACHMENT_PRESENTER_H

/* =========================================================
 * attachments in an editor's text view (docs/ui.md §5.8–5.10, docs/api.md §8): hides the
 * characters of each attachment link, makes room for it and shows the image, a file chip or a
 * placeholder over that room (an overlay of the text view); opens one (preview, the system's
 * app), saves and copies it; adds new ones (paste, drop, Attach File…).
 *
 * The editor owns the text view and the mirror of the core's text; the presenter never edits the
 * buffer itself: it attaches through brs_editor_attach(), whose insertion comes back to the
 * editor through the remote-edit callback like any other, and then emits note-changed. It never
 * inserts anything of its own into the buffer (no child anchors: the buffer stays the core's
 * text, docs/api.md §8). Offsets are the buffer's (code points, BRS_UNIT_CODEPOINT).
 *
 * The presenter keeps its own tags (made in the buffer's tag table, names "beresta-attachment-*")
 * and its own controllers on the text view: a drop target for files and images (a drop on
 * an attachment link moves to its nearer edge; nothing is dropped in a read-only note), and the
 * overlays take their own clicks and keys (docs/ui.md §5.10).
 *
 * Signals:
 *   note-changed: the presenter changed the note (attached files): the editor asks the core for
 *     its spans and attachments again and calls beresta_attachment_presenter_update()
 *   notify::inserting: TRUE from a paste, drop or Attach File… (the clipboard read, the file
 *     dialog open) until its last file is attached (one per turn of the main loop); Attach File…
 *     waits while TRUE
 * ========================================================= */

#include <adwaita.h>

#include "core/library.h"

G_BEGIN_DECLS

// a copied attachment link of Beresta: its Markdown text, pasted as text so the same blob is reused
#define BERESTA_ATTACHMENT_LINK_MIME "application/x-beresta-attachment-link"

#define BERESTA_TYPE_ATTACHMENT_PRESENTER (beresta_attachment_presenter_get_type())
G_DECLARE_FINAL_TYPE(BerestaAttachmentPresenter, beresta_attachment_presenter, BERESTA, ATTACHMENT_PRESENTER, GObject)

BerestaAttachmentPresenter *beresta_attachment_presenter_new(BerestaLibrary *library, GtkTextView *view);

// the editor of the note shown (NULL: none) and whether it can be edited (not in the trash).
// A new editor cancels the rest of an import queue and the opening or preview of an attachment
// whose file is not there yet (a large one waiting to be decrypted, a copy being made); a copy
// to the clipboard goes on
void beresta_attachment_presenter_set_editor(BerestaAttachmentPresenter *self, brs_editor_t *editor, gboolean editable);

// after every batch of changes (the editor's style tags applied), with what
// brs_editor_attachments() gave, or NULL, 0
void beresta_attachment_presenter_update(BerestaAttachmentPresenter *self, const struct brs_attachment_ref_t *refs, size_t n);

// tests: how many times a sharper picture was asked of a decrypted file
guint beresta_attachment_presenter_get_full_loads(BerestaAttachmentPresenter *self);

// the attachment link that holds offset (start <= offset < end): TRUE and its range, for the
// editor's caret and selection rules (the caret never stands inside a link)
gboolean beresta_attachment_presenter_range_at(BerestaAttachmentPresenter *self, int offset, int *start, int *end);

// TRUE if a clipboard (or drop) with these formats has attachments: files, images without text,
// or a copied attachment link
gboolean beresta_attachment_presenter_can_paste(BerestaAttachmentPresenter *self, GdkContentFormats *formats);
// adds the attachments of the clipboard at offset (the editor removed the selection first);
// reads the clipboard asynchronously
void beresta_attachment_presenter_paste(BerestaAttachmentPresenter *self, GdkClipboard *clipboard, int offset);

// Attach File… (Ctrl+Shift+A): a file dialog for several files, then inserts them at offset
void beresta_attachment_presenter_choose_files(BerestaAttachmentPresenter *self, int offset);
gboolean beresta_attachment_presenter_get_inserting(BerestaAttachmentPresenter *self);

// removes the decrypted copies made for other apps (Open, Copy: "Beresta Open/<id>/") and
// leftover pasted images: at startup and at shutdown (the application calls it); a running app
// drops copies a day old itself
void beresta_attachments_remove_temporary_copies(void);

G_END_DECLS

#endif // BERESTA_ATTACHMENTS_ATTACHMENT_PRESENTER_H
