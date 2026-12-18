#ifndef BRS_APP_BRSAPPDELEGATE_H
#define BRS_APP_BRSAPPDELEGATE_H

/* =========================================================
 * the app: opens the one library that every window (scene) shows, with its sync, and keeps
 * house (docs/api.md §14) as the app goes to the background and comes back. Without a key (the
 * first run) the windows show the welcome pages (Sync/BRSOnboardingViewController) until one of
 * them gives the key.
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Core/BRSLibrary.h"
#import "Sync/BRSSyncController.h"

NS_ASSUME_NONNULL_BEGIN

// the first run is over: the library is open (or failed to open: libraryError); object: the app's
// delegate
extern NSNotificationName const BRSLibraryDidOpenNotification;

@interface BRSAppDelegate : UIResponder <UIApplicationDelegate>

// the app's delegate; nil in unit tests, which run without the app
@property(class, readonly, nullable) BRSAppDelegate *shared;

// the library of every window; nil until it is opened, or if it failed to open (libraryError)
@property(readonly, nullable) BRSLibrary *library;
@property(readonly, nullable) NSError *libraryError;
// sync of the library: made and started once the library is open, stopped before it closes; nil
// without a library (and in unit tests)
@property(readonly, nullable) BRSSyncController *syncController;

// no key yet (or -BRSOnboarding YES): the windows show the first run's pages
@property(readonly) BOOL needsOnboarding;
// the first run gave the key (saved already): the library opens and every window shows it
- (void)finishOnboardingWithKey:(NSData *)key;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_APP_BRSAPPDELEGATE_H
