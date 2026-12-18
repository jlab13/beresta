#ifndef BRS_SYNC_BRSSETTINGSVIEWCONTROLLER_H
#define BRS_SYNC_BRSSETTINGSVIEWCONTROLLER_H

/* =========================================================
 * Settings (docs/ui.md §2.6), a sheet over the window: the state of sync and Sync Now, the form
 * of the storage with Check and Save and Turn Off Sync, then the recovery key and the pairing QR
 * code of Add Another Device (each a page of its own, after the device's passcode or Face ID),
 * and the version
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Core/BRSLibrary.h"
#import "Sync/BRSForm.h"
#import "Sync/BRSSyncController.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, BRSSettingsPage) {
	BRSSettingsPageMain,
	BRSSettingsPageRecoveryKey,
	BRSSettingsPagePairing,
};

// the identifiers of its rows (UI tests)
extern NSString *const BRSSettingsStatusRow;
extern NSString *const BRSSettingsSyncNowRow;
extern NSString *const BRSSettingsSaveRow;
extern NSString *const BRSSettingsTurnOffRow;
extern NSString *const BRSSettingsRecoveryKeyRow;
extern NSString *const BRSSettingsPairingRow;

@interface BRSSettingsViewController : BRSFormViewController

- (instancetype)initWithLibrary:(BRSLibrary *)library sync:(nullable BRSSyncController *)sync NS_DESIGNATED_INITIALIZER;
- (instancetype)initWithNibName:(nullable NSString *)nib bundle:(nullable NSBundle *)bundle NS_UNAVAILABLE;
- (instancetype)initWithCoder:(NSCoder *)coder NS_UNAVAILABLE;

// Settings over the window of vc, on the page asked for (if it is up already: that page)
+ (void)showFrom:(UIViewController *)vc library:(BRSLibrary *)library sync:(nullable BRSSyncController *)sync page:(BRSSettingsPage)page;

// the recovery key and the pairing code after the device's owner is known (the passcode, Face
// ID); NO: at once (tests). YES at first unless -BRSDeviceAuth NO
@property BOOL asksForOwner;
// pushes the page (after asking for the owner)
- (void)openPage:(BRSSettingsPage)page;

/* what the buttons do (tests) */
- (void)checkAndSave;
- (void)turnOff;
// the form's settings as they are now, and what is wrong with them after Check and Save
@property(readonly) BRSSyncSettings *formSettings;
- (void)setFormSettings:(BRSSyncSettings *)settings;
@property(readonly, copy, nullable) NSString *problem;
// the text of the status row
@property(readonly, copy) NSString *statusText;

@end

// the pages it pushes, made alone (tests)
BRSFormViewController *BRSRecoveryKeyPage(NSData *key);
BRSFormViewController *BRSPairingPage(NSData *key, BRSSyncSettings *settings);

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSSETTINGSVIEWCONTROLLER_H
