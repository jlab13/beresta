#ifndef BRS_SYNC_BRSONBOARDINGVIEWCONTROLLER_H
#define BRS_SYNC_BRSONBOARDINGVIEWCONTROLLER_H

/* =========================================================
 * the first run (docs/ui.md §2.5): a new library (a new key, its recovery key shown, a storage
 * or not yet) or joining one (a pairing text scanned, pasted or read from an image, or the
 * recovery key and a storage). A navigation stack of pages that fills the window in place of the
 * notes; the key and the settings are saved before it is done.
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

// done: the key of the library, saved already (with the settings of the storage chosen)
- (instancetype)initWithCompletion:(void (^)(NSData *key))done;

// where the key and the settings go: the Keychain (or the file of -BRSKeyFile) and the standard
// defaults at first; tests put their own
@property(copy) BOOL (^saveKey)(NSData *key, NSError **error);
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
