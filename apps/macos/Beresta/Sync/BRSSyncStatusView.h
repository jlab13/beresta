#ifndef BRS_SYNC_BRSSYNCSTATUSVIEW_H
#define BRS_SYNC_BRSSYNCSTATUSVIEW_H

/* =========================================================
 * the state of sync in a line, for the main window (the foot of the sidebar): an icon and
 * "Synced 2 min ago" / "Syncing…" / an error; a click opens Settings (showSettings: up the
 * responder chain). Follows BRSSyncStatusDidChangeNotification by itself.
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Sync/BRSSyncController.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSSyncStatusView : NSView
- (instancetype)initWithSync:(nullable BRSSyncController *)sync;
// may be set later (the controller is made after the main window)
@property(nonatomic, nullable) BRSSyncController *sync;
@end

// "just now", "2 min ago" (the locale's words); "" for nil
NSString *BRSSyncRelativeDate(NSDate *_Nullable date);
// the line about the controller: what the status view and Settings show
NSString *BRSSyncStatusText(BRSSyncController *_Nullable sync);
// an SF Symbol name and its tint for the controller's state
NSString *BRSSyncStatusSymbol(BRSSyncController *_Nullable sync, NSColor *_Nullable *_Nullable tint);

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSSYNCSTATUSVIEW_H
