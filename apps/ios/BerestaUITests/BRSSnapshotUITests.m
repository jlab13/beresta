// the steps of snapshot.sh: not a test of its own, a way to drive the app from the command line.
// The steps come in the environment (BRS_STEPS, one per line; xcodebuild passes
// TEST_RUNNER_BRS_STEPS on); without them the test is skipped.
//
//   launch [seed] [dark] [uk|en] [landscape] [onboarding]   the app on a new library (seed: sample
//                              notes; onboarding: the first run's pages instead)
//   tap <id or label>          press <id or label>     (a long press: context menus)
//   tapat <x> <y>              a point of the screen in fractions of its size (outside a popover)
//   type <text>                key <key> [cmd] [shift] [alt] [ctrl]   (return, tab, escape, delete, up, down, left, right, or a character)
//   swipe <left|right|up|down> [id or label]
//   back                       the navigation bar's back button
//   rotate <portrait|landscape>
//   wait <seconds>
//   shot [name]                a screenshot in the result
//   dump                       the accessibility tree as text in the result
//   audit                      the accessibility audit's issues as text in the result

#import "BRSUITestCase.h"

@interface BRSSnapshotUITests : BRSUITestCase
@end

@implementation BRSSnapshotUITests {
	NSUInteger _shots;
}

- (void)testSteps {
	NSString *steps = NSProcessInfo.processInfo.environment[@"BRS_STEPS"];
	if (!steps.length) {
		XCTSkip(@"no BRS_STEPS: run it through snapshot.sh");
		return;
	}
	for (NSString *line in [steps componentsSeparatedByString:@"\n"]) {
		NSString *step = [line stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
		if (step.length)
			[XCTContext runActivityNamed:step
								   block:^(id<XCTActivity> activity) {
									 [self run:step];
								   }];
	}
}

- (void)run:(NSString *)step {
	NSRange space			   = [step rangeOfString:@" "];
	NSString *verb			   = space.location == NSNotFound ? step : [step substringToIndex:space.location];
	NSString *rest			   = space.location == NSNotFound ? @"" : [step substringFromIndex:space.location + 1];
	NSArray<NSString *> *words = rest.length ? [rest componentsSeparatedByString:@" "] : @[];

	if ([verb isEqualToString:@"launch"]) {
		NSMutableArray *args = [NSMutableArray array];
		// the simulator's own appearance: the app has no setting that would override it
		XCUIDevice.sharedDevice.appearance = [words containsObject:@"dark"] ? XCUIDeviceAppearanceDark : XCUIDeviceAppearanceLight;
		NSString *lang					   = [words containsObject:@"en"] ? @"en" : @"uk";
		[args addObjectsFromArray:@[ @"-AppleLanguages", [NSString stringWithFormat:@"(%@)", lang], @"-AppleLocale", lang ]];
		if ([words containsObject:@"onboarding"])
			[args addObjectsFromArray:@[ @"-BRSOnboarding", @"YES" ]];
		XCUIDevice.sharedDevice.orientation =
				[words containsObject:@"landscape"] ? UIDeviceOrientationLandscapeLeft : UIDeviceOrientationPortrait;
		[self launchSeeded:[words containsObject:@"seed"] arguments:args];
	} else if ([verb isEqualToString:@"tap"]) {
		XCUIElement *e = [self waitFor:rest];
		if (e.elementType == XCUIElementTypeTextView)
			[self tapIn:e];
		else
			[e tap];
	} else if ([verb isEqualToString:@"tapat"] && words.count == 2)
		// a point of the screen, as fractions of its width and height ("tapat 0.5 0.9")
		[[self.app coordinateWithNormalizedOffset:CGVectorMake(words[0].doubleValue, words[1].doubleValue)] tap];
	else if ([verb isEqualToString:@"press"])
		[[self waitFor:rest] pressForDuration:1.0];
	else if ([verb isEqualToString:@"type"])
		[self.app typeText:rest];
	else if ([verb isEqualToString:@"key"])
		[self key:words];
	else if ([verb isEqualToString:@"swipe"]) {
		XCUIElement *e = words.count > 1
								 ? [self waitFor:[[words subarrayWithRange:NSMakeRange(1, words.count - 1)] componentsJoinedByString:@" "]]
								 : self.app;
		NSString *dir  = words.firstObject;
		if ([dir isEqualToString:@"left"])
			[e swipeLeft];
		else if ([dir isEqualToString:@"right"])
			[e swipeRight];
		else if ([dir isEqualToString:@"up"])
			[e swipeUp];
		else
			[e swipeDown];
	} else if ([verb isEqualToString:@"back"])
		[self.app.navigationBars.buttons.firstMatch tap];
	else if ([verb isEqualToString:@"rotate"])
		XCUIDevice.sharedDevice.orientation =
				[rest isEqualToString:@"landscape"] ? UIDeviceOrientationLandscapeLeft : UIDeviceOrientationPortrait;
	else if ([verb isEqualToString:@"wait"])
		[NSThread sleepForTimeInterval:rest.doubleValue];
	else if ([verb isEqualToString:@"shot"]) {
		// let animations end first
		[NSThread sleepForTimeInterval:0.6];
		[self shot:[NSString stringWithFormat:@"%02lu-%@", (unsigned long)++_shots, rest.length ? rest : @"shot"]];
	} else if ([verb isEqualToString:@"dump"])
		[self attachText:self.app.debugDescription named:@"dump"];
	else if ([verb isEqualToString:@"audit"]) {
		NSMutableString *issues = [NSMutableString string];
		[self.app performAccessibilityAuditWithAuditTypes:XCUIAccessibilityAuditTypeAll
											 issueHandler:^BOOL(XCUIAccessibilityAuditIssue *issue) {
											   [issues appendFormat:@"%@: %@ (%@)\n", issue.compactDescription, issue.detailedDescription,
													   issue.element.debugDescription];
											   return YES; // reported, not failed
											 }
													error:NULL];
		[self attachText:issues.length ? issues : @"no issues\n" named:@"audit"];
	} else
		XCTFail(@"unknown step: %@", step);
}

- (void)key:(NSArray<NSString *> *)words {
	NSDictionary *named = @{
		@"return" : @"\n", // XCUIKeyboardKeyReturn ("\r") never reaches the app outside a text field
		@"tab" : XCUIKeyboardKeyTab,
		@"escape" : XCUIKeyboardKeyEscape,
		@"delete" : XCUIKeyboardKeyDelete,
		@"up" : XCUIKeyboardKeyUpArrow,
		@"down" : XCUIKeyboardKeyDownArrow,
		@"left" : XCUIKeyboardKeyLeftArrow,
		@"right" : XCUIKeyboardKeyRightArrow,
		@"space" : XCUIKeyboardKeySpace,
	};
	NSString *key				   = named[words.firstObject] ?: words.firstObject;
	XCUIKeyModifierFlags modifiers = 0;
	for (NSString *w in words) {
		if ([w isEqualToString:@"cmd"])
			modifiers |= XCUIKeyModifierCommand;
		else if ([w isEqualToString:@"shift"])
			modifiers |= XCUIKeyModifierShift;
		else if ([w isEqualToString:@"alt"])
			modifiers |= XCUIKeyModifierOption;
		else if ([w isEqualToString:@"ctrl"])
			modifiers |= XCUIKeyModifierControl;
	}
	[self.app typeKey:key modifierFlags:modifiers];
}

- (void)attachText:(NSString *)text named:(NSString *)name {
	XCTAttachment *a = [XCTAttachment attachmentWithString:text];
	a.name			 = [NSString stringWithFormat:@"%02lu-%@", (unsigned long)++_shots, name];
	a.lifetime		 = XCTAttachmentLifetimeKeepAlways;
	[self addAttachment:a];
}

@end
