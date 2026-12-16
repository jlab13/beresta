#import <XCTest/XCTest.h>

#import "Attachments/BRSAttachmentImport.h"
#import "Attachments/BRSAttachmentPresenter.h"
#import "Attachments/BRSAttachmentView.h"
#import "Core/BRSLibrary.h"


/* ==== what the editor does: the text view and the core kept in step (docs/api.md §8) ==== */

@interface BRSTestMirror : NSObject <NSTextStorageDelegate>
@property brs_editor_t *editor;
@property BOOL remote;
@property NSUInteger failures;
@end

@implementation BRSTestMirror

- (void)textStorage:(NSTextStorage *)ts
		didProcessEditing:(NSTextStorageEditActions)mask
					range:(NSRange)range
		   changeInLength:(NSInteger)delta {
	if (!(mask & NSTextStorageEditedCharacters) || self.remote || !self.editor)
		return;
	NSData *ins = [[ts.string substringWithRange:range] dataUsingEncoding:NSUTF8StringEncoding];
	if (brs_editor_replace(self.editor, range.location, range.length - delta, ins.bytes, ins.length) < 0)
		self.failures++;
}

@end

static void remote_edit(void *arg, size_t pos, size_t del, const char *ins, size_t len) {
	NSTextStorage *ts = (__bridge NSTextStorage *)arg;
	BRSTestMirror *m  = (BRSTestMirror *)ts.delegate;
	NSString *s		  = [[NSString alloc] initWithBytes:ins length:len encoding:NSUTF8StringEncoding] ?: @"";
	m.remote		  = YES;
	[ts replaceCharactersInRange:NSMakeRange(pos, del) withString:s];
	m.remote = NO;
}


@interface BRSAttachmentPresenter (Testing)
- (BOOL)insertFiles:(NSArray<NSURL *> *)urls
		 generation:(NSUInteger)generation
			 cursor:(const brs_cursor_t *)cursor
		   position:(NSUInteger)position;
@end


@interface BRSAttachmentPresenterTests : XCTestCase
@end

@implementation BRSAttachmentPresenterTests {
	NSString *_dir;
	BRSLibrary *_lib;
	brs_editor_t *_ed;
	BRSTestMirror *_mirror;
	NSTextStorage *_storage;
	NSLayoutManager *_lm;
	NSTextContainer *_tc;
	NSTextView *_tv;
	BRSAttachmentPresenter *_presenter;
	NSUInteger _changes;
}

- (void)setUp {
	_dir = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	[NSFileManager.defaultManager createDirectoryAtPath:_dir withIntermediateDirectories:YES attributes:nil error:NULL];
	uint8_t key[BRS_KEY_LEN];
	brs_key_generate(key);
	NSError *error = nil;
	_lib		   = [BRSLibrary openAtPath:[_dir stringByAppendingPathComponent:@"lib.db"]
										key:[NSData dataWithBytes:key length:sizeof key]
								 deviceName:@"test"
									  error:&error];
	XCTAssertNotNil(_lib, @"%@", error);
	NSString *note = [_lib createNoteInFolder:nil text:@"Hello\n" error:&error];
	XCTAssertNotNil(note, @"%@", error);
	XCTAssertEqual(brs_editor_open(_lib.handle, note.UTF8String, BRS_UNIT_UTF16, &_ed), BRS_OK);
	const char *text = NULL;
	XCTAssertEqual(brs_editor_text(_ed, &text, NULL), BRS_OK);

	_storage		  = [[NSTextStorage alloc] initWithString:@(text) attributes:@{NSFontAttributeName : [NSFont systemFontOfSize:13]}];
	_mirror			  = [BRSTestMirror new];
	_mirror.editor	  = _ed;
	_storage.delegate = _mirror;
	_lm				  = [NSLayoutManager new];
	_tc				  = [[NSTextContainer alloc] initWithSize:NSMakeSize(400, CGFLOAT_MAX)];
	_tc.widthTracksTextView = YES;
	[_lm addTextContainer:_tc];
	[_storage addLayoutManager:_lm];
	_tv					   = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 400, 600) textContainer:_tc];
	_tv.textContainerInset = NSMakeSize(8, 12);
	brs_editor_on_remote_edit(_ed, remote_edit, (__bridge void *)_storage);

	_presenter				 = [[BRSAttachmentPresenter alloc] initWithLibrary:_lib textView:_tv];
	_presenter.editor		 = _ed;
	__weak typeof(self) weak = self;
	_presenter.noteDidChange = ^{
	  typeof(self) strong = weak;
	  if (strong)
		  strong->_changes++;
	};
	XCTAssertEqual((id)_lm.delegate, (id)_presenter);
}

