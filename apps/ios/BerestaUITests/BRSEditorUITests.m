// the editor's main flows on the seeded notes, on an iPhone and an iPad: a checklist ticked and
// continued, the Format panel, undo, the keys of a hardware keyboard

#import "BRSUITestCase.h"

@interface BRSEditorUITests : BRSUITestCase
@end

@implementation BRSEditorUITests

// the one of the buttons with this identifier that can be tapped now (the keyboard's bar, the
// navigation bar and the toolbar each have their own)
- (XCUIElement *)button:(NSString *)identifier {
	XCUIElementQuery *q = [self.app.buttons matchingIdentifier:identifier];
	XCTAssertTrue([q.firstMatch waitForExistenceWithTimeout:5], @"no button %@", identifier);
	for (XCUIElement *e in q.allElementsBoundByIndex)
		if (e.isHittable)
			return e;
	return q.firstMatch;
}

- (BOOL)isPad {
	return UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad;
}

// a seeded note open in the editor, its text view in editing with the caret at the end
- (XCUIElement *)openNote:(NSString *)title edit:(BOOL)edit {
	[self launchSeeded:YES arguments:@[]];
	[[self waitFor:title] tap];
	XCUIElement *editor = [self waitFor:@"editor"];
	XCTAssertTrue([[editor valueForKey:@"value"] containsString:title]);
	if (edit) {
		// below the text: the caret at its end
		[[editor coordinateWithNormalizedOffset:CGVectorMake(0.5, 0.9)] tap];
		XCTAssertTrue([self.app.keyboards.firstMatch waitForExistenceWithTimeout:5] || self.isPad);
	}
	return editor;
}

- (NSString *)textOf:(XCUIElement *)editor {
	return [editor valueForKey:@"value"];
}

- (void)testChecklistTickedAndContinued {
	XCUIElement *editor = [self openNote:@"Покупки" edit:NO];
	// a tap on a checkbox ticks it without bringing up the keyboard
	XCUIElement *box = [self.app.otherElements matchingIdentifier:@"checkbox"].firstMatch;
	if (!box.exists)
		box = [self element:@"checkbox"];
	XCTAssertTrue([box waitForExistenceWithTimeout:5]);
	XCTAssertEqualObjects(box.value, @"0");
	[box tap];
	XCTAssertTrue([[self textOf:editor] containsString:@"- [x] молоко"], @"%@", [self textOf:editor]);
	XCTAssertFalse(self.app.keyboards.firstMatch.exists && !self.isPad);

	// Return at the end of the last item makes the next one
	[[editor coordinateWithNormalizedOffset:CGVectorMake(0.5, 0.9)] tap];
	[self.app typeText:@"\ncheese"];
	NSString *text = [self textOf:editor].lowercaseString;
	XCTAssertTrue([text hasSuffix:@"- [ ] яблука #дім\n- [ ] cheese"], @"%@", text);
	[self shot:@"checklist"];
}

- (void)testFormatPanelAndUndo {
	XCUIElement *editor = [self openNote:@"Покупки" edit:YES];
	[[self button:@"format"] tap];
	XCTAssertTrue([[self waitFor:@"formatPanel"] waitForExistenceWithTimeout:5]);
	[self shot:@"panel"];
	[[self button:@"formatHeading"] tap];
	XCTAssertTrue([[self textOf:editor] containsString:@"\n## яблука"], @"%@", [self textOf:editor]);
	XCUIElement *heading = [self button:@"formatHeading"];
	XCTAssertTrue(heading.isSelected);

	// iPhone: the panel goes as it came (its close button), the nav bar's undo takes the change
	// back; iPad: the popover goes with a tap outside, ⌘Z takes it back
	if (self.isPad) {
		[[self.app coordinateWithNormalizedOffset:CGVectorMake(0.7, 0.6)] tap];
		XCUIElement *panel = [self element:@"formatPanel"];
		[self expectationForPredicate:[NSPredicate predicateWithFormat:@"exists == NO"] evaluatedWithObject:panel handler:nil];
		[self waitForExpectationsWithTimeout:5 handler:nil];
		// the keys go to the text again once the popover has gone
		[self expectationForPredicate:[NSPredicate predicateWithFormat:@"hasKeyboardFocus == YES"] evaluatedWithObject:editor handler:nil];
		[self waitForExpectationsWithTimeout:5 handler:nil];
		// a plain key first: XCUIAutomation loses the first ⌘ key it makes after another test's ⇧⌘
		// keys (by hand ⌘Z works straight away)
		[editor typeKey:XCUIKeyboardKeyRightArrow modifierFlags:0];
		[editor typeKey:@"z" modifierFlags:XCUIKeyModifierCommand];
	} else {
		[[self button:@"formatClose"] tap];
		[[self button:@"undo"] tap];
	}
	XCTAssertTrue([[self textOf:editor] containsString:@"- [ ] яблука"], @"%@", [self textOf:editor]);
}

// the keys of Notes with a hardware keyboard: ⇧⌘T makes the caret's line the title, ⇧⌘L a checklist
- (void)testFormatKeys {
	XCUIElement *editor = [self openNote:@"Ідеї" edit:YES];
	[self.app typeKey:@"t" modifierFlags:XCUIKeyModifierCommand | XCUIKeyModifierShift];
	XCTAssertTrue([[self textOf:editor] hasSuffix:@"\n# Кінець."], @"%@", [self textOf:editor]);
	[self.app typeKey:@"l" modifierFlags:XCUIKeyModifierCommand | XCUIKeyModifierShift];
	XCTAssertTrue([[self textOf:editor] hasSuffix:@"\n- [ ] Кінець."], @"%@", [self textOf:editor]);
}

@end
