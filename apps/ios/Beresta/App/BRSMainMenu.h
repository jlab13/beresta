#ifndef BRS_APP_BRSMAINMENU_H
#define BRS_APP_BRSMAINMENU_H

/* =========================================================
 * the menu bar of iPadOS (UIMainMenuSystem): the macOS menus of docs/ui.md §7.1 over the
 * system's, with the Mac's keys (§6.2)
 *
 * File (New Note, New Folder, New Window, Open Note in New Window — the system's Close — Attach
 * File, Import and Export Markdown), Search Notes in Edit's Find (⇧⌘F: on iPadOS ⌥⌘F is a text
 * view's own Find and Replace, which no menu overrides), Format (the editor's +formatMenu in
 * place of the system's), Note (pin, delete, recover, delete permanently) and View (sort, the
 * focus between the columns, the system's sidebar).
 * Every command is an action of App/BRSActions.h (or a system one) sent along the responder
 * chain and validated by the part that handles it. Its keys work on iPhone with a keyboard too:
 * iOS builds the main menu there as well, without showing it.
 * ========================================================= */

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

// the identifiers of the menus of our own
extern UIMenuIdentifier const BRSMenuNote;
extern UIMenuIdentifier const BRSMenuSort;

// what of the system's the app has no use for: documents, printing, the toolbar, an inspector,
// the system's New Window (ours is ⌥⌘N: ⌘N is New Note, as in Notes)
UIMainMenuSystemConfiguration *BRSMainMenuConfiguration(void);
// our menus into the system's
void BRSBuildMainMenu(id<UIMenuBuilder> builder);
// sets the configuration and the build, and tells the editors to leave their keys to the menus
void BRSInstallMainMenu(void);

NS_ASSUME_NONNULL_END

#endif // BRS_APP_BRSMAINMENU_H
