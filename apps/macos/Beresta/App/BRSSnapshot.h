#ifndef BRS_APP_BRSSNAPSHOT_H
#define BRS_APP_BRSSNAPSHOT_H

/* =========================================================
 * pictures of the app's own windows for checking the UI from a terminal, which may not record
 * the screen: the views draw themselves into PNG files, no permission asked. Only with
 * `-BRSSnapshot <dir>`: two seconds after launch, then on every SIGUSR1. Before each picture
 * the lines of <dir>/commands run (the file is then removed):
 *   action <selector:>     sent to the first responder (newNote:, toggleSidebar:, ...)
 *   type <text>            typed into the first responder
 *   click <x> <y>          a left click at a point of the main window, from its top left
 *   key <name>             return, tab, backtab, escape, delete, up, down, left, right
 *   paste <type> <file>    a file's bytes pasted as the type, from a pasteboard of its own
 *   crop <x> <y> <w> <h>  the next picture of the front window only that part (points, top left)
 *   tree                   <dir>/tree.txt: the window's views and layers
 *   text                   <dir>/text.txt: the first responder's selection and text
 *   wait <seconds>
 * `-BRSSnapshotQuit YES` quits after the first picture.
 * ========================================================= */

#import <AppKit/AppKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface BRSSnapshot : NSObject
// starts when the arguments ask for it
+ (void)startIfRequested;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_APP_BRSSNAPSHOT_H
