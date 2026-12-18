#ifndef BRS_ATTACHMENTS_BRSATTACHMENTPRESENTER_H
#define BRS_ATTACHMENTS_BRSATTACHMENTPRESENTER_H

/* =========================================================
 * attachments in the editor's text view (TextKit 1), as on the Mac: hides the characters of each
 * attachment link and shows the image, a PDF's first page or a file chip in their place
 * (docs/api.md §8, attachments), opens them in Quick Look (a tap), offers a context menu (a long
 * press: Quick Look, Share, Copy, Save, Delete) and dragging out, and adds new ones (paste, drop,
 * Attach File: the photo library, the camera, the scanner, Files). docs/ui.md §5.10.
 *
 * It is the editor's BRSEditorAttachmentPresenter: the delegate of the text view's
 * NSLayoutManager and its text drop delegate. Every call into the core is on the main thread;
 * files are attached one per turn of the run loop, a large one behind a spinner.
 * ========================================================= */

#import <UIKit/UIKit.h>

#include <beresta/beresta.h>

#import "Attachments/BRSAttachmentFile.h"
#import "Core/BRSLibrary.h"
#import "Editor/BRSEditorAttachments.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSAttachmentPresenter : NSObject <BRSEditorAttachmentPresenter>
- (instancetype)initWithLibrary:(BRSLibrary *)library;

@property(nonatomic, weak, nullable) UITextView *textView;
@property(nonatomic, nullable) brs_editor_t *editor;
@property(copy, nullable) void (^noteDidChange)(void);
@property(readonly, getter=isInserting) BOOL inserting;

// where the attachment at this character index is shown, in the text view; CGRectZero if it is
// not (no attachment there, or not laid out yet)
- (CGRect)frameOfAttachmentAtIndex:(NSUInteger)index;
// files to attach at a position (in the editor's unit), one per turn of the run loop
- (void)insertFiles:(NSArray<BRSAttachmentFile *> *)files atPosition:(NSUInteger)position;
// the items of a paste or a drop: links of Beresta typed as text, files and images loaded and
// attached; YES if any
- (BOOL)insertItemProviders:(NSArray<NSItemProvider *> *)providers atPosition:(NSUInteger)position;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_ATTACHMENTS_BRSATTACHMENTPRESENTER_H
