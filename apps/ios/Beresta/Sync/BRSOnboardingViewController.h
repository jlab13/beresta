#ifndef BRS_SYNC_BRSONBOARDINGVIEWCONTROLLER_H
#define BRS_SYNC_BRSONBOARDINGVIEWCONTROLLER_H

/* =========================================================
 * the first run (docs/ui.md §2.5): a new library (a new key, its recovery key shown, a storage
 * or not yet) or joining one (a pairing text scanned, pasted or read from an image, or the
 * recovery key and a storage). A navigation stack of pages that fills the window in place of the
 * notes; it is done once the app has opened the library with the key and kept it.
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Sync/BRSForm.h"
#import "Sync/BRSSyncSettings.h"

NS_ASSUME_NONNULL_BEGIN

// the identifiers of the pages' rows and buttons (UI tests)
extern NSString *const BRSOnboardingCodeRow;
extern NSString *const BRSOnboardingStatusRow;
extern NSString *const BRSOnboardingProblemRow;
extern NSString *const BRSOnboardingSavedRow;

@interface BRSOnboardingViewController : UINavigationController

// done: the key of the library, with the settings of the storage chosen saved already: the app opens
// the library with it and keeps it. NO with an error if it cannot: the page says so and stays for
// another try
- (instancetype)initWithCompletion:(BOOL (^)(NSData *key, NSError **error))done;

// where the settings go: the standard defaults and the Keychain at first; tests put their own
@property NSUserDefaults *defaults;
@property id<BRSSecretStore> secrets;

/* the pages, as the buttons open them (tests) */
- (void)showCreate;
- (void)showCreateStorage;
- (void)showJoin;
// the key of Create: made once, so the key the user saved stays the key
@property(readonly, nullable) NSData *createdKey;
// Continue, Start Using Beresta, Join: what the bottom buttons do
- (void)createContinue;
- (void)createDone;
- (void)join;
// the code of Join changed (typed: the field's text), or an image came
- (void)joinCodeChanged;
- (void)joinWithImage:(UIImage *)image;
@property(readonly, nullable) UIButton *bottomButton; // of the page on top

@end

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSONBOARDINGVIEWCONTROLLER_H
