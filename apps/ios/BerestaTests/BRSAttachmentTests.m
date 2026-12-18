// the attachment presenter in a real editor over a real library: what is inserted (paste, drop,
// files) becomes a link of the core shown as one box, the link's characters hidden; a missing
// attachment is a placeholder; Delete takes the link away (docs/ui.md §5.10)

#import <XCTest/XCTest.h>

#import "Attachments/BRSAttachmentImport.h"
#import "Attachments/BRSAttachmentPresenter.h"
#import "Attachments/BRSAttachmentSources.h"
#import "Attachments/BRSAttachmentView.h"
#import "Core/BRSLibrary.h"
#import "Editor/BRSEditorTextView.h"
#import "Editor/BRSEditorViewController.h"

// what the tests reach beyond the headers
@interface BRSAttachmentPresenter (Tests)
- (id)refAtIndex:(NSUInteger)index;
- (void)deleteRef:(id)ref;
- (void)move:(id)ref to:(NSUInteger)index;
- (UIMenu *)menuForRef:(id)ref;
- (NSArray<UIMenuElement *> *)attachMenuElements;
@end

@interface BRSEditorViewController (AttachmentTests) <BRSEditorTextViewHost>
@end

// a drop as UIKit hands it to the text view's drop delegate (only what the presenter asks)
@interface BRSFakeDrop : NSObject
@property UITextPosition *dropPosition;
@property UITextDropProposal *suggestedProposal;
@property NSArray<UIDragItem *> *items;
@property BOOL isSameView;
@end

@implementation BRSFakeDrop
- (id)dropSession {
	return self;
}
@end

@interface BRSAttachmentTests : XCTestCase
@end

@implementation BRSAttachmentTests {
	NSString *_dir;
	BRSLibrary *_lib;
	UIWindow *_window;
	BRSEditorViewController *_vc;
	BRSAttachmentPresenter *_presenter;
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
}

- (void)tearDown {
	_vc.noteID				   = nil;
	_window.hidden			   = YES;
	_window.rootViewController = nil;
	_window					   = nil;
	_vc						   = nil;
	_presenter				   = nil;
	[self spin:0.05];
	[_lib close];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}

