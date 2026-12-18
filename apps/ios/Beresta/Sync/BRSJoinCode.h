#ifndef BRS_SYNC_BRSJOINCODE_H
#define BRS_SYNC_BRSJOINCODE_H

/* =========================================================
 * what was typed, pasted or scanned on Join an Existing Library, and what the page does with it
 * (the table of docs/ui.md §2.5): a pairing text (the key and maybe a storage), a recovery key,
 * or nothing that opens a library; plus the check of a storage before it is saved
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Sync/BRSSyncSettings.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, BRSJoinCodeKind) {
	BRSJoinCodeEmpty,
	BRSJoinCodeInvalid,		   // neither a code nor a key: the message says what is wrong
	BRSJoinCodeCredentials,	   // a pairing text whose storage needs credentials (S3, WebDAV)
	BRSJoinCodeStorage,		   // a pairing text whose storage needs none (a relay)
	BRSJoinCodeUnknownStorage, // a pairing text whose storage this app does not know
	BRSJoinCodeFolder,		   // a pairing text whose storage is a folder (a Mac's): not on iOS
	BRSJoinCodeNoStorage,	   // a pairing text without a storage
	BRSJoinCodeRecoveryKey,	   // a recovery key typed by hand
	BRSJoinCodeNoQRCode,	   // an image without a QR code
};

@interface BRSJoinCode : NSObject
+ (instancetype)codeWithText:(nullable NSString *)text;
// the text of the image's QR code (as codeWithText:), or BRSJoinCodeNoQRCode
+ (instancetype)codeWithImage:(nullable UIImage *)image;

@property(readonly) BRSJoinCodeKind kind;
// the text checked (from the QR code of an image)
@property(readonly, copy, nullable) NSString *text;
// the key of the library; nil unless it is a code or a key
@property(readonly, nullable) NSData *key;
// a pairing text's storage, without credentials
@property(readonly, nullable) BRSSyncSettings *settings;
// the line under the field: nil when empty
@property(readonly, copy, nullable) NSString *message;
// the line is a warning (orange), not a success (green)
@property(readonly) BOOL isError;
// the storage's form shows (a key is there); its kind cannot be changed (the code says it)
@property(readonly) BOOL showsStorage;
@property(readonly) BOOL locksKind;
@end

// what is wrong with a storage before anything is saved: the fields, then the core's reading of
// the URI; nil if it is fine or none
NSString *_Nullable BRSStorageProblem(BRSSyncSettings *settings);

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSJOINCODE_H
