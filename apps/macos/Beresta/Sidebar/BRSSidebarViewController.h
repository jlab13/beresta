#ifndef BRS_SIDEBAR_BRSSIDEBARVIEWCONTROLLER_H
#define BRS_SIDEBAR_BRSSIDEBARVIEWCONTROLLER_H

/* =========================================================
 * the sidebar: All Notes, the folders (the default "Notes" first), the tags, Recently Deleted
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@class BRSSidebarViewController;

@protocol BRSSidebarDelegate <NSObject>
- (void)sidebar:(BRSSidebarViewController *)sidebar didSelectSource:(BRSSource *)source;
@end

@interface BRSSidebarViewController : NSViewController
- (instancetype)initWithLibrary:(BRSLibrary *)library;
@property(weak, nullable) id<BRSSidebarDelegate> delegate;
@property(readonly, copy) BRSSource *selectedSource;
// selects it without telling the delegate
- (void)selectSource:(BRSSource *)source;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_SIDEBAR_BRSSIDEBARVIEWCONTROLLER_H
