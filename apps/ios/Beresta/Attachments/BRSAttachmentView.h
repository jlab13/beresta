#ifndef BRS_ATTACHMENTS_BRSATTACHMENTVIEW_H
#define BRS_ATTACHMENTS_BRSATTACHMENTVIEW_H

/* =========================================================
 * what stands over the hidden text of an attachment link: the image, a PDF's first page, or a
 * chip with the file's symbol, name and size, or a placeholder while it is not here. A subview of
 * the text view, placed by BRSAttachmentPresenter after each layout; taps come to the presenter
 * through the editor, the context menu and dragging through the interactions it adds.
 * ========================================================= */

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@class BRSAttachmentView;

@protocol BRSAttachmentViewOwner <NSObject>
// VoiceOver activates it: Quick Look
- (void)activateAttachmentView:(BRSAttachmentView *)view;
@end

typedef NS_ENUM(NSInteger, BRSAttachmentViewState) {
	BRSAttachmentViewReady,	  // the file is here
	BRSAttachmentViewMissing, // known, comes with sync (not local)
	BRSAttachmentViewUnknown, // another device's, not synced yet (BRS_ERR_NOTFOUND)
};

typedef NS_ENUM(NSInteger, BRSAttachmentViewKind) {
	BRSAttachmentViewImage, // ![..](blob:): the picture, or a placeholder without one
	BRSAttachmentViewPage,	// a PDF with a picture of its first page: the page and its name
	BRSAttachmentViewChip,	// another file: symbol, name, size
};

@interface BRSAttachmentView : UIView
@property(weak, nullable) id<BRSAttachmentViewOwner> owner;
@property(copy) NSString *attachmentID;
@property(nonatomic) BRSAttachmentViewKind kind;
@property(nonatomic) BRSAttachmentViewState state;
@property(nonatomic, copy) NSString *name;
@property(nonatomic, copy) NSString *detail; // the size, "Not downloaded yet", ...
@property(nonatomic, nullable) UIImage *picture;
@property(nonatomic, copy, nullable) NSString *symbol; // the file kind's SF Symbol
@property(nonatomic) BOOL selected;					   // inside the text view's selection
@property(nonatomic) BOOL busy;						   // decrypting: a spinner
// the shape, for the previews of the context menu and dragging
@property(readonly) UIBezierPath *shape;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_ATTACHMENTS_BRSATTACHMENTVIEW_H
