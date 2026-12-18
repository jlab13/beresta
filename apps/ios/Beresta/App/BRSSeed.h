#ifndef BRS_APP_BRSSEED_H
#define BRS_APP_BRSSEED_H

/* =========================================================
 * sample notes for UI tests and snapshots: `-BRSSeed YES` fills an empty library with the
 * notes of apps/linux/seed.sh (folders, a checklist, a table, tags, a pinned and a deleted note)
 * and a note with a picture in "Подорожі"
 * ========================================================= */

#import <Foundation/Foundation.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSSeed : NSObject
// does it when asked by the argument and the library has no notes yet
+ (void)seedIfRequested:(BRSLibrary *)library;
+ (void)seed:(BRSLibrary *)library;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_APP_BRSSEED_H