- (void)spin:(NSTimeInterval)seconds {
	[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}

// turns of the run loop until the condition holds (5 s at most)
- (BOOL)waitUntil:(BOOL (^)(void))condition {
	NSDate *limit = [NSDate dateWithTimeIntervalSinceNow:5];
	while (!condition() && [limit timeIntervalSinceNow] > 0)
		[self spin:0.02];
	return condition();
}

// a note open in an editor with the presenter, in a window of the host app
- (UITextView *)open:(NSString *)text {
	NSError *error = nil;
	NSString *note = [_lib createNoteInFolder:nil text:text error:&error];
	XCTAssertNotNil(note, @"%@", error);
	_vc						   = [[BRSEditorViewController alloc] initWithLibrary:_lib];
	_presenter				   = [[BRSAttachmentPresenter alloc] initWithLibrary:_lib];
	_vc.attachmentPresenter	   = _presenter;
	UIWindowScene *scene	   = (UIWindowScene *)UIApplication.sharedApplication.connectedScenes.anyObject;
	_window					   = [[UIWindow alloc] initWithWindowScene:scene];
	_window.rootViewController = [[UINavigationController alloc] initWithRootViewController:_vc];
	[_window makeKeyAndVisible];
	_vc.noteID = note;
	[_window layoutIfNeeded];
	XCTAssertEqual(_presenter.textView, _vc.textView);
	XCTAssertTrue(_presenter.editor != NULL);
	return _vc.textView;
}

- (void)layOut:(UITextView *)tv {
	[tv.layoutManager ensureLayoutForTextContainer:tv.textContainer];
	[tv layoutIfNeeded];
}

- (NSString *)coreText {
	return [_lib textOfNote:_vc.noteID error:NULL];
}

// the one link of an attachment in the text
- (NSRange)linkIn:(NSString *)text image:(BOOL)image {
	NSString *pattern		= image ? @"!\\[[^\\]]+\\]\\(blob:[0-9a-f]{32}\\)" : @"(?<!!)\\[[^\\]]+\\]\\(blob:[0-9a-f]{32}\\)";
	NSRegularExpression *re = [NSRegularExpression regularExpressionWithPattern:pattern options:0 error:NULL];
	NSArray *all			= [re matchesInString:text options:0 range:NSMakeRange(0, text.length)];
	XCTAssertEqual(all.count, 1u, @"%@", text);
	return all.count ? [all.firstObject range] : NSMakeRange(NSNotFound, 0);
}

- (BRSAttachmentView *)viewIn:(UITextView *)tv {
	for (UIView *v in tv.subviews)
		if ([v isKindOfClass:BRSAttachmentView.class] && !v.hidden)
			return (BRSAttachmentView *)v;
	return nil;
}

- (NSData *)pngOfSize:(CGSize)size {
	UIGraphicsImageRendererFormat *f = [UIGraphicsImageRendererFormat preferredFormat];
	f.scale							 = 1;
	UIImage *image = [[[UIGraphicsImageRenderer alloc] initWithSize:size format:f] imageWithActions:^(UIGraphicsImageRendererContext *c) {
	  [UIColor.systemTealColor setFill];
	  UIRectFill(CGRectMake(0, 0, size.width, size.height));
	}];
	return UIImagePNGRepresentation(image);
}

- (NSString *)write:(NSData *)data named:(NSString *)name {
	NSString *path = [_dir stringByAppendingPathComponent:name];
	XCTAssertTrue([data writeToFile:path atomically:YES]);
	return path;
}

- (BRSAttachmentFile *)file:(NSString *)path {
	BRSAttachmentFile *f = [BRSAttachmentFile new];
	f.path				 = path;
	f.name				 = path.lastPathComponent;
	f.mime				 = BRSMimeTypeForFileName(f.name);
	return f;
}

// the glyphs of a link: the first one the box, the rest nothing
- (void)assertHidden:(NSRange)link in:(UITextView *)tv {
	NSLayoutManager *lm = tv.layoutManager;
	NSUInteger first	= [lm glyphIndexForCharacterAtIndex:link.location];
	XCTAssertEqual([lm propertyForGlyphAtIndex:first], NSGlyphPropertyControlCharacter);
	for (NSUInteger i = link.location + 1; i < NSMaxRange(link); i++)
		XCTAssertEqual([lm propertyForGlyphAtIndex:[lm glyphIndexForCharacterAtIndex:i]], NSGlyphPropertyNull, @"at %lu", (unsigned long)i);
}


/* ==== inserting ==== */

// an image pasted as data: a link of the core, its characters one box of the image's size, the
// caret after it, the line as tall as the box
- (void)testImagePastedFromThePasteboard {
	UITextView *tv	 = [self open:@"# Фото\nперед "];
	UIPasteboard *pb = [UIPasteboard pasteboardWithUniqueName];
	pb.items		 = @[ @{UTTypePNG.identifier : [self pngOfSize:CGSizeMake(60, 40)]} ];
	XCTAssertTrue(BRSPasteboardHasAttachments(pb));
	XCTAssertTrue([_presenter canInsertFromPasteboard:pb]);
	tv.selectedRange = NSMakeRange(tv.text.length, 0);
	// through the editor, as ⌘V and the edit menu go
	XCTAssertTrue([_vc textView:(BRSEditorTextView *)tv paste:pb plain:NO]);
	XCTAssertTrue([self waitUntil:^BOOL {
	  return !self->_presenter.inserting && [tv.text containsString:@"blob:"];
	}]);
	[self spin:0.05];
	[self layOut:tv];

	NSRange link = [self linkIn:tv.text image:YES];
	XCTAssertTrue([[tv.text substringWithRange:link] hasSuffix:@")"]);
	XCTAssertTrue([[tv.text substringWithRange:link] containsString:@".png]"], @"%@", tv.text);
	XCTAssertEqualObjects(tv.text, [self coreText]);
	XCTAssertEqual(tv.selectedRange.location, NSMaxRange(link));
	XCTAssertTrue(NSEqualRanges([_presenter attachmentRangeAtIndex:link.location + 3], link));
	XCTAssertEqual([_presenter attachmentRangeAtIndex:0].location, (NSUInteger)NSNotFound);
	[self assertHidden:link in:tv];

	CGRect box = [_presenter frameOfAttachmentAtIndex:link.location];
	XCTAssertEqual(box.size.width, 60);
	XCTAssertEqual(box.size.height, 40);
	BRSAttachmentView *v = [self viewIn:tv];
	XCTAssertNotNil(v);
	XCTAssertEqual(v.kind, BRSAttachmentViewImage);
	XCTAssertEqual(v.state, BRSAttachmentViewReady);
	XCTAssertNotNil(v.picture);
	XCTAssertTrue(CGRectEqualToRect(v.frame, box));
	CGRect line = [tv.layoutManager lineFragmentRectForGlyphAtIndex:[tv.layoutManager glyphIndexForCharacterAtIndex:link.location]
													 effectiveRange:NULL];
	XCTAssertGreaterThanOrEqual(line.size.height, 44);
	// a tap on the box is the attachment's, not the caret's
	CGPoint inBox = CGPointMake(CGRectGetMidX(box), CGRectGetMidY(box));
	XCTAssertEqual([(BRSEditorTextView *)tv characterIndexAtPoint:inBox], link.location);

	// selected with the text around it
	tv.selectedRange = NSMakeRange(0, tv.text.length);
	XCTAssertTrue(v.selected);
	tv.selectedRange = NSMakeRange(0, 0);
	XCTAssertFalse(v.selected);
	// the editor lists it for VoiceOver
	XCTAssertTrue([[_presenter attachmentAccessibilityElements] containsObject:v]);
	XCTAssertEqualObjects(v.accessibilityIdentifier, @"attachment");
}

// a picture that is here but not decrypted (the cache trimmed, the app started again) is drawn
// sharper than its thumbnail once the note shows: a phone's width wants more than 400 pixels
- (void)testPictureIsDecryptedToBeDrawnSharp {
	UITextView *tv	 = [self open:@"# Фото\n"];
	UIPasteboard *pb = [UIPasteboard pasteboardWithUniqueName];
	pb.items		 = @[ @{UTTypePNG.identifier : [self pngOfSize:CGSizeMake(1600, 1000)]} ];
	tv.selectedRange = NSMakeRange(tv.text.length, 0);
	XCTAssertTrue([_vc textView:(BRSEditorTextView *)tv paste:pb plain:NO]);
	XCTAssertTrue([self waitUntil:^BOOL {
	  return !self->_presenter.inserting && [tv.text containsString:@"blob:"];
	}]);
	NSString *note = _vc.noteID;
	_vc.noteID	   = nil;
	[_lib trimCacheToBytes:0];

	// another editor and presenter, as after a new start of the app
	_vc						   = [[BRSEditorViewController alloc] initWithLibrary:_lib];
	_presenter				   = [[BRSAttachmentPresenter alloc] initWithLibrary:_lib];
	_vc.attachmentPresenter	   = _presenter;
	_window.rootViewController = [[UINavigationController alloc] initWithRootViewController:_vc];
	_vc.noteID				   = note;
	[_window layoutIfNeeded];
	tv = _vc.textView;
	[self layOut:tv];
	XCTAssertTrue([self waitUntil:^BOOL {
	  UIImage *p = [self viewIn:tv].picture;
	  return p && p.size.width * p.scale > 500;
	}],
			@"still the thumbnail: %@", NSStringFromCGSize([self viewIn:tv].picture.size));
}

// a PDF shows its first page, as wide as the text and as tall as the page's aspect wants
- (void)testPDFShowsItsFirstPage {
	UITextView *tv			 = [self open:@"звіт\n"];
	UIGraphicsPDFRenderer *r = [[UIGraphicsPDFRenderer alloc] initWithBounds:CGRectMake(0, 0, 612, 792)];
	NSData *pdf				 = [r PDFDataWithActions:^(UIGraphicsPDFRendererContext *c) {
	  [c beginPage];
	  [@"Сторінка" drawAtPoint:CGPointMake(72, 72) withAttributes:@{NSFontAttributeName : [UIFont systemFontOfSize:40]}];
	}];
	BRSImageInfo *info		 = BRSImageInfoForPDF([self write:pdf named:@"first.pdf"]);
	XCTAssertEqual(info.width, 612u);
	XCTAssertEqual(info.height, 792u);
	XCTAssertGreaterThan(info.thumbnail.length, 0u);

	BRSAttachmentFile *f = [self file:[self write:pdf named:@"Звіт.pdf"]];
	f.temporary			 = NO;
	[_presenter insertFiles:@[ f ] atPosition:tv.text.length];
	XCTAssertTrue([self waitUntil:^BOOL {
	  return !self->_presenter.inserting;
	}]);
	[self spin:0.05];
	[self layOut:tv];
	NSRange link = [self linkIn:tv.text image:NO];
	XCTAssertTrue([[tv.text substringWithRange:link] hasPrefix:@"[Звіт.pdf]"], @"%@", tv.text);
	XCTAssertEqualObjects(tv.text, [self coreText]);
	[self assertHidden:link in:tv];
	BRSAttachmentView *v = [self viewIn:tv];
	XCTAssertEqual(v.kind, BRSAttachmentViewPage);
	XCTAssertNotNil(v.picture);
	CGSize s = [_presenter frameOfAttachmentAtIndex:link.location].size;
	XCTAssertGreaterThan(s.width, 100);
	XCTAssertEqualWithAccuracy(s.width / s.height, 612.0 / 792.0, 0.01);
	XCTAssertTrue([NSFileManager.defaultManager fileExistsAtPath:f.path]); // not a temporary file: kept
}

// another file is a chip of 320 × 48 (narrower in a narrow window); a temporary copy goes once
// attached
- (void)testOtherFileIsAChip {
	UITextView *tv		 = [self open:@""];
	NSString *folder	 = BRSNewPastedFilesFolder(NULL);
	BRSAttachmentFile *f = [self file:[folder stringByAppendingPathComponent:@"нотатки.txt"]];
	XCTAssertTrue([[@"текст" dataUsingEncoding:NSUTF8StringEncoding] writeToFile:f.path atomically:YES]);
	f.temporary = YES;
	[_presenter insertFiles:@[ f ] atPosition:0];
	XCTAssertTrue(_presenter.inserting);
	XCTAssertTrue([self waitUntil:^BOOL {
	  return !self->_presenter.inserting;
	}]);
	[self spin:0.05];
	[self layOut:tv];
	NSRange link = [self linkIn:tv.text image:NO];
	XCTAssertTrue([tv.text hasPrefix:@"[нотатки.txt](blob:"], @"%@", tv.text);
	BRSAttachmentView *v = [self viewIn:tv];
	XCTAssertEqual(v.kind, BRSAttachmentViewChip);
	XCTAssertEqualObjects(v.name, @"нотатки.txt");
	XCTAssertEqualObjects(v.symbol, @"doc.text");
	CGSize s = [_presenter frameOfAttachmentAtIndex:link.location].size;
	XCTAssertEqual(s.width, MIN(320, tv.textContainer.size.width - 2 * tv.textContainer.lineFragmentPadding));
	XCTAssertGreaterThanOrEqual(s.height, 48);
	XCTAssertFalse([NSFileManager.defaultManager fileExistsAtPath:folder]);
}

// a large file (≥ 16 MB) shows "Attaching …" over the editor while it is encrypted
- (void)testLargeFileShowsProgress {
	UITextView *tv = [self open:@""];
	NSString *path = [_dir stringByAppendingPathComponent:@"великий.bin"];
	XCTAssertTrue([[NSMutableData dataWithLength:17 << 20] writeToFile:path atomically:NO]);
	BRSAttachmentFile *f  = [self file:path];
	UIView * (^hud)(void) = ^UIView * {
	  for (UIView *v in tv.superview.subviews)
		  if ([v.accessibilityLabel containsString:@"великий.bin"])
			  return v;
	  return nil;
	};
	[_presenter insertFiles:@[ f ] atPosition:0];
	XCTAssertNotNil(hud());
	XCTAssertTrue([self waitUntil:^BOOL {
	  return !self->_presenter.inserting;
	}]);
	XCTAssertNil(hud());
	XCTAssertTrue([tv.text hasPrefix:@"[великий.bin](blob:"], @"%@", tv.text);
}

// a drop or a paste of files: their item providers load, then attach in their order
- (void)testItemProvidersAttachInOrder {
	UITextView *tv	   = [self open:@"x"];
	NSString *png	   = [self write:[self pngOfSize:CGSizeMake(30, 30)] named:@"square.png"];
	NSString *txt	   = [self write:[@"a" dataUsingEncoding:NSUTF8StringEncoding] named:@"a.txt"];
	NSItemProvider *p1 = [[NSItemProvider alloc] initWithContentsOfURL:[NSURL fileURLWithPath:png]];
	NSItemProvider *p2 = [[NSItemProvider alloc] initWithContentsOfURL:[NSURL fileURLWithPath:txt]];
	// as a drag from Files gives them (a provider made here has no name of its own)
	p1.suggestedName = @"square.png";
	p2.suggestedName = @"a.txt";
	// text is no attachment: the text view's own
	NSItemProvider *text = [[NSItemProvider alloc] initWithObject:@"просто текст"];
	XCTAssertTrue(BRSItemProviderIsAttachment(p1));
	XCTAssertFalse(BRSItemProviderIsAttachment(text));
	XCTAssertTrue(([_presenter insertItemProviders:@[ p1, p2 ] atPosition:1]));
	XCTAssertTrue(_presenter.inserting);
	XCTAssertTrue([self waitUntil:^BOOL {
	  return !self->_presenter.inserting && [tv.text containsString:@"a.txt"];
	}]);
	XCTAssertTrue([tv.text hasPrefix:@"x![square.png](blob:"], @"%@", tv.text);
	XCTAssertTrue([tv.text containsString:@")[a.txt](blob:"], @"%@", tv.text);
	XCTAssertEqualObjects(tv.text, [self coreText]);
	XCTAssertFalse([_presenter insertItemProviders:@[ text ] atPosition:0]);
}

// a copied attachment pastes its link: the same blob, no copy of the file
- (void)testCopiedLinkPastesTheSameAttachment {
	NSString *link	 = @"![кіт.png](blob:00112233445566778899aabbccddeeff)";
	UITextView *tv	 = [self open:@"a"];
	UIPasteboard *pb = [UIPasteboard pasteboardWithUniqueName];
	pb.items		 = @[ @{BRSAttachmentLinkPasteboardType : [link dataUsingEncoding:NSUTF8StringEncoding]} ];
	XCTAssertTrue(BRSPasteboardHasAttachments(pb));
	XCTAssertTrue([_presenter insertFromPasteboard:pb atPosition:1]);
	XCTAssertEqualObjects(tv.text, ([NSString stringWithFormat:@"a%@", link]));
	XCTAssertEqualObjects(tv.text, [self coreText]);
	// text with a picture of itself (Word, Pages) is text
	UIPasteboard *rich = [UIPasteboard pasteboardWithUniqueName];
	rich.items		   = @[ @{UTTypeUTF8PlainText.identifier : @"слово", UTTypePNG.identifier : [self pngOfSize:CGSizeMake(4, 4)]} ];
	XCTAssertFalse(BRSPasteboardHasAttachments(rich));
}


/* ==== showing ==== */

// an attachment of another device, not synced yet: a placeholder with the link's name
- (void)testMissingAttachmentIsAPlaceholder {
	UITextView *tv = [self open:@"a\n![кіт](blob:00112233445566778899aabbccddeeff)\n[звіт.pdf](blob:ffeeddccbbaa99887766554433221100)"];
	[self spin:0.05];
	[self layOut:tv];
	NSRange image = [tv.text rangeOfString:@"![кіт]"];
	CGRect box	  = [_presenter frameOfAttachmentAtIndex:image.location];
	XCTAssertEqual(box.size.width, 240);
	XCTAssertEqual(box.size.height, 160);
	NSMutableArray<BRSAttachmentView *> *views = [NSMutableArray array];
	for (UIView *v in tv.subviews)
		if ([v isKindOfClass:BRSAttachmentView.class])
			[views addObject:(BRSAttachmentView *)v];
	XCTAssertEqual(views.count, 2u);
	BRSAttachmentView *cat = nil, *report = nil;
	for (BRSAttachmentView *v in views) {
		if ([v.name isEqualToString:@"кіт"])
			cat = v;
		if ([v.name isEqualToString:@"звіт.pdf"])
			report = v;
	}
	XCTAssertEqual(cat.state, BRSAttachmentViewUnknown);
	XCTAssertEqual(cat.kind, BRSAttachmentViewImage);
	XCTAssertNil(cat.picture);
	XCTAssertEqual(report.state, BRSAttachmentViewUnknown);
	XCTAssertEqual(report.kind, BRSAttachmentViewChip);
	XCTAssertGreaterThan(report.detail.length, 0u);
	// a tap shows why it cannot open; nothing else happens
	XCTAssertTrue([_presenter tapAtCharacterIndex:image.location]);
	XCTAssertEqual([[_presenter valueForKey:@"failure"] code], BRS_ERR_NOTFOUND);
	// its menu: nothing to open, copy or share, but it can go
	UIMenu *menu = [_presenter menuForRef:[_presenter refAtIndex:image.location]];
	UIMenu *open = (UIMenu *)menu.children.firstObject;
	for (UIMenuElement *e in open.children)
		XCTAssertTrue(((UIAction *)e).attributes & UIMenuElementAttributesDisabled, @"%@", e.title);
	XCTAssertEqual(menu.children.count, 2u);
}


/* ==== editing ==== */

// Delete takes the link out of the text; undo brings it back; a drag moves it
- (void)testDeleteAndMove {
	UITextView *tv = [self open:@"один\nдва"];
	NSString *png  = [self write:[self pngOfSize:CGSizeMake(20, 20)] named:@"dot.png"];
	[_presenter insertFiles:@[ [self file:png] ] atPosition:4];
	XCTAssertTrue([self waitUntil:^BOOL {
	  return !self->_presenter.inserting;
	}]);
	[self spin:0.05];
	NSRange link	 = [self linkIn:tv.text image:YES];
	NSString *linked = tv.text;
	XCTAssertEqual(link.location, 4u);

	// the menu of an attachment that is here
	UIMenu *menu		   = [_presenter menuForRef:[_presenter refAtIndex:link.location]];
	NSMutableArray *titles = [NSMutableArray array];
	for (UIMenu *group in menu.children)
		for (UIMenuElement *e in group.children)
			[titles addObject:e.title];
	XCTAssertEqual(titles.count, 6u, @"%@", titles); // Quick Look, Share, Copy, Save Image, Save to Files, Delete

	// moved to the end: one step of undo
	[_presenter move:[_presenter refAtIndex:link.location] to:tv.text.length];
	[self spin:0.05];
	NSString *link_ = [linked substringWithRange:link];
	XCTAssertEqualObjects(tv.text, ([NSString stringWithFormat:@"один\nдва%@", link_]));
	XCTAssertEqualObjects(tv.text, [self coreText]);

	NSRange moved = [self linkIn:tv.text image:YES];
	[_presenter deleteRef:[_presenter refAtIndex:moved.location]];
	[self spin:0.05];
	XCTAssertEqualObjects(tv.text, @"один\nдва");
	XCTAssertEqualObjects(tv.text, [self coreText]);
	XCTAssertNil([self viewIn:tv]);
	[tv.undoManager undo];
	[self spin:0.05];
	XCTAssertEqualObjects(tv.text, ([NSString stringWithFormat:@"один\nдва%@", link_]));
	[self layOut:tv];
	XCTAssertNotNil([self viewIn:tv]);
}

// a drop of files: a copy at the drop point (out of a link), the text view's own for text; an
// attachment dragged within its note moves
- (void)testDrop {
	UITextView *tv			 = [self open:@"один два"];
	id<UITextDropDelegate> d = (id<UITextDropDelegate>)_presenter;
	XCTAssertEqual(tv.textDropDelegate, d);
	NSString *png		   = [self write:[self pngOfSize:CGSizeMake(10, 10)] named:@"dot.png"];
	NSItemProvider *file   = [[NSItemProvider alloc] initWithContentsOfURL:[NSURL fileURLWithPath:png]];
	file.suggestedName	   = @"dot.png";
	BRSFakeDrop *drop	   = [BRSFakeDrop new];
	drop.suggestedProposal = [[UITextDropProposal alloc] initWithDropOperation:UIDropOperationCopy];
	drop.items			   = @[ [[UIDragItem alloc] initWithItemProvider:file] ];
	drop.dropPosition	   = [tv positionFromPosition:tv.beginningOfDocument offset:4];
	UITextDropProposal *p  = [d textDroppableView:tv proposalForDrop:(id<UITextDropRequest>)drop];
	XCTAssertEqual(p.operation, UIDropOperationCopy);
	XCTAssertEqual(p.dropPerformer, UITextDropPerformerDelegate);
	[d textDroppableView:tv willPerformDrop:(id<UITextDropRequest>)drop];
	XCTAssertTrue([self waitUntil:^BOOL {
	  return !self->_presenter.inserting && [tv.text containsString:@"blob:"];
	}]);
	XCTAssertTrue([tv.text hasPrefix:@"один![dot.png](blob:"], @"%@", tv.text);
	XCTAssertTrue([tv.text hasSuffix:@") два"], @"%@", tv.text);

	// text is the text view's
	BRSFakeDrop *text	   = [BRSFakeDrop new];
	text.suggestedProposal = drop.suggestedProposal;
	text.items			   = @[ [[UIDragItem alloc] initWithItemProvider:[[NSItemProvider alloc] initWithObject:@"слово"]] ];
	XCTAssertEqual([d textDroppableView:tv proposalForDrop:(id<UITextDropRequest>)text], text.suggestedProposal);

	// the attachment dragged to the start: moved, not copied
	[self spin:0.05];
	NSRange link		   = [self linkIn:tv.text image:YES];
	NSString *linkText	   = [tv.text substringWithRange:link];
	UIDragItem *dragged	   = [[UIDragItem alloc] initWithItemProvider:file];
	dragged.localObject	   = [_presenter refAtIndex:link.location];
	BRSFakeDrop *move	   = [BRSFakeDrop new];
	move.suggestedProposal = drop.suggestedProposal;
	move.items			   = @[ dragged ];
	move.dropPosition	   = tv.beginningOfDocument;
	XCTAssertEqual([d textDroppableView:tv proposalForDrop:(id<UITextDropRequest>)move].operation, UIDropOperationMove);
	[d textDroppableView:tv willPerformDrop:(id<UITextDropRequest>)move];
	[self spin:0.05];
	XCTAssertEqualObjects(tv.text, ([NSString stringWithFormat:@"%@один два", linkText]));
	XCTAssertEqualObjects(tv.text, [self coreText]);

	// nothing into the trash
	tv.editable = NO;
	XCTAssertEqual([d textDroppableView:tv proposalForDrop:(id<UITextDropRequest>)drop].operation, UIDropOperationForbidden);
}

// Attach File's menu: the photo library and Files always; the camera and the scanner where the
// device has them
- (void)testAttachMenu {
	[self open:@""];
	XCTAssertNotNil([_presenter attachMenu]);
	NSMutableArray *ids = [NSMutableArray array];
	for (UIMenuElement *e in [_presenter attachMenuElements]) {
		[ids addObject:((UIAction *)e).identifier];
		XCTAssertFalse(((UIAction *)e).attributes & UIMenuElementAttributesDisabled);
	}
	XCTAssertTrue([ids containsObject:@"attach.photos"]);
	XCTAssertTrue([ids containsObject:@"attach.files"]);
	XCTAssertEqual([ids containsObject:@"attach.camera"], [BRSAttachmentSources isAvailable:BRSAttachmentSourceCamera]);
	XCTAssertEqual([ids containsObject:@"attach.scan"], [BRSAttachmentSources isAvailable:BRSAttachmentSourceScanner]);
	// nothing to attach to in the trash
	_vc.textView.editable = NO;
	for (UIMenuElement *e in [_presenter attachMenuElements])
		XCTAssertTrue(((UIAction *)e).attributes & UIMenuElementAttributesDisabled);
}

@end
