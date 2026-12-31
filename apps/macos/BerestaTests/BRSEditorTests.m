#import <XCTest/XCTest.h>

#import "App/BRSActions.h"
#import "Attachments/BRSAttachmentImport.h"
#import "Core/BRSLibrary.h"
#import "Editor/BRSEditorLayoutManager.h"
#import "Editor/BRSEditorStyle.h"
#import "Editor/BRSEditorTextView.h"
#import "Editor/BRSEditorViewController.h"

// the editor view controller off screen, kept in step with the core: the view's text is always
// the core's (docs/api.md §8)
// a drop of things on a pasteboard of its own (never the user's)
@interface BRSFakeDrop : NSObject
@property NSPasteboard *draggingPasteboard;
@end

@implementation BRSFakeDrop
@end

@interface BRSEditorGoneRecorder : NSObject <BRSEditorViewControllerDelegate>
@property NSUInteger calls;
@end

@implementation BRSEditorGoneRecorder
- (void)editorViewControllerNoteDidGoAway:(BRSEditorViewController *)editor {
	self.calls++;
}
@end

@interface BRSEditorTests : XCTestCase
@end

@implementation BRSEditorTests {
	NSString *_dir;
	BRSLibrary *_lib;
	NSMutableArray<NSWindow *> *_windows;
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
	_windows = [NSMutableArray array];
}

- (void)tearDown {
	for (NSWindow *w in _windows) {
		((BRSEditorViewController *)w.contentViewController).noteID = nil;
		w.contentViewController										= nil;
		[w close];
	}
	[_windows removeAllObjects];
	[self spin];
	[_lib close];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}

// a few turns of the run loop: batches end on the next one
- (void)spin {
	[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
}

- (NSString *)noteWithText:(NSString *)text {
	NSError *error = nil;
	NSString *note = [_lib createNoteInFolder:nil text:text error:&error];
	XCTAssertNotNil(note, @"%@", error);
	return note;
}

// an editor in a window that is never shown, its text view the first responder
- (BRSEditorViewController *)editorOn:(NSString *)note {
	BRSEditorViewController *vc = [[BRSEditorViewController alloc] initWithLibrary:_lib];
	NSWindow *w					= [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 600, 500)
															  styleMask:NSWindowStyleMaskTitled
																backing:NSBackingStoreBuffered
																  defer:YES];
	w.releasedWhenClosed		= NO;
	w.contentViewController		= vc;
	vc.noteID					= note;
	[w makeFirstResponder:vc.textView];
	[_windows addObject:w];
	return vc;
}

- (NSString *)coreText:(NSString *)note {
	return [_lib textOfNote:note error:NULL];
}

// the core's text of an open note is saved on every edit: compare it with the view
- (void)assertInStep:(BRSEditorViewController *)vc note:(NSString *)note {
	XCTAssertEqualObjects(vc.textView.string, [self coreText:note]);
}

- (void)type:(NSString *)s in:(BRSEditorViewController *)vc {
	[vc.textView insertText:s replacementRange:NSMakeRange(NSNotFound, 0)];
}

- (void)testTypingKeepsTheCoreInStep {
	NSString *note				= [self noteWithText:@""];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	XCTAssertTrue(tv.isEditable);
	[self type:@"Привіт" in:vc];
	[self type:@" 👋🏽 " in:vc];
	[self type:@"світ 🇺🇦!" in:vc];
	[self assertInStep:vc note:note];
	XCTAssertEqualObjects(tv.string, @"Привіт 👋🏽 світ 🇺🇦!");

	// replace a word, delete the emoji with its skin tone, edit through the storage
	NSRange r = [tv.string rangeOfString:@"світ"];
	[tv insertText:@"друже" replacementRange:r];
	[self assertInStep:vc note:note];
	r = [tv.string rangeOfString:@"👋🏽"];
	[tv setSelectedRange:r];
	[tv deleteBackward:nil];
	[self assertInStep:vc note:note];
	XCTAssertEqualObjects(tv.string, @"Привіт  друже 🇺🇦!");
	[tv.textStorage replaceCharactersInRange:NSMakeRange(0, 0) withString:@"# "];
	[tv setSelectedRange:NSMakeRange(tv.string.length, 0)];
	[tv deleteBackward:nil];
	[self assertInStep:vc note:note];
	XCTAssertEqualObjects(tv.string, @"# Привіт  друже 🇺🇦");
	// several edits in one batch of the storage: one replacement in the core
	[tv.textStorage beginEditing];
	[tv.textStorage replaceCharactersInRange:NSMakeRange(0, 2) withString:@""];
	[tv.textStorage replaceCharactersInRange:NSMakeRange(tv.textStorage.length, 0) withString:@"\nдругий рядок"];
	[tv.textStorage endEditing];
	[self spin];
	[self assertInStep:vc note:note];
}

