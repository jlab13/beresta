#ifndef BRS_SYNC_BRSPAIRING_H
#define BRS_SYNC_BRSPAIRING_H

/* =========================================================
 * the key for people: the recovery key text, the pairing text (key + storage URI) and its QR
 * code, both ways (docs/api.md §4–§5)
 * ========================================================= */

#import "Core/BRSPlatform.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSPairing : NSObject

// "XXXXX-XXXXX-...": BRS_RECOVERY_LEN characters
+ (NSString *)recoveryKeyForKey:(NSData *)key;
// "beresta:1:<key>:<uri>"; the URI's credentials are left out by the core anyway
+ (NSString *)pairingTextForKey:(NSData *)key storageURI:(nullable NSString *)uri;

// the key of a pairing text or of a recovery key typed by hand (whichever the text is), and the
// storage URI of a pairing text ("" if it has none, nil for a recovery key). The error's
// message tells the user what is wrong: a typo, not a Beresta code, a newer app needed
+ (nullable NSData *)keyFromText:(NSString *)text storageURI:(NSString *_Nullable *_Nullable)uri error:(NSError **)error;

// a QR code of the text, sharp at any size: one module is a whole number of pixels, scaled
// without smoothing; size in points (the image has pixels for a Retina screen)
+ (nullable BRSImage *)QRCodeForText:(NSString *)text size:(CGFloat)size;
// the text of the first QR code found in the image (a screenshot, a photo), or nil
+ (nullable NSString *)textOfQRCodeInImage:(BRSImage *)image;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSPAIRING_H
