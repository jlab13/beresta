#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <XCTest/XCTest.h>

#import "Attachments/BRSAttachmentImport.h"

@interface BRSAttachmentImportTests : XCTestCase
@end

@implementation BRSAttachmentImportTests {
	NSString *_dir;
}

- (void)setUp {
	_dir = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	[NSFileManager.defaultManager createDirectoryAtPath:_dir withIntermediateDirectories:YES attributes:nil error:NULL];
}

- (void)tearDown {
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}

static CGImageRef makeImage(size_t w, size_t h, BOOL alpha) {
	CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
	CGContextRef ctx =
			CGBitmapContextCreate(NULL, w, h, 8, 0, cs, (CGBitmapInfo)(alpha ? kCGImageAlphaPremultipliedLast : kCGImageAlphaNoneSkipLast));
	CGColorSpaceRelease(cs);
	CGContextSetRGBFillColor(ctx, 0.2, 0.6, 0.9, alpha ? 0.5 : 1);
	CGContextFillRect(ctx, CGRectMake(0, 0, w / 2, h));
	CGImageRef image = CGBitmapContextCreateImage(ctx);
	CGContextRelease(ctx);
	return image;
}

- (NSString *)write:(CGImageRef)image name:(NSString *)name type:(UTType *)type properties:(NSDictionary *)props {
	NSString *path			   = [_dir stringByAppendingPathComponent:name];
	CGImageDestinationRef dest = CGImageDestinationCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:path],
			(__bridge CFStringRef)type.identifier, 1, NULL);
	CGImageDestinationAddImage(dest, image, (__bridge CFDictionaryRef)props);
	XCTAssertTrue(CGImageDestinationFinalize(dest));
	CFRelease(dest);
	return path;
}

static NSSize pixelSize(NSData *data) {
	NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:data];
	return NSMakeSize(rep.pixelsWide, rep.pixelsHigh);
}

- (void)testMimeTypes {
	XCTAssertEqualObjects(BRSMimeTypeForFileName(@"a.png"), @"image/png");
	XCTAssertEqualObjects(BRSMimeTypeForFileName(@"a.JPG"), @"image/jpeg");
	XCTAssertEqualObjects(BRSMimeTypeForFileName(@"notes.txt"), @"text/plain");
	XCTAssertEqualObjects(BRSMimeTypeForFileName(@"report.pdf"), @"application/pdf");
	XCTAssertEqualObjects(BRSMimeTypeForFileName(@"Makefile"), @"application/octet-stream");
	XCTAssertEqualObjects(BRSMimeTypeForFileName(@"x.no-such-extension"), @"application/octet-stream");
	XCTAssertNotNil(BRSIconForFile(@"report.pdf", @"application/pdf"));
	XCTAssertNotNil(BRSIconForFile(@"blob", @"application/octet-stream"));
}

- (void)testPhotoGetsAJpegThumbnail {
	CGImageRef image = makeImage(1200, 900, NO);
	NSString *path	 = [self write:image name:@"photo.jpg" type:UTTypeJPEG properties:@{}];
	CGImageRelease(image);
	BRSImageInfo *info = BRSImageInfoForFile(path);
	XCTAssertNotNil(info);
	XCTAssertEqual(info.width, 1200u);
	XCTAssertEqual(info.height, 900u);
	const uint8_t *b = info.thumbnail.bytes;
	XCTAssertGreaterThan(info.thumbnail.length, 2u);
	XCTAssertTrue(b[0] == 0xFF && b[1] == 0xD8); // JPEG
	NSSize s = pixelSize(info.thumbnail);
	XCTAssertEqual(s.width, BRSThumbnailMaxPixels);
	XCTAssertEqual(s.height, 300);
}

- (void)testTransparentImageGetsAPngThumbnail {
	CGImageRef image = makeImage(200, 100, YES);
	NSString *path	 = [self write:image name:@"icon.png" type:UTTypePNG properties:@{}];
	CGImageRelease(image);
	BRSImageInfo *info = BRSImageInfoForFile(path);
	XCTAssertEqual(info.width, 200u);
	XCTAssertEqual(info.height, 100u);
	const uint8_t *b = info.thumbnail.bytes;
	XCTAssertTrue(info.thumbnail.length > 4 && b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G');
	// never made bigger than the image
	XCTAssertTrue(NSEqualSizes(pixelSize(info.thumbnail), NSMakeSize(200, 100)));
}

- (void)testRotatedPhotoIsUpright {
	CGImageRef image	= makeImage(300, 200, NO);
	NSDictionary *props = @{(__bridge NSString *)kCGImagePropertyOrientation : @6};
	NSString *path		= [self write:image name:@"turned.jpg" type:UTTypeJPEG properties:props];
	CGImageRelease(image);
	BRSImageInfo *info = BRSImageInfoForFile(path);
	XCTAssertEqual(info.width, 200u);
	XCTAssertEqual(info.height, 300u);
	XCTAssertTrue(NSEqualSizes(pixelSize(info.thumbnail), NSMakeSize(200, 300)));
}

- (void)testNotAnImage {
	NSString *path = [_dir stringByAppendingPathComponent:@"a.txt"];
	[@"text" writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:NULL];
	XCTAssertNil(BRSImageInfoForFile(path));
	XCTAssertNil(BRSImageInfoForFile([_dir stringByAppendingPathComponent:@"missing.png"]));
}

- (void)testPasteboardFiles {
	NSString *file	 = [_dir stringByAppendingPathComponent:@"a.txt"];
	NSString *folder = [_dir stringByAppendingPathComponent:@"sub"];
	[@"text" writeToFile:file atomically:YES encoding:NSUTF8StringEncoding error:NULL];
	[NSFileManager.defaultManager createDirectoryAtPath:folder withIntermediateDirectories:NO attributes:nil error:NULL];
	NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
	[pb clearContents];
	[pb writeObjects:@[ [NSURL fileURLWithPath:file], [NSURL fileURLWithPath:folder] ]];
	XCTAssertTrue(BRSPasteboardHasAttachments(pb));
	NSUInteger skipped					= 0;
	NSArray<BRSAttachmentFile *> *files = BRSAttachmentFilesFromPasteboard(pb, &skipped, NULL);
	XCTAssertEqual(files.count, 1u);
	XCTAssertEqual(skipped, 1u);
	XCTAssertEqualObjects(files[0].name, @"a.txt");
	XCTAssertEqualObjects(files[0].mime, @"text/plain");
	XCTAssertFalse(files[0].temporary);

	// TIFF data (a screenshot, Preview) is written as a PNG file
	CGImageRef image = makeImage(40, 30, NO);
	NSData *tiff	 = [[NSBitmapImageRep alloc] initWithCGImage:image].TIFFRepresentation;
	CGImageRelease(image);
	[pb clearContents];
	[pb setData:tiff forType:NSPasteboardTypeTIFF];
	files = BRSAttachmentFilesFromPasteboard(pb, NULL, NULL);
	XCTAssertEqual(files.count, 1u);
	XCTAssertTrue(files[0].temporary);
	XCTAssertEqualObjects(files[0].name, [NSLocalizedStringFromTable(@"Image", @"Attachments", nil) stringByAppendingPathExtension:@"png"]);
	XCTAssertEqualObjects(files[0].mime, @"image/png");
	BRSImageInfo *info = BRSImageInfoForFile(files[0].path);
	XCTAssertEqual(info.width, 40u);
	XCTAssertEqual(info.height, 30u);
	[NSFileManager.defaultManager removeItemAtPath:files[0].path.stringByDeletingLastPathComponent error:NULL];
}

@end
