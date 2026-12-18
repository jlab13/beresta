#import "Attachments/BRSAttachmentSources.h"

#import <PhotosUI/PhotosUI.h>
#import <VisionKit/VisionKit.h>

#define T(s) NSLocalizedStringFromTable(s, @"Attachments", nil)

@interface BRSAttachmentSources () <PHPickerViewControllerDelegate, UIImagePickerControllerDelegate, UINavigationControllerDelegate,
		UIDocumentPickerDelegate, VNDocumentCameraViewControllerDelegate>
@end

@implementation BRSAttachmentSources {
	BRSAttachmentFilesLoaded _done;
	BRSAttachmentSources *_keep; // itself, while its screen is up
}

+ (BOOL)isAvailable:(BRSAttachmentSource)source {
	switch (source) {
	case BRSAttachmentSourceCamera:
		return [UIImagePickerController isSourceTypeAvailable:UIImagePickerControllerSourceTypeCamera];
	case BRSAttachmentSourceScanner:
		return VNDocumentCameraViewController.isSupported;
	case BRSAttachmentSourcePhotos:
	case BRSAttachmentSourceFiles:
		return YES;
	}
	return NO;
}

- (void)show:(BRSAttachmentSource)source from:(UIViewController *)controller done:(BRSAttachmentFilesLoaded)done {
	_done = [done copy];
	_keep = self;
	// the camera's picker throws where there is no camera
	if (![BRSAttachmentSources isAvailable:source]) {
		[self finish:@[] folders:0 error:nil];
		return;
	}
	UIViewController *vc = nil;
	switch (source) {
	case BRSAttachmentSourcePhotos: {
		// without a library the picker runs out of process: no permission is asked
		PHPickerConfiguration *c = [[PHPickerConfiguration alloc] init];
		c.selectionLimit		 = 0;
		c.selection				 = PHPickerConfigurationSelectionOrdered;
		// JPEG and H.264 rather than HEIF and HEVC: a note is read on Linux too
		c.preferredAssetRepresentationMode = PHPickerConfigurationAssetRepresentationModeCompatible;
		PHPickerViewController *p		   = [[PHPickerViewController alloc] initWithConfiguration:c];
		p.delegate						   = self;
		vc								   = p;
		break;
	}
	case BRSAttachmentSourceCamera: {
		UIImagePickerController *p = [[UIImagePickerController alloc] init];
		p.sourceType			   = UIImagePickerControllerSourceTypeCamera;
		p.mediaTypes			   = @[ UTTypeImage.identifier ];
		p.delegate				   = self;
		vc						   = p;
		break;
	}
	case BRSAttachmentSourceScanner: {
		VNDocumentCameraViewController *p = [[VNDocumentCameraViewController alloc] init];
		p.delegate						  = self;
		vc								  = p;
		break;
	}
	case BRSAttachmentSourceFiles: {
		// copies: the files stay readable after the picker, and are ours to remove
		UIDocumentPickerViewController *p = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[ UTTypeItem ] asCopy:YES];
		p.allowsMultipleSelection		  = YES;
		p.delegate						  = self;
		vc								  = p;
		break;
	}
	}
	[controller presentViewController:vc animated:YES completion:nil];
}

- (void)finish:(NSArray<BRSAttachmentFile *> *)files folders:(NSUInteger)folders error:(NSError *)error {
	BRSAttachmentFilesLoaded done = _done;
	_done						  = nil;
	_keep						  = nil;
	if (done)
		done(files, folders, error);
}


/* ==== the photo library ==== */

- (void)picker:(PHPickerViewController *)picker didFinishPicking:(NSArray<PHPickerResult *> *)results {
	[picker dismissViewControllerAnimated:YES completion:nil];
	NSMutableArray<NSItemProvider *> *providers = [NSMutableArray array];
	for (PHPickerResult *r in results)
		[providers addObject:r.itemProvider];
	BRSLoadAttachmentFiles(providers, ^(NSArray<BRSAttachmentFile *> *files, NSUInteger folders, NSError *error) {
	  [self finish:files folders:folders error:error];
	});
}


/* ==== the camera ==== */

- (void)imagePickerController:(UIImagePickerController *)picker
		didFinishPickingMediaWithInfo:(NSDictionary<UIImagePickerControllerInfoKey, id> *)info {
	[picker dismissViewControllerAnimated:YES completion:nil];
	UIImage *image = info[UIImagePickerControllerOriginalImage];
	// the turn of the camera goes into the JPEG's orientation, as a photo of the library has it
	NSData *jpeg		 = image ? UIImageJPEGRepresentation(image, 0.9) : nil;
	NSError *error		 = nil;
	BRSAttachmentFile *f = jpeg ? BRSAttachmentFileWithData(jpeg, [T(@"Photo") stringByAppendingPathExtension:@"jpg"], &error) : nil;
	[self finish:f ? @[ f ] : @[] folders:0 error:error];
}

