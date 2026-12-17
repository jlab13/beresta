#import <XCTest/XCTest.h>

#import "Core/BRSLibrary.h"
#import "Import/BRSAppleNotesImportController.h"
#import "Import/BRSAppleNotesImporter.h"

// the import from Apple Notes without Notes: bodies as notes-export.js gives them, the reader
// fed by a shell instead of osascript, defaults of the test's own
@interface BRSAppleNotesImportTests : XCTestCase
@end

@implementation BRSAppleNotesImportTests {
	NSString *_dir;
	BRSLibrary *_lib;
	NSString *_suite;
	NSUserDefaults *_defaults;
}

- (void)setUp {
	_dir = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	uint8_t key[BRS_KEY_LEN];
	brs_key_generate(key);
	NSError *error = nil;
	_lib		   = [BRSLibrary openAtPath:[_dir stringByAppendingPathComponent:@"lib.db"]
										key:[NSData dataWithBytes:key length:sizeof key]
								 deviceName:@"test"
									  error:&error];
	XCTAssertNotNil(_lib, @"%@", error);
	_suite	  = [@"BerestaTests-" stringByAppendingString:NSUUID.UUID.UUIDString];
	_defaults = [[NSUserDefaults alloc] initWithSuiteName:_suite];
}

- (void)tearDown {
	[_defaults removePersistentDomainForName:_suite];
	[_lib close];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}

static NSString *pngBase64(void) {
	NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
																	pixelsWide:4
																	pixelsHigh:3
																 bitsPerSample:8
															   samplesPerPixel:4
																	  hasAlpha:YES
																	  isPlanar:NO
																colorSpaceName:NSDeviceRGBColorSpace
																   bytesPerRow:0
																  bitsPerPixel:0];
	return [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] base64EncodedStringWithOptions:0];
}

// a body as Notes writes it: divs, a title in h1, a picture as a data: URL, monostyle in tt
static NSString *notesBody(void) {
	return [NSString stringWithFormat:@"<div><h1>Покупки</h1></div><div>молоко <b>2</b> л</div><div><br></div>"
									  @"<ul><li>хліб</li><li>сир</li></ul><div><br></div>"
									  @"<div><img style=\"max-width: 100%%;\" src=\"data:image/png;base64,%@\"><br></div>"
									  @"<div><br></div><div><tt>make test</tt></div>",
			pngBase64()];
}

- (void)testBodyBecomesMarkdown {
	NSMutableArray<BRSNotesImage *> *images = [NSMutableArray array];
	NSString *md							= BRSMarkdownFromNotesHTML(notesBody(), images);
	XCTAssertTrue([md hasPrefix:@"# Покупки\nмолоко **2** л\n\n- хліб\n- сир\n"], @"%@", md);
	XCTAssertEqual(images.count, 1u);
	NSString *line = [NSString stringWithFormat:@"\n%@\n", images.firstObject.placeholder];
	XCTAssertTrue([md containsString:line], @"%@", md);
	XCTAssertTrue([md hasSuffix:@"```\nmake test\n```"], @"%@", md);
	XCTAssertEqualObjects(images[0].mime, @"image/png");
	XCTAssertTrue(images[0].data.length > 8);
	// no formatting: the plain text
	XCTAssertEqualObjects(BRSMarkdownFromNotesHTML(@"<div>just</div><div>words&nbsp;here</div>", nil), @"just\nwords here");
}

- (BRSAppleNote *)note:(NSString *)appleID folder:(NSArray *)folder html:(NSString *)html {
	return [BRSAppleNote noteWithJSON:@{
		@"note" : @{
					@"id" : appleID,
					@"account" : @"iCloud",
					@"folder" : folder,
					@"name" : @"Покупки",
					@"created" : @(1600000000000.0),
					@"modified" : @(1650000000000.0),
					@"locked" : @NO,
					@"html" : html,
					@"attachments" : @[ @{@"name" : @"IMG.png", @"url" : NSNull.null}, @{@"name" : @"Сайт", @"url" : @"https://example.org/"} ],
					}
	}];
}

