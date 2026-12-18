#ifndef BRS_APP_BRSAPPDELEGATE_H
#define BRS_APP_BRSAPPDELEGATE_H

/* =========================================================
 * the app: opens the one library that every window (scene) shows, and keeps house
 * (docs/api.md §14) as the app goes to the background and comes back
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Core/BRSLibrary.h"
#import "Sync/BRSSyncController.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSAppDelegate : UIResponder <UIApplicationDelegate>

// the app's delegate; nil in unit tests, which run without the app
@property(class, readonly, nullable) BRSAppDelegate *shared;

// the library of every window; nil until it is opened, or if it failed to open (libraryError)
@property(readonly, nullable) BRSLibrary *library;
@property(readonly, nullable) NSError *libraryError;

/* ==== sync (Sync/BRSSyncController) ==== */
// sync of the library: made and started once the library is open, stopped before it closes; nil
// without a library (and in unit tests)
@property(readonly, nullable) BRSSyncController *syncController;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_APP_BRSAPPDELEGATE_H
