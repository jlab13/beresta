// the editor view controller in a window of the host app, kept in step with the core: the view's
// text is always the core's (docs/api.md §8)

#import <XCTest/XCTest.h>

#import "App/BRSActions.h"
#import "Core/BRSLibrary.h"
#import "Editor/BRSEditorFormatPanel.h"
#import "Editor/BRSEditorLayoutManager.h"
#import "Editor/BRSEditorStyle.h"
#import "Editor/BRSEditorTextView.h"
#import "Editor/BRSEditorViewController.h"

// what the tests reach of the editor beyond its header
@interface BRSEditorViewController (Tests) <BRSEditorTextViewHost, UITextViewDelegate>
- (NSUInteger)checkboxAtPoint:(CGPoint)p;
- (int)tapTargetAt:(CGPoint)p;
- (void)shiftReturnKey:(id)sender;
- (void)optionReturnKey:(id)sender;
- (void)shiftTabKey:(id)sender;
- (void)optionTabKey:(id)sender;
- (void)checklistButton:(id)sender;
- (void)formatButton:(id)sender;
- (void)closeFormatPanel:(id)sender;
- (BRSEditorFormatPanel *)panel;
- (void)undoButton:(id)sender;
- (void)caretRightKey:(id)sender;
- (void)caretLeftKey:(id)sender;
- (NSArray<UIMenuElement *> *)noteMenuElements;
@end

@interface BRSEditorGoneRecorder : NSObject <BRSEditorViewControllerDelegate>
@property NSUInteger calls;
@end

@implementation BRSEditorGoneRecorder
- (void)editorViewControllerNoteDidGoAway:(BRSEditorViewController *)editor {
	self.calls++;
}
@end

// a presenter that only knows where attachment links are: enough for the editor's rules about them
@interface BRSFakePresenter : NSObject <BRSEditorAttachmentPresenter>
@property(nonatomic, weak) UITextView *textView;
@property(nonatomic) brs_editor_t *editor;
@property(copy) void (^noteDidChange)(void);
@property(readonly, getter=isInserting) BOOL inserting;
@property NSUInteger updates;
@end

@implementation BRSFakePresenter

- (void)updateWithRefs:(const struct brs_attachment_ref_t *)refs count:(size_t)n {
	self.updates++;
}

- (NSRange)attachmentRangeAtIndex:(NSUInteger)index {
	NSString *text			= self.textView.text;
	NSRegularExpression *re = [NSRegularExpression regularExpressionWithPattern:@"!\\[[^\\]]*\\]\\(blob:[0-9a-f]{32}\\)"
																		options:0
																		  error:NULL];
	for (NSTextCheckingResult *m in [re matchesInString:text options:0 range:NSMakeRange(0, text.length)])
		if (NSLocationInRange(index, m.range))
			return m.range;
	return NSMakeRange(NSNotFound, 0);
}

- (BOOL)tapAtCharacterIndex:(NSUInteger)index {
	return NO;
}

- (BOOL)canInsertFromPasteboard:(UIPasteboard *)pasteboard {
	return NO;
}

- (BOOL)insertFromPasteboard:(UIPasteboard *)pasteboard atPosition:(NSUInteger)position {
	return NO;
}

- (void)chooseFilesAndInsertAtPosition:(NSUInteger)position sender:(id)sender {
}

@end


@interface BRSEditorTests : XCTestCase
@end

