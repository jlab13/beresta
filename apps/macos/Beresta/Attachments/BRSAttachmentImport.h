#ifndef BRS_ATTACHMENTS_BRSATTACHMENTIMPORT_H
#define BRS_ATTACHMENTS_BRSATTACHMENTIMPORT_H

/* =========================================================
 * what a new attachment needs before brs_editor_attach(): the files of a pasteboard (or images
 * pasted as data, written to temporary files) and their icons; the rest is shared with iOS
 * (apps/apple/Attachments/BRSAttachmentFile.h)
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Attachments/BRSAttachmentFile.h"

NS_ASSUME_NONNULL_BEGIN

// a copied attachment link of Beresta: its Markdown text, pasted as text so the same blob is reused
extern NSPasteboardType const BRSAttachmentLinkPasteboardType;

// the size and a thumbnail of an image file; nil if it is not one ImageIO or NSImage can read
BRSImageInfo *_Nullable BRSImageInfoForFile(NSString *path);
// the icon of a file kind, from its name or else its MIME type
NSImage *BRSIconForFile(NSString *name, NSString *mime);

// YES if the pasteboard has files, an image or a copied attachment link
BOOL BRSPasteboardHasAttachments(NSPasteboard *pasteboard);
// the files of the pasteboard; image data is written to temporary files (temporary = YES).
// Folders are left out and counted in *skipped
NSArray<BRSAttachmentFile *> *BRSAttachmentFilesFromPasteboard(NSPasteboard *pasteboard, NSUInteger *_Nullable skipped,
		NSError *_Nullable *_Nullable error);

NS_ASSUME_NONNULL_END

#endif // BRS_ATTACHMENTS_BRSATTACHMENTIMPORT_H
