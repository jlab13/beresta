#ifndef BRS_SYNC_BRSSYNCSETTINGS_H
#define BRS_SYNC_BRSSYNCSETTINGS_H

/* =========================================================
 * the storage that sync uses: its kind and fields, kept in NSUserDefaults with the secrets (S3
 * secret key, WebDAV password) in the Keychain; turned into the URI of brs_storage_open() and
 * back from the URI of a pairing text
 * ========================================================= */

#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, BRSStorageKind) {
	BRSStorageKindNone,	  // sync is off
	BRSStorageKindFolder, // dir:/path (iCloud Drive, Dropbox, Syncthing)
	BRSStorageKindS3,	  // s3://bucket/prefix?endpoint=...&region=...
	BRSStorageKindWebDAV, // webdav(s)://host/path
	BRSStorageKindRelay,  // relay(s)://host: the Worker, realtime pokes
};

// where the secrets live: BRSKeychain (its class object) in the app, a dictionary in tests
@protocol BRSSecretStore <NSObject>
- (nullable NSString *)secretForAccount:(NSString *)account;
- (BOOL)setSecret:(nullable NSString *)secret forAccount:(NSString *)account error:(NSError **)error;
@end

@interface BRSSyncSettings : NSObject <NSCopying>

@property BRSStorageKind kind;
/* folder */
@property(copy) NSString *folderPath;
/* S3-compatible: endpoint empty means AWS itself; region empty means the default (us-east-1) */
@property(copy) NSString *s3Bucket;
@property(copy) NSString *s3Prefix;
@property(copy) NSString *s3Endpoint;
@property(copy) NSString *s3Region;
@property(copy) NSString *s3AccessKey;
@property(copy) NSString *s3SecretKey; // a secret
/* WebDAV: the server's URL as the user knows it (https://...) */
@property(copy) NSString *webdavURL;
@property(copy) NSString *webdavUser;
@property(copy) NSString *webdavPassword; // a secret
/* relay: the Worker's host ("beresta.me.workers.dev", "http://localhost:8787"); its secret
   derives from the key */
@property(copy) NSString *relayHost;
// WebDAV and relay over http:// to a host that is not loopback (a trusted local network)
@property BOOL allowInsecure;

// the standard defaults and the Keychain; -BRSKeyFile (a test library) keeps settings of its own
+ (NSUserDefaults *)standardDefaults;
+ (id<BRSSecretStore>)standardSecrets;
+ (instancetype)loadFromDefaults:(NSUserDefaults *)defaults secrets:(id<BRSSecretStore>)secrets;
- (BOOL)saveToDefaults:(NSUserDefaults *)defaults secrets:(id<BRSSecretStore>)secrets error:(NSError **)error;
// the key of the defaults under which settings are kept (with the -BRSKeyFile suffix)
+ (NSString *)defaultsKey:(NSString *)name;

// what is wrong with the fields, for the user; nil if they make a storage
- (nullable NSString *)problem;
// the URI for brs_storage_open(), credentials percent-encoded in the user part; nil if off or
// the fields are wrong
- (nullable NSString *)storageURI;
// the same without credentials: for the pairing text
- (nullable NSString *)publicURI;
// the fields of a storage URI (a pairing text's, without credentials); nil if not one
+ (nullable instancetype)settingsWithURI:(NSString *)uri;
// S3 and WebDAV: credentials that the user types (they never travel in a pairing text)
@property(readonly) BOOL needsCredentials;
// "S3 · bucket/prefix", for the status line
@property(readonly) NSString *summary;

@end

// percent-encodes everything but the unreserved characters of RFC 3986 (ASCII letters, digits,
// "-._~"): safe in the user part and query of a URI
NSString *BRSPercentEncode(NSString *s);

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSSYNCSETTINGS_H
