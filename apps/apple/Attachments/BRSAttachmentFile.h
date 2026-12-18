#ifndef BRS_ATTACHMENTS_BRSATTACHMENTFILE_H
#define BRS_ATTACHMENTS_BRSATTACHMENTFILE_H

/* =========================================================
 * what a new attachment needs before brs_editor_attach(), the same on the Mac and on iOS: the
 * file, its MIME type by its name, an image's size and thumbnail (ImageIO), a PDF's first page,
 * and the folders pasted or dropped data is written to. Shared by both Apple apps; their own
 * Attachments/BRSAttachmentImport reads their pasteboards.
 * ========================================================= */

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

// a file to attach
@interface BRSAttachmentFile : NSObject
@property(copy) NSString *path;
@property(copy) NSString *name; // shown and kept as the link's text
@property(copy) NSString *mime;
@property BOOL temporary; // written from pasted or dropped data: its folder is removed once attached
@end

// an image's size and thumbnail, for brs_editor_attach()
@interface BRSImageInfo : NSObject
@property NSUInteger width; // pixels, upright (EXIF orientation applied); a PDF's page: points
@property NSUInteger height;
@property(copy, nullable) NSData *thumbnail; // JPEG, or PNG when the image has alpha; at most BRSThumbnailMaxPixels
@end

extern const NSUInteger BRSThumbnailMaxPixels;

// the MIME type by the file name's extension; "application/octet-stream" if unknown
NSString *BRSMimeTypeForFileName(NSString *name);
// the size and a thumbnail of an image file ImageIO reads; nil if it cannot
BRSImageInfo *_Nullable BRSImageInfoFromImageIO(NSString *path);
// the first page of a PDF: its size in points and a thumbnail of it; nil if it is no PDF
BRSImageInfo *_Nullable BRSImageInfoForPDF(NSString *path);
// a thumbnail of a picture: JPEG 0.8, or PNG when alpha (keeps transparency)
NSData *_Nullable BRSEncodeThumbnail(CGImageRef image, BOOL alpha);
// an image file decoded no larger than maxPixels on its longer side (EXIF orientation applied),
// or a PDF's first page drawn so; NULL if neither. Any thread; the caller releases it
CGImageRef _Nullable BRSCreateDownsampledImage(NSString *path, NSUInteger maxPixels) CF_RETURNS_RETAINED;

// where pasted or dropped data is written (one folder per file, removed once attached)
NSString *BRSPastedFilesDirectory(void);
// a new empty folder in it, so the file keeps its plain name
NSString *_Nullable BRSNewPastedFilesFolder(NSError *_Nullable *_Nullable error);

NS_ASSUME_NONNULL_END

#endif // BRS_ATTACHMENTS_BRSATTACHMENTFILE_H
