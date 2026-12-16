#ifndef BRS_ATTACHMENTS_BRSATTACHMENTPRESENTER_H
#define BRS_ATTACHMENTS_BRSATTACHMENTPRESENTER_H

/* =========================================================
 * attachments in an editor's text view (TextKit 1): hides the characters of each attachment
 * link and shows the image or a file chip in their place (docs/api.md §8, attachments), opens
 * one (Quick Look), adds new ones (paste, drop, Attach File…).
 *
 * The presenter is the delegate of the text view's NSLayoutManager: the editor never sets that
 * delegate itself (it subclasses NSLayoutManager if it needs to draw).
 * ========================================================= */

#import <AppKit/AppKit.h>

#include <beresta/beresta.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSAttachmentPresenter : NSObject
- (instancetype)initWithLibrary:(BRSLibrary *)library textView:(NSTextView *)textView;
// the editor of the note shown (UTF-16 positions); NULL: none
@property(nullable) brs_editor_t *editor;
// after every batch of changes, with what brs_editor_attachments() gave (or NULL, 0)
- (void)updateWithRefs:(const struct brs_attachment_ref_t *_Nullable)refs count:(size_t)n;
// the attachment link at this character index, if any: its range in the text
- (NSRange)attachmentRangeAtIndex:(NSUInteger)index;
// a click on the character at index: opens its attachment (Quick Look); YES if there was one
- (BOOL)clickAtCharacterIndex:(NSUInteger)index;
// YES if the pasteboard has files or an image this presenter can insert
- (BOOL)canInsertFromPasteboard:(NSPasteboard *)pasteboard;
// adds the files or images of the pasteboard as attachments at a position; YES if any
- (BOOL)insertFromPasteboard:(NSPasteboard *)pasteboard atPosition:(NSUInteger)position;
// File > Attach File…: an open panel, then inserts at the position
- (void)chooseFilesAndInsertAtPosition:(NSUInteger)position;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_ATTACHMENTS_BRSATTACHMENTPRESENTER_H
