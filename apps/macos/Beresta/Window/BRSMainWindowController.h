#ifndef BRS_WINDOW_BRSMAINWINDOWCONTROLLER_H
#define BRS_WINDOW_BRSMAINWINDOWCONTROLLER_H

/* =========================================================
 * the main window: sidebar | list of notes | editor, and the toolbar
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Core/BRSLibrary.h"
#import "Sync/BRSSyncController.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSMainWindowController : NSWindowController
// sync nil: its state is not shown
- (instancetype)initWithLibrary:(BRSLibrary *)library sync:(nullable BRSSyncController *)sync;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_WINDOW_BRSMAINWINDOWCONTROLLER_H
