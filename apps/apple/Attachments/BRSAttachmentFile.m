#import "Attachments/BRSAttachmentFile.h"

#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

const NSUInteger BRSThumbnailMaxPixels = 400;

@implementation BRSAttachmentFile
@end

@implementation BRSImageInfo
@end


/* ==== types ==== */

NSString *BRSMimeTypeForFileName(NSString *name) {
	NSString *ext  = name.pathExtension;
	UTType *type   = ext.length ? [UTType typeWithFilenameExtension:ext] : nil;
	NSString *mime = type.preferredMIMEType;
	return mime.length ? mime.lowercaseString : @"application/octet-stream";
}


/* ==== images ==== */

NSData *BRSEncodeThumbnail(CGImageRef image, BOOL alpha) {
	NSMutableData *data		   = [NSMutableData data];
	CFStringRef type		   = (__bridge CFStringRef)(alpha ? UTTypePNG : UTTypeJPEG).identifier;
	CGImageDestinationRef dest = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)data, type, 1, NULL);
	if (!dest)
		return nil;
	NSDictionary *props = @{(__bridge NSString *)kCGImageDestinationLossyCompressionQuality : @0.8};
	CGImageDestinationAddImage(dest, image, (__bridge CFDictionaryRef)props);
	BOOL ok = CGImageDestinationFinalize(dest);
	CFRelease(dest);
	return ok && data.length ? data : nil;
}

static CGImageRef thumbnailOf(CGImageSourceRef src, NSUInteger maxPixels) {
	NSDictionary *opts = @{
		(__bridge NSString *)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
		(__bridge NSString *)kCGImageSourceCreateThumbnailWithTransform : @YES,
		(__bridge NSString *)kCGImageSourceThumbnailMaxPixelSize : @(maxPixels),
		(__bridge NSString *)kCGImageSourceShouldCacheImmediately : @YES,
	};
	return CGImageSourceGetCount(src) ? CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)opts) : NULL;
}

BRSImageInfo *BRSImageInfoFromImageIO(NSString *path) {
	CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:path], NULL);
	if (!src)
		return nil;
	BRSImageInfo *info = nil;
	if (CGImageSourceGetCount(src) > 0) {
		NSDictionary *props = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, 0, NULL));
		NSUInteger w		= [props[(__bridge NSString *)kCGImagePropertyPixelWidth] unsignedIntegerValue];
		NSUInteger h		= [props[(__bridge NSString *)kCGImagePropertyPixelHeight] unsignedIntegerValue];
		// orientations 5..8 turn the picture a quarter: the upright image is h x w
		NSInteger orientation = [props[(__bridge NSString *)kCGImagePropertyOrientation] integerValue];
		if (orientation >= 5 && orientation <= 8) {
			NSUInteger t = w;
			w			 = h;
			h			 = t;
		}
		if (w && h) {
			info			 = [BRSImageInfo new];
			info.width		 = w;
			info.height		 = h;
			CGImageRef thumb = thumbnailOf(src, BRSThumbnailMaxPixels);
			if (thumb) {
				CGImageAlphaInfo a = CGImageGetAlphaInfo(thumb);
				BOOL alpha		   = [props[(__bridge NSString *)kCGImagePropertyHasAlpha] boolValue] && a != kCGImageAlphaNone &&
									 a != kCGImageAlphaNoneSkipFirst && a != kCGImageAlphaNoneSkipLast;
				info.thumbnail	   = BRSEncodeThumbnail(thumb, alpha);
				CGImageRelease(thumb);
			}
		}
	}
	CFRelease(src);
	return info;
}


/* ==== PDF ==== */

// the first page drawn on white, its longer side maxPixels
static CGImageRef drawFirstPage(CGPDFDocumentRef doc, NSUInteger maxPixels, CGSize *pageSize) {
	CGPDFPageRef page = CGPDFDocumentGetNumberOfPages(doc) ? CGPDFDocumentGetPage(doc, 1) : NULL;
	if (!page)
		return NULL;
	// the box as shown: the crop box, turned as the page says
	CGRect box	   = CGPDFPageGetBoxRect(page, kCGPDFCropBox);
	int rotation   = ((CGPDFPageGetRotationAngle(page) % 360) + 360) % 360;
	CGSize upright = rotation == 90 || rotation == 270 ? CGSizeMake(box.size.height, box.size.width) : box.size;
	if (upright.width < 1 || upright.height < 1)
		return NULL;
	if (pageSize)
		*pageSize = upright;
	CGFloat scale = MIN((CGFloat)maxPixels / MAX(upright.width, upright.height), 4);
	size_t w = MAX(1, (size_t)round(upright.width * scale)), h = MAX(1, (size_t)round(upright.height * scale));
	CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	CGContextRef ctx	= CGBitmapContextCreate(NULL, w, h, 8, 0, rgb, (CGBitmapInfo)kCGImageAlphaNoneSkipLast);
	CGColorSpaceRelease(rgb);
	if (!ctx)
		return NULL;
	CGContextSetRGBFillColor(ctx, 1, 1, 1, 1);
	CGContextFillRect(ctx, CGRectMake(0, 0, w, h));
	CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
	// the page's own transform turns its box upright into a rect of its size (it never scales up):
	// the scale is ours
	CGContextScaleCTM(ctx, scale, scale);
	CGContextConcatCTM(ctx, CGPDFPageGetDrawingTransform(page, kCGPDFCropBox, CGRectMake(0, 0, upright.width, upright.height), 0, true));
	CGContextDrawPDFPage(ctx, page);
	CGImageRef image = CGBitmapContextCreateImage(ctx);
	CGContextRelease(ctx);
	return image;
}

BRSImageInfo *BRSImageInfoForPDF(NSString *path) {
	CGPDFDocumentRef doc = CGPDFDocumentCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:path]);
	if (!doc)
		return nil;
	BRSImageInfo *info = nil;
	CGSize size		   = CGSizeZero;
	// a locked PDF shows no page without its password: a file like any other
	CGImageRef page = CGPDFDocumentIsUnlocked(doc) ? drawFirstPage(doc, BRSThumbnailMaxPixels, &size) : NULL;
	if (page) {
		info		   = [BRSImageInfo new];
		info.width	   = (NSUInteger)ceil(size.width);
		info.height	   = (NSUInteger)ceil(size.height);
		info.thumbnail = BRSEncodeThumbnail(page, NO);
		CGImageRelease(page);
	}
	CGPDFDocumentRelease(doc);
	return info;
}

CGImageRef BRSCreateDownsampledImage(NSString *path, NSUInteger maxPixels) {
	NSURL *url = [NSURL fileURLWithPath:path];
	if ([path.pathExtension.lowercaseString isEqualToString:@"pdf"]) {
		CGPDFDocumentRef doc = CGPDFDocumentCreateWithURL((__bridge CFURLRef)url);
		CGImageRef image	 = doc && CGPDFDocumentIsUnlocked(doc) ? drawFirstPage(doc, maxPixels, NULL) : NULL;
		if (doc)
			CGPDFDocumentRelease(doc);
		return image;
	}
	CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)url, NULL);
	if (!src)
		return NULL;
	CGImageRef image = thumbnailOf(src, maxPixels);
	CFRelease(src);
	return image;
}


/* ==== pasted and dropped data ==== */

NSString *BRSPastedFilesDirectory(void) { return [NSTemporaryDirectory() stringByAppendingPathComponent:@"Beresta Paste"]; }

NSString *BRSNewPastedFilesFolder(NSError **error) {
	NSString *dir = [BRSPastedFilesDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	return [NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:error] ? dir : nil;
}