- (void)testSecondEditorGetsRemoteEdits {
	NSString *note			   = [self noteWithText:@"abc"];
	BRSEditorViewController *a = [self editorOn:note];
	BRSEditorViewController *b = [self editorOn:note];
	// b's caret at its end: text a inserts right there goes after it, text before moves it
	[b.textView setSelectedRange:NSMakeRange(3, 0)];
	[a.textView setSelectedRange:NSMakeRange(3, 0)];
	[self type:@"💡d" in:a];
	XCTAssertEqualObjects(b.textView.string, @"abc💡d");
	[a.textView setSelectedRange:NSMakeRange(0, 0)];
	[self type:@"Ї" in:a];
	XCTAssertEqualObjects(b.textView.string, @"Їabc💡d");
	[self spin];
	XCTAssertEqual(b.textView.selectedRange.location, 4u);
	XCTAssertEqual(b.textView.selectedRange.length, 0u);
	[self assertInStep:b note:note];

	// and back
	[b.textView setSelectedRange:NSMakeRange(b.textView.string.length, 0)];
	[self type:@" кінець" in:b];
	XCTAssertEqualObjects(a.textView.string, @"Їabc💡d кінець");
	[self spin];
	[self assertInStep:a note:note];
}

- (void)testUndoRedo {
	NSString *note				= [self noteWithText:@"один"];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	XCTAssertFalse(tv.allowsUndo);
	[tv setSelectedRange:NSMakeRange(4, 0)];
	[self type:@" два" in:vc];
	NSMenuItem *undo = [[NSMenuItem alloc] initWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@""];
	NSMenuItem *redo = [[NSMenuItem alloc] initWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@""];
	XCTAssertTrue([(id)vc validateMenuItem:undo]);
	XCTAssertFalse([(id)vc validateMenuItem:redo]);
	[(id<BRSActions>)vc undo:nil];
	XCTAssertEqualObjects(tv.string, @"один");
	XCTAssertEqual(tv.selectedRange.location, 4u);
	[self assertInStep:vc note:note];
	XCTAssertTrue([(id)vc validateMenuItem:redo]);
	[(id<BRSActions>)vc redo:nil];
	XCTAssertEqualObjects(tv.string, @"один два");
	XCTAssertEqualObjects([tv.string substringWithRange:tv.selectedRange], @" два");
	[self assertInStep:vc note:note];
	// the text view hands undo: to the core as well (the Edit menu goes to the first responder)
	[tv doCommandBySelector:@selector(undo:)];
	XCTAssertEqualObjects(tv.string, @"один");
}

- (void)testReturnContinuesAList {
	NSString *note				= [self noteWithText:@"- [ ] хліб"];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	[tv setSelectedRange:NSMakeRange(tv.string.length, 0)];
	[tv doCommandBySelector:@selector(insertNewline:)];
	XCTAssertEqualObjects(tv.string, @"- [ ] хліб\n- [ ] ");
	XCTAssertEqual(tv.selectedRange.location, tv.string.length);
	[self type:@"молоко" in:vc];
	[self assertInStep:vc note:note];
	// a plain line: the view breaks it itself
	NSString *plain				= [self noteWithText:@"текст"];
	BRSEditorViewController *pv = [self editorOn:plain];
	[pv.textView setSelectedRange:NSMakeRange(2, 3)];
	[pv.textView doCommandBySelector:@selector(insertNewline:)];
	XCTAssertEqualObjects(pv.textView.string, @"те\n");
	[self assertInStep:pv note:plain];
}

- (void)testTabIndentsAListItem {
	NSString *list				= @"- один\n- два";
	NSString *note				= [self noteWithText:list];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	[tv setSelectedRange:NSMakeRange([list rangeOfString:@"два"].location, 0)];
	[tv doCommandBySelector:@selector(insertTab:)];
	XCTAssertNotEqualObjects(tv.string, list);
	XCTAssertTrue([tv.string hasSuffix:@"- два"]);
	XCTAssertFalse([tv.string containsString:@"\t"]);
	XCTAssertEqualObjects([tv.string substringFromIndex:tv.selectedRange.location], @"два");
	[self assertInStep:vc note:note];
	[tv doCommandBySelector:@selector(insertBacktab:)];
	XCTAssertEqualObjects(tv.string, list);
	// outside a list Tab is a tab, typed by the view
	[tv setSelectedRange:NSMakeRange(0, 0)];
	[(id<BRSActions>)vc formatDashedList:nil]; // "- " off
	[tv setSelectedRange:NSMakeRange(0, 0)];
	[tv doCommandBySelector:@selector(insertTab:)];
	XCTAssertTrue([tv.string hasPrefix:@"\tодин"]);
	[self assertInStep:vc note:note];
}

// Shift-Tab: an item moves out and stays there at the outermost level; outside a list it asks for
// the note list, which this window (as a note's own) has not
- (void)testShiftTabOutsideAListKeepsTheText {
	NSString *text				= @"- один\n\nдва";
	NSString *note				= [self noteWithText:text];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	for (NSNumber *at in @[ @3, @(text.length) ]) {
		[tv setSelectedRange:NSMakeRange(at.unsignedIntegerValue, 0)];
		[tv doCommandBySelector:@selector(insertBacktab:)];
		XCTAssertEqualObjects(tv.string, text);
		XCTAssertEqual(tv.window.firstResponder, tv);
	}
	[self assertInStep:vc note:note];
}

