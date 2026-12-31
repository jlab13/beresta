#ifndef BRS_SYNC_BRSSYNCCONTROLLER_H
#define BRS_SYNC_BRSSYNCCONTROLLER_H

/* =========================================================
 * sync of the library with the storage of the settings: rounds planned at start, after edits,
 * while the app is in front and on relay pokes (docs/api.md §9–§11)
 *
 * One interface, two implementations: the macOS app's runs rounds on a worker thread
 * (brs_lib_sync_start, libcurl: apps/macos/Beresta/Sync/BRSSyncController.m), the iOS app's
 * performs the engine's requests with URLSession (brs_lib_sync_next/complete:
 * apps/ios/Beresta/Sync/BRSSyncController.m).
 * ========================================================= */

#import <Foundation/Foundation.h>

#import "Core/BRSLibrary.h"
#import "Sync/BRSSyncSettings.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, BRSSyncStatus) {
	BRSSyncStatusOff,	  // no storage set up
	BRSSyncStatusIdle,	  // the last round went well
	BRSSyncStatusRunning, // a round is running
	BRSSyncStatusFailed,  // the last round failed: lastError
};

// object: the controller
extern NSNotificationName const BRSSyncStatusDidChangeNotification;

@interface BRSSyncController : NSObject
// the standard defaults and the Keychain
- (instancetype)initWithLibrary:(BRSLibrary *)library;
// tests: settings from a defaults suite of their own and secrets in memory
- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults secrets:(id<BRSSecretStore>)secrets;
@property(readonly) BRSSyncStatus status;
// the error of the last round (domain BRSErrorDomain, code a brs_err_t), with a message for the
// user; BRS_ERR_NET is retried by itself, BRS_ERR_AUTH and BRS_ERR_CRYPTO wait for the user
@property(readonly, nullable) NSError *lastError;
@property(readonly, nullable) NSDate *lastSync;
// the settings in use (a copy)
@property(readonly, copy) BRSSyncSettings *settings;
// reads the settings and starts planning rounds (and the relay listener)
- (void)start;
// cancels the round, the timers and the listener (before the library closes)
- (void)stop;
// a round now (File > Sync Now); also after an error that waits for the user
- (void)syncNow;
// saves new settings and starts over with them: a round at once. NO if they cannot be saved
// (the Keychain refused) or do not make a storage (BRS_ERR_INVALID)
- (BOOL)applySettings:(BRSSyncSettings *)settings error:(NSError **)error;

// tests: shorter pauses (2 s after an edit, 45 s while in front, 5 min behind, 5 s first retry)
@property NSTimeInterval editDelay;
@property NSTimeInterval activeInterval;
@property NSTimeInterval backgroundInterval;
@property NSTimeInterval firstRetryDelay;
// rounds finished since start (tests wait for them)
@property(readonly) NSUInteger roundCount;
// what the relay's listener calls (and tests, as the relay): connected again after the network was
// away, and the poke of another device's write (a round that only pulls)
- (void)relayDidConnect;
- (void)relayDidPoke;
@end

// an NSError for the result of a round, with a message about sync for the user
NSError *BRSSyncErrorMake(int rc);

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSSYNCCONTROLLER_H
