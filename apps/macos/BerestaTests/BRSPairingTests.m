#import <XCTest/XCTest.h>

#import "BRSSyncTestSupport.h"
#import "Sync/BRSPairing.h"

@interface BRSPairingTests : XCTestCase
@end

@implementation BRSPairingTests

- (void)testRecoveryKey {
	NSData *key	   = BRSTestKey();
	NSString *text = [BRSPairing recoveryKeyForKey:key];
	XCTAssertEqual(text.length, (NSUInteger)BRS_RECOVERY_LEN);
	NSError *error = nil;
	NSString *uri  = @"x";
	XCTAssertEqualObjects([BRSPairing keyFromText:text storageURI:&uri error:&error], key);
	XCTAssertNil(uri);
	// typed by hand: lower case, spaces, no dashes
	NSString *typed = [[text stringByReplacingOccurrencesOfString:@"-" withString:@" "] lowercaseString];
	XCTAssertEqualObjects([BRSPairing keyFromText:typed storageURI:NULL error:&error], key);

	// a typo
	unichar c	   = [text characterAtIndex:3];
	NSString *typo = [text stringByReplacingCharactersInRange:NSMakeRange(3, 1) withString:c == 'A' ? @"B" : @"A"];
	XCTAssertNil([BRSPairing keyFromText:typo storageURI:NULL error:&error]);
	XCTAssertEqual(error.code, BRS_ERR_INVALID);
	XCTAssertTrue([error.localizedDescription length] > 0);
	XCTAssertNil([BRSPairing keyFromText:@"  " storageURI:NULL error:&error]);
}

- (void)testPairingText {
	NSData *key	   = BRSTestKey();
	NSString *text = [BRSPairing pairingTextForKey:key storageURI:@"webdavs://me:secret@dav.example.com/remote.php/dav/files/me/Beresta"];
	XCTAssertTrue([text hasPrefix:@"beresta:1:"]);
	XCTAssertFalse([text containsString:@"secret"]);
	NSString *uri	 = nil;
	NSError *error	 = nil;
	NSString *pasted = [NSString stringWithFormat:@"\n %@ \n", text];
	XCTAssertEqualObjects([BRSPairing keyFromText:pasted storageURI:&uri error:&error], key);
	XCTAssertEqualObjects(uri, @"webdavs://dav.example.com/remote.php/dav/files/me/Beresta");

	// the key only: sync off on the other device
	text = [BRSPairing pairingTextForKey:key storageURI:nil];
	XCTAssertEqualObjects([BRSPairing keyFromText:text storageURI:&uri error:&error], key);
	XCTAssertEqualObjects(uri, @"");

	// damaged, not ours, newer
	XCTAssertNil([BRSPairing keyFromText:[text substringToIndex:30] storageURI:&uri error:&error]);
	XCTAssertEqual(error.code, BRS_ERR_INVALID);
	XCTAssertNil([BRSPairing keyFromText:@"beresta:9:ABC" storageURI:&uri error:&error]);
	XCTAssertEqual(error.code, BRS_ERR_VERSION);
	XCTAssertNil([BRSPairing keyFromText:@"https://example.com" storageURI:&uri error:&error]);
	XCTAssertEqual(error.code, BRS_ERR_INVALID);
}

- (void)testQRCodeRoundTrip {
	NSData *key	   = BRSTestKey();
	NSString *text = [BRSPairing pairingTextForKey:key
										storageURI:@"s3://notes/beresta?endpoint=https%3A%2F%2Facc.r2.cloudflarestorage.com&region=auto"];
	NSImage *qr	   = [BRSPairing QRCodeForText:text size:220];
	XCTAssertNotNil(qr);
	XCTAssertLessThanOrEqual(qr.size.width, 220);
	XCTAssertGreaterThan(qr.size.width, 110);
	// whole pixels per module: twice the points, square
	CGImageRef cg = [qr CGImageForProposedRect:NULL context:nil hints:nil];
	XCTAssertEqual(CGImageGetWidth(cg), (size_t)(qr.size.width * 2));
	XCTAssertEqual(CGImageGetWidth(cg), CGImageGetHeight(cg));
	XCTAssertEqualObjects([BRSPairing textOfQRCodeInImage:qr], text);

	// a screenshot of it, drawn larger and smoothly on a grey window
	NSImage *shot		  = [NSImage imageWithSize:NSMakeSize(600, 500)
										   flipped:NO
									drawingHandler:^BOOL(NSRect r) {
							  [NSColor.windowBackgroundColor setFill];
							  NSRectFill(r);
							  [qr drawInRect:NSMakeRect(130, 70, 330, 330)];
							  return YES;
									}];
	NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithCGImage:[shot CGImageForProposedRect:NULL context:nil hints:nil]];
	NSImage *png		  = [[NSImage alloc] initWithData:[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}]];
	XCTAssertEqualObjects([BRSPairing textOfQRCodeInImage:png], text);

	NSImage *blank = [NSImage imageWithSize:NSMakeSize(100, 100)
									flipped:NO
							 drawingHandler:^BOOL(NSRect r) {
							   [NSColor.whiteColor setFill];
							   NSRectFill(r);
							   return YES;
							 }];
	XCTAssertNil([BRSPairing textOfQRCodeInImage:blank]);
}

@end