// a marker cut by another attribute gets one bullet, not one at each part
- (void)testABulletIsDrawnOnce {
	NSTextStorage *ts = [[NSTextStorage alloc] initWithString:@"ab* cd"];
	NSFont *font	  = [NSFont systemFontOfSize:15];
	[ts addAttribute:BRSConcealAttribute value:@(BRS_CONCEAL_BULLET) range:NSMakeRange(2, 2)];
	[ts addAttribute:NSForegroundColorAttributeName value:NSColor.redColor range:NSMakeRange(3, 2)];
	const NSUInteger chars[6] = {0, 1, 2, 3, 4, 5};
	CGGlyph glyphs[6]		  = {0};
	NSGlyphProperty props[6]  = {0};
	XCTAssertTrue(BRSEditorConcealGlyphs(ts, chars, 6, font, glyphs, props));
	for (int i = 0; i < 6; i++)
		XCTAssertEqual(glyphs[i] != 0, i == 2, @"%d", i);
	// a chunk of glyphs that begins inside the marker
	glyphs[2] = 0;
	XCTAssertFalse(BRSEditorConcealGlyphs(ts, chars + 3, 3, font, glyphs + 3, props + 3));
}

// Notes' two unordered lists: Shift-Cmd-7 "* ", Shift-Cmd-8 "- "; the other one changes the marker
- (void)testBulletedAndDashedLists {
	NSString *note				= [self noteWithText:@"один\nдва"];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	[tv setSelectedRange:NSMakeRange(0, tv.string.length)];
	[(id<BRSActions>)vc formatBulletList:nil];
	XCTAssertEqualObjects(tv.string, @"* один\n* два");
	[(id<BRSActions>)vc formatDashedList:nil];
	XCTAssertEqualObjects(tv.string, @"- один\n- два");
	[(id<BRSActions>)vc formatDashedList:nil];
	XCTAssertEqualObjects(tv.string, @"один\nдва");
	[self assertInStep:vc note:note];
}

- (void)testFormatWrapsAndStylesBold {
	NSString *note				= [self noteWithText:@"дуже важливо"];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	[tv setSelectedRange:[tv.string rangeOfString:@"важливо"]];
	[(id<BRSActions>)vc formatBold:nil];
	XCTAssertEqualObjects(tv.string, @"дуже **важливо**");
	XCTAssertEqualObjects([tv.string substringWithRange:tv.selectedRange], @"важливо");
	[self assertInStep:vc note:note];
	NSFont *bold = [tv.textStorage attribute:NSFontAttributeName atIndex:[tv.string rangeOfString:@"важливо"].location effectiveRange:NULL];
	NSFont *plain = [tv.textStorage attribute:NSFontAttributeName atIndex:0 effectiveRange:NULL];
	XCTAssertTrue(bold.fontDescriptor.symbolicTraits & NSFontDescriptorTraitBold);
	XCTAssertFalse(plain.fontDescriptor.symbolicTraits & NSFontDescriptorTraitBold);
	// the markers are dimmed, not hidden
	NSColor *marker = [tv.textStorage attribute:NSForegroundColorAttributeName
										atIndex:[tv.string rangeOfString:@"**"].location
								 effectiveRange:NULL];
	XCTAssertEqualObjects(marker, NSColor.tertiaryLabelColor);

	// typed Markdown is styled on the next turn
	[tv setSelectedRange:NSMakeRange(tv.string.length, 0)];
	[self type:@"\n# Заголовок" in:vc];
	[self spin];
	NSFont *heading = [tv.textStorage attribute:NSFontAttributeName atIndex:tv.string.length - 1 effectiveRange:NULL];
	XCTAssertGreaterThan(heading.pointSize, plain.pointSize);
	// the size follows Format > Font
	NSString *key = @"BRSEditorFontSize";
	id saved	  = [NSUserDefaults.standardUserDefaults objectForKey:key];
	[(id<BRSActions>)vc makeTextBigger:nil];
	NSFont *bigger = [tv.textStorage attribute:NSFontAttributeName atIndex:0 effectiveRange:NULL];
	XCTAssertGreaterThan(bigger.pointSize, plain.pointSize);
	[(id<BRSActions>)vc makeTextStandardSize:nil];
	if (saved)
		[NSUserDefaults.standardUserDefaults setObject:saved forKey:key];
	else
		[NSUserDefaults.standardUserDefaults removeObjectForKey:key];
}

