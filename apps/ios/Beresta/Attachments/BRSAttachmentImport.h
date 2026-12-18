#ifndef BRS_ATTACHMENTS_BRSATTACHMENTIMPORT_H
#define BRS_ATTACHMENTS_BRSATTACHMENTIMPORT_H

/* =========================================================
 * what comes to be attached on iOS: the general pasteboard and the item providers of a paste, a
 * drop or the photo picker, loaded into files (copies in BRSPastedFilesDirectory, removed once
 * attached), and the symbol a file kind is shown with. The rest (types, thumbnails) is shared
 * with the Mac: apps/apple/Attachments/BRSAttachmentFile.h.
 * ========================================================= */

#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#import "Attachments/BRSAttachmentFile.h"

NS_ASSUME_NONNULL_BEGIN

// a copied attachment link of Beresta: its Markdown text, pasted as text so the same blob is reused
extern NSString *const BRSAttachmentLinkPasteboardType;

// YES if the pasteboard has a copied attachment link, files, or images or other data without
// text; by its types alone (no paste prompt)
BOOL BRSPasteboardHasAttachments(UIPasteboard *pasteboard);
// the copied attachment link on it, if any
NSString *_Nullable BRSAttachmentLinkFromPasteboard(UIPasteboard *pasteboard);

// an item of a paste or a drop is a file or an image to attach (not text, not a link of ours)
BOOL BRSItemProviderIsAttachment(NSItemProvider *provider);
// an item that is a copied attachment link of Beresta (a drag from another note)
BOOL BRSItemProviderIsAttachmentLink(NSItemProvider *provider);

// what loading items gave: the files in their order, the folders left out, the first error
typedef void (^BRSAttachmentFilesLoaded)(NSArray<BRSAttachmentFile *> *files, NSUInteger folders, NSError *_Nullable error);
// copies the files of items (attachments: BRSItemProviderIsAttachment) to temporary files; done
// on the main queue once all have come
void BRSLoadAttachmentFiles(NSArray<NSItemProvider *> *providers, BRSAttachmentFilesLoaded done);
// a file chosen in the document picker (a copy of ours): moved into a folder of its own, so it can
// be removed once attached; nil for a folder (*folder set)
BRSAttachmentFile *_Nullable BRSAttachmentFileTakingURL(NSURL *url, BOOL *folder, NSError *_Nullable *_Nullable error);
// data (a photo, a scan) written to a temporary file of this name
BRSAttachmentFile *_Nullable BRSAttachmentFileWithData(NSData *data, NSString *name, NSError *_Nullable *_Nullable error);

// the SF Symbol a file kind is shown with, from its name or else its MIME type
NSString *BRSSymbolForFile(NSString *name, NSString *mime);
// the type of an attachment's file, from its MIME type or else its name
UTType *BRSTypeForAttachment(NSString *name, NSString *mime);

NS_ASSUME_NONNULL_END

#endif // BRS_ATTACHMENTS_BRSATTACHMENTIMPORT_H
