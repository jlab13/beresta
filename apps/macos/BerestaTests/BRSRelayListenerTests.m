#import <Network/Network.h>
#import <XCTest/XCTest.h>

#import "BRSSyncTestSupport.h"
#import "Sync/BRSRelayListener.h"

/* ==== a WebSocket server on loopback (Network.framework), as the relay's /v1/ws ==== */

@interface BRSTestRelayServer : NSObject
@property(readonly) uint16_t port;
@property BOOL mute; // no "pong" to a "ping"
- (instancetype)initWithSecret:(NSString *)secret;
- (BOOL)start;
- (void)stop;
- (void)sendToAll:(NSString *)text;
- (void)dropAll;
- (NSArray<NSString *> *)received;
- (NSArray<NSString *> *)authorizations;
@end

@implementation BRSTestRelayServer {
	NSString *_secret;
	dispatch_queue_t _q;
	nw_listener_t _listener;
	NSMutableArray *_conns;
	NSMutableArray<NSString *> *_received, *_auths;
}

- (instancetype)initWithSecret:(NSString *)secret {
	if ((self = [super init])) {
		_secret	  = secret;
		_q		  = dispatch_queue_create("relay-server", DISPATCH_QUEUE_SERIAL);
		_conns	  = [NSMutableArray array];
		_received = [NSMutableArray array];
		_auths	  = [NSMutableArray array];
	}
	return self;
}

