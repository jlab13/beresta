#ifndef BRS_UITESTS_BRSUITESTCASE_H
#define BRS_UITESTS_BRSUITESTCASE_H

/* =========================================================
 * the base of the UI tests: the app launched on a new library of its own (in its container's
 * tmp, its key in a file: never the Keychain's), and screenshots kept in the result
 * ========================================================= */

#import <XCTest/XCTest.h>
#import <XCUIAutomation/XCUIAutomation.h>

NS_ASSUME_NONNULL_BEGIN

@interface BRSUITestCase : XCTestCase

@property(readonly) XCUIApplication *app;

// launches the app on an empty library; seeded: the sample notes of App/BRSSeed.h
- (void)launch;
- (void)launchSeeded:(BOOL)seeded arguments:(NSArray<NSString *> *)arguments;

// an element of any kind by its accessibility identifier or label
- (XCUIElement *)element:(NSString *)name;
// waits for it to exist (fails the test if it does not within 5 s)
- (XCUIElement *)waitFor:(NSString *)name;

// a tap at the middle of the element: a text view focuses only so
- (void)tapIn:(XCUIElement *)e;

// a screenshot of the whole screen in the result, under this name (snapshot.sh exports them)
- (void)shot:(NSString *)name;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_UITESTS_BRSUITESTCASE_H
