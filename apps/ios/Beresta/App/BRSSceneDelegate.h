#ifndef BRS_APP_BRSSCENEDELEGATE_H
#define BRS_APP_BRSSCENEDELEGATE_H

/* =========================================================
 * one window of the app (a scene): the three columns over the library (a main window), a note
 * alone (a note window, iPad: App/BRSWindows.h), or what went wrong when the library could not be
 * opened (an iOS app does not quit itself: HIG). It keeps what its window shows for the next
 * launch (stateRestorationActivity) and performs the Home Screen quick actions.
 * ========================================================= */

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

// the quick actions of the app's icon (Info.plist's UIApplicationShortcutItems, and the note
// edited last, which the app delegate puts there)
extern NSString *const BRSShortcutNewNote;
extern NSString *const BRSShortcutSearch;
extern NSString *const BRSShortcutOpenNote; // userInfo: noteID, library (its path)

@interface BRSSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong, nullable) UIWindow *window;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_APP_BRSSCENEDELEGATE_H
