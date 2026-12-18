#ifndef BRS_SYNC_BRSQRSCANNERVIEWCONTROLLER_H
#define BRS_SYNC_BRSQRSCANNERVIEWCONTROLLER_H

/* =========================================================
 * the camera reading the QR code that another device shows (Add Another Device): AVFoundation's
 * metadata output, as VisionKit's DataScannerViewController is Swift only. Presented in a
 * navigation controller of its own; Cancel or the first Beresta code ends it.
 * ========================================================= */

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, BRSCameraAccess) {
	BRSCameraAccessNone,	// no camera (the simulator)
	BRSCameraAccessDenied,	// the user said no, or a profile does: Settings can change it
	BRSCameraAccessAllowed, // or not asked yet: the system asks when the scanner opens
};

@interface BRSQRScannerViewController : UIViewController
+ (BRSCameraAccess)cameraAccess;
// done: the text of the code (a pairing text), or nil if the user cancelled
+ (UINavigationController *)scannerWithCompletion:(void (^)(NSString *_Nullable text))done;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSQRSCANNERVIEWCONTROLLER_H
