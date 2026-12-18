#ifndef BRS_CORE_BRSPLATFORM_H
#define BRS_CORE_BRSPLATFORM_H

/* =========================================================
 * what differs between the macOS app (AppKit) and the iOS app (UIKit) in the code they share
 * (apps/apple): the one UI framework to import and the image class
 * ========================================================= */

#import <TargetConditionals.h>

#if TARGET_OS_OSX
#import <AppKit/AppKit.h>
@compatibility_alias BRSImage NSImage;
#else
#import <UIKit/UIKit.h>
@compatibility_alias BRSImage UIImage;
#endif

#endif // BRS_CORE_BRSPLATFORM_H
