#ifndef BRS_SYNC_BRSSYNCUI_H
#define BRS_SYNC_BRSSYNCUI_H

/* =========================================================
 * the pieces that the screens of Sync/ share: the words for the state of sync, the texts that
 * name this iPhone or iPad, the recovery key's box, the pairing QR code, and the form of a
 * storage (the rows of a BRSFormViewController)
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Sync/BRSForm.h"
#import "Sync/BRSSyncController.h"
#import "Sync/BRSSyncSettings.h"

NS_ASSUME_NONNULL_BEGIN

/* ==== words ==== */

// the text of the iPhone or of the iPad (the macOS texts name "this Mac"): both are keys of the
// Sync table, the device's idiom picks one
NSString *BRSDeviceText(NSString *iPhone, NSString *iPad);
// "just now", "2 min ago" (the locale's words); "" for nil
NSString *BRSSyncRelativeDate(NSDate *_Nullable date);
// the short line about the controller (the sidebar, docs/ui.md §2.7)
NSString *BRSSyncStatusText(BRSSyncController *_Nullable sync);
// an SF Symbol name and its tint for the controller's state
NSString *BRSSyncStatusSymbol(BRSSyncController *_Nullable sync, UIColor *_Nullable *_Nullable tint);
// the long line of Settings (docs/ui.md §2.6): checking, the storage and when it synced, the
// error's message
NSString *BRSSyncStatusDetail(BRSSyncController *_Nullable sync, BOOL checking);

// the file that Save to File… writes: the key with a few words about it
NSString *BRSRecoveryKeyFileText(NSString *recoveryKey);


/* ==== the recovery key ==== */

// the key in two lines of groups, monospaced, with Copy and Save to File… under it
@interface BRSRecoveryKeyView : UIView
- (instancetype)initWithRecoveryKey:(NSString *)text;
@property(readonly, copy) NSString *recoveryKey;
// presents the export of the file
@property(weak, nullable) UIViewController *host;
@end


/* ==== adding a device ==== */

// the pairing text's QR code on white (in Dark Mode too), the text under it and Copy
@interface BRSPairingCodeView : UIView
- (instancetype)initWithPairingText:(NSString *)text;
@property(readonly, copy) NSString *pairingText;
@property(readonly) UIImageView *codeView;
@end


/* ==== the form of a storage ==== */

// the identifiers of its rows (UI tests)
extern NSString *const BRSStorageKindRow;

@interface BRSStorageForm : NSObject
// noneTitle: the choice of no storage ("Off", "Not Now: This iPhone Only", "None: Set Up Later")
- (instancetype)initWithNoneTitle:(NSString *)noneTitle;
// set: fills the rows; get: the rows as settings (the secrets kept as loaded)
@property(nonatomic, copy) BRSSyncSettings *settings;
// the kinds that the pop-up offers on iOS (no folder: an app sees none but its own)
+ (NSArray<NSNumber *> *)kinds;
// a row changed; kindChanged: other rows now (the host takes the section again)
@property(copy, nullable) void (^onChange)(BOOL kindChanged);
// Return in a field: the host focuses the next row
@property(copy, nullable) void (^onFocus)(NSString *row);
// the kind can not be changed (it came with a pairing text)
@property(nonatomic) BOOL kindLocked;
// the section of the form: the kind, its fields, the switch for http; the kind's explanation
// as its footer
- (BRSFormSection *)sectionWithID:(NSString *)identifier header:(nullable NSString *)header;
// the explanation of the kind chosen
- (NSString *)hint;
// the row of the first empty field of the kind; of the credentials (the secret one if the
// other is filled)
- (nullable NSString *)firstEmptyRow;
- (nullable NSString *)credentialsRow;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSSYNCUI_H