@implementation BRSEditorTests {
	NSString *_dir;
	BRSLibrary *_lib;
	NSMutableArray<UIWindow *> *_windows;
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
	for (UIWindow *w in _windows) {
		UINavigationController *nav								  = (UINavigationController *)w.rootViewController;
		((BRSEditorViewController *)nav.topViewController).noteID = nil;
		w.hidden												  = YES;
		w.rootViewController									  = nil;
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

// an editor in a navigation controller in a window of the host app's scene, its text view the
// first responder
- (BRSEditorViewController *)editorOn:(NSString *)note {
	BRSEditorViewController *vc = [[BRSEditorViewController alloc] initWithLibrary:_lib];
	UIWindowScene *scene		= (UIWindowScene *)UIApplication.sharedApplication.connectedScenes.anyObject;
	UIWindow *w					= [[UIWindow alloc] initWithWindowScene:scene];
	w.rootViewController		= [[UINavigationController alloc] initWithRootViewController:vc];
	[w makeKeyAndVisible];
	vc.noteID = note;
	[w layoutIfNeeded]; // the editor's view in the window
	XCTAssertTrue([vc.textView becomeFirstResponder]);
	[_windows addObject:w];
	return vc;
}

- (NSString *)coreText:(NSString *)note {
	return [_lib textOfNote:note error:NULL];
}

// the core's text of an open note is saved on every edit: compare it with the view
- (void)assertInStep:(BRSEditorViewController *)vc note:(NSString *)note {
	XCTAssertEqualObjects(vc.textView.text, [self coreText:note]);
}

- (void)type:(NSString *)s in:(BRSEditorViewController *)vc {
	[vc.textView insertText:s];
}

- (void)testTypingKeepsTheCoreInStep {
	NSString *note				= [self noteWithText:@""];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	XCTAssertTrue(tv.editable);
	XCTAssertTrue(tv.isFirstResponder);
	[self type:@"Привіт" in:vc];
	[self type:@" 👋🏽 " in:vc];
	[self type:@"світ 🇺🇦!" in:vc];
	[self assertInStep:vc note:note];
	XCTAssertEqualObjects(tv.text, @"Привіт 👋🏽 світ 🇺🇦!");

	// replace a word, delete the emoji with its skin tone, edit through the storage
	tv.selectedRange = [tv.text rangeOfString:@"світ"];
	[self type:@"друже" in:vc];
	[self assertInStep:vc note:note];
	tv.selectedRange = [tv.text rangeOfString:@"👋🏽"];
	[tv deleteBackward];
	[self assertInStep:vc note:note];
	XCTAssertEqualObjects(tv.text, @"Привіт  друже 🇺🇦!");
	[tv.textStorage replaceCharactersInRange:NSMakeRange(0, 0) withString:@"# "];
	tv.selectedRange = NSMakeRange(tv.text.length, 0);
	[tv deleteBackward];
	[self assertInStep:vc note:note];
	XCTAssertEqualObjects(tv.text, @"# Привіт  друже 🇺🇦");
	// several edits in one batch of the storage
	[tv.textStorage beginEditing];
	[tv.textStorage replaceCharactersInRange:NSMakeRange(0, 2) withString:@""];
	[tv.textStorage replaceCharactersInRange:NSMakeRange(tv.textStorage.length, 0) withString:@"\nдругий рядок"];
	[tv.textStorage endEditing];
	[self spin];
	[self assertInStep:vc note:note];
	XCTAssertEqualObjects(tv.text, @"Привіт  друже 🇺🇦\nдругий рядок");
}

- (void)testSecondEditorGetsRemoteEdits {
	NSString *note			   = [self noteWithText:@"abc"];
	BRSEditorViewController *a = [self editorOn:note];
	BRSEditorViewController *b = [self editorOn:note];
	// b's caret at its end: text a inserts right there goes after it, text before moves it
	b.textView.selectedRange = NSMakeRange(3, 0);
	[self spin];
	a.textView.selectedRange = NSMakeRange(3, 0);
	[self type:@"💡d" in:a];
	XCTAssertEqualObjects(b.textView.text, @"abc💡d");
	a.textView.selectedRange = NSMakeRange(0, 0);
	[self type:@"Ї" in:a];
	XCTAssertEqualObjects(b.textView.text, @"Їabc💡d");
	[self spin];
	XCTAssertEqual(b.textView.selectedRange.location, 4u);
	XCTAssertEqual(b.textView.selectedRange.length, 0u);
	[self assertInStep:b note:note];

	// and back
	b.textView.selectedRange = NSMakeRange(b.textView.text.length, 0);
	[self type:@" кінець" in:b];
	XCTAssertEqualObjects(a.textView.text, @"Їabc💡d кінець");
	[self spin];
	[self assertInStep:a note:note];
}

- (void)testUndoRedoThroughTheCore {
	NSString *note				= [self noteWithText:@"один"];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	tv.selectedRange			= NSMakeRange(4, 0);
	[self type:@" два" in:vc];
	// the text view's undo manager is the core's: shake, ⌘Z, the keyboard's buttons all ask it
	NSUndoManager *um = tv.undoManager;
	XCTAssertTrue(um.canUndo);
	XCTAssertFalse(um.canRedo);
	[um undo];
	XCTAssertEqualObjects(tv.text, @"один");
	XCTAssertEqual(tv.selectedRange.location, 4u);
	[self assertInStep:vc note:note];
	XCTAssertTrue(um.canRedo);
	[um redo];
	XCTAssertEqualObjects(tv.text, @"один два");
	[self assertInStep:vc note:note];
	// the actions of the edit menu and the bar's button
	// the menu's Undo (⌘Z): UIKit's undo: action
	const SEL undo = NSSelectorFromString(@"undo:");
	XCTAssertTrue([tv canPerformAction:undo withSender:nil]);
	((void (*)(id, SEL, id))[tv methodForSelector:undo])(tv, undo, nil);
	XCTAssertEqualObjects(tv.text, @"один");
	[vc undoButton:nil];
	XCTAssertEqualObjects(tv.text, @"один"); // nothing more to undo
	[um redo];
	XCTAssertEqualObjects(tv.text, @"один два");
	// what UITextView registers itself never reaches it
	[um registerUndoWithTarget:self selector:@selector(spin) object:nil];
	[um undo];
	XCTAssertEqualObjects(tv.text, @"один");
}

- (void)testReturnContinuesAList {
	NSString *note				= [self noteWithText:@"- [ ] хліб"];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	tv.selectedRange			= NSMakeRange(tv.text.length, 0);
	[self type:@"\n" in:vc];
	XCTAssertEqualObjects(tv.text, @"- [ ] хліб\n- [ ] ");
	XCTAssertEqual(tv.selectedRange.location, tv.text.length);
	[self type:@"молоко" in:vc];
	[self assertInStep:vc note:note];
	// a plain line: the view breaks it itself
	NSString *plain				= [self noteWithText:@"текст"];
	BRSEditorViewController *pv = [self editorOn:plain];
	pv.textView.selectedRange	= NSMakeRange(2, 3);
	[self type:@"\n" in:pv];
	XCTAssertEqualObjects(pv.textView.text, @"те\n");
	[self assertInStep:pv note:plain];
}

- (void)testTabIndentsAListItem {
	NSString *list				= @"- один\n- два";
	NSString *note				= [self noteWithText:list];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	tv.selectedRange			= NSMakeRange([list rangeOfString:@"два"].location, 0);
	[self type:@"\t" in:vc];
	XCTAssertNotEqualObjects(tv.text, list);
	XCTAssertTrue([tv.text hasSuffix:@"- два"]);
	XCTAssertFalse([tv.text containsString:@"\t"]);
	XCTAssertEqualObjects([tv.text substringFromIndex:tv.selectedRange.location], @"два");
	[self assertInStep:vc note:note];
	[vc shiftTabKey:nil];
	XCTAssertEqualObjects(tv.text, list);
	// outside a list Tab is a tab, typed by the view
	tv.selectedRange = NSMakeRange(0, 0);
	[(id<BRSActions>)vc formatDashedList:nil]; // "- " off
	tv.selectedRange = NSMakeRange(0, 0);
	[self type:@"\t" in:vc];
	XCTAssertTrue([tv.text hasPrefix:@"\tодин"]);
	[self assertInStep:vc note:note];
}

- (void)testBulletedAndDashedLists {
	NSString *note				= [self noteWithText:@"один\nдва"];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	tv.selectedRange			= NSMakeRange(0, tv.text.length);
	[(id<BRSActions>)vc formatBulletList:nil];
	XCTAssertEqualObjects(tv.text, @"* один\n* два");
	[(id<BRSActions>)vc formatDashedList:nil];
	XCTAssertEqualObjects(tv.text, @"- один\n- два");
	[(id<BRSActions>)vc formatDashedList:nil];
	XCTAssertEqualObjects(tv.text, @"один\nдва");
	[self assertInStep:vc note:note];
}

- (void)testFormatWrapsAndStylesBold {
	NSString *note				= [self noteWithText:@"дуже важливо"];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	tv.selectedRange			= [tv.text rangeOfString:@"важливо"];
	[(id<BRSActions>)vc formatBold:nil];
	XCTAssertEqualObjects(tv.text, @"дуже **важливо**");
	XCTAssertEqualObjects([tv.text substringWithRange:tv.selectedRange], @"важливо");
	[self assertInStep:vc note:note];
	UIFont *bold  = [tv.textStorage attribute:NSFontAttributeName atIndex:[tv.text rangeOfString:@"важливо"].location effectiveRange:NULL];
	UIFont *plain = [tv.textStorage attribute:NSFontAttributeName atIndex:0 effectiveRange:NULL];
	XCTAssertTrue(bold.fontDescriptor.symbolicTraits & UIFontDescriptorTraitBold);
	XCTAssertFalse(plain.fontDescriptor.symbolicTraits & UIFontDescriptorTraitBold);
	// the markers are dimmed, not hidden
	UIColor *marker = [tv.textStorage attribute:NSForegroundColorAttributeName
										atIndex:[tv.text rangeOfString:@"**"].location
								 effectiveRange:NULL];
	XCTAssertEqualObjects(marker, UIColor.tertiaryLabelColor);
	// the system's Bold (⌘B, the edit menu) is the core's too: off again
	tv.selectedRange = [tv.text rangeOfString:@"важливо"];
	XCTAssertTrue([tv canPerformAction:@selector(toggleBoldface:) withSender:nil]);
	[tv toggleBoldface:nil];
	XCTAssertEqualObjects(tv.text, @"дуже важливо");

	// typed Markdown is styled on the next turn
	tv.selectedRange = NSMakeRange(tv.text.length, 0);
	[self type:@"\n# Заголовок" in:vc];
	[self spin];
	UIFont *heading = [tv.textStorage attribute:NSFontAttributeName atIndex:tv.text.length - 1 effectiveRange:NULL];
	XCTAssertGreaterThan(heading.pointSize, plain.pointSize);
	// the size follows ⌘+ (the text view hands increaseSize: on) and ⌘0
	NSString *key = @"BRSEditorFontSize";
	id saved	  = [NSUserDefaults.standardUserDefaults objectForKey:key];
	[tv increaseSize:nil];
	UIFont *bigger = [tv.textStorage attribute:NSFontAttributeName atIndex:0 effectiveRange:NULL];
	XCTAssertGreaterThan(bigger.pointSize, plain.pointSize);
	[(id<BRSActions>)vc makeTextStandardSize:nil];
	UIFont *standard = [tv.textStorage attribute:NSFontAttributeName atIndex:0 effectiveRange:NULL];
	XCTAssertEqual(standard.pointSize, plain.pointSize);
	if (saved)
		[NSUserDefaults.standardUserDefaults setObject:saved forKey:key];
	else
		[NSUserDefaults.standardUserDefaults removeObjectForKey:key];
}

// the formatted view (docs/ui.md §5.1): the markup not drawn, the caret never in it, deleting
// through the core
- (void)testFormattedView {
	NSString *note				= [self noteWithText:@"# Title\n\nsome **bold** text\n* item"];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	BRSEditorStyle.formatted	= YES;
	@try {
		[self spin];
		NSTextStorage *ts = tv.textStorage;
		XCTAssertNotNil([ts attribute:BRSConcealAttribute atIndex:0 effectiveRange:NULL]); // "# "
		const NSUInteger stars = [tv.text rangeOfString:@"**"].location;
		XCTAssertNotNil([ts attribute:BRSConcealAttribute atIndex:stars effectiveRange:NULL]);
		XCTAssertNil([ts attribute:BRSConcealAttribute atIndex:stars + 2 effectiveRange:NULL]);
		XCTAssertEqualObjects([ts attribute:BRSConcealAttribute atIndex:[tv.text rangeOfString:@"* item"].location effectiveRange:NULL],
				@(BRS_CONCEAL_BULLET));
		// the hidden markers of a line lie in its own line, not in the blank one above
		NSLayoutManager *lm = tv.layoutManager;
		NSRange line;
		const NSUInteger sub = [tv.text rangeOfString:@"some"].location;
		[lm lineFragmentRectForGlyphAtIndex:[lm glyphIndexForCharacterAtIndex:0] effectiveRange:&line];
		XCTAssertTrue(NSLocationInRange([lm glyphIndexForCharacterAtIndex:2], line));
		[lm lineFragmentRectForGlyphAtIndex:[lm glyphIndexForCharacterAtIndex:sub - 1] effectiveRange:&line];
		XCTAssertEqual(line.length, 1u); // the blank line

		// a caret never stands in hidden text: at the line start it goes after the markers
		tv.selectedRange = NSMakeRange(0, 0);
		XCTAssertEqual(tv.selectedRange.location, 2u);
		// typing after the bold continues it
		const NSUInteger end = NSMaxRange([tv.text rangeOfString:@"bold**"]);
		tv.selectedRange	 = NSMakeRange(end, 0);
		[self type:@"er" in:vc];
		XCTAssertEqualObjects(tv.text, @"# Title\n\nsome **bolder** text\n* item");
		// → steps over the hidden markers and one character
		XCTAssertTrue([vc canPerformAction:@selector(caretRightKey:) withSender:nil]);
		[vc caretRightKey:nil];
		XCTAssertEqualObjects([tv.text substringToIndex:tv.selectedRange.location], @"# Title\n\nsome **bolder** ");
		// deleting all the bold takes its markers
		tv.selectedRange = [tv.text rangeOfString:@"bolder"];
		[tv deleteBackward];
		XCTAssertEqualObjects(tv.text, @"# Title\n\nsome  text\n* item");
		[self assertInStep:vc note:note];
		// Backspace at the item's text takes the bullet
		tv.selectedRange = NSMakeRange(tv.text.length - 4, 0);
		[tv deleteBackward];
		XCTAssertEqualObjects(tv.text, @"# Title\n\nsome  text\nitem");
		// at the heading's text, the heading
		tv.selectedRange = NSMakeRange(2, 0);
		[tv deleteBackward];
		XCTAssertEqualObjects(tv.text, @"Title\n\nsome  text\nitem");
		// a plain character
		tv.selectedRange = NSMakeRange(tv.text.length, 0);
		[tv deleteBackward];
		XCTAssertEqualObjects(tv.text, @"Title\n\nsome  text\nite");
		[self spin];
		[self assertInStep:vc note:note];
		// the note's … menu switches back
		XCTAssertTrue([[vc.noteMenuElements valueForKeyPath:@"children.title"] containsObject:@"Show Markdown"] ||
					  [[[vc.noteMenuElements valueForKeyPath:@"children.title"] valueForKeyPath:@"@unionOfArrays.self"]
							  containsObject:NSLocalizedStringFromTable(@"Show Markdown", @"Editor", nil)]);
	} @finally {
		BRSEditorStyle.formatted = NO;
	}
	[self spin];
	XCTAssertNil([tv.textStorage attribute:BRSConcealAttribute atIndex:0 effectiveRange:NULL]);
	XCTAssertFalse([vc canPerformAction:@selector(caretRightKey:) withSender:nil]);
}

- (void)testToggleTask {
	NSString *note				= [self noteWithText:@"- [ ] купити хліб"];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	tv.selectedRange			= NSMakeRange(tv.text.length, 0);
	[(id<BRSActions>)vc toggleTaskAtCaret:nil];
	XCTAssertEqualObjects(tv.text, @"- [x] купити хліб");
	XCTAssertEqual(tv.selectedRange.location, tv.text.length);
	[self assertInStep:vc note:note];
	XCTAssertEqualObjects([tv.textStorage attribute:BRSTaskAttribute atIndex:3 effectiveRange:NULL], @YES);
	NSNumber *strike = [tv.textStorage attribute:NSStrikethroughStyleAttributeName atIndex:tv.text.length - 1 effectiveRange:NULL];
	XCTAssertEqual(strike.integerValue, NSUnderlineStyleSingle);
	[tv.undoManager undo];
	XCTAssertEqualObjects(tv.text, @"- [ ] купити хліб");
	// a checklist from plain lines
	NSString *plain				= [self noteWithText:@"чай"];
	BRSEditorViewController *pv = [self editorOn:plain];
	[(id<BRSActions>)pv formatChecklist:nil];
	XCTAssertEqualObjects(pv.textView.text, @"- [ ] чай");
}

// a tap on a checkbox is the editor's, not the text view's; its accessibility element toggles it too
- (void)testCheckboxTapAndAccessibility {
	NSString *note				= [self noteWithText:@"Список\n- [ ] чай\n- [x] хліб"];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	[tv.layoutManager ensureLayoutForTextContainer:tv.textContainer];
	const NSRange box	 = [tv.text rangeOfString:@"[ ]"];
	const CGPoint origin = CGPointMake(tv.textContainerInset.left, tv.textContainerInset.top);
	CGRect r			 = [(BRSEditorLayoutManager *)tv.layoutManager checkboxRectForCharacterRange:box origin:origin];
	XCTAssertFalse(CGRectIsEmpty(r));
	XCTAssertEqual([vc checkboxAtPoint:CGPointMake(CGRectGetMidX(r), CGRectGetMidY(r))], box.location);
	// a finger's width around it still hits; the text after it does not
	XCTAssertEqual([vc checkboxAtPoint:CGPointMake(CGRectGetMinX(r) - 8, CGRectGetMidY(r) + 6)], box.location);
	XCTAssertEqual([vc checkboxAtPoint:CGPointMake(CGRectGetMaxX(r) + 20, CGRectGetMidY(r))], (NSUInteger)NSNotFound);
	XCTAssertEqual([vc tapTargetAt:CGPointMake(CGRectGetMidX(r), CGRectGetMidY(r))], 1);

	NSArray *elements								= vc.view.accessibilityElements;
	NSMutableArray<UIAccessibilityElement *> *boxes = [NSMutableArray array];
	for (id e in elements)
		if ([[e accessibilityIdentifier] isEqualToString:@"checkbox"])
			[boxes addObject:e];
	XCTAssertEqual(boxes.count, 2u);
	XCTAssertEqualObjects(boxes[0].accessibilityLabel, @"чай");
	XCTAssertEqualObjects(boxes[0].accessibilityValue, @"0");
	XCTAssertEqualObjects(boxes[1].accessibilityValue, @"1");
	XCTAssertTrue(boxes[1].accessibilityTraits & UIAccessibilityTraitSelected);
	tv.selectedRange = NSMakeRange(2, 0);
	XCTAssertTrue([boxes[0] accessibilityActivate]);
	XCTAssertEqualObjects(tv.text, @"Список\n- [x] чай\n- [x] хліб");
	XCTAssertEqual(tv.selectedRange.location, 2u); // the caret stays where it was
	[self assertInStep:vc note:note];
	[self spin];
}

// links open by a tap when the note is only read, by a Command-tap while it is edited
- (void)testLinkTaps {
	NSString *note				= [self noteWithText:@"see [site](https://example.org) then"];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	[tv.layoutManager ensureLayoutForTextContainer:tv.textContainer];
	CGPoint (^at)(NSString *) = ^CGPoint(NSString *s) {
	  const NSRange c = NSMakeRange([tv.text rangeOfString:s].location + 1, 1);
	  const NSRange g = [tv.layoutManager glyphRangeForCharacterRange:c actualCharacterRange:NULL];
	  const CGRect r  = [tv.layoutManager boundingRectForGlyphRange:g inTextContainer:tv.textContainer];
	  return CGPointMake(CGRectGetMidX(r) + tv.textContainerInset.left, CGRectGetMidY(r) + tv.textContainerInset.top);
	};
	XCTAssertEqual([vc tapTargetAt:at(@"site")], 0); // editing: the caret goes there
	[tv resignFirstResponder];
	XCTAssertEqual([vc tapTargetAt:at(@"site")], 3);
	XCTAssertEqual([vc tapTargetAt:at(@"then")], 0);
}

- (void)testMarkedTextHoldsComposition {
	NSString *note				= [self noteWithText:@"a"];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	tv.selectedRange			= NSMakeRange(1, 0);
	XCTAssertFalse(_lib.composing);
	[tv setMarkedText:@"´" selectedRange:NSMakeRange(1, 0)];
	XCTAssertNotNil(tv.markedTextRange);
	XCTAssertTrue(_lib.composing);
	// the marked text is in the storage, so in the core too
	[self assertInStep:vc note:note];
	// no commands meanwhile, nor undo
	XCTAssertFalse([vc canPerformAction:@selector(formatBold:) withSender:nil]);
	XCTAssertFalse(tv.undoManager.canUndo);
	[tv insertText:@"é"];
	XCTAssertNil(tv.markedTextRange);
	XCTAssertFalse(_lib.composing);
	XCTAssertEqualObjects(tv.text, @"aé");
	[self assertInStep:vc note:note];

	// closing the note in the middle of a composition ends it
	[tv setMarkedText:@"に" selectedRange:NSMakeRange(1, 0)];
	XCTAssertTrue(_lib.composing);
	vc.noteID = nil;
	XCTAssertFalse(_lib.composing);
}

- (void)testRemoteEditEndsAComposition {
	NSString *note			   = [self noteWithText:@"abc"];
	BRSEditorViewController *a = [self editorOn:note];
	BRSEditorViewController *b = [self editorOn:note];
	a.textView.selectedRange   = NSMakeRange(3, 0);
	[a.textView setMarkedText:@"に" selectedRange:NSMakeRange(1, 0)];
	XCTAssertTrue(_lib.composing);
	b.textView.selectedRange = NSMakeRange(0, 0);
	[self type:@"Z" in:b];
	XCTAssertNil(a.textView.markedTextRange);
	[self spin];
	XCTAssertFalse(_lib.composing);
	XCTAssertEqualObjects(a.textView.text, @"Zabcに");
	[self assertInStep:a note:note];
}

- (void)testFailedReplacePutsTheViewBack {
	NSString *note				= [self noteWithText:@"🙂 ok"];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	// between the halves of a surrogate pair: the core refuses and sends the view back
	[tv.textStorage replaceCharactersInRange:NSMakeRange(1, 0) withString:@"x"];
	[self spin];
	XCTAssertEqualObjects(tv.text, @"🙂 ok");
	[self assertInStep:vc note:note];
	[tv.textStorage replaceCharactersInRange:NSMakeRange(1, 1) withString:@""];
	[self spin];
	XCTAssertEqualObjects(tv.text, @"🙂 ok");
	// typing goes on as usual afterwards
	tv.selectedRange = NSMakeRange(tv.text.length, 0);
	[self type:@"!" in:vc];
	XCTAssertEqualObjects([self coreText:note], @"🙂 ok!");
}

- (void)testTrashedNoteIsReadOnlyAndPurgedNoteEmpties {
	BRSEditorGoneRecorder *rec	= [[BRSEditorGoneRecorder alloc] init];
	NSString *note				= [self noteWithText:@"нотатка"];
	BRSEditorViewController *vc = [self editorOn:note];
	vc.delegate					= rec;
	XCTAssertTrue(vc.textView.editable);
	XCTAssertTrue([vc canPerformAction:@selector(trashNote:) withSender:nil]);
	[(id<BRSActions>)vc trashNote:nil];
	XCTAssertFalse(vc.textView.editable);
	XCTAssertFalse([vc canPerformAction:@selector(formatBold:) withSender:nil]);
	XCTAssertTrue([vc canPerformAction:@selector(restoreNote:) withSender:nil]);
	XCTAssertEqualObjects(vc.textView.text, @"нотатка");
	XCTAssertTrue([_lib purgeNote:note error:NULL]);
	[self spin];
	XCTAssertNil(vc.noteID);
	XCTAssertEqualObjects(vc.textView.text, @"");
	XCTAssertTrue(vc.textView.hidden);
	XCTAssertNotNil(vc.contentUnavailableConfiguration);
	XCTAssertEqual(rec.calls, 1u);
}

- (void)testOpeningAnotherNoteClosesTheFirst {
	NSString *one				= [self noteWithText:@"перша"];
	NSString *two				= [self noteWithText:@"друга"];
	BRSEditorViewController *vc = [self editorOn:one];
	vc.noteID					= two;
	XCTAssertEqualObjects(vc.textView.text, @"друга");
	vc.textView.selectedRange = NSMakeRange(0, 0);
	[self type:@"Ще " in:vc];
	XCTAssertEqualObjects([self coreText:two], @"Ще друга");
	XCTAssertEqualObjects([self coreText:one], @"перша");
	vc.noteID = nil;
	XCTAssertTrue(vc.textView.hidden);
	XCTAssertFalse(vc.textView.editable);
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

- (void)testPasteRichTextAsMarkdown {
	NSString *note				= [self noteWithText:@"ab"];
	BRSEditorViewController *vc = [self editorOn:note];
	BRSEditorTextView *tv		= (BRSEditorTextView *)vc.textView;
	tv.selectedRange			= NSMakeRange(1, 0);
	UIPasteboard *pb			= [UIPasteboard pasteboardWithUniqueName];
	pb.items = @[ @{@"public.html" : [@"<b>жир</b>" dataUsingEncoding:NSUTF8StringEncoding], @"public.utf8-plain-text" : @"жир"} ];
	XCTAssertTrue([vc textView:tv paste:pb plain:NO]);
	XCTAssertEqualObjects(tv.text, @"a**жир**b");
	XCTAssertEqual(tv.selectedRange.location, 8u);
	XCTAssertTrue([vc textView:tv paste:pb plain:YES]);
	XCTAssertEqualObjects(tv.text, @"a**жир**жирb");
	[self assertInStep:vc note:note];
	// one paste, one undo
	[tv.undoManager undo];
	[self spin];
	XCTAssertEqualObjects(tv.text, @"a**жир**b");
	[UIPasteboard removePasteboardWithName:pb.name];
}

// a pasted table is set apart from the text around it by blank lines
- (void)testPasteTableBetweenLines {
	NSString *note				= [self noteWithText:@"ab\nc"];
	BRSEditorViewController *vc = [self editorOn:note];
	BRSEditorTextView *tv		= (BRSEditorTextView *)vc.textView;
	tv.selectedRange			= NSMakeRange(1, 0);
	UIPasteboard *pb			= [UIPasteboard pasteboardWithUniqueName];
	NSString *html				= @"<table><tr><td>x</td><td>y</td></tr><tr><td>1</td><td>2</td></tr></table>";
	pb.items = @[ @{@"public.html" : [html dataUsingEncoding:NSUTF8StringEncoding], @"public.utf8-plain-text" : @"x\ty\n1\t2"} ];
	XCTAssertTrue([vc textView:tv paste:pb plain:NO]);
	XCTAssertEqualObjects(tv.text, @"a\n\n| x   | y   |\n| --- | --- |\n| 1   | 2   |\n\nb\nc");
	[self assertInStep:vc note:note];
	[UIPasteboard removePasteboardWithName:pb.name];
}

- (void)testNotesFormats {
	NSString *note				= [self noteWithText:@"- item\nplain"];
	BRSEditorViewController *vc = [self editorOn:note];
	id<BRSActions> act			= (id<BRSActions>)vc;
	UITextView *tv				= vc.textView;
	tv.selectedRange			= NSMakeRange(3, 0);
	[act formatTitle:nil];
	XCTAssertEqualObjects(tv.text, @"# item\nplain");
	[act formatHeading:nil];
	XCTAssertEqualObjects(tv.text, @"## item\nplain");
	[act formatSubheading:nil];
	XCTAssertEqualObjects(tv.text, @"### item\nplain");
	[act formatBody:nil];
	XCTAssertEqualObjects(tv.text, @"item\nplain");
	[self assertInStep:vc note:note];

	// Monostyle: a part of a line is inline code, the line a code block
	tv.selectedRange = NSMakeRange(0, 2);
	[act formatMonostyle:nil];
	XCTAssertEqualObjects(tv.text, @"`it`em\nplain");
	[tv.undoManager undo];
	XCTAssertEqualObjects(tv.text, @"item\nplain");
	tv.selectedRange = NSMakeRange(tv.text.length, 0);
	[act formatMonostyle:nil];
	XCTAssertTrue([tv.text containsString:@"```\nplain"], @"%@", tv.text);
	[self assertInStep:vc note:note];
}

- (void)testNotesInsertionsAndItems {
	NSString *note				= [self noteWithText:@"- a\n- b"];
	BRSEditorViewController *vc = [self editorOn:note];
	id<BRSActions> act			= (id<BRSActions>)vc;
	UITextView *tv				= vc.textView;
	tv.selectedRange			= NSMakeRange(2, 0);
	[act moveItemDown:nil];
	XCTAssertEqualObjects(tv.text, @"- b\n- a");
	[act moveItemUp:nil];
	XCTAssertEqualObjects(tv.text, @"- a\n- b");
	// Shift-Return stays in the item; Option-Tab is a tab, not an indent
	tv.selectedRange = NSMakeRange(3, 0);
	[vc shiftReturnKey:nil];
	XCTAssertEqualObjects(tv.text, @"- a\n  \n- b");
	[vc optionTabKey:nil];
	XCTAssertEqualObjects(tv.text, @"- a\n  \t\n- b");
	[self assertInStep:vc note:note];

	// ⌘K over a word: [word](), the caret where the address goes
	NSString *other				 = [self noteWithText:@"see docs"];
	BRSEditorViewController *two = [self editorOn:other];
	two.textView.selectedRange	 = NSMakeRange(4, 4);
	[(id<BRSActions>)two addLink:nil];
	XCTAssertEqualObjects(two.textView.text, @"see [docs]()");
	XCTAssertEqual(two.textView.selectedRange.location, 11u);
	// a divider and a table on lines of their own
	two.textView.selectedRange = NSMakeRange(two.textView.text.length, 0);
	[(id<BRSActions>)two insertDivider:nil];
	XCTAssertTrue([two.textView.text containsString:@"\n\n---\n"], @"%@", two.textView.text);
	[(id<BRSActions>)two insertNoteTable:nil];
	XCTAssertTrue([two.textView.text containsString:@"| --- | --- |"], @"%@", two.textView.text);
	[self assertInStep:two note:other];
}

// a table as in Notes: Tab and Return move through the cells and add rows, Select All takes the
// cell, then the table, then everything; outside a table the keys keep their meaning
- (void)testTableKeys {
	NSString *note				= [self noteWithText:@"x"];
	BRSEditorViewController *vc = [self editorOn:note];
	id<BRSActions> act			= (id<BRSActions>)vc;
	UITextView *tv				= vc.textView;
	tv.selectedRange			= NSMakeRange(1, 0);
	[act insertNoteTable:nil];
	[self spin];
	[self type:@"a" in:vc];
	[self type:@"\t" in:vc];
	[self type:@"bb" in:vc];
	[self type:@"\n" in:vc]; // the cell below
	[self type:@"c" in:vc];
	[self spin];
	NSArray<NSString *> *lines = [tv.text componentsSeparatedByString:@"\n"];
	XCTAssertEqualObjects(lines[2], @"| a   | bb  |", @"%@", tv.text);
	XCTAssertTrue([lines[4] hasPrefix:@"|     | c"], @"%@", tv.text);
	[self assertInStep:vc note:note];

	[tv selectAll:nil];
	XCTAssertEqualObjects([tv.text substringWithRange:tv.selectedRange], @"c");
	[tv selectAll:nil];
	XCTAssertTrue([[tv.text substringWithRange:tv.selectedRange] hasPrefix:@"| a"]);
	[tv selectAll:nil];
	XCTAssertEqual(tv.selectedRange.length, tv.text.length);

	// the table's commands only in a table
	tv.selectedRange = NSMakeRange([tv.text rangeOfString:@"bb"].location, 0);
	XCTAssertTrue([vc canPerformAction:@selector(tableAddColumnRight:) withSender:nil]);
	[act tableAddColumnRight:nil];
	XCTAssertTrue([tv.text containsString:@"| a   | bb  |     |"], @"%@", tv.text);
	tv.selectedRange = NSMakeRange(0, 0);
	XCTAssertFalse([vc canPerformAction:@selector(tableAddColumnRight:) withSender:nil]);
	[self assertInStep:vc note:note];

	// the table gone, its keys are the text's again
	tv.selectedRange = NSMakeRange(0, tv.text.length);
	[self type:@"plain" in:vc];
	[self spin];
	XCTAssertFalse([vc canPerformAction:@selector(tableAddColumnRight:) withSender:nil]);
	[self type:@"\t" in:vc];
	XCTAssertEqualObjects(tv.text, @"plain\t");
}

// the keys of docs/ui.md §6.2 are the editor's while its text has the focus
- (void)testKeyCommands {
	NSString *note										  = [self noteWithText:@"x"];
	BRSEditorViewController *vc							  = [self editorOn:note];
	NSMutableDictionary<NSString *, UIKeyCommand *> *keys = [NSMutableDictionary dictionary];
	for (UIKeyCommand *k in vc.keyCommands)
		keys[[NSString stringWithFormat:@"%@ %ld", k.input, (long)k.modifierFlags]] = k;
	const long cs = UIKeyModifierCommand | UIKeyModifierShift;
	XCTAssertEqual(keys[([NSString stringWithFormat:@"t %ld", cs])].action, @selector(formatTitle:));
	XCTAssertEqual(keys[([NSString stringWithFormat:@"l %ld", cs])].action, @selector(formatChecklist:));
	XCTAssertEqual(keys[([NSString stringWithFormat:@"\r %ld", (long)UIKeyModifierShift])].action, @selector(shiftReturnKey:));
	XCTAssertEqual(keys[([NSString stringWithFormat:@"t %ld", (long)(UIKeyModifierCommand | UIKeyModifierAlternate)])].action,
			@selector(insertNoteTable:));
	// Bold and Italic are the system's (UIKit's menu has them)
	XCTAssertNil(keys[([NSString stringWithFormat:@"b %ld", (long)UIKeyModifierCommand])]);
	// the menu bar's copy has them, and every item of it
	UIMenu *menu = BRSEditorViewController.formatMenu;
	XCTAssertGreaterThan(menu.children.count, 4u);
	[vc.textView resignFirstResponder];
	XCTAssertEqual(vc.keyCommands.count, 0u);
}

// the bars: Checklist out of editing goes on at the end of the note, the Format panel shows what
// the caret's line has
- (void)testBarsAndFormatPanel {
	NSString *note				= [self noteWithText:@"# Покупки\nхліб"];
	BRSEditorViewController *vc = [self editorOn:note];
	UITextView *tv				= vc.textView;
	[tv resignFirstResponder];
	[vc checklistButton:nil];
	XCTAssertTrue(tv.isFirstResponder);
	XCTAssertEqualObjects(tv.text, @"# Покупки\nхліб\n- [ ] ");
	[self type:@"молоко" in:vc];
	[self assertInStep:vc note:note];

	tv.selectedRange = NSMakeRange(3, 0);
	[vc formatButton:nil];
	XCTAssertEqual(vc.panel.state.paragraph, BRSParagraphTitle);
	XCTAssertTrue(vc.panel.state.enabled);
	tv.selectedRange = NSMakeRange(tv.text.length, 0);
	XCTAssertEqual(vc.panel.state.list, BRSListChecklist);
	XCTAssertEqual(vc.panel.state.paragraph, BRSParagraphBody);
	[vc closeFormatPanel:nil];
	[self spin];
}

// an attachment link is one thing: typing inside it lands at its nearer edge
- (void)testTypingInsideAnAttachmentLandsAtItsEdge {
	NSString *link				= @"![кіт](blob:00112233445566778899aabbccddeeff)";
	NSString *note				= [self noteWithText:[NSString stringWithFormat:@"a%@b", link]];
	BRSEditorViewController *vc = [self editorOn:note];
	BRSFakePresenter *p			= [[BRSFakePresenter alloc] init];
	vc.attachmentPresenter		= p;
	XCTAssertEqual(p.textView, vc.textView);
	XCTAssertTrue(p.editor != NULL);
	XCTAssertGreaterThan(p.updates, 0u);
	UITextView *tv	 = vc.textView;
	tv.selectedRange = NSMakeRange(3, 0); // inside "![кіт]": the caret goes to its edge
	XCTAssertEqual(tv.selectedRange.location, 1u);
	[self type:@"X" in:vc];
	XCTAssertEqualObjects(tv.text, ([NSString stringWithFormat:@"aX%@b", link]));
	// an edit the keyboard asks about
	XCTAssertFalse([vc textView:tv shouldChangeTextInRange:NSMakeRange(2 + link.length - 2, 0) replacementText:@"Y"]);
	XCTAssertEqualObjects(tv.text, ([NSString stringWithFormat:@"aX%@Yb", link]));
	[self assertInStep:vc note:note];
	vc.noteID = nil;
	XCTAssertTrue(p.editor == NULL);
}

// a marker cut by another attribute gets one bullet, not one at each part
- (void)testABulletIsDrawnOnce {
	NSTextStorage *ts = [[NSTextStorage alloc] initWithString:@"ab* cd"];
	UIFont *font	  = [UIFont systemFontOfSize:15];
	[ts addAttribute:BRSConcealAttribute value:@(BRS_CONCEAL_BULLET) range:NSMakeRange(2, 2)];
	[ts addAttribute:NSForegroundColorAttributeName value:UIColor.redColor range:NSMakeRange(3, 2)];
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

@end
