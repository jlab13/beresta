#ifndef BRS_CORE_BRSKEYCHAIN_H
#define BRS_CORE_BRSKEYCHAIN_H

/* =========================================================
 * the master key and the storage's credentials in the login Keychain (generic passwords of the
 * service net.jlab13.beresta); the core never stores them
 * ========================================================= */

#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@interface BRSKeychain : NSObject

// the master key of the library (BRS_KEY_LEN bytes); nil if none (first run) or on error
+ (nullable NSData *)loadKeyWithError:(NSError **)error;
+ (BOOL)saveKey:(NSData *)key error:(NSError **)error;
+ (BOOL)deleteKeyWithError:(NSError **)error;

// a secret of the sync settings (S3 secret key, WebDAV password) under a name of the caller
+ (nullable NSString *)secretForAccount:(NSString *)account;
+ (BOOL)setSecret:(nullable NSString *)secret forAccount:(NSString *)account error:(NSError **)error;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_CORE_BRSKEYCHAIN_H
