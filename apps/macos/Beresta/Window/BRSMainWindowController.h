#ifndef BRS_WINDOW_BRSMAINWINDOWCONTROLLER_H
#define BRS_WINDOW_BRSMAINWINDOWCONTROLLER_H

/* =========================================================
 * the main window: sidebar | list of notes | editor, and the toolbar
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSMainWindowController : NSWindowController
- (instancetype)initWithLibrary:(BRSLibrary *)library;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_WINDOW_BRSMAINWINDOWCONTROLLER_H
