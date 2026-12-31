// attachments in the editor (docs/ui.md §5.10): the seeded note "Карпати" has a picture. A tap
// opens Quick Look, a long press the attachment's menu; the paperclip shows the sources

#import "BRSUITestCase.h"

@interface BRSAttachmentUITests : BRSUITestCase
@end

@implementation BRSAttachmentUITests

- (XCUIElement *)openPicture {
	// the menus' titles below are English
	[self launchSeeded:YES arguments:@[ @"-AppleLanguages", @"(en)", @"-AppleLocale", @"en" ]];
	[[self waitFor:@"Карпати"] tap];
	XCUIElement *editor = [self waitFor:@"editor"];
	XCTAssertTrue([[editor valueForKey:@"value"] containsString:@"![Карпати.jpg](blob:"]);
	XCUIElement *picture = [self.app.buttons matchingIdentifier:@"attachment"].firstMatch;
	XCTAssertTrue([picture waitForExistenceWithTimeout:5]);
	// VoiceOver: the name without ".jpg", the kind of file in the value
	XCTAssertEqualObjects(picture.label, @"Карпати");
	XCTAssertTrue([picture.value hasPrefix:@"JPEG"], @"%@", picture.value);
	return picture;
}

- (void)testTapOpensQuickLook {
	XCUIElement *picture = [self openPicture];
	[self shot:@"picture"];
	[picture tap];
	XCUIElement *ql = [self.app.otherElements matchingIdentifier:@"quickLook"].firstMatch;
	XCTAssertTrue([ql waitForExistenceWithTimeout:10]);
	[self shot:@"quickLook"];
	// until Quick Look itself is gone: while the picture loads (seconds on a simulator) its close
	// button does nothing and may leave the tree, and later it hides its bars, which a tap in the
	// middle shows again
	XCUIElement *close = self.app.buttons[@"QLOverlayDoneButtonAccessibilityIdentifier"];
	for (int i = 0; i < 10 && ql.exists; i++) {
		if ([close waitForExistenceWithTimeout:3])
			[close tap];
		else if (ql.exists)
			[[ql coordinateWithNormalizedOffset:CGVectorMake(0.5, 0.5)] tap];
		[ql waitForNonExistenceWithTimeout:2];
	}
	XCTAssertFalse(ql.exists);
	// back in the note, no keyboard brought up by the tap
	XCTAssertTrue([[self element:@"editor"] waitForExistenceWithTimeout:5]);
	XCTAssertTrue(picture.exists);
}

// an open context menu beside a drag interaction never lets the app go idle for XCUITest (each
// step then waits a minute): run on the iPhone only, the iPad's menu is the same
- (void)testLongPressMenuDeletes {
	if (UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad)
		return;
	XCUIElement *picture = [self openPicture];
	[picture pressForDuration:1.0];
	XCUIElement *del = self.app.buttons[@"attachment.delete"];
	XCTAssertTrue([del waitForExistenceWithTimeout:5]);
	for (NSString *item in @[ @"quickLook", @"share", @"copy", @"saveImage", @"saveToFiles" ])
		XCTAssertTrue(self.app.buttons[[@"attachment." stringByAppendingString:item]].exists, @"no %@", item);
	[self shot:@"menu"];
	[del tap];
	XCTAssertTrue([picture waitForNonExistenceWithTimeout:5]);
	XCUIElement *editor = [self element:@"editor"];
	XCTAssertFalse([[editor valueForKey:@"value"] containsString:@"blob:"]);
}

// the picture dragged up to the title moves there
- (void)testDragMovesThePicture {
	XCUIElement *picture = [self openPicture];
	XCUIElement *editor	 = [self element:@"editor"];
	XCUIElement *date	 = [self.app.staticTexts matchingIdentifier:@"noteDate"].firstMatch;
	// held over the place, so the text view has settled where the drop goes
	[picture pressForDuration:1.0 thenDragToElement:date withVelocity:XCUIGestureVelocitySlow thenHoldForDuration:1.0];
	NSString *text = nil;
	for (int i = 0; i < 50; i++) {
		text		 = [editor valueForKey:@"value"];
		NSRange link = [text rangeOfString:@"![Карпати.jpg](blob:"], line = [text rangeOfString:@"Гори взимку."];
		if (link.location != NSNotFound && link.location < line.location)
			break;
		[NSThread sleepForTimeInterval:0.2];
	}
	// moved, not copied: one link, now before the second line
	XCTAssertLessThan([text rangeOfString:@"![Карпати.jpg]"].location, [text rangeOfString:@"Гори взимку."].location, @"%@", text);
	XCTAssertEqual([text componentsSeparatedByString:@"blob:"].count, 2u, @"%@", text);
	[self shot:@"dragged"];
}

- (void)testPaperclipShowsTheSources {
	[self openPicture];
	XCUIElementQuery *clips = [self.app.buttons matchingIdentifier:@"attach"];
	XCUIElement *clip		= clips.firstMatch;
	for (XCUIElement *e in clips.allElementsBoundByIndex)
		if (e.isHittable)
			clip = e;
	[clip tap];
	XCUIElement *photos = self.app.buttons[@"attach.photos"];
	XCTAssertTrue([photos waitForExistenceWithTimeout:5]);
	XCTAssertTrue(self.app.buttons[@"attach.files"].exists);
	[self shot:@"sources"];
}

@end
