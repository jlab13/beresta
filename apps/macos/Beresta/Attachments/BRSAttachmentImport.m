#import "Attachments/BRSAttachmentImport.h"

#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

NSPasteboardType const BRSAttachmentLinkPasteboardType = @"net.jlab13.beresta.attachment-link";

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

NSImage *BRSIconForFile(NSString *name, NSString *mime) {
	NSString *ext = name.pathExtension;
	UTType *type  = ext.length ? [UTType typeWithFilenameExtension:ext] : nil;
	// a name without a known extension says nothing (a dynamic type): the MIME type may
	if (!type || type.isDynamic)
		type = [UTType typeWithMIMEType:mime] ?: UTTypeData;
	return [NSWorkspace.sharedWorkspace iconForContentType:type];
}


/* ==== images ==== */

// the encoded thumbnail: PNG keeps transparency, JPEG is smaller for photos
static NSData *encode(CGImageRef image, BOOL alpha) {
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

static BRSImageInfo *imageSourceInfo(NSString *path) {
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
			info			   = [BRSImageInfo new];
			info.width		   = w;
			info.height		   = h;
			NSDictionary *opts = @{
				(__bridge NSString *)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
				(__bridge NSString *)kCGImageSourceCreateThumbnailWithTransform : @YES,
				(__bridge NSString *)kCGImageSourceThumbnailMaxPixelSize : @(BRSThumbnailMaxPixels),
				(__bridge NSString *)kCGImageSourceShouldCacheImmediately : @YES,
			};
			CGImageRef thumb = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)opts);
			if (thumb) {
				CGImageAlphaInfo a = CGImageGetAlphaInfo(thumb);
				BOOL alpha		   = [props[(__bridge NSString *)kCGImagePropertyHasAlpha] boolValue] && a != kCGImageAlphaNone &&
									 a != kCGImageAlphaNoneSkipFirst && a != kCGImageAlphaNoneSkipLast;
				info.thumbnail	   = encode(thumb, alpha);
				CGImageRelease(thumb);
			}
		}
	}
	CFRelease(src);
	return info;
}

// what ImageIO cannot read but NSImage can (SVG, PDF): drawn into a bitmap
static BRSImageInfo *drawnInfo(NSString *path) {
	NSImage *image = [[NSImage alloc] initWithContentsOfFile:path];
	NSSize size	   = image.size;
	if (!image || size.width < 1 || size.height < 1)
		return nil;
	BRSImageInfo *info = [BRSImageInfo new];
	info.width		   = (NSUInteger)ceil(size.width);
	info.height		   = (NSUInteger)ceil(size.height);
	CGFloat scale	   = MIN(1.0, (CGFloat)BRSThumbnailMaxPixels / MAX(size.width, size.height));
	NSInteger tw = MAX(1, (NSInteger)round(size.width * scale)), th = MAX(1, (NSInteger)round(size.height * scale));
	NSBitmapImageRep *rep  = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
																	 pixelsWide:tw
																	 pixelsHigh:th
																  bitsPerSample:8
																samplesPerPixel:4
																	   hasAlpha:YES
																	   isPlanar:NO
																 colorSpaceName:NSDeviceRGBColorSpace
																	bytesPerRow:0
																   bitsPerPixel:0];
	NSGraphicsContext *ctx = rep ? [NSGraphicsContext graphicsContextWithBitmapImageRep:rep] : nil;
	if (ctx) {
		[NSGraphicsContext saveGraphicsState];
		NSGraphicsContext.currentContext = ctx;
		[image drawInRect:NSMakeRect(0, 0, tw, th)];
		[NSGraphicsContext restoreGraphicsState];
		info.thumbnail = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
	}
	return info;
}

BRSImageInfo *BRSImageInfoForFile(NSString *path) { return imageSourceInfo(path) ?: drawnInfo(path); }


/* ==== pasteboard ==== */

static NSArray<NSURL *> *fileURLs(NSPasteboard *pb) {
	NSArray *urls = [pb readObjectsForClasses:@[ NSURL.class ] options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
	return urls ?: @[];
}

// image data, unless the pasteboard is text that also has a picture of itself (Word, Pages)
static NSPasteboardType imageType(NSPasteboard *pb) {
	if ([pb availableTypeFromArray:@[ NSPasteboardTypeString ]])
		return nil;
	return [pb availableTypeFromArray:@[ NSPasteboardTypePNG, UTTypeJPEG.identifier, NSPasteboardTypeTIFF ]];
}

BOOL BRSPasteboardHasAttachments(NSPasteboard *pb) {
	return [pb availableTypeFromArray:@[ BRSAttachmentLinkPasteboardType ]] || fileURLs(pb).count || imageType(pb);
}

// a new empty directory for pasted data, so the file keeps its plain name
NSString *BRSPastedFilesDirectory(void) { return [NSTemporaryDirectory() stringByAppendingPathComponent:@"Beresta Paste"]; }

static NSString *tempDirectory(NSError **error) {
	NSString *dir = [BRSPastedFilesDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	return [NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:error] ? dir : nil;
}

NSArray<BRSAttachmentFile *> *BRSAttachmentFilesFromPasteboard(NSPasteboard *pb, NSUInteger *skipped, NSError **error) {
	NSMutableArray<BRSAttachmentFile *> *files = [NSMutableArray array];
	NSUInteger folders						   = 0;
	for (NSURL *url in fileURLs(pb)) {
		NSNumber *dir = nil;
		[url getResourceValue:&dir forKey:NSURLIsDirectoryKey error:NULL];
		if (dir.boolValue) {
			folders++;
			continue;
		}
		BRSAttachmentFile *f = [BRSAttachmentFile new];
		f.path				 = url.path;
		f.name				 = url.lastPathComponent;
		f.mime				 = BRSMimeTypeForFileName(f.name);
		[files addObject:f];
	}
	if (skipped)
		*skipped = folders;
	if (files.count || folders)
		return files;

	NSPasteboardType type = imageType(pb);
	NSData *data		  = type ? [pb dataForType:type] : nil;
	if (!data)
		return files;
	NSString *ext = @"png";
	if ([type isEqualToString:UTTypeJPEG.identifier])
		ext = @"jpg";
	else if (![type isEqualToString:NSPasteboardTypePNG]) {
		// TIFF is large and not viewable everywhere: PNG keeps it lossless
		data = [[NSBitmapImageRep imageRepWithData:data] representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
		if (!data)
			return files;
	}
	NSString *dir = tempDirectory(error);
	if (!dir)
		return files;
	BRSAttachmentFile *f = [BRSAttachmentFile new];
	f.name				 = [NSLocalizedStringFromTable(@"Image", @"Attachments", nil) stringByAppendingPathExtension:ext];
	f.path				 = [dir stringByAppendingPathComponent:f.name];
	f.mime				 = BRSMimeTypeForFileName(f.name);
	f.temporary			 = YES;
	if (![data writeToFile:f.path options:NSDataWritingAtomic error:error])
		return files;
	[files addObject:f];
	return files;
}
