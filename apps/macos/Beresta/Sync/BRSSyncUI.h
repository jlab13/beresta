#ifndef BRS_SYNC_BRSSYNCUI_H
#define BRS_SYNC_BRSSYNCUI_H

/* =========================================================
 * the pieces that the windows of Sync/ share: labels, the recovery key with its buttons, the
 * form of a storage
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Sync/BRSSyncSettings.h"

NS_ASSUME_NONNULL_BEGIN

/* ==== labels ==== */

NSTextField *BRSLabel(NSString *text);
// wraps at width; secondary: the grey of explanations
NSTextField *BRSWrappingLabel(NSString *text, CGFloat width, BOOL secondary);
NSTextField *BRSTitleLabel(NSString *text);
// an SF Symbol and a wrapping text beside it (warnings, notes)
NSView *BRSNoteView(NSString *symbol, NSColor *tint, NSString *text, CGFloat width);
NSButton *BRSPushButton(NSString *title, id _Nullable target, SEL _Nullable action);
// a vertical stack, leading-aligned
NSStackView *BRSVStack(NSArray<NSView *> *views, CGFloat spacing);
NSStackView *BRSHStack(NSArray<NSView *> *views, CGFloat spacing);


/* ==== the recovery key ==== */

// the key in a monospaced, selectable box, with Copy and Save to File…
@interface BRSRecoveryKeyView : NSView
- (instancetype)initWithRecoveryKey:(NSString *)text;
@property(readonly, copy) NSString *recoveryKey;
// the user copied or saved it (onboarding's hint)
@property(copy, nullable) void (^onExport)(void);
@end


/* ==== the form of a storage ==== */

@interface BRSStorageForm : NSView
// noneTitle: the popup's item for no storage ("Off", "Not Now: This Mac Only")
- (instancetype)initWithNoneTitle:(NSString *)noneTitle;
// set: fills the fields; get: the fields as settings (secrets kept as loaded)
@property(nonatomic, copy) BRSSyncSettings *settings;
// a field or the popup changed
@property(copy, nullable) void (^onChange)(void);
// the kind can not be changed (it came with a pairing text)
@property(nonatomic) BOOL kindLocked;
// the first empty field of the kind, or the secret one (after BRS_ERR_AUTH)
- (void)focusFirstEmptyField;
- (void)focusCredentials;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSSYNCUI_H
