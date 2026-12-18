#ifndef BRS_TESTS_BRSSYNCTESTSUPPORT_H
#define BRS_TESTS_BRSSYNCTESTSUPPORT_H

/* =========================================================
 * what the sync tests share: secrets in memory, a defaults suite of their own, temp libraries,
 * spinning the main run loop, an HTTP stub (NSURLProtocol) and an in-memory relay behind it
 * (docs/relay.md)
 * ========================================================= */

#import <Foundation/Foundation.h>

#import "Core/BRSLibrary.h"
#import "Sync/BRSSyncSettings.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSMemorySecrets : NSObject <BRSSecretStore>
@property(readonly) NSMutableDictionary<NSString *, NSString *> *items;
@end

// a fresh suite (removed by BRSRemoveDefaults)
NSUserDefaults *BRSTestDefaults(void);
void BRSRemoveDefaults(NSUserDefaults *defaults);

NSData *BRSTestKey(void);
// a library in dir (made if missing)
BRSLibrary *_Nullable BRSTestLibrary(NSString *dir, NSString *name, NSData *key);
// the relay secret of a library (brs_lib_relay_secret)
NSString *BRSTestRelaySecret(BRSLibrary *library);

// runs the main run loop until cond() or timeout seconds; returns cond()
BOOL BRSSpinUntil(NSTimeInterval timeout, BOOL (^cond)(void));


/* ==== an HTTP stub ==== */

@interface BRSTestHTTPResponse : NSObject
+ (instancetype)status:(NSInteger)status headers:(nullable NSDictionary<NSString *, NSString *> *)headers body:(nullable NSData *)body;
// the connection fails
+ (instancetype)failure;
// no Content-Length: the body comes in pieces
@property BOOL chunked;
@property(readonly) NSInteger status;
@property(readonly, nullable) NSDictionary<NSString *, NSString *> *headers;
@property(readonly, nullable) NSData *body;
@end

// a request as the stub saw it
@interface BRSTestHTTPRequest : NSObject
@property(readonly) NSURLRequest *request;
@property(readonly) NSData *body;
@property(readonly) NSString *method;
@property(readonly) NSString *url;
- (nullable NSString *)header:(NSString *)name;
@end

typedef BRSTestHTTPResponse *_Nonnull (^BRSTestHTTPHandler)(BRSTestHTTPRequest *request);

// answers every http(s) request of the sessions that ask it (BRSStorageClient.protocolClasses)
// with the handler, on the loading thread; records them
@interface BRSTestHTTP : NSURLProtocol
@property(class, copy, nullable) BRSTestHTTPHandler handler;
@property(class, readonly) NSArray<BRSTestHTTPRequest *> *requests;
+ (void)reset;
@end


/* ==== the relay in memory ==== */

@interface BRSTestRelay : NSObject
- (instancetype)initWithSecret:(NSString *)secret;
@property(copy) NSString *secret;
// the most entries of a list page (the relay's 1000); tests make it small
@property NSUInteger maxPage;
// the bodies of POST /v1/notify
@property(readonly) NSArray<NSString *> *notifications;
@property(readonly) NSDictionary<NSString *, NSData *> *objects;
- (BRSTestHTTPResponse *)respond:(BRSTestHTTPRequest *)request;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_TESTS_BRSSYNCTESTSUPPORT_H