- (void)imagePickerControllerDidCancel:(UIImagePickerController *)picker {
	[picker dismissViewControllerAnimated:YES completion:nil];
	[self finish:@[] folders:0 error:nil];
}


/* ==== the document scanner ==== */

// the scanned pages as one PDF: each page as wide as US Letter and as tall as its scan, the
// picture kept as JPEG
static NSData *pdfOfScan(NSArray<UIImage *> *pages) {
	NSMutableData *data		   = [NSMutableData data];
	CGDataConsumerRef consumer = CGDataConsumerCreateWithCFData((__bridge CFMutableDataRef)data);
	CGContextRef ctx		   = consumer ? CGPDFContextCreate(consumer, NULL, NULL) : NULL;
	if (consumer)
		CGDataConsumerRelease(consumer);
	if (!ctx)
		return nil;
	for (UIImage *page in pages) {
		NSData *jpeg		 = UIImageJPEGRepresentation(page, 0.8);
		CGDataProviderRef dp = jpeg ? CGDataProviderCreateWithCFData((__bridge CFDataRef)jpeg) : NULL;
		CGImageRef image	 = dp ? CGImageCreateWithJPEGDataProvider(dp, NULL, true, kCGRenderingIntentDefault) : NULL;
		if (dp)
			CGDataProviderRelease(dp);
		if (!image)
			continue;
		const CGFloat w = 612, h = round(612.0 * CGImageGetHeight(image) / MAX(1, CGImageGetWidth(image)));
		CGRect box = CGRectMake(0, 0, w, h);
		CGPDFContextBeginPage(ctx,
				(__bridge CFDictionaryRef) @{(__bridge NSString *)kCGPDFContextMediaBox : [NSData dataWithBytes:&box length:sizeof box]});
		CGContextDrawImage(ctx, box, image);
		CGPDFContextEndPage(ctx);
		CGImageRelease(image);
	}
	CGPDFContextClose(ctx);
	CGContextRelease(ctx);
	return data.length ? data : nil;
}

- (void)documentCameraViewController:(VNDocumentCameraViewController *)controller didFinishWithScan:(VNDocumentCameraScan *)scan {
	[controller dismissViewControllerAnimated:YES completion:nil];
	NSMutableArray<UIImage *> *pages = [NSMutableArray array];
	for (NSUInteger i = 0; i < scan.pageCount; i++)
		[pages addObject:[scan imageOfPageAtIndex:i]];
	NSString *title = scan.title.length ? scan.title : T(@"Scanned Document");
	NSString *name	= [[title stringByReplacingOccurrencesOfString:@"/" withString:@"-"] stringByAppendingPathExtension:@"pdf"];
	// a few pages take a moment to encode: not on the main thread
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
	  NSData *pdf		   = pdfOfScan(pages);
	  NSError *error	   = nil;
	  BRSAttachmentFile *f = pdf ? BRSAttachmentFileWithData(pdf, name, &error) : nil;
	  dispatch_async(dispatch_get_main_queue(), ^{
		[self finish:f ? @[ f ] : @[] folders:0 error:error];
	  });
	});
}

- (void)documentCameraViewControllerDidCancel:(VNDocumentCameraViewController *)controller {
	[controller dismissViewControllerAnimated:YES completion:nil];
	[self finish:@[] folders:0 error:nil];
}

- (void)documentCameraViewController:(VNDocumentCameraViewController *)controller didFailWithError:(NSError *)error {
	[controller dismissViewControllerAnimated:YES completion:nil];
	[self finish:@[] folders:0 error:error];
}


/* ==== Files ==== */

- (void)documentPicker:(UIDocumentPickerViewController *)controller didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
	NSMutableArray<BRSAttachmentFile *> *files = [NSMutableArray array];
	NSUInteger folders						   = 0;
	NSError *first							   = nil;
	for (NSURL *url in urls) {
		BOOL folder			 = NO;
		NSError *error		 = nil;
		BRSAttachmentFile *f = BRSAttachmentFileTakingURL(url, &folder, &error);
		if (f)
			[files addObject:f];
		else if (folder)
			folders++;
		else if (!first)
			first = error;
	}
	[self finish:files folders:folders error:first];
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController *)controller {
	[self finish:@[] folders:0 error:nil];
}

@end