- (void)testFormattedView {
	NSString *note				= [self noteWithText:@"# Title\nsome **bold** text\n* item"];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	BRSEditorStyle.formatted	= YES;
	@try {
		[self spin];
		NSTextStorage *ts = tv.textStorage;
		XCTAssertNotNil([ts attribute:BRSConcealAttribute atIndex:0 effectiveRange:NULL]); // "# "
		const NSUInteger stars = [tv.string rangeOfString:@"**"].location;
		XCTAssertNotNil([ts attribute:BRSConcealAttribute atIndex:stars effectiveRange:NULL]);
		XCTAssertNil([ts attribute:BRSConcealAttribute atIndex:stars + 2 effectiveRange:NULL]);
		XCTAssertEqualObjects([ts attribute:BRSConcealAttribute atIndex:[tv.string rangeOfString:@"* item"].location effectiveRange:NULL],
				@(BRS_CONCEAL_BULLET));

		// a caret never stands in hidden text: at the line start it goes after the markers
		[tv setSelectedRange:NSMakeRange(0, 0)];
		XCTAssertEqual(tv.selectedRange.location, 2u);
		// typing after the bold continues it
		const NSUInteger end = NSMaxRange([tv.string rangeOfString:@"bold**"]);
		[tv setSelectedRange:NSMakeRange(end, 0)];
		[self type:@"er" in:vc];
		XCTAssertEqualObjects(tv.string, @"# Title\nsome **bolder** text\n* item");
		// Right steps over the hidden markers and one character
		[tv doCommandBySelector:@selector(moveRight:)];
		XCTAssertEqualObjects([tv.string substringToIndex:tv.selectedRange.location], @"# Title\nsome **bolder** ");
		// deleting all the bold takes its markers
		[tv setSelectedRange:[tv.string rangeOfString:@"bolder"]];
		[tv deleteBackward:nil];
		XCTAssertEqualObjects(tv.string, @"# Title\nsome  text\n* item");
		[self assertInStep:vc note:note];
		// Backspace at the item's text takes the bullet
		[tv setSelectedRange:NSMakeRange(tv.string.length - 4, 0)];
		[tv deleteBackward:nil];
		XCTAssertEqualObjects(tv.string, @"# Title\nsome  text\nitem");
		// at the heading's text, the heading
		[tv setSelectedRange:NSMakeRange(2, 0)];
		[tv deleteBackward:nil];
		XCTAssertEqualObjects(tv.string, @"Title\nsome  text\nitem");
		[self spin];
		[self assertInStep:vc note:note];
	} @finally {
		BRSEditorStyle.formatted = NO;
	}
	[self spin];
	XCTAssertNil([tv.textStorage attribute:BRSConcealAttribute atIndex:0 effectiveRange:NULL]);
}

// hidden markup at a line's start lies in that line: Up from a heading's text goes to the line above
- (void)testFormattedUpAndDownCrossHeadings {
	NSString *text				= @"# Title\n\ntext\n\n## Sub\n### Third\n\nend";
	NSString *note				= [self noteWithText:text];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	BRSEditorStyle.formatted	= YES;
	@try {
		[self spin];
		// the line starts, bottom up: end, the blank line, Third, Sub, the blank line, text, the blank line, Title
		const NSUInteger up[] = {32, 26, 18, 14, 9, 8, 2};
		[tv setSelectedRange:NSMakeRange(text.length - 3, 0)];
		for (size_t i = 0; i < sizeof up / sizeof *up; i++) {
			[tv doCommandBySelector:@selector(moveUp:)];
			XCTAssertEqual(tv.selectedRange.location, up[i], @"Up %zu", i);
		}
		for (size_t i = sizeof up / sizeof *up - 1; i-- > 0;) {
			[tv doCommandBySelector:@selector(moveDown:)];
			XCTAssertEqual(tv.selectedRange.location, up[i], @"Down %zu", i);
		}
		// and over a code block whose fences are hidden: the blank line, the code, the blank line, "end"
		[tv setSelectedRange:NSMakeRange(tv.string.length, 0)];
		[self type:@"\n\n```\ncode\n```\n\nlast" in:vc];
		[self spin];
		const NSUInteger len   = tv.string.length;
		const NSUInteger code  = [tv.string rangeOfString:@"code"].location;
		const NSUInteger ups[] = {len - 5, code, code - 5, code - 9};
		[tv setSelectedRange:NSMakeRange(len - 4, 0)];
		for (size_t i = 0; i < sizeof ups / sizeof *ups; i++) {
			[tv doCommandBySelector:@selector(moveUp:)];
			XCTAssertEqual(tv.selectedRange.location, ups[i], @"Up over the code %zu", i);
		}
	} @finally {
		BRSEditorStyle.formatted = NO;
	}
}

- (void)testToggleTask {
	NSString *note				= [self noteWithText:@"- [ ] купити хліб"];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	[tv setSelectedRange:NSMakeRange(tv.string.length, 0)];
	[(id<BRSActions>)vc toggleTaskAtCaret:nil];
	XCTAssertEqualObjects(tv.string, @"- [x] купити хліб");
	XCTAssertEqual(tv.selectedRange.location, tv.string.length);
	[self assertInStep:vc note:note];
	NSNumber *done = [tv.textStorage attribute:@"BRSTask" atIndex:3 effectiveRange:NULL];
	XCTAssertEqualObjects(done, @YES);
	NSNumber *strike = [tv.textStorage attribute:NSStrikethroughStyleAttributeName atIndex:tv.string.length - 1 effectiveRange:NULL];
	XCTAssertEqual(strike.integerValue, NSUnderlineStyleSingle);
	[(id<BRSActions>)vc undo:nil];
	XCTAssertEqualObjects(tv.string, @"- [ ] купити хліб");
	// a checklist from plain lines
	NSString *plain				= [self noteWithText:@"чай"];
	BRSEditorViewController *pv = [self editorOn:plain];
	[(id<BRSActions>)pv formatChecklist:nil];
	XCTAssertEqualObjects(pv.textView.string, @"- [ ] чай");
}

