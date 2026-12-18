#ifndef BRS_SYNC_BRSSYNCCONTROLLER_IOS_H
#define BRS_SYNC_BRSSYNCCONTROLLER_IOS_H

/* =========================================================
 * what only the iOS sync controller has beyond the shared interface: blob transfers in the
 * background session and its events (docs/api.md §9)
 * ========================================================= */

#import "Sync/BRSSyncController.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSSyncController ()
// blob transfers (attachments) through the app's background URLSession, so they go on while the
// app is in the background; set before start. The app turns it on, tests leave it off (a
// background session never asks their URL protocol stubs)
@property BOOL backgroundTransfers;
// tests: the entries of an S3 or relay list page (0: the server's default)
@property NSUInteger listPageSize;

// the app delegate's application:handleEventsForBackgroundURLSession:completionHandler:; NO if
// the session is not sync's (the caller calls the handler then)
+ (BOOL)handleEventsForBackgroundURLSession:(NSString *)identifier completionHandler:(void (^)(void))handler;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSSYNCCONTROLLER_IOS_H
