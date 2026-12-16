#ifndef BRS_ATTACHMENTS_BRSATTACHMENTVIEW_H
#define BRS_ATTACHMENTS_BRSATTACHMENTVIEW_H

/* =========================================================
 * what stands over the hidden text of an attachment link: the image, or a chip with the file's
 * icon, name and size, or a placeholder while it is not here. A subview of the text view, placed
 * by BRSAttachmentPresenter after each layout; the mouse, keys and Quick Look go to its owner.
 * ========================================================= */

#import <AppKit/AppKit.h>
#import <Quartz/Quartz.h>

NS_ASSUME_NONNULL_BEGIN

@class BRSAttachmentView;

@protocol BRSAttachmentViewOwner <NSObject>
- (void)attachmentView:(BRSAttachmentView *)view mouseDown:(NSEvent *)event;
- (nullable NSMenu *)menuForAttachmentView:(BRSAttachmentView *)view;
// a key while the view is the first responder
- (void)attachmentView:(BRSAttachmentView *)view keyDown:(NSEvent *)event;
- (void)copyAttachmentView:(BRSAttachmentView *)view;
- (BOOL)attachmentViewAcceptsPreviewPanelControl:(BRSAttachmentView *)view;
- (void)attachmentView:(BRSAttachmentView *)view beginPreviewPanelControl:(QLPreviewPanel *)panel;
- (void)attachmentView:(BRSAttachmentView *)view endPreviewPanelControl:(QLPreviewPanel *)panel;
@end

typedef NS_ENUM(NSInteger, BRSAttachmentViewState) {
	BRSAttachmentViewReady,	  // the file is here
	BRSAttachmentViewMissing, // known, comes with sync (not local)
	BRSAttachmentViewUnknown, // another device's, not synced yet (BRS_ERR_NOTFOUND)
};

@interface BRSAttachmentView : NSView
@property(weak, nullable) id<BRSAttachmentViewOwner> owner;
@property(copy) NSString *attachmentID;
@property BOOL image; // ![..](blob:): the picture; else a file chip
@property(nonatomic) BRSAttachmentViewState state;
@property(nonatomic, copy) NSString *name;
@property(nonatomic, copy) NSString *detail; // the size, "Not downloaded yet", ...
@property(nonatomic, nullable) NSImage *picture;
@property(nonatomic, nullable) NSImage *icon;
@property(nonatomic) BOOL selected; // inside the text view's selection
@property(nonatomic) BOOL busy;		// decrypting: a spinner
@end

NS_ASSUME_NONNULL_END

#endif // BRS_ATTACHMENTS_BRSATTACHMENTVIEW_H
