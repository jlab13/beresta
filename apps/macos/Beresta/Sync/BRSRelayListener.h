#ifndef BRS_SYNC_BRSRELAYLISTENER_H
#define BRS_SYNC_BRSRELAYLISTENER_H

/* =========================================================
 * the relay's realtime pokes (docs/relay.md): a WebSocket to wss://<host>/v1/ws with the
 * library's relay secret, a text "ping" every 30 s, a new connection with a growing pause when
 * the old one fails or a "pong" does not come in 10 s. NSURLSessionWebSocketTask, as the system
 * libcurl has no WebSocket; everything on the main thread.
 * ========================================================= */

#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@interface BRSRelayListener : NSObject

// the WebSocket of a relay storage URI (relays://host -> wss://host/v1/ws; ws:// only for
// loopback or ?insecure=1, as the core allows http); nil for anything else
+ (nullable NSURL *)webSocketURLForStorageURI:(NSString *)uri;
// the tag of a poke message ({"type":"poke","from":"<tag>"}), nil for anything else
+ (nullable NSString *)senderOfPoke:(NSString *)message;

- (instancetype)initWithURL:(NSURL *)url secret:(NSString *)secret;
// after each (re)connect: pokes may have been missed, so sync
@property(copy, nullable) void (^onConnect)(void);
// another device (or this one: compare the tag) wrote
@property(copy, nullable) void (^onPoke)(NSString *from);
@property(readonly, getter=isConnected) BOOL connected;

// tests shorten these; 30 s, 10 s, 2 s (doubling to 2 min)
@property NSTimeInterval pingInterval;
@property NSTimeInterval pongTimeout;
@property NSTimeInterval firstRetryDelay;

- (void)start;
// closes the socket; no more callbacks
- (void)stop;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSRELAYLISTENER_H
