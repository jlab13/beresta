#ifndef BRS_APP_BRSSCENEDELEGATE_H
#define BRS_APP_BRSSCENEDELEGATE_H

/* =========================================================
 * one window of the app (a scene): the three columns over the library, or what went wrong when
 * the library could not be opened (an iOS app does not quit itself: HIG)
 * ========================================================= */

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface BRSSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong, nullable) UIWindow *window;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_APP_BRSSCENEDELEGATE_H
