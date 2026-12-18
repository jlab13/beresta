#import "Sync/BRSPairing.h"

#import <CoreImage/CoreImage.h>

#include <beresta/beresta.h>

#import "Core/BRSLibrary.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)


static NSError *pairingError(int rc, BOOL pairing) {
	NSString *msg;
	if (rc == BRS_ERR_VERSION)
#if TARGET_OS_OSX
		msg = T(@"This code was made by a newer version of Beresta. Update the app on this Mac.");
#else
		msg = UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad
					  ? T(@"This code was made by a newer version of Beresta. Update the app on this iPad.")
					  : T(@"This code was made by a newer version of Beresta. Update the app on this iPhone.");
#endif
	else if (pairing)
		msg = T(@"This is not a Beresta code, or it is damaged or cut short.");
	else
		msg = T(@"The recovery key has a typo. Check it and try again.");
	return [NSError errorWithDomain:BRSErrorDomain code:rc userInfo:@{NSLocalizedDescriptionKey : msg}];
}


@implementation BRSPairing

/* ==== texts ==== */

+ (NSString *)recoveryKeyForKey:(NSData *)key {
	char text[BRS_RECOVERY_LEN + 1];
	if (key.length != BRS_KEY_LEN || brs_key_to_recovery(key.bytes, text, sizeof text) < 0)
		return @"";
	NSString *s = [NSString stringWithUTF8String:text];
	memset_s(text, sizeof text, 0, sizeof text);
	return s;
}

+ (NSString *)pairingTextForKey:(NSData *)key storageURI:(NSString *)uri {
	if (key.length != BRS_KEY_LEN)
		return @"";
	const char *u	 = uri.length ? uri.UTF8String : NULL;
	const size_t cap = 67 + 3 * (u ? strlen(u) : 0) + 1;
	char *text		 = malloc(cap);
	if (!text)
		return @"";
	NSString *s = brs_pairing_encode(key.bytes, u, text, cap) < 0 ? @"" : [NSString stringWithUTF8String:text];
	memset_s(text, cap, 0, cap);
	free(text);
	return s;
}

+ (NSData *)keyFromText:(NSString *)text storageURI:(NSString **)uri error:(NSError **)error {
	NSString *t = [text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
	uint8_t key[BRS_KEY_LEN];
	if (uri)
		*uri = nil;
	if ([t.lowercaseString hasPrefix:@"beresta:"]) {
		const char *c	 = t.UTF8String;
		const size_t cap = strlen(c) + 1; // the URI is never longer than its encoding
		char *u			 = malloc(cap);
		if (!u)
			return nil;
		const int rc = brs_pairing_decode(c, key, u, cap);
		if (rc < 0) {
			free(u);
			if (error)
				*error = pairingError(rc, YES);
			return nil;
		}
		if (uri)
			*uri = [NSString stringWithUTF8String:u] ?: @"";
		free(u);
	} else {
		const int rc = t.length ? brs_key_from_recovery(t.UTF8String, key) : BRS_ERR_INVALID;
		if (rc < 0) {
			if (error)
				*error = pairingError(rc, NO);
			return nil;
		}
	}
	NSData *data = [NSData dataWithBytes:key length:sizeof key];
	memset_s(key, sizeof key, 0, sizeof key);
	return data;
}


/* ==== QR codes ==== */

+ (BRSImage *)QRCodeForText:(NSString *)text size:(CGFloat)size {
	CIFilter *f = [CIFilter filterWithName:@"CIQRCodeGenerator"];
	[f setValue:[text dataUsingEncoding:NSUTF8StringEncoding] forKey:@"inputMessage"];
	[f setValue:@"M" forKey:@"inputCorrectionLevel"];
	CIImage *code = f.outputImage;
	if (!code || code.extent.size.width < 1)
		return nil;
	// whole pixels per module for a 2x screen, and the point size that shows them 1:1
	const CGFloat modules = code.extent.size.width;
	const CGFloat scale	  = MAX(1, floor(size * 2 / modules));
	CIImage *big		  = [[code imageBySamplingNearest] imageByApplyingTransform:CGAffineTransformMakeScale(scale, scale)];
	CIContext *ctx		  = [CIContext contextWithOptions:@{kCIContextUseSoftwareRenderer : @NO}];
	CGImageRef cg		  = [ctx createCGImage:big fromRect:big.extent];
	if (!cg)
		return nil;
#if TARGET_OS_OSX
	NSImage *image = [[NSImage alloc] initWithCGImage:cg size:NSMakeSize(modules * scale / 2, modules * scale / 2)];
#else
	UIImage *image = [UIImage imageWithCGImage:cg scale:2 orientation:UIImageOrientationUp];
#endif
	CGImageRelease(cg);
	return image;
}

+ (NSString *)textOfQRCodeInImage:(BRSImage *)image {
#if TARGET_OS_OSX
	CGImageRef cg = [image CGImageForProposedRect:NULL context:nil hints:nil];
#else
	CGImageRef cg = image.CGImage;
#endif
	if (!cg)
		return nil;
	// on white with a margin: a tightly cropped screenshot has no quiet zone around the code
	const size_t w = CGImageGetWidth(cg), h = CGImageGetHeight(cg), m = MAX(w, h) / 8 + 8;
	CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
	CGContextRef bm		= CGBitmapContextCreate(NULL, w + 2 * m, h + 2 * m, 8, 0, rgb, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
	CGColorSpaceRelease(rgb);
	if (!bm)
		return nil;
	CGContextSetRGBFillColor(bm, 1, 1, 1, 1);
	CGContextFillRect(bm, CGRectMake(0, 0, w + 2 * m, h + 2 * m));
	CGContextDrawImage(bm, CGRectMake(m, m, w, h), cg);
	CGImageRef padded = CGBitmapContextCreateImage(bm);
	CGContextRelease(bm);
	if (!padded)
		return nil;
	CIDetector *detector = [CIDetector detectorOfType:CIDetectorTypeQRCode
											  context:nil
											  options:@{CIDetectorAccuracy : CIDetectorAccuracyHigh}];
	NSArray *features	 = [detector featuresInImage:[CIImage imageWithCGImage:padded]];
	CGImageRelease(padded);
	for (CIFeature *f in features)
		if ([f isKindOfClass:CIQRCodeFeature.class] && ((CIQRCodeFeature *)f).messageString.length)
			return ((CIQRCodeFeature *)f).messageString;
	return nil;
}

@end
