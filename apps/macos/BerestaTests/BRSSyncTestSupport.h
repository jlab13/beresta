#ifndef BRS_TESTS_BRSSYNCTESTSUPPORT_H
#define BRS_TESTS_BRSSYNCTESTSUPPORT_H

/* =========================================================
 * what the sync tests share: secrets in memory, a defaults suite of their own, temp libraries,
 * spinning the main run loop until a condition holds
 * ========================================================= */

#import <Foundation/Foundation.h>

#import "Core/BRSLibrary.h"
#import "Sync/BRSSyncSettings.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSMemorySecrets : NSObject <BRSSecretStore>
@property(readonly) NSMutableDictionary<NSString *, NSString *> *items;
@end

// a fresh suite (removed by BRSRemoveDefaults)
NSUserDefaults *BRSTestDefaults(void);
void BRSRemoveDefaults(NSUserDefaults *defaults);

NSData *BRSTestKey(void);
// a library in dir (made if missing)
BRSLibrary *_Nullable BRSTestLibrary(NSString *dir, NSString *name, NSData *key);

// runs the main run loop until cond() or timeout seconds; returns cond()
BOOL BRSSpinUntil(NSTimeInterval timeout, BOOL (^cond)(void));

NS_ASSUME_NONNULL_END

#endif // BRS_TESTS_BRSSYNCTESTSUPPORT_H