- (void)testClickOnCheckboxTogglesIt {
	NSString *note				= [self noteWithText:@"Список\n- [ ] чай"];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	[tv.layoutManager ensureLayoutForTextContainer:tv.textContainer];
	const NSRange box = [tv.string rangeOfString:@"[ ]"];
	NSRect r		  = [(BRSEditorLayoutManager *)tv.layoutManager checkboxRectForCharacterRange:box origin:tv.textContainerOrigin];
	XCTAssertFalse(NSIsEmptyRect(r));
	const NSPoint p = [tv convertPoint:NSMakePoint(NSMidX(r), NSMidY(r)) toView:nil];
	// a mouse up queued first: if the click fell through, the text view's tracking ends on it
	[NSApp postEvent:[NSEvent mouseEventWithType:NSEventTypeLeftMouseUp
										location:p
								   modifierFlags:0
									   timestamp:0
									windowNumber:tv.window.windowNumber
										 context:nil
									 eventNumber:0
									  clickCount:1
										pressure:0]
			 atStart:NO];
	[tv mouseDown:[NSEvent mouseEventWithType:NSEventTypeLeftMouseDown
									 location:p
								modifierFlags:0
									timestamp:0
								 windowNumber:tv.window.windowNumber
									  context:nil
								  eventNumber:0
								   clickCount:1
									 pressure:1]];
	XCTAssertEqualObjects(tv.string, @"Список\n- [x] чай");
	[self assertInStep:vc note:note];
	[self spin];
}

