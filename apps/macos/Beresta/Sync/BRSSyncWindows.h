#ifndef BRS_SYNC_BRSSYNCWINDOWS_H
#define BRS_SYNC_BRSSYNCWINDOWS_H

/* =========================================================
 * the windows of sync and keys: Settings (the storage), the recovery key, adding a device (QR)
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Core/BRSLibrary.h"
#import "Sync/BRSSyncController.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSSyncWindows : NSObject
+ (void)showSettingsWithLibrary:(BRSLibrary *)library sync:(BRSSyncController *)sync;
+ (void)showRecoveryKeyWithLibrary:(BRSLibrary *)library;
+ (void)showPairingWithLibrary:(BRSLibrary *)library sync:(BRSSyncController *)sync;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSSYNCWINDOWS_H
