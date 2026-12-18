#ifndef BRS_SYNC_BRSSTORAGECLIENT_H
#define BRS_SYNC_BRSSTORAGECLIENT_H

/* =========================================================
 * the requests of the sync engine (brs_lib_sync_next) performed with URLSession, for the
 * platforms without the core's libcurl storages (docs/api.md §9): the relay (docs/relay.md),
 * S3 (signed here with SigV4) and WebDAV over HTTP, and dir: with the core's own directory
 * storage on a queue of its own.
 *
 * The URIs of brs_storage_open() and the semantics of src/transport (transport.h): paths
 * checked, ETags without the quotes of HTTP (and with them in If-None-Match), LIST as the sorted
 * entries with valid names over all its pages, bodies over max_len stopped with BRS_ERR_RANGE,
 * GET into a file only on 200, 401/403 as BRS_ERR_AUTH, connection errors and 5xx as status 0
 * with BRS_ERR_NET (idempotent requests are tried once more first). Plain http only to a
 * loopback host or with ?insecure=1, as the core allows it.
 *
 * Foundation only (the macOS app could use it too). The network runs on a queue of its own;
 * responses come on the main thread, in any order.
 * ========================================================= */

#import <Foundation/Foundation.h>

#include <beresta/beresta.h>

NS_ASSUME_NONNULL_BEGIN

// a request of brs_lib_sync_next(), copied at once: the core's pointers live only until it is
// completed
@interface BRSStorageRequest : NSObject
+ (instancetype)requestWithRequest:(const struct brs_req_t *)req;
@property(readonly) uint32_t requestID;
@property(readonly) enum brs_req_kind_t kind;
@property(readonly, copy) NSString *path;
@property(readonly, copy, nullable) NSData *body;
@property(readonly, copy, nullable) NSString *bodyPath;
@property(readonly) BOOL createOnly;
@property(readonly, copy, nullable) NSString *ifNoneMatch;
@property(readonly, copy, nullable) NSString *savePath;
@property(readonly) uint64_t maxLength;
@end

@interface BRSStorageEntry : NSObject
- (instancetype)initWithName:(NSString *)name size:(uint64_t)size etag:(nullable NSString *)etag;
@property(readonly, copy) NSString *name; // a directory's with a trailing '/'
@property(readonly) uint64_t size;
@property(readonly, copy, nullable) NSString *etag;
@end

@interface BRSStorageResponse : NSObject
// status 0 and how the request failed (BRS_ERR_NET, BRS_ERR_AUTH, BRS_ERR_RANGE, ...)
+ (instancetype)failure:(int)err;
@property(readonly) int status;
@property(readonly) int error;
@property(readonly, nullable) NSData *body; // GET into memory with status 200
@property(readonly, copy, nullable) NSString *etag;
@property(readonly, nullable) NSArray<BRSStorageEntry *> *entries; // LIST with status 200
// the response as brs_lib_sync_complete() takes it: it and its pointers live during the block
- (int)withResponse:(int (^)(const struct brs_resp_t *resp))block;
@end

@interface BRSStorageClient : NSObject

// a client of a storage URI (dir:, s3://, webdav(s)://, relay(s)://, as brs_storage_open()
// takes them, credentials in the user part); relaySecret is for a relay URI without one. nil and
// *error BRS_ERR_INVALID if the URI makes no storage (or the error of the directory)
+ (nullable instancetype)clientWithURI:(NSString *)uri relaySecret:(nullable NSString *)relaySecret error:(int *_Nullable)error;

// blob transfers (PUT from a file, GET into a file) through the app's background session, so
// that they go on while the app is in the background (iOS). Off: tests, whose stubs a background
// session never sees
@property BOOL backgroundTransfers;
// S3 and relay: the entries of a list page (0: the server's default), so tests reach page two
@property NSUInteger listPageSize;

// performs a request; completion comes on the main thread once, unless the client was cancelled
- (void)perform:(BRSStorageRequest *)request completion:(void (^)(BRSStorageResponse *response))completion;
// stops every request in flight: no completion comes after this
- (void)cancel;

// the background session's events after the system woke or relaunched the app for them
// (application:handleEventsForBackgroundURLSession:completionHandler:): NO if the session is not
// this one's (call the handler yourself then). Results of a process that is gone are dropped
+ (BOOL)handleEventsForBackgroundURLSession:(NSString *)identifier completionHandler:(void (^)(void))handler;

/* tests */

// NSURLProtocol classes that the next clients' sessions ask first
@property(class, copy, nullable) NSArray<Class> *protocolClasses;
// how many tasks went to the background session since launch
@property(class, readonly) NSUInteger backgroundTaskCount;
// the SigV4 Authorization header of a request: host from the URL, the other headers to sign
// given (with x-amz-date and x-amz-content-sha256), the query of the URL already canonical
+ (NSString *)sigV4AuthorizationForMethod:(NSString *)method
									  URL:(NSURL *)url
								  headers:(NSDictionary<NSString *, NSString *> *)headers
								   region:(NSString *)region
								accessKey:(NSString *)accessKey
								secretKey:(NSString *)secretKey;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSSTORAGECLIENT_H