- (BOOL)start {
	nw_parameters_t params			= nw_parameters_create_secure_tcp(NW_PARAMETERS_DISABLE_PROTOCOL, NW_PARAMETERS_DEFAULT_CONFIGURATION);
	nw_protocol_options_t ws		= nw_ws_create_options(nw_ws_version_13);
	__weak BRSTestRelayServer *weak = self;
	NSString *expected				= [@"Bearer " stringByAppendingString:_secret];
	nw_ws_options_set_client_request_handler(ws, _q, ^nw_ws_response_t(nw_ws_request_t request) {
	  __block NSString *auth = @"";
	  nw_ws_request_enumerate_additional_headers(request, ^bool(const char *name, const char *value) {
		if (strcasecmp(name, "Authorization") == 0)
			auth = [NSString stringWithUTF8String:value];
		return true;
	  });
	  BRSTestRelayServer *me = weak;
	  @synchronized(me) {
		  [me->_auths addObject:auth];
	  }
	  return nw_ws_response_create([auth isEqualToString:expected] ? nw_ws_response_status_accept : nw_ws_response_status_reject, NULL);
	});
	nw_protocol_stack_t stack = nw_parameters_copy_default_protocol_stack(params);
	nw_protocol_stack_prepend_application_protocol(stack, ws);
	nw_parameters_set_local_endpoint(params, nw_endpoint_create_host("127.0.0.1", "0"));
	_listener = nw_listener_create(params);
	if (!_listener)
		return NO;
	nw_listener_set_queue(_listener, _q);
	dispatch_semaphore_t ready = dispatch_semaphore_create(0);
	nw_listener_set_state_changed_handler(_listener, ^(nw_listener_state_t state, nw_error_t error) {
	  if (state == nw_listener_state_ready || state == nw_listener_state_failed)
		  dispatch_semaphore_signal(ready);
	});
	nw_listener_set_new_connection_handler(_listener, ^(nw_connection_t c) {
	  BRSTestRelayServer *me = weak;
	  if (!me)
		  return;
	  @synchronized(me) {
		  [me->_conns addObject:c];
	  }
	  nw_connection_set_queue(c, me->_q);
	  nw_connection_start(c);
	  [me receiveOn:c];
	});
	nw_listener_start(_listener);
	dispatch_semaphore_wait(ready, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
	_port = nw_listener_get_port(_listener);
	return _port != 0;
}

- (void)receiveOn:(nw_connection_t)c {
	__weak BRSTestRelayServer *weak = self;
	nw_connection_receive_message(c, ^(dispatch_data_t content, nw_content_context_t ctx, bool complete, nw_error_t error) {
	  BRSTestRelayServer *me = weak;
	  if (!me || error)
		  return;
	  nw_protocol_metadata_t meta = ctx ? nw_content_context_copy_protocol_metadata(ctx, nw_protocol_copy_ws_definition()) : nil;
	  if (meta && nw_ws_metadata_get_opcode(meta) == nw_ws_opcode_text && content) {
		  NSString *text = [[NSString alloc] initWithData:(NSData *)content encoding:NSUTF8StringEncoding];
		  @synchronized(me) {
			  [me->_received addObject:text ?: @""];
		  }
		  if ([text isEqualToString:@"ping"] && !me.mute)
			  [me send:@"pong" on:c];
	  }
	  if (meta && nw_ws_metadata_get_opcode(meta) == nw_ws_opcode_close)
		  return;
	  [me receiveOn:c];
	});
}

- (void)send:(NSString *)text on:(nw_connection_t)c {
	nw_protocol_metadata_t meta = nw_ws_create_metadata(nw_ws_opcode_text);
	nw_content_context_t ctx	= nw_content_context_create("text");
	nw_content_context_set_metadata_for_protocol(ctx, meta);
	NSData *d			 = [text dataUsingEncoding:NSUTF8StringEncoding];
	dispatch_data_t data = dispatch_data_create(d.bytes, d.length, _q, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
	nw_connection_send(c, data, ctx, true,
			^(nw_error_t error){
			});
}

- (void)sendToAll:(NSString *)text {
	dispatch_async(_q, ^{
	  NSArray *conns;
	  @synchronized(self) {
		  conns = [self->_conns copy];
	  }
	  for (nw_connection_t c in conns)
		  [self send:text on:c];
	});
}

- (void)dropAll {
	dispatch_sync(_q, ^{
	  NSArray *conns;
	  @synchronized(self) {
		  conns = [self->_conns copy];
		  [self->_conns removeAllObjects];
	  }
	  for (nw_connection_t c in conns)
		  nw_connection_force_cancel(c);
	});
}

- (void)stop {
	[self dropAll];
	if (_listener)
		nw_listener_cancel(_listener);
	_listener = nil;
}

- (NSArray<NSString *> *)received {
	@synchronized(self) {
		return [_received copy];
	}
}

- (NSArray<NSString *> *)authorizations {
	@synchronized(self) {
		return [_auths copy];
	}
}

@end


/* ==== the tests ==== */

@interface BRSRelayListenerTests : XCTestCase
@end

@implementation BRSRelayListenerTests

- (void)testPokesPingsAndReconnects {
	BRSTestRelayServer *server = [[BRSTestRelayServer alloc] initWithSecret:@"0123456789abcdef"];
	XCTAssertTrue([server start]);
	NSURL *url = [BRSRelayListener webSocketURLForStorageURI:[NSString stringWithFormat:@"relay://127.0.0.1:%u", server.port]];
	XCTAssertNotNil(url);

	BRSRelayListener *relay			  = [[BRSRelayListener alloc] initWithURL:url secret:@"0123456789abcdef"];
	relay.pingInterval				  = 0.2;
	relay.pongTimeout				  = 0.5;
	relay.firstRetryDelay			  = 0.1;
	__block NSUInteger connects		  = 0;
	NSMutableArray<NSString *> *pokes = [NSMutableArray array];
	relay.onConnect					  = ^{
	  connects++;
	};
	relay.onPoke = ^(NSString *from) {
	  [pokes addObject:from];
	};
	[relay start];
	XCTAssertTrue(BRSSpinUntil(5, ^BOOL {
	  return connects == 1;
	}));
	XCTAssertTrue(relay.connected);
	XCTAssertEqualObjects(server.authorizations.firstObject, @"Bearer 0123456789abcdef");

	// pokes come through, anything else is ignored
	[server sendToAll:@"hello"];
	[server sendToAll:@"{\"type\":\"poke\",\"from\":\"0011223344556677\"}"];
	XCTAssertTrue(BRSSpinUntil(5, ^BOOL {
	  return pokes.count == 1;
	}));
	XCTAssertEqualObjects(pokes, @[ @"0011223344556677" ]);

	// pings get pongs: the connection stays
	BRSSpinUntil(1.2, ^BOOL {
	  return NO;
	});
	XCTAssertTrue([server.received containsObject:@"ping"]);
	XCTAssertEqual(connects, 1u);

	// the server drops it: a new connection, and onConnect again (pokes may have been missed)
	[server dropAll];
	XCTAssertTrue(BRSSpinUntil(10, ^BOOL {
	  return connects == 2;
	}));

	// no pong: a dead connection is noticed and replaced
	server.mute = YES;
	XCTAssertTrue(BRSSpinUntil(10, ^BOOL {
	  return connects == 3;
	}));

	[relay stop];
	server.mute			   = NO;
	const NSUInteger after = connects;
	[server sendToAll:@"{\"type\":\"poke\",\"from\":\"8899aabbccddeeff\"}"];
	BRSSpinUntil(0.5, ^BOOL {
	  return NO;
	});
	XCTAssertEqual(connects, after);
	XCTAssertEqual(pokes.count, 1u);
	[server stop];
}

// the Worker answers a wrong secret with 401 before any upgrade: the listener tries again later
- (void)testRefusedSecretRetries {
	nw_parameters_t params = nw_parameters_create_secure_tcp(NW_PARAMETERS_DISABLE_PROTOCOL, NW_PARAMETERS_DEFAULT_CONFIGURATION);
	nw_parameters_set_local_endpoint(params, nw_endpoint_create_host("127.0.0.1", "0"));
	nw_listener_t listener				 = nw_listener_create(params);
	dispatch_queue_t q					 = dispatch_queue_create("http-401", DISPATCH_QUEUE_SERIAL);
	dispatch_semaphore_t ready			 = dispatch_semaphore_create(0);
	NSMutableArray<NSString *> *requests = [NSMutableArray array];
	nw_listener_set_queue(listener, q);
	nw_listener_set_state_changed_handler(listener, ^(nw_listener_state_t state, nw_error_t error) {
	  if (state == nw_listener_state_ready || state == nw_listener_state_failed)
		  dispatch_semaphore_signal(ready);
	});
	nw_listener_set_new_connection_handler(listener, ^(nw_connection_t c) {
	  nw_connection_set_queue(c, q);
	  nw_connection_start(c);
	  nw_connection_receive(c, 1, 65536, ^(dispatch_data_t content, nw_content_context_t ctx, bool complete, nw_error_t error) {
		NSString *req = content ? [[NSString alloc] initWithData:(NSData *)content encoding:NSUTF8StringEncoding] : @"";
		@synchronized(requests) {
			[requests addObject:req ?: @""];
		}
		const char *resp	 = "HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Bearer\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
		dispatch_data_t data = dispatch_data_create(resp, strlen(resp), q, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
		nw_connection_send(c, data, NW_CONNECTION_FINAL_MESSAGE_CONTEXT, true, ^(nw_error_t e) {
		  nw_connection_cancel(c);
		});
	  });
	});
	nw_listener_start(listener);
	dispatch_semaphore_wait(ready, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
	const uint16_t port = nw_listener_get_port(listener);
	XCTAssertNotEqual(port, 0);

	NSURL *url					= [NSURL URLWithString:[NSString stringWithFormat:@"ws://127.0.0.1:%u/v1/ws", port]];
	BRSRelayListener *relay		= [[BRSRelayListener alloc] initWithURL:url secret:@"wrong-secret-0123"];
	relay.firstRetryDelay		= 0.1;
	__block NSUInteger connects = 0;
	relay.onConnect				= ^{
	  connects++;
	};
	[relay start];
	// refused, tried again with a growing pause (0.1, 0.2, 0.4, ...)
	XCTAssertTrue(BRSSpinUntil(5, ^BOOL {
	  @synchronized(requests) {
		  return requests.count >= 3;
	  }
	}));
	XCTAssertEqual(connects, 0u);
	XCTAssertFalse(relay.connected);
	@synchronized(requests) {
		XCTAssertTrue([requests.firstObject hasPrefix:@"GET /v1/ws HTTP/1.1"]);
		XCTAssertTrue([requests.firstObject containsString:@"Authorization: Bearer wrong-secret-0123"]);
	}
	[relay stop];
	nw_listener_cancel(listener);
}

@end