- (void)testImportKeepsFoldersPicturesAndDates {
	BRSAppleNotesImporter *imp = [[BRSAppleNotesImporter alloc] initWithLibrary:_lib defaults:_defaults];
	NSError *error			   = nil;
	NSString *noteID = [imp importNote:[self note:@"x-coredata://1" folder:@[ @"Робота", @"Проєкти" ] html:notesBody()] error:&error];
	XCTAssertNotNil(noteID, @"%@", error);
	BRSNote *note = [_lib noteWithID:noteID];
	XCTAssertEqual(note.attachmentCount, 1u);
	XCTAssertEqualWithAccuracy(note.created.timeIntervalSince1970, 1600000000.0, 0.001);
	XCTAssertEqualWithAccuracy(note.updated.timeIntervalSince1970, 1650000000.0, 0.001);
	NSString *text = [_lib textOfNote:noteID error:NULL];
	XCTAssertTrue([text containsString:@"](blob:"], @"%@", text);
	XCTAssertFalse([text containsString:@"BRSNOTESIMAGE"], @"%@", text);
	XCTAssertTrue([text hasSuffix:@"[Сайт](https://example.org/)"], @"%@", text);
	BRSFolder *folder = nil;
	for (BRSFolder *f in _lib.folders)
		if ([f.folderID isEqualToString:note.folderID])
			folder = f;
	XCTAssertEqualObjects(folder.name, @"Робота / Проєкти");
	XCTAssertEqual(imp.lostAttachments, 0u); // the picture was the attachment without a URL

	// the default folder of an account is ours; the same folder name is the same folder
	NSString *second = [imp importNote:[self note:@"x-coredata://2" folder:@[] html:@"<div>Друга</div>"] error:&error];
	XCTAssertEqualObjects([_lib noteWithID:second].folderID, @"");
	NSString *third = [imp importNote:[self note:@"x-coredata://3" folder:@[ @"робота", @"проєкти" ] html:@"<div>Третя</div>"]
								error:&error];
	XCTAssertEqualObjects([_lib noteWithID:third].folderID, note.folderID);
	XCTAssertEqual(imp.imported, 3u);
	XCTAssertEqual(imp.lostAttachments, 2u); // their attachment without a URL is a file Notes does not give

	// once only, also for another importer of the same library
	BRSAppleNotesImporter *again = [[BRSAppleNotesImporter alloc] initWithLibrary:_lib defaults:_defaults];
	XCTAssertNil([again importNote:[self note:@"x-coredata://1" folder:@[] html:@"<div>x</div>"] error:&error]);
	XCTAssertEqual(again.again, 1u);
	XCTAssertEqual(again.imported, 0u);
}

- (void)testLockedNotesAreSkipped {
	BRSAppleNotesImporter *imp = [[BRSAppleNotesImporter alloc] initWithLibrary:_lib defaults:_defaults];
	BRSAppleNote *note		   = [self note:@"x-coredata://9" folder:@[] html:@""];
	note.locked				   = YES;
	NSError *error			   = nil;
	XCTAssertNil([imp importNote:note error:&error]);
	XCTAssertNil(error);
	XCTAssertEqual(imp.locked, 1u);
	XCTAssertEqual([_lib noteCountForQuery:nil], 0u);
}

- (void)testNotJSONOfANote {
	XCTAssertNil([BRSAppleNote noteWithJSON:@{@"total" : @3}]);
	XCTAssertNil([BRSAppleNote noteWithJSON:@{@"note" : @{@"name" : @"no id"}}]);
	BRSAppleNote *n = [BRSAppleNote noteWithJSON:@{
		@"note" : @{@"id" : @"a", @"folder" : @[ @1, @"F" ], @"created" : @"soon"}
	}];
	XCTAssertEqualObjects(n.folder, @[ @"F" ]);
	XCTAssertEqual(n.created, 0);
}

// the reader of a command's JSON lines: totals, notes in order, the end
- (NSError *)readFromShell:(NSString *)script total:(NSUInteger *)total notes:(NSMutableArray *)notes {
	BRSAppleNotesReader *r	= [[BRSAppleNotesReader alloc] initWithLaunchPath:@"/bin/sh" arguments:@[ @"-c", script ]];
	__block NSError *result = nil;
	__block BOOL done		= NO;
	r.onTotal				= ^(NSUInteger n) {
	  *total = n;
	};
	r.onNote = ^(NSDictionary *json) {
	  [notes addObject:json];
	};
	r.onDone = ^(NSError *error) {
	  result = error;
	  done	 = YES;
	};
	[r start];
	NSDate *limit = [NSDate dateWithTimeIntervalSinceNow:10];
	while (!done && limit.timeIntervalSinceNow > 0)
		[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
	XCTAssertTrue(done);
	return result;
}

- (void)testReader {
	NSUInteger total	  = 0;
	NSMutableArray *notes = [NSMutableArray array];
	NSError *error		  = [self readFromShell:@"echo '{\"total\": 2}'; echo 'noise'; echo '{\"note\": {\"id\": \"a\"}}'; "
												@"printf '{\"note\": {\"id\": \"b\"}}\\n{\"done\": true}\\n'"
										  total:&total
										  notes:notes];
	XCTAssertNil(error);
	XCTAssertEqual(total, 2u);
	XCTAssertEqualObjects([notes valueForKeyPath:@"note.id"], (@[ @"a", @"b" ]));

	// cut short: an error; refused by Notes: the way to allow it
	[notes removeAllObjects];
	error = [self readFromShell:@"echo '{\"total\": 1}'" total:&total notes:notes];
	XCTAssertNotNil(error);
	error = [self readFromShell:@"echo 'execution error: Not authorized to send Apple events to Notes. (-1743)' >&2; exit 1"
						  total:&total
						  notes:notes];
	XCTAssertTrue([error.localizedRecoverySuggestion containsString:@"Automation"] ||
						  [error.localizedRecoverySuggestion containsString:@"Автоматизація"],
			@"%@", error.localizedRecoverySuggestion);
}

@end
