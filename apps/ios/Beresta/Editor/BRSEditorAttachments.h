#ifndef BRS_EDITOR_BRSEDITORATTACHMENTS_H
#define BRS_EDITOR_BRSEDITORATTACHMENTS_H

/* =========================================================
 * the hook of the attachments stage: what the editor asks of an attachment presenter
 *
 * The editor works without one (the links show as text). A presenter (Attachments/, as on
 * macOS) is given the editor's text view and becomes the delegate of its NSLayoutManager
 * (TextKit 1): -layoutManager:shouldGenerateGlyphs:… hides the characters of each attachment link
 * but the first, -layoutManager:shouldUseAction:… and -boundingBoxForControlGlyphAtIndex:… give
 * that one the size of the image or file box, and a subview of the text view shows it there
 * (docs/api.md §8, attachments). The text itself is never changed for that: the offsets of the
 * view stay the core's. The editor never sets that delegate itself; BRSEditorLayoutManager only
 * draws (checkboxes, code blocks, quotes, rules).
 *
 * The editor gives it the brs_editor_t of the note shown and, after every batch of changes, the
 * links of brs_editor_attachments(); it asks it about taps, paste and Attach File, and keeps the
 * caret and the ends of the selection out of a link (docs/ui.md §5.10).
 * ========================================================= */

#import <UIKit/UIKit.h>

#include <beresta/beresta.h>

NS_ASSUME_NONNULL_BEGIN

@protocol BRSEditorAttachmentPresenter <NSObject>

// the editor's text view, given once: the presenter becomes its layout manager's delegate
@property(nonatomic, weak, nullable) UITextView *textView;
// the editor of the note shown (UTF-16 positions); NULL: none
@property(nonatomic, nullable) brs_editor_t *editor;
// after every batch of changes, with what brs_editor_attachments() gave (or NULL, 0)
- (void)updateWithRefs:(const struct brs_attachment_ref_t *_Nullable)refs count:(size_t)n;
// the attachment link at this character index, if any: its range in the text (NSNotFound: none)
- (NSRange)attachmentRangeAtIndex:(NSUInteger)index;
// a tap on the character at index: shows its attachment (Quick Look); YES if there was one
- (BOOL)tapAtCharacterIndex:(NSUInteger)index;
// YES if the pasteboard has files or images this presenter can insert
- (BOOL)canInsertFromPasteboard:(UIPasteboard *)pasteboard;
// adds them as attachments at a position (through brs_editor_attach); YES if any
- (BOOL)insertFromPasteboard:(UIPasteboard *)pasteboard atPosition:(NSUInteger)position;
// Attach File: the document picker or the photo library, then inserts at the position; sender
// is the control it came from (the anchor of a popover)
- (void)chooseFilesAndInsertAtPosition:(NSUInteger)position sender:(nullable id)sender;
// YES while files are being attached (one per turn of the run loop): Attach File waits
@property(readonly, getter=isInserting) BOOL inserting;

// set by the editor: called after the presenter itself changed the note (attachments inserted
// later, which came to the view through the remote-edit callback), so it restyles
@property(copy, nullable) void (^noteDidChange)(void);

@optional
// the text view's selection changed (by the user or not): an attachment inside it looks selected
- (void)selectionDidChange;
// the menu of the Attach File buttons (the photo library, the camera, the scanner, Files), whose
// items insert at the caret; without it a tap calls chooseFilesAndInsertAtPosition:sender:
- (nullable UIMenu *)attachMenu;
// the attachments shown, for VoiceOver and UI tests: they follow the text among the editor's
// accessibility elements (the text view is one element, its subviews are not seen)
- (NSArray *)attachmentAccessibilityElements;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORATTACHMENTS_H