- (void)testMarkedTextHoldsComposition {
	NSString *note				= [self noteWithText:@"a"];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	[tv setSelectedRange:NSMakeRange(1, 0)];
	XCTAssertFalse(_lib.composing);
	[tv setMarkedText:@"´" selectedRange:NSMakeRange(1, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
	XCTAssertTrue(tv.hasMarkedText);
	XCTAssertTrue(_lib.composing);
	// the marked text is in the storage, so in the core too
	[self assertInStep:vc note:note];
	// no commands meanwhile
	NSMenuItem *bold = [[NSMenuItem alloc] initWithTitle:@"Bold" action:@selector(formatBold:) keyEquivalent:@""];
	XCTAssertFalse([(id)vc validateMenuItem:bold]);
	[tv insertText:@"é" replacementRange:NSMakeRange(NSNotFound, 0)];
	XCTAssertFalse(tv.hasMarkedText);
	XCTAssertFalse(_lib.composing);
	XCTAssertEqualObjects(tv.string, @"aé");
	[self assertInStep:vc note:note];

	// closing the note in the middle of a composition ends it
	[tv setMarkedText:@"に" selectedRange:NSMakeRange(1, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
	XCTAssertTrue(_lib.composing);
	vc.noteID = nil;
	XCTAssertFalse(_lib.composing);
}

- (void)testFailedReplacePutsTheViewBack {
	NSString *note				= [self noteWithText:@"🙂 ok"];
	BRSEditorViewController *vc = [self editorOn:note];
	NSTextView *tv				= vc.textView;
	// between the halves of a surrogate pair: the core refuses and sends the view back
	[tv.textStorage replaceCharactersInRange:NSMakeRange(1, 0) withString:@"x"];
	[self spin];
	XCTAssertEqualObjects(tv.string, @"🙂 ok");
	[self assertInStep:vc note:note];
	// half a pair deleted
	[tv.textStorage replaceCharactersInRange:NSMakeRange(1, 1) withString:@""];
	[self spin];
	XCTAssertEqualObjects(tv.string, @"🙂 ok");
	// typing goes on as usual afterwards
	[tv setSelectedRange:NSMakeRange(tv.string.length, 0)];
	[self type:@"!" in:vc];
	XCTAssertEqualObjects([self coreText:note], @"🙂 ok!");
}

- (void)testTrashedNoteIsReadOnlyAndPurgedNoteEmpties {
	NSString *note				= [self noteWithText:@"нотатка"];
	BRSEditorViewController *vc = [self editorOn:note];
	XCTAssertTrue(vc.textView.isEditable);
	[(id<BRSActions>)vc trashNote:nil];
	XCTAssertFalse(vc.textView.isEditable);
	XCTAssertEqualObjects(vc.textView.string, @"нотатка");
	XCTAssertTrue([_lib purgeNote:note error:NULL]);
	[self spin];
	XCTAssertNil(vc.noteID);
	XCTAssertEqualObjects(vc.textView.string, @"");
	XCTAssertTrue(vc.textView.enclosingScrollView.isHidden);
}

- (void)testOpeningAnotherNoteClosesTheFirst {
	NSString *one				= [self noteWithText:@"перша"];
	NSString *two				= [self noteWithText:@"друга"];
	BRSEditorViewController *vc = [self editorOn:one];
	vc.noteID					= two;
	XCTAssertEqualObjects(vc.textView.string, @"друга");
	[vc.textView setSelectedRange:NSMakeRange(0, 0)];
	[self type:@"Ще " in:vc];
	XCTAssertEqualObjects([self coreText:two], @"Ще друга");
	XCTAssertEqualObjects([self coreText:one], @"перша");
	vc.noteID = nil;
	XCTAssertTrue(vc.textView.enclosingScrollView.isHidden);
	XCTAssertFalse(vc.textView.isEditable);
}

static NSString *const catLink = @"![кіт](blob:00112233445566778899aabbccddeeff)";

- (BOOL)drop:(NSString *)text on:(BRSEditorViewController *)vc atIndex:(NSUInteger)index {
	NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
	[pb clearContents];
	[pb setString:text forType:BRSAttachmentLinkPasteboardType];
	BRSFakeDrop *drop			   = [[BRSFakeDrop alloc] init];
	drop.draggingPasteboard		   = pb;
	id<BRSEditorTextViewHost> host = (id<BRSEditorTextViewHost>)vc;
	BRSEditorTextView *tv		   = (BRSEditorTextView *)vc.textView;
	BOOL ok = [host textView:tv canTakeDrop:(id<NSDraggingInfo>)drop] && [host textView:tv takeDrop:(id<NSDraggingInfo>)drop atIndex:index];
	[pb releaseGlobally];
	return ok;
}

- (void)testPasteRichTextAsMarkdown {
	NSString *note				= [self noteWithText:@"ab"];
	BRSEditorViewController *vc = [self editorOn:note];
	[vc.textView setSelectedRange:NSMakeRange(1, 0)];
	NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
	[pb declareTypes:@[ NSPasteboardTypeHTML, NSPasteboardTypeString ] owner:nil];
	[pb setData:[@"<b>жир</b>" dataUsingEncoding:NSUTF8StringEncoding] forType:NSPasteboardTypeHTML];
	[pb setString:@"жир" forType:NSPasteboardTypeString];
	[(BRSEditorTextView *)vc.textView pasteFromPasteboard:pb plain:NO];
	XCTAssertEqualObjects(vc.textView.string, @"a**жир**b");
	XCTAssertEqual(vc.textView.selectedRange.location, 8u);
	[(BRSEditorTextView *)vc.textView pasteFromPasteboard:pb plain:YES];
	XCTAssertEqualObjects(vc.textView.string, @"a**жир**жирb");
	[pb releaseGlobally];
	[self assertInStep:vc note:note];
	// one paste, one undo (undo is the core's)
	[(id<BRSActions>)vc undo:nil];
	[self spin];
	XCTAssertEqualObjects(vc.textView.string, @"a**жир**b");
}

// Command over a link shows the pointing hand (where Command-click opens it); not without
// Command, nor over plain text
- (void)testLinkUnderCommand {
	NSString *note				= [self noteWithText:@"see [site](https://example.org) and https://e.org/x then"];
	BRSEditorViewController *vc = [self editorOn:note];
	BRSEditorTextView *tv		= (BRSEditorTextView *)vc.textView;
	[tv.layoutManager ensureLayoutForTextContainer:tv.textContainer];
	NSPoint (^at)(NSString *) = ^NSPoint(NSString *s) {
	  const NSRange c = NSMakeRange([tv.string rangeOfString:s].location + 1, 1);
	  const NSRange g = [tv.layoutManager glyphRangeForCharacterRange:c actualCharacterRange:NULL];
	  const NSRect r  = [tv.layoutManager boundingRectForGlyphRange:g inTextContainer:tv.textContainer];
	  return NSMakePoint(NSMidX(r) + tv.textContainerOrigin.x, NSMidY(r) + tv.textContainerOrigin.y);
	};
	XCTAssertTrue([tv linkAtPoint:at(@"site") modifiers:NSEventModifierFlagCommand]);
	XCTAssertTrue([tv linkAtPoint:at(@"e.org/x") modifiers:NSEventModifierFlagCommand | NSEventModifierFlagCapsLock]);
	XCTAssertFalse([tv linkAtPoint:at(@"site") modifiers:0]);
	XCTAssertFalse([tv linkAtPoint:at(@"site") modifiers:NSEventModifierFlagCommand | NSEventModifierFlagShift]);
	XCTAssertFalse([tv linkAtPoint:at(@"then") modifiers:NSEventModifierFlagCommand]);
}

// a pasted table is set apart from the text around it by blank lines, or that text would be
// one of its rows
- (void)testPasteTableBetweenLines {
	NSString *note				= [self noteWithText:@"ab\nc"];
	BRSEditorViewController *vc = [self editorOn:note];
	[vc.textView setSelectedRange:NSMakeRange(1, 0)];
	NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
	[pb declareTypes:@[ NSPasteboardTypeHTML, NSPasteboardTypeString ] owner:nil];
	[pb setData:[@"<table><tr><td>x</td><td>y</td></tr><tr><td>1</td><td>2</td></tr></table>" dataUsingEncoding:NSUTF8StringEncoding]
			forType:NSPasteboardTypeHTML];
	[pb setString:@"x\ty\n1\t2" forType:NSPasteboardTypeString];
	[(BRSEditorTextView *)vc.textView pasteFromPasteboard:pb plain:NO];
	XCTAssertEqualObjects(vc.textView.string, @"a\n\n| x   | y   |\n| --- | --- |\n| 1   | 2   |\n\nb\nc");
	// at the end of a line with a line of text below
	[vc.textView setSelectedRange:NSMakeRange(vc.textView.string.length - 2, 0)];
	[(BRSEditorTextView *)vc.textView pasteFromPasteboard:pb plain:NO];
	XCTAssertTrue([vc.textView.string hasSuffix:@"\n\nb\n\n| x   | y   |\n| --- | --- |\n| 1   | 2   |\n\nc"], @"%@", vc.textView.string);
	[pb releaseGlobally];
	[self assertInStep:vc note:note];
}

// the Format menu of Notes: its commands are the core's (one undo step each)
- (void)testNotesFormats {
	NSString *note				= [self noteWithText:@"- item\nplain"];
	BRSEditorViewController *vc = [self editorOn:note];
	id<BRSActions> act			= (id<BRSActions>)vc;
	NSTextView *tv				= vc.textView;
	[tv setSelectedRange:NSMakeRange(3, 0)];
	[act formatTitle:nil];
	XCTAssertEqualObjects(tv.string, @"# item\nplain");
	[act formatHeading:nil];
	XCTAssertEqualObjects(tv.string, @"## item\nplain");
	[act formatSubheading:nil];
	XCTAssertEqualObjects(tv.string, @"### item\nplain");
	[act formatBody:nil];
	XCTAssertEqualObjects(tv.string, @"item\nplain");
	[self assertInStep:vc note:note];

	// Monostyle: a part of a line is inline code, the line a code block
	[tv setSelectedRange:NSMakeRange(0, 2)];
	[act formatMonostyle:nil];
	XCTAssertEqualObjects(tv.string, @"`it`em\nplain");
	[(id<BRSActions>)vc undo:nil];
	XCTAssertEqualObjects(tv.string, @"item\nplain");
	[tv setSelectedRange:NSMakeRange(tv.string.length, 0)];
	[act formatMonostyle:nil];
	XCTAssertTrue([tv.string containsString:@"```\nplain"], @"%@", tv.string);
	[self assertInStep:vc note:note];
}

- (void)testNotesInsertionsAndItems {
	NSString *note				= [self noteWithText:@"- a\n- b"];
	BRSEditorViewController *vc = [self editorOn:note];
	id<BRSActions> act			= (id<BRSActions>)vc;
	NSTextView *tv				= vc.textView;
	// ⌃⌘↓ and ⌃⌘↑ move the item
	[tv setSelectedRange:NSMakeRange(2, 0)];
	[act moveItemDown:nil];
	XCTAssertEqualObjects(tv.string, @"- b\n- a");
	[act moveItemUp:nil];
	XCTAssertEqualObjects(tv.string, @"- a\n- b");
	// Shift-Return stays in the item; Option-Tab is a tab, not an indent
	[tv setSelectedRange:NSMakeRange(3, 0)];
	[tv doCommandBySelector:@selector(insertLineBreak:)];
	XCTAssertEqualObjects(tv.string, @"- a\n  \n- b");
	[tv doCommandBySelector:@selector(insertTabIgnoringFieldEditor:)];
	XCTAssertEqualObjects(tv.string, @"- a\n  \t\n- b");
	[self assertInStep:vc note:note];

	// ⌘K over a word: [word](), the caret where the address goes
	NSString *other				 = [self noteWithText:@"see docs"];
	BRSEditorViewController *two = [self editorOn:other];
	[two.textView setSelectedRange:NSMakeRange(4, 4)];
	[(id<BRSActions>)two addLink:nil];
	XCTAssertEqualObjects(two.textView.string, @"see [docs]()");
	XCTAssertEqual(two.textView.selectedRange.location, 11u);
	// ⌘L and ⌥⌘T: a divider and a table on lines of their own
	[two.textView setSelectedRange:NSMakeRange(two.textView.string.length, 0)];
	[(id<BRSActions>)two insertDivider:nil];
	XCTAssertTrue([two.textView.string containsString:@"\n\n---\n"], @"%@", two.textView.string);
	[(id<BRSActions>)two insertNoteTable:nil];
	XCTAssertTrue([two.textView.string containsString:@"| --- | --- |"], @"%@", two.textView.string);
	[self assertInStep:two note:other];
}

// a table as in Notes: Tab and Return move through the cells and add rows, ⌘A takes the cell,
// then the table, then everything; outside a table the keys keep their meaning
- (void)testTableKeys {
	NSString *note				= [self noteWithText:@"x"];
	BRSEditorViewController *vc = [self editorOn:note];
	id<BRSActions> act			= (id<BRSActions>)vc;
	NSTextView *tv				= vc.textView;
	[tv setSelectedRange:NSMakeRange(1, 0)];
	[act insertNoteTable:nil];
	[self spin];
	[self type:@"a" in:vc];
	[tv doCommandBySelector:@selector(insertTab:)];
	[self type:@"bb" in:vc];
	[tv doCommandBySelector:@selector(insertNewline:)]; // the cell below
	[self type:@"c" in:vc];
	[self spin];
	NSArray<NSString *> *lines = [tv.string componentsSeparatedByString:@"\n"];
	XCTAssertEqualObjects(lines[2], @"| a   | bb  |", @"%@", tv.string);
	XCTAssertTrue([lines[4] hasPrefix:@"|     | c"], @"%@", tv.string);
	[self assertInStep:vc note:note];

	// ⌘A: the cell, the table, all of it
	[tv selectAll:nil];
	XCTAssertEqualObjects([tv.string substringWithRange:tv.selectedRange], @"c");
	[tv selectAll:nil];
	XCTAssertTrue([[tv.string substringWithRange:tv.selectedRange] hasPrefix:@"| a"]);
	[tv selectAll:nil];
	XCTAssertEqual(tv.selectedRange.length, tv.string.length);

	// the menu: a column, and its validation outside the table
	[tv setSelectedRange:NSMakeRange([tv.string rangeOfString:@"bb"].location, 0)];
	NSMenuItem *add = [[NSMenuItem alloc] initWithTitle:@"" action:@selector(tableAddColumnRight:) keyEquivalent:@""];
	XCTAssertTrue([(id)vc validateMenuItem:add]);
	[act tableAddColumnRight:nil];
	XCTAssertTrue([tv.string containsString:@"| a   | bb  |     |"], @"%@", tv.string);
	[tv setSelectedRange:NSMakeRange(0, 0)];
	XCTAssertFalse([(id)vc validateMenuItem:add]);
	[self assertInStep:vc note:note];

	// the table gone, its keys are the text's again
	[tv setSelectedRange:NSMakeRange(0, tv.string.length)];
	[self type:@"plain" in:vc];
	[self spin];
	XCTAssertFalse([(id)vc validateMenuItem:add]);
	[tv doCommandBySelector:@selector(insertTab:)];
	XCTAssertEqualObjects(tv.string, @"plain\t");
}

- (void)testDroppedLinkKeepsTheCaretAfterIt {
	NSString *note			   = [self noteWithText:@"ab"];
	BRSEditorViewController *a = [self editorOn:note];
	BRSEditorViewController *b = [self editorOn:note];
	XCTAssertTrue([self drop:catLink on:a atIndex:2]);
	NSString *expected = [@"ab" stringByAppendingString:catLink];
	XCTAssertEqualObjects(a.textView.string, expected);
	XCTAssertEqual(a.textView.selectedRange.location, expected.length);
	[self spin];
	// another window types before it: the caret stays after the catLink, not before it
	[b.textView setSelectedRange:NSMakeRange(0, 0)];
	[self type:@"Z" in:b];
	[self spin];
	XCTAssertEqualObjects(a.textView.string, [@"Z" stringByAppendingString:expected]);
	XCTAssertEqual(a.textView.selectedRange.location, expected.length + 1);
	[self assertInStep:a note:note];
}

- (void)testDropInsideALinkLandsAtItsEdge {
	NSString *text				= [NSString stringWithFormat:@"a%@b", catLink];
	NSString *note				= [self noteWithText:text];
	BRSEditorViewController *vc = [self editorOn:note];
	[self spin];
	XCTAssertTrue([self drop:@"X" on:vc atIndex:4]); // inside "![кіт]"
	XCTAssertEqualObjects(vc.textView.string, ([NSString stringWithFormat:@"aX%@b", catLink]));
	// typed text too: an insertion point inside the catLink goes to its nearer edge
	[vc.textView insertText:@"Y" replacementRange:NSMakeRange(2 + catLink.length - 2, 0)];
	XCTAssertEqualObjects(vc.textView.string, ([NSString stringWithFormat:@"aX%@Yb", catLink]));
	[self assertInStep:vc note:note];
}

- (void)testRemoteEditEndsAComposition {
	NSString *note			   = [self noteWithText:@"abc"];
	BRSEditorViewController *a = [self editorOn:note];
	BRSEditorViewController *b = [self editorOn:note];
	[a.textView setSelectedRange:NSMakeRange(3, 0)];
	[a.textView setMarkedText:@"に" selectedRange:NSMakeRange(1, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
	XCTAssertTrue(_lib.composing);
	[b.textView setSelectedRange:NSMakeRange(0, 0)];
	[self type:@"Z" in:b];
	XCTAssertFalse(a.textView.hasMarkedText);
	[self spin];
	XCTAssertFalse(_lib.composing);
	XCTAssertEqualObjects(a.textView.string, @"Zabcに");
	[self assertInStep:a note:note];
}

- (void)testDeallocLeavesNoDanglingDelegate {
	NSString *note = [self noteWithText:@"x"];
	NSTextView *tv = nil;
	@autoreleasepool {
		BRSEditorViewController *vc = [[BRSEditorViewController alloc] initWithLibrary:_lib];
		vc.noteID					= note;
		tv							= vc.textView;
		XCTAssertNotNil(tv.delegate);
	}
	XCTAssertNil(tv.delegate);
}

- (void)testOpeningAPurgedNoteTellsTheDelegate {
	BRSEditorGoneRecorder *rec	= [[BRSEditorGoneRecorder alloc] init];
	BRSEditorViewController *vc = [[BRSEditorViewController alloc] initWithLibrary:_lib];
	vc.delegate					= rec;
	vc.noteID					= @"00000000000000000000000000000000";
	XCTAssertNil(vc.noteID);
	[self spin];
	XCTAssertEqual(rec.calls, 1u);
}

@end
