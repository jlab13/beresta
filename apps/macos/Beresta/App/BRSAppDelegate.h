#ifndef BRS_APP_BRSAPPDELEGATE_H
#define BRS_APP_BRSAPPDELEGATE_H

#import <AppKit/AppKit.h>

#import "Core/BRSLibrary.h"
#import "Sync/BRSSyncController.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSAppDelegate : NSObject <NSApplicationDelegate>
@property(readonly, nullable) BRSLibrary *library;
@property(readonly, nullable) BRSSyncController *sync;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_APP_BRSAPPDELEGATE_H
