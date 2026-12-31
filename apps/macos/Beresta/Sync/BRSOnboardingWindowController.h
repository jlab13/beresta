#ifndef BRS_SYNC_BRSONBOARDINGWINDOWCONTROLLER_H
#define BRS_SYNC_BRSONBOARDINGWINDOWCONTROLLER_H

/* =========================================================
 * the first run: a new library (a new key, its recovery key shown) or joining one (a pairing
 * text or QR image, or the recovery key and a storage)
 * ========================================================= */

#import <AppKit/AppKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface BRSOnboardingWindowController : NSWindowController
// on the main thread: the key, with the sync settings saved already: the app opens the library with
// it and keeps it. NO with an error if it cannot: the window says so and stays for another try.
// nil if the user gave up (the app quits)
+ (void)runWithCompletion:(BOOL (^)(NSData *_Nullable key, NSError **error))completion;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSONBOARDINGWINDOWCONTROLLER_H