- (void)tearDown {
	_presenter.editor = NULL;
	_presenter		  = nil;
	brs_editor_close(_ed);
	[_lib close];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}


/* ==== helpers ==== */

- (NSString *)writeImageNamed:(NSString *)name width:(NSInteger)w height:(NSInteger)h {
	NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
																	pixelsWide:w
																	pixelsHigh:h
																 bitsPerSample:8
															   samplesPerPixel:3
																	  hasAlpha:NO
																	  isPlanar:NO
																colorSpaceName:NSDeviceRGBColorSpace
																   bytesPerRow:0
																  bitsPerPixel:0];
	for (NSInteger y = 0; y < h; y += 7)
		for (NSInteger x = 0; x < w; x += 7)
			[rep setColor:[NSColor colorWithDeviceRed:x / (CGFloat)w green:y / (CGFloat)h blue:0.5 alpha:1] atX:x y:y];
	NSString *path = [_dir stringByAppendingPathComponent:name];
	XCTAssertTrue([[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:path atomically:YES]);
	return path;
}

- (NSString *)writeTextNamed:(NSString *)name {
	NSString *path = [_dir stringByAppendingPathComponent:name];
	XCTAssertTrue([@"some notes\n" writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:NULL]);
	return path;
}

- (NSPasteboard *)pasteboardWithFiles:(NSArray<NSString *> *)paths {
	NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
	[pb clearContents];
	NSMutableArray *urls = [NSMutableArray array];
	for (NSString *p in paths)
		[urls addObject:[NSURL fileURLWithPath:p]];
	XCTAssertTrue([pb writeObjects:urls]);
	return pb;
}

