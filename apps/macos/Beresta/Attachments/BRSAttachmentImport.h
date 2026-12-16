#ifndef BRS_ATTACHMENTS_BRSATTACHMENTIMPORT_H
#define BRS_ATTACHMENTS_BRSATTACHMENTIMPORT_H

/* =========================================================
 * what a new attachment needs before brs_editor_attach(): the files of a pasteboard (or images
 * pasted as data, written to temporary files), their MIME types, image sizes and thumbnails
 * ========================================================= */

#import <AppKit/AppKit.h>

NS_ASSUME_NONNULL_BEGIN

// a copied attachment link of Beresta: its Markdown text, pasted as text so the same blob is reused
extern NSPasteboardType const BRSAttachmentLinkPasteboardType;

// a file to attach
@interface BRSAttachmentFile : NSObject
@property(copy) NSString *path;
@property(copy) NSString *name; // shown and kept as the link's text
@property(copy) NSString *mime;
@property BOOL temporary; // written from pasted data: removed once attached
@end

// an image's size and thumbnail, for brs_editor_attach()
@interface BRSImageInfo : NSObject
@property NSUInteger width; // pixels, upright (EXIF orientation applied)
@property NSUInteger height;
@property(copy, nullable) NSData *thumbnail; // JPEG, or PNG when the image has alpha; at most BRSThumbnailMaxPixels
@end

extern const NSUInteger BRSThumbnailMaxPixels;

// the MIME type by the file name's extension; "application/octet-stream" if unknown
NSString *BRSMimeTypeForFileName(NSString *name);
// the size and a thumbnail of an image file; nil if it is not one ImageIO or NSImage can read
BRSImageInfo *_Nullable BRSImageInfoForFile(NSString *path);
// the icon of a file kind, from its name or else its MIME type
NSImage *BRSIconForFile(NSString *name, NSString *mime);

// where pasted image data is written (one folder per paste, removed once attached)
NSString *BRSPastedFilesDirectory(void);

// YES if the pasteboard has files, an image or a copied attachment link
BOOL BRSPasteboardHasAttachments(NSPasteboard *pasteboard);
// the files of the pasteboard; image data is written to temporary files (temporary = YES).
// Folders are left out and counted in *skipped
NSArray<BRSAttachmentFile *> *BRSAttachmentFilesFromPasteboard(NSPasteboard *pasteboard, NSUInteger *_Nullable skipped,
		NSError *_Nullable *_Nullable error);

NS_ASSUME_NONNULL_END

#endif // BRS_ATTACHMENTS_BRSATTACHMENTIMPORT_H
