#ifndef BRS_SYNC_BRSSYNCCONTROLLER_H
#define BRS_SYNC_BRSSYNCCONTROLLER_H

/* =========================================================
 * sync of the library with the storage of the settings: rounds on a worker thread
 * (brs_lib_sync_start, libcurl), planned at start, after edits, while the app is in front and on
 * relay pokes (docs/api.md §9–§11)
 * ========================================================= */

#import <Foundation/Foundation.h>

#import "Core/BRSLibrary.h"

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
- (instancetype)initWithLibrary:(BRSLibrary *)library;
@property(readonly) BRSSyncStatus status;
@property(readonly, nullable) NSError *lastError;
@property(readonly, nullable) NSDate *lastSync;
// reads the settings and starts planning rounds (and the relay listener)
- (void)start;
// cancels the round, the timers and the listener (before the library closes)
- (void)stop;
// a round now (File > Sync Now)
- (void)syncNow;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSSYNCCONTROLLER_H