- (void)waitForInserting {
	NSDate *limit = [NSDate dateWithTimeIntervalSinceNow:10];
	while (_presenter.isInserting && limit.timeIntervalSinceNow > 0)
		[NSRunLoop.mainRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
	XCTAssertFalse(_presenter.isInserting);
}

// what the editor does after a batch of changes
- (NSArray<NSDictionary *> *)refresh {
	const struct brs_attachment_ref_t *refs = NULL;
	size_t n								= 0;
	XCTAssertEqual(brs_editor_attachments(_ed, &refs, &n), BRS_OK);
	NSMutableArray *out = [NSMutableArray array];
	for (size_t i = 0; i < n; i++)
		[out addObject:@{
			@"range" : [NSValue valueWithRange:NSMakeRange(refs[i].start, refs[i].end - refs[i].start)],
			@"id" : @(refs[i].id),
			@"image" : @(refs[i].image)
		}];
	[_presenter updateWithRefs:refs count:n];
	[_lm ensureLayoutForTextContainer:_tc];
	return out;
}

- (NSString *)coreText {
	const char *text = NULL;
	XCTAssertEqual(brs_editor_text(_ed, &text, NULL), BRS_OK);
	return @(text);
}

- (NSArray<BRSAttachmentView *> *)views {
	NSMutableArray *out = [NSMutableArray array];
	for (NSView *v in _tv.subviews)
		if ([v isKindOfClass:BRSAttachmentView.class])
			[out addObject:v];
	return out;
}

- (BRSAttachmentView *)viewAt:(NSUInteger)index {
	NSRect frame = [_presenter frameOfAttachmentAtIndex:index];
	for (BRSAttachmentView *v in self.views)
		if (NSEqualRects(v.frame, frame) && !v.hidden)
			return v;
	return nil;
}

// the link's characters: one control glyph for the first, null glyphs for the rest
- (void)checkHidden:(NSRange)range {
	NSRange glyphs = [_lm glyphRangeForCharacterRange:range actualCharacterRange:NULL];
	XCTAssertGreaterThan(glyphs.length, 0u);
	NSUInteger controls = 0, nulls = 0;
	for (NSUInteger g = glyphs.location; g < NSMaxRange(glyphs); g++) {
		NSGlyphProperty p = [_lm propertyForGlyphAtIndex:g];
		if (p & NSGlyphPropertyControlCharacter) {
			controls++;
			XCTAssertEqual([_lm characterIndexForGlyphAtIndex:g], range.location);
		} else if (p & NSGlyphPropertyNull)
			nulls++;
	}
	XCTAssertEqual(controls, 1u);
	XCTAssertEqual(nulls, glyphs.length - 1);
}

// plain text: every character but the line breaks has a glyph of its own
- (void)checkShown:(NSRange)range {
	NSRange glyphs = [_lm glyphRangeForCharacterRange:range actualCharacterRange:NULL];
	for (NSUInteger g = glyphs.location; g < NSMaxRange(glyphs); g++) {
		if ([_storage.string characterAtIndex:[_lm characterIndexForGlyphAtIndex:g]] == '\n')
			continue;
		XCTAssertEqual([_lm propertyForGlyphAtIndex:g] & (NSGlyphPropertyNull | NSGlyphPropertyControlCharacter), 0);
	}
}


/* ==== tests ==== */

- (void)testAttachImageAndFile {
	NSString *png	 = [self writeImageNamed:@"photo.png" width:800 height:600];
	NSString *txt	 = [self writeTextNamed:@"notes.txt"];
	NSPasteboard *pb = [self pasteboardWithFiles:@[ png, txt ]];
	XCTAssertTrue([_presenter canInsertFromPasteboard:pb]);
	XCTAssertTrue([_presenter insertFromPasteboard:pb atPosition:6]);
	XCTAssertTrue(_presenter.isInserting);
	[self waitForInserting];
	XCTAssertEqual(_changes, 1u);
	XCTAssertEqual(_mirror.failures, 0u);
	XCTAssertEqualObjects(_storage.string, [self coreText]);
	XCTAssertTrue([_storage.string hasPrefix:@"Hello\n![photo.png](blob:"], @"%@", _storage.string);

	NSArray<NSDictionary *> *refs = [self refresh];
	XCTAssertEqual(refs.count, 2u);
	NSRange image = [refs[0][@"range"] rangeValue], file = [refs[1][@"range"] rangeValue];
	XCTAssertTrue([refs[0][@"image"] boolValue]);
	XCTAssertFalse([refs[1][@"image"] boolValue]);
	XCTAssertEqual(image.location, 6u);
	XCTAssertEqual(file.location, NSMaxRange(image)); // the second after the first
	XCTAssertTrue([[_storage.string substringWithRange:file] hasPrefix:@"[notes.txt](blob:"]);
	XCTAssertEqual(_tv.selectedRange.location, NSMaxRange(file)); // the caret after them

	// the link is atomic: every index inside gives its range
	XCTAssertTrue(NSEqualRanges([_presenter attachmentRangeAtIndex:image.location], image));
	XCTAssertTrue(NSEqualRanges([_presenter attachmentRangeAtIndex:NSMaxRange(image) - 1], image));
	XCTAssertTrue(NSEqualRanges([_presenter attachmentRangeAtIndex:NSMaxRange(image)], file));
	XCTAssertEqual([_presenter attachmentRangeAtIndex:2].location, (NSUInteger)NSNotFound);
	XCTAssertEqual([_presenter attachmentRangeAtIndex:NSMaxRange(file)].location, (NSUInteger)NSNotFound);

	[self checkHidden:image];
	[self checkHidden:file];
	[self checkShown:NSMakeRange(0, 5)];

	// the image fits the container's width (400 - 2 * 8 inset - 2 * 5 padding), keeping its aspect
	NSRect box = [_presenter frameOfAttachmentAtIndex:image.location];
	XCTAssertEqualWithAccuracy(NSWidth(box), 374, 1);
	XCTAssertEqualWithAccuracy(NSHeight(box), 374 * 600.0 / 800, 1);
	XCTAssertLessThanOrEqual(NSMaxX(box), 400 - 8 - 5);
	XCTAssertEqualWithAccuracy(NSMinX(box), 8 + 5, 1); // inset + padding
	NSRect line = [_lm lineFragmentRectForGlyphAtIndex:[_lm glyphIndexForCharacterAtIndex:image.location] effectiveRange:NULL];
	XCTAssertGreaterThanOrEqual(NSHeight(line), NSHeight(box));
	XCTAssertGreaterThanOrEqual(NSMinY(box), NSMinY(line) + 12); // below the line's top (inset 12)
	XCTAssertLessThanOrEqual(NSMaxY(box), NSMaxY(line) + 12 + 1);

	// the chip: on the next line (no room beside the image), under the image
	NSRect chip = [_presenter frameOfAttachmentAtIndex:file.location];
	XCTAssertEqual(NSHeight(chip), 48);
	XCTAssertEqual(NSWidth(chip), 320);
	XCTAssertGreaterThanOrEqual(NSMinY(chip), NSMaxY(box));
	XCTAssertFalse(NSIntersectsRect(box, chip));

	BRSAttachmentView *iv = [self viewAt:image.location], *fv = [self viewAt:file.location];
	XCTAssertNotNil(iv);
	XCTAssertNotNil(fv);
	XCTAssertTrue(iv.image);
	XCTAssertEqual(iv.state, BRSAttachmentViewReady);
	XCTAssertNotNil(iv.picture);
	XCTAssertEqualObjects(fv.name, @"notes.txt");
	XCTAssertNotNil(fv.icon);
	XCTAssertEqual(self.views.count, 2u);

	BRSAttachment *a = [_lib attachmentWithID:refs[0][@"id"] error:NULL];
	XCTAssertEqualObjects(a.mime, @"image/png");
	XCTAssertEqual(a.width, 800u);
	XCTAssertEqual(a.height, 600u);
	XCTAssertTrue(a.local);
	XCTAssertNotNil(a.thumbPath);
	NSBitmapImageRep *thumb = (NSBitmapImageRep *)[NSImageRep imageRepWithContentsOfFile:a.thumbPath];
	XCTAssertNotNil(thumb);
	XCTAssertEqual(MAX(thumb.pixelsWide, thumb.pixelsHigh), 400);
	BRSAttachment *t = [_lib attachmentWithID:refs[1][@"id"] error:NULL];
	XCTAssertEqualObjects(t.mime, @"text/plain");
	XCTAssertEqualObjects(t.name, @"notes.txt");
	XCTAssertNil(t.thumbPath);

	// the selection over a link marks its view
	_tv.selectedRange = image;
	XCTAssertTrue(iv.selected);
	XCTAssertFalse(fv.selected);
	_tv.selectedRange = NSMakeRange(0, 0);
	XCTAssertFalse(iv.selected);

	// a second update with the same links changes nothing
	[self refresh];
	XCTAssertEqual(self.views.count, 2u);
	XCTAssertEqual([self viewAt:image.location], iv);
}

- (void)testEditsAroundTheLinkKeepItInPlace {
	NSString *png = [self writeImageNamed:@"a.png" width:100 height:50];
	XCTAssertTrue([_presenter insertFromPasteboard:[self pasteboardWithFiles:@[ png ]] atPosition:6]);
	[self waitForInserting];
	NSRange image = [[self refresh][0][@"range"] rangeValue];
	NSRect box	  = [_presenter frameOfAttachmentAtIndex:image.location];
	XCTAssertEqual(NSWidth(box), 100); // small: its own size
	XCTAssertEqual(NSHeight(box), 50);

	// typed before it: the link moves at once, before the editor's next update
	[_storage replaceCharactersInRange:NSMakeRange(0, 0) withString:@"Hi "];
	NSRange moved = NSMakeRange(image.location + 3, image.length);
	XCTAssertTrue(NSEqualRanges([_presenter attachmentRangeAtIndex:moved.location], moved));
	[_lm ensureLayoutForTextContainer:_tc];
	[self checkHidden:moved];
	[self checkShown:NSMakeRange(0, 8)];
	XCTAssertTrue(NSEqualRects([_presenter frameOfAttachmentAtIndex:moved.location], box)); // same line, same place

	NSArray *refs = [self refresh];
	XCTAssertEqual(refs.count, 1u);
	XCTAssertTrue(NSEqualRanges([refs[0][@"range"] rangeValue], moved));
	[self checkHidden:moved];

	// two lines before it: it goes down with the text
	[_storage replaceCharactersInRange:NSMakeRange(0, 0) withString:@"one\ntwo\n"];
	[self refresh];
	moved.location += 8;
	NSRect down = [_presenter frameOfAttachmentAtIndex:moved.location];
	XCTAssertEqual(NSMinX(down), NSMinX(box));
	XCTAssertGreaterThan(NSMinY(down), NSMinY(box) + 20);
	[self checkHidden:moved];

	// typed after it: it stays
	[_storage replaceCharactersInRange:NSMakeRange(NSMaxRange(moved), 0) withString:@" tail"];
	[self refresh];
	XCTAssertTrue(NSEqualRects([_presenter frameOfAttachmentAtIndex:moved.location], down));
	XCTAssertEqualObjects(_storage.string, [self coreText]);

	// the whole link deleted: its view goes, nothing is hidden any more
	[_storage replaceCharactersInRange:moved withString:@""];
	XCTAssertEqual([_presenter attachmentRangeAtIndex:moved.location].location, (NSUInteger)NSNotFound);
	XCTAssertEqual([self refresh].count, 0u);
	XCTAssertEqual(self.views.count, 0u);
	[self checkShown:NSMakeRange(0, _storage.length)];
	XCTAssertEqualObjects(_storage.string, [self coreText]);
}

- (void)testBrokenLinkShowsAsText {
	NSString *png = [self writeImageNamed:@"a.png" width:100 height:50];
	XCTAssertTrue([_presenter insertFromPasteboard:[self pasteboardWithFiles:@[ png ]] atPosition:0]);
	[self waitForInserting];
	NSRange image = [[self refresh][0][@"range"] rangeValue];
	// the ")" taken away: no link any more, its text shows
	[_storage replaceCharactersInRange:NSMakeRange(NSMaxRange(image) - 1, 1) withString:@""];
	XCTAssertEqual([self refresh].count, 0u);
	XCTAssertEqual(self.views.count, 0u);
	[self checkShown:NSMakeRange(0, _storage.length)];
}

- (void)testBoxesOnALineWithText {
	// after text on its line, a wide image takes the room left, never past the edge
	NSString *wide = [self writeImageNamed:@"wide.png" width:1000 height:500];
	XCTAssertTrue([_presenter insertFromPasteboard:[self pasteboardWithFiles:@[ wide ]] atPosition:5]);
	[self waitForInserting];
	NSRange image = [[self refresh][0][@"range"] rangeValue];
	XCTAssertEqual(image.location, 5u);
	NSRect box	  = [_presenter frameOfAttachmentAtIndex:image.location];
	CGFloat hello = [@"Hello" sizeWithAttributes:@{NSFontAttributeName : [NSFont systemFontOfSize:13]}].width;
	XCTAssertEqualWithAccuracy(NSMinX(box), 8 + 5 + hello, 1);
	XCTAssertLessThanOrEqual(NSMaxX(box), 400 - 8 - 5);
	XCTAssertGreaterThan(NSWidth(box), 300);
	XCTAssertEqualWithAccuracy(NSHeight(box), NSWidth(box) / 2, 1);
	// the text before it sits on the same baseline, at the box's bottom
	NSUInteger g	 = [_lm glyphIndexForCharacterAtIndex:0];
	CGFloat baseline = _tv.textContainerOrigin.y + NSMinY([_lm lineFragmentRectForGlyphAtIndex:g effectiveRange:NULL]) +
					   [_lm locationForGlyphAtIndex:g].y;
	XCTAssertEqualWithAccuracy(NSMaxY(box), baseline, 1);
}

- (void)testSmallImagesSideBySide {
	NSString *a		 = [self writeImageNamed:@"a.png" width:100 height:50];
	NSString *b		 = [self writeImageNamed:@"b.png" width:120 height:80];
	NSPasteboard *pb = [self pasteboardWithFiles:@[ a, b ]];
	XCTAssertTrue([_presenter insertFromPasteboard:pb atPosition:6]);
	[self waitForInserting];
	NSArray *refs = [self refresh];
	XCTAssertEqual(refs.count, 2u);
	NSRect first  = [_presenter frameOfAttachmentAtIndex:[refs[0][@"range"] rangeValue].location];
	NSRect second = [_presenter frameOfAttachmentAtIndex:[refs[1][@"range"] rangeValue].location];
	XCTAssertEqual(NSMaxX(first), NSMinX(second));
	XCTAssertEqual(NSMaxY(first), NSMaxY(second)); // one baseline
	XCTAssertEqual(NSHeight(second), 80);
}

- (void)testNonContiguousLayout {
	_lm.allowsNonContiguousLayout = YES;
	NSMutableString *text		  = [NSMutableString string];
	for (int i = 0; i < 300; i++)
		[text appendFormat:@"line %d of a long note\n", i];
	[_storage replaceCharactersInRange:NSMakeRange(_storage.length, 0) withString:text];
	NSString *png = [self writeImageNamed:@"a.png" width:100 height:50];
	XCTAssertTrue([_presenter insertFromPasteboard:[self pasteboardWithFiles:@[ png ]] atPosition:_storage.length]);
	[self waitForInserting];
	NSRange image = [[self refresh][0][@"range"] rangeValue];
	NSRect box	  = [_presenter frameOfAttachmentAtIndex:image.location];
	NSRect line	  = [_lm lineFragmentRectForGlyphAtIndex:[_lm glyphIndexForCharacterAtIndex:image.location] effectiveRange:NULL];
	XCTAssertEqualWithAccuracy(NSMaxY(box), _tv.textContainerOrigin.y + NSMaxY(line), 4);
	[self checkHidden:image];

	// an edit far before it: once laid out again, the box follows its line
	[_storage replaceCharactersInRange:NSMakeRange(0, 0) withString:@"new\nlines\n"];
	[self refresh];
	image.location += 10;
	box	 = [_presenter frameOfAttachmentAtIndex:image.location];
	line = [_lm lineFragmentRectForGlyphAtIndex:[_lm glyphIndexForCharacterAtIndex:image.location] effectiveRange:NULL];
	XCTAssertEqualWithAccuracy(NSMaxY(box), _tv.textContainerOrigin.y + NSMaxY(line), 4);
	XCTAssertEqualObjects(_storage.string, [self coreText]);
}

- (void)testUnknownChangeIsHarmless {
	NSString *png = [self writeImageNamed:@"a.png" width:100 height:50];
	XCTAssertTrue([_presenter insertFromPasteboard:[self pasteboardWithFiles:@[ png ]] atPosition:6]);
	[self waitForInserting];
	NSArray *refs = [self refresh];
	NSRect box	  = [_presenter frameOfAttachmentAtIndex:[refs[0][@"range"] rangeValue].location];
	[NSNotificationCenter.defaultCenter
			postNotificationName:BRSLibraryDidChangeNotification
						  object:_lib
						userInfo:@{BRSChangedAttachmentsKey : [NSSet setWithObjects:refs[0][@"id"], @"nope", nil]}];
	[_lm ensureLayoutForTextContainer:_tc];
	XCTAssertTrue(NSEqualRects([_presenter frameOfAttachmentAtIndex:[refs[0][@"range"] rangeValue].location], box));
}

- (NSUInteger)generation {
	return [[_presenter valueForKey:@"_generation"] unsignedIntegerValue];
}

- (void)testFilesChosenForAnotherNoteAreDropped {
	NSURL *txt = [NSURL fileURLWithPath:[self writeTextNamed:@"a.txt"]];
	// the panel was open while the note was closed and another one got the same editor pointer
	NSUInteger chosen = self.generation;
	_presenter.editor = NULL;
	_presenter.editor = _ed;
	XCTAssertNotEqual(self.generation, chosen);
	XCTAssertFalse([_presenter insertFiles:@[ txt ] generation:chosen cursor:NULL position:6]);
	XCTAssertFalse(_presenter.isInserting);
	XCTAssertEqualObjects(_storage.string, @"Hello\n");

	// the same note, read-only (in the trash): nothing either
	_tv.editable = NO;
	XCTAssertFalse([_presenter insertFiles:@[ txt ] generation:self.generation cursor:NULL position:6]);
	XCTAssertFalse([_presenter canInsertFromPasteboard:[self pasteboardWithFiles:@[ txt.path ]]]);
	_tv.editable = YES;

	XCTAssertTrue([_presenter insertFiles:@[ txt ] generation:self.generation cursor:NULL position:6]);
	[self waitForInserting];
	XCTAssertEqual([self refresh].count, 1u);
}

- (void)testQueueStopsWhenTheNoteGoesReadOnly {
	NSString *a = [self writeTextNamed:@"a.txt"], *b = [self writeTextNamed:@"b.txt"];
	NSPasteboard *pb = [self pasteboardWithFiles:@[ a, b ]];
	XCTAssertTrue([_presenter insertFromPasteboard:pb atPosition:6]);
	_tv.editable = NO; // trashed before the first turn
	[self waitForInserting];
	XCTAssertEqualObjects(_storage.string, @"Hello\n");
	XCTAssertEqual(_changes, 0u);
}

- (void)testQueueWaitsForComposition {
	[_tv setSelectedRange:NSMakeRange(5, 0)];
	[_tv setMarkedText:@"ka" selectedRange:NSMakeRange(2, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
	XCTAssertTrue(_tv.hasMarkedText);
	NSString *before = _storage.string;
	NSString *txt	 = [self writeTextNamed:@"a.txt"];
	XCTAssertTrue([_presenter insertFromPasteboard:[self pasteboardWithFiles:@[ txt ]] atPosition:0]);
	[NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.3]];
	XCTAssertTrue(_presenter.isInserting);
	XCTAssertEqualObjects(_storage.string, before); // nothing came in the middle of the composition

	[_tv unmarkText];
	[NSNotificationCenter.defaultCenter postNotificationName:BRSLibraryCompositionDidEndNotification object:_lib];
	[self waitForInserting];
	XCTAssertEqual([self refresh].count, 1u);
	XCTAssertTrue([_storage.string hasPrefix:@"[a.txt](blob:"]);
	XCTAssertEqualObjects(_storage.string, [self coreText]);
}

- (void)testRemoveTemporaryCopies {
	NSString *dir = [[NSTemporaryDirectory() stringByAppendingPathComponent:@"Beresta Open"] stringByAppendingPathComponent:@"x"];
	XCTAssertTrue([NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL]);
	XCTAssertTrue([@"secret" writeToFile:[dir stringByAppendingPathComponent:@"a.txt"]
							  atomically:YES
								encoding:NSUTF8StringEncoding
								   error:NULL]);
	[BRSAttachmentPresenter removeTemporaryCopies];
	XCTAssertFalse([NSFileManager.defaultManager fileExistsAtPath:dir.stringByDeletingLastPathComponent]);
	XCTAssertFalse([NSFileManager.defaultManager fileExistsAtPath:BRSPastedFilesDirectory()]);
}

- (void)testContainerWidthChanges {
	NSString *png = [self writeImageNamed:@"wide.png" width:1000 height:500];
	XCTAssertTrue([_presenter insertFromPasteboard:[self pasteboardWithFiles:@[ png ]] atPosition:6]);
	[self waitForInserting];
	NSRange image = [[self refresh][0][@"range"] rangeValue];
	XCTAssertEqualWithAccuracy(NSWidth([_presenter frameOfAttachmentAtIndex:image.location]), 374, 1);

	[_tv setFrameSize:NSMakeSize(300, 600)];
	[_lm ensureLayoutForTextContainer:_tc];
	NSRect box = [_presenter frameOfAttachmentAtIndex:image.location];
	XCTAssertEqualWithAccuracy(NSWidth(box), 300 - 16 - 10, 1);
	XCTAssertLessThanOrEqual(NSMaxX(box), 300 - 8 - 5);
	XCTAssertEqualWithAccuracy(NSHeight(box), NSWidth(box) / 2, 1);

	[_tv setFrameSize:NSMakeSize(1400, 600)];
	[_lm ensureLayoutForTextContainer:_tc];
	box = [_presenter frameOfAttachmentAtIndex:image.location];
	XCTAssertEqual(NSWidth(box), 1000); // never wider than the image
	XCTAssertEqual(NSHeight(box), 500);
}

- (void)testPasteboardKinds {
	NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
	[pb clearContents];
	XCTAssertFalse([_presenter canInsertFromPasteboard:pb]);

	[pb clearContents];
	[pb setString:@"just text" forType:NSPasteboardTypeString];
	XCTAssertFalse([_presenter canInsertFromPasteboard:pb]);

	NSString *png	= [self writeImageNamed:@"p.png" width:64 height:32];
	NSData *pngData = [NSData dataWithContentsOfFile:png];
	NSData *tiff	= [[NSImage alloc] initWithContentsOfFile:png].TIFFRepresentation;

	// text with a picture of itself (Word, Pages) is text
	[pb clearContents];
	[pb setString:@"a table" forType:NSPasteboardTypeString];
	[pb setData:tiff forType:NSPasteboardTypeTIFF];
	XCTAssertFalse([_presenter canInsertFromPasteboard:pb]);

	[pb clearContents];
	[pb setData:tiff forType:NSPasteboardTypeTIFF];
	XCTAssertTrue([_presenter canInsertFromPasteboard:pb]);

	[pb clearContents];
	[pb setData:pngData forType:NSPasteboardTypePNG];
	XCTAssertTrue([_presenter canInsertFromPasteboard:pb]);

	XCTAssertTrue([_presenter canInsertFromPasteboard:[self pasteboardWithFiles:@[ png ]]]);

	// no note: nothing to insert into
	_presenter.editor = NULL;
	XCTAssertFalse([_presenter canInsertFromPasteboard:pb]);
	XCTAssertFalse([_presenter insertFromPasteboard:pb atPosition:0]);
	_presenter.editor = _ed;

	// pasted image data becomes a PNG file named "Image.png" (in the app's language)
	XCTAssertTrue([_presenter insertFromPasteboard:pb atPosition:0]);
	[self waitForInserting];
	NSArray *refs = [self refresh];
	XCTAssertEqual(refs.count, 1u);
	XCTAssertTrue([refs[0][@"image"] boolValue]);
	BRSAttachment *a = [_lib attachmentWithID:refs[0][@"id"] error:NULL];
	NSString *pasted = [NSLocalizedStringFromTable(@"Image", @"Attachments", nil) stringByAppendingPathExtension:@"png"];
	XCTAssertEqualObjects(a.name, pasted);
	XCTAssertEqualObjects(a.mime, @"image/png");
	XCTAssertEqual(a.width, 64u);
	XCTAssertEqual(a.height, 32u);
	XCTAssertNotNil(a.thumbPath);
	NSString *prefix = [NSString stringWithFormat:@"![%@](blob:", pasted];
	XCTAssertTrue([_storage.string hasPrefix:prefix]);

	// a copied link is pasted as its text: the same attachment, no new file
	NSRange range = [refs[0][@"range"] rangeValue];
	[pb clearContents];
	[pb setString:[_storage.string substringWithRange:range] forType:BRSAttachmentLinkPasteboardType];
	XCTAssertTrue([_presenter canInsertFromPasteboard:pb]);
	XCTAssertTrue([_presenter insertFromPasteboard:pb atPosition:_storage.length]);
	refs = [self refresh];
	XCTAssertEqual(refs.count, 2u);
	XCTAssertEqualObjects(refs[0][@"id"], refs[1][@"id"]);
	XCTAssertEqualObjects(_storage.string, [self coreText]);
	XCTAssertEqual(self.views.count, 2u);
}

- (void)testUnknownAttachmentIsAPlaceholder {
	// another device's attachment, before sync: the link is there, the library knows nothing
	NSString *link = @"![holiday](blob:0123456789abcdef0123456789abcdef)";
	[_storage replaceCharactersInRange:NSMakeRange(6, 0) withString:link];
	XCTAssertEqualObjects(_storage.string, [self coreText]);
	NSArray *refs = [self refresh];
	XCTAssertEqual(refs.count, 1u);
	NSRange range = [refs[0][@"range"] rangeValue];
	XCTAssertEqual(range.length, link.length);
	[self checkHidden:range];
	NSRect box = [_presenter frameOfAttachmentAtIndex:range.location];
	XCTAssertEqual(NSWidth(box), 240);
	XCTAssertEqual(NSHeight(box), 160);
	BRSAttachmentView *v = [self viewAt:range.location];
	XCTAssertEqual(v.state, BRSAttachmentViewUnknown);
	XCTAssertEqualObjects(v.name, @"holiday");
	XCTAssertNil(v.picture);

	// a file link too: a chip
	[_storage replaceCharactersInRange:NSMakeRange(_storage.length, 0) withString:@"\n[report.pdf](blob:fedcba9876543210fedcba9876543210)"];
	refs = [self refresh];
	XCTAssertEqual(refs.count, 2u);
	NSRange file = [refs[1][@"range"] rangeValue];
	XCTAssertEqual(NSHeight([_presenter frameOfAttachmentAtIndex:file.location]), 48);
	XCTAssertEqualObjects([self viewAt:file.location].name, @"report.pdf");
	XCTAssertEqual([self viewAt:file.location].state, BRSAttachmentViewUnknown);
}

- (void)testNoteSwitchClearsTheViews {
	NSString *png = [self writeImageNamed:@"a.png" width:100 height:50];
	XCTAssertTrue([_presenter insertFromPasteboard:[self pasteboardWithFiles:@[ png ]] atPosition:0]);
	[self waitForInserting];
	XCTAssertEqual([self refresh].count, 1u);
	XCTAssertEqual(self.views.count, 1u);
	_presenter.editor = NULL;
	XCTAssertEqual(self.views.count, 0u);
	XCTAssertEqual([_presenter attachmentRangeAtIndex:0].location, (NSUInteger)NSNotFound);
	[_presenter updateWithRefs:NULL count:0];
	XCTAssertFalse([_presenter clickAtCharacterIndex:0]);
	[_lm ensureLayoutForTextContainer:_tc];
	[self checkShown:NSMakeRange(0, _storage.length)];
	_presenter.editor = _ed;
}

- (void)testFolderIsNotAttached {
	NSString *folder = [_dir stringByAppendingPathComponent:@"folder"];
	[NSFileManager.defaultManager createDirectoryAtPath:folder withIntermediateDirectories:NO attributes:nil error:NULL];
	NSPasteboard *pb = [self pasteboardWithFiles:@[ folder ]];
	XCTAssertTrue([_presenter insertFromPasteboard:pb atPosition:0]); // handled: an alert says why
	XCTAssertFalse(_presenter.isInserting);
	XCTAssertEqualObjects(_storage.string, @"Hello\n");
}

@end
