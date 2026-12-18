#import "Core/BRSKeychain.h"

#import <Security/Security.h>

#include <beresta/beresta.h>

static NSString *const service	  = @"net.jlab13.beresta";
static NSString *const keyAccount = @"master-key";


static NSError *keychainError(OSStatus status) {
	NSString *msg = CFBridgingRelease(SecCopyErrorMessageString(status, NULL));
	return [NSError errorWithDomain:NSOSStatusErrorDomain code:status userInfo:msg ? @{NSLocalizedDescriptionKey : msg} : nil];
}

static NSMutableDictionary *query(NSString *account) {
	return [@{
		(__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
		(__bridge id)kSecAttrService : service,
		(__bridge id)kSecAttrAccount : account,
	} mutableCopy];
}

static NSData *_Nullable load(NSString *account, NSError **error) {
	NSMutableDictionary *q		   = query(account);
	q[(__bridge id)kSecReturnData] = @YES;
	q[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
	CFTypeRef data				   = NULL;
	OSStatus status				   = SecItemCopyMatching((__bridge CFDictionaryRef)q, &data);
	if (status == errSecItemNotFound)
		return nil;
	if (status != errSecSuccess) {
		if (error)
			*error = keychainError(status);
		return nil;
	}
	return CFBridgingRelease(data);
}

static BOOL store(NSString *account, NSData *_Nullable data, NSError **error) {
	NSMutableDictionary *q = query(account);
	OSStatus status		   = SecItemDelete((__bridge CFDictionaryRef)q);
	if (status != errSecSuccess && status != errSecItemNotFound) {
		if (error)
			*error = keychainError(status);
		return NO;
	}
	if (!data)
		return YES;
	q[(__bridge id)kSecValueData]	   = data;
	q[(__bridge id)kSecAttrAccessible] = (__bridge id)kSecAttrAccessibleAfterFirstUnlock;
	q[(__bridge id)kSecAttrLabel]	   = [@"Beresta " stringByAppendingString:account];
	status							   = SecItemAdd((__bridge CFDictionaryRef)q, NULL);
	if (status != errSecSuccess) {
		if (error)
			*error = keychainError(status);
		return NO;
	}
	return YES;
}


// development and tests: `-BRSKeyFile <path>` keeps the master key in that file instead of the
// Keychain, so a test library never touches the real one. "~" is the app's home (its container
// on iOS, where a UI test cannot know the full path)
static NSString *_Nullable keyFile(void) {
	return [NSUserDefaults.standardUserDefaults stringForKey:@"BRSKeyFile"].stringByStandardizingPath;
}

// a key file holds the key's bytes, or the recovery key as text (the CLI's <library.db>.key)
static NSData *_Nullable keyOfFile(NSData *data) {
	if (data.length == BRS_KEY_LEN)
		return data;
	NSString *text = [[[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding]
			stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
	uint8_t key[BRS_KEY_LEN];
	if (!text || brs_key_from_recovery(text.UTF8String, key) != BRS_OK)
		return nil;
	NSData *out = [NSData dataWithBytes:key length:sizeof key];
	memset_s(key, sizeof key, 0, sizeof key);
	return out;
}


@implementation BRSKeychain

+ (NSData *)loadKeyWithError:(NSError **)error {
	NSString *file = keyFile();
	if (file) {
		if (![NSFileManager.defaultManager fileExistsAtPath:file])
			return nil;
		NSData *data = [NSData dataWithContentsOfFile:file options:0 error:error];
		NSData *key	 = data ? keyOfFile(data) : nil;
		if (data && !key && error)
			*error = [NSError errorWithDomain:NSCocoaErrorDomain code:NSFileReadCorruptFileError userInfo:@{NSFilePathErrorKey : file}];
		return key;
	}
	return load(keyAccount, error);
}

+ (BOOL)saveKey:(NSData *)key error:(NSError **)error {
	NSString *file = keyFile();
	if (file)
		return [NSFileManager.defaultManager createDirectoryAtPath:file.stringByDeletingLastPathComponent
									   withIntermediateDirectories:YES
														attributes:nil
															 error:error] &&
			   [key writeToFile:file options:NSDataWritingAtomic error:error] &&
			   [NSFileManager.defaultManager setAttributes:@{NSFilePosixPermissions : @0600} ofItemAtPath:file error:error];
	return store(keyAccount, key, error);
}

+ (BOOL)deleteKeyWithError:(NSError **)error {
	NSString *file = keyFile();
	if (file)
		return ![NSFileManager.defaultManager fileExistsAtPath:file] || [NSFileManager.defaultManager removeItemAtPath:file error:error];
	return store(keyAccount, nil, error);
}

// with -BRSKeyFile the secrets get its path as a prefix: a test library has its own
static NSString *account_of(NSString *account) {
	NSString *file = keyFile();
	return file ? [NSString stringWithFormat:@"%@:%@", file, account] : account;
}

+ (NSString *)secretForAccount:(NSString *)account {
	NSData *data = load(account_of(account), NULL);
	return data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : nil;
}

+ (BOOL)setSecret:(NSString *)secret forAccount:(NSString *)account error:(NSError **)error {
	return store(account_of(account), [secret dataUsingEncoding:NSUTF8StringEncoding], error);
}

@end
