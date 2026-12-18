#ifndef BRS_SYNC_BRSSYNCSTATUSITEM_H
#define BRS_SYNC_BRSSYNCSTATUSITEM_H

/* =========================================================
 * the state of sync in a line at the foot of the sidebar (docs/ui.md §2.7), as Mail shows
 * "Updated Just Now" in its toolbar: an icon and "Synced 2 min ago" / "Syncing…" / an error. A
 * tap opens Settings, where the error says all it has to say. Follows
 * BRSSyncStatusDidChangeNotification by itself and grows older every 30 s.
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Sync/BRSSyncController.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSSyncStatusItem : UIBarButtonItem
- (instancetype)initWithSync:(nullable BRSSyncController *)sync action:(void (^)(void))action;
// may be set later (the controller comes with the library)
@property(nonatomic, nullable) BRSSyncController *sync;
// what it shows (tests)
@property(readonly) UIButton *button;
- (void)update;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSSYNCSTATUSITEM_H
