#ifndef BRS_APP_BRSWINDOWS_H
#define BRS_APP_BRSWINDOWS_H

/* =========================================================
 * the app's windows (scenes): main windows (sidebar | list | editor) and, on iPad, a note in a
 * window of its own (docs/ui.md §2.4), told apart by the user activity that opened them
 *
 * A note window's activity is what a row dragged out of the list carries, what "Open in New
 * Window" asks the system for, and what brings the window back after a relaunch. Each activity
 * names its library: a window of another library (a test's) is not restored.
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

// a note window: userInfo noteID, library (its path); in Info.plist's NSUserActivityTypes
extern NSString *const BRSNoteWindowActivityType;
// a main window: what it showed (the source and the note, for its restoration) or what it is to
// do (a quick action from a note window)
extern NSString *const BRSMainWindowActivityType;

@interface BRSWindows : NSObject

// several windows: iPad (UIApplication.supportsMultipleScenes); never on iPhone
@property(class, readonly) BOOL canOpenWindows;

+ (NSUserActivity *)activityForNote:(NSString *)noteID library:(BRSLibrary *)library;
// the note of a note window's activity, if the activity is of this library
+ (nullable NSString *)noteIDOfActivity:(nullable NSUserActivity *)activity library:(BRSLibrary *)library;
// a main window's activity with its state (the keys below), of this library
+ (NSUserActivity *)mainWindowActivityWithState:(NSDictionary<NSString *, id> *)state library:(BRSLibrary *)library;
// its state, if the activity is a main window's of this library
+ (nullable NSDictionary<NSString *, id> *)stateOfMainWindowActivity:(nullable NSUserActivity *)activity library:(BRSLibrary *)library;

// the note in a window of its own, or the window that shows it already brought forward (one
// window per note); scene: the window that asked
+ (void)openNote:(NSString *)noteID library:(BRSLibrary *)library from:(nullable UIScene *)scene;
// another main window
+ (void)openMainWindowFrom:(nullable UIScene *)scene;
// a main window brought forward (a new one if there is none) to do what the activity says
+ (void)activateMainWindowWithActivity:(nullable NSUserActivity *)activity from:(nullable UIScene *)scene;

// what a session's userInfo keeps of its window: the note of a note window and its library
+ (void)session:(UISceneSession *)session showsNote:(nullable NSString *)noteID library:(BRSLibrary *)library;
// the note a session's window showed, if of this library
+ (nullable NSString *)noteOfSession:(UISceneSession *)session library:(BRSLibrary *)library;

@end

// the state of a main window (BRSMainWindowActivityType)
extern NSString *const BRSWindowSourceKindKey;	// NSNumber BRSSourceKind
extern NSString *const BRSWindowSourceValueKey; // NSString
extern NSString *const BRSWindowNoteKey;		// NSString: the note selected
extern NSString *const BRSWindowActionKey;		// NSString: a quick action's type, to perform

NS_ASSUME_NONNULL_END

#endif // BRS_APP_BRSWINDOWS_H
