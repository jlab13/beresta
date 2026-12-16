#ifndef BRS_EDITOR_BRSNOTEWINDOWCONTROLLER_H
#define BRS_EDITOR_BRSNOTEWINDOWCONTROLLER_H

/* =========================================================
 * a note in a window of its own (File > Open Note in New Window, a double click in the list)
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSNoteWindowController : NSWindowController
// a new window on the note (another window of the same note shares its text and undo)
+ (void)openNote:(NSString *)noteID library:(BRSLibrary *)library;
// closes every note window (the library is closing)
+ (void)closeAll;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSNOTEWINDOWCONTROLLER_H
