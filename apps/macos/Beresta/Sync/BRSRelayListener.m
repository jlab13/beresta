#import "Sync/BRSRelayListener.h"

// the longest pause between two attempts to connect
static const NSTimeInterval maxRetryDelay = 120;


@interface BRSRelayListener () <NSURLSessionWebSocketDelegate>
@end

@implementation BRSRelayListener {
	NSURL *_url;
	NSString *_secret;
	NSURLSession *_session;
	NSURLSessionWebSocketTask *_task;
	NSTimer *_pingTimer, *_pongTimer, *_retryTimer;
	NSTimeInterval _retryDelay;
	BOOL _running;
}

/* ==== the protocol ==== */

static BOOL loopback(NSString *host) {
	NSString *h = host.lowercaseString;
	return [h isEqualToString:@"localhost"] || [h isEqualToString:@"::1"] || [h isEqualToString:@"[::1]"] || [h hasPrefix:@"127."];
}

+ (NSURL *)webSocketURLForStorageURI:(NSString *)uri {
	NSURLComponents *c = [NSURLComponents componentsWithString:uri];
	NSString *scheme   = c.scheme.lowercaseString;
	if (!c.host.length || !([scheme isEqualToString:@"relays"] || [scheme isEqualToString:@"relay"]))
		return nil;
	BOOL insecure = NO;
	for (NSURLQueryItem *q in c.queryItems)
		if ([q.name isEqualToString:@"insecure"])
			insecure = [q.value isEqualToString:@"1"];
	// the secret goes in every request, so plain ws:// only where the core allows http://
	if ([scheme isEqualToString:@"relay"] && !insecure && !loopback(c.host))
		return nil;
	NSURLComponents *ws	  = [[NSURLComponents alloc] init];
	ws.scheme			  = [scheme isEqualToString:@"relays"] ? @"wss" : @"ws";
	ws.percentEncodedHost = c.percentEncodedHost;
	ws.port				  = c.port;
	ws.path				  = @"/v1/ws";
	return ws.URL;
}

+ (NSString *)senderOfPoke:(NSString *)message {
	NSData *data = [message dataUsingEncoding:NSUTF8StringEncoding];
	id obj		 = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL] : nil;
	if (![obj isKindOfClass:NSDictionary.class] || ![obj[@"type"] isEqual:@"poke"])
		return nil;
	id from = obj[@"from"];
	if (![from isKindOfClass:NSString.class] || [from length] == 0 || [from length] > 64)
		return nil;
	return from;
}


/* ==== the connection ==== */

- (instancetype)initWithURL:(NSURL *)url secret:(NSString *)secret {
	if ((self = [super init])) {
		_url			 = url;
		_secret			 = [secret copy];
		_pingInterval	 = 30;
		_pongTimeout	 = 10;
		_firstRetryDelay = 2;
	}
	return self;
}

- (void)dealloc {
	[self stop];
}

- (void)start {
	if (_running)
		return;
	_running	= YES;
	_retryDelay = _firstRetryDelay;
	// the session keeps its delegate: stop invalidates it, which lets this object go
	NSURLSessionConfiguration *config = NSURLSessionConfiguration.ephemeralSessionConfiguration;
	config.waitsForConnectivity		  = NO;
	_session = [NSURLSession sessionWithConfiguration:config delegate:self delegateQueue:NSOperationQueue.mainQueue];
	[self connect];
}

- (void)stop {
	_running = NO;
	[self dropTask];
	[_retryTimer invalidate];
	_retryTimer = nil;
	[_session invalidateAndCancel];
	_session = nil;
}

- (void)connect {
	_retryTimer = nil;
	if (!_running)
		return;
	NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:_url];
	req.timeoutInterval		 = 30;
	[req setValue:[@"Bearer " stringByAppendingString:_secret] forHTTPHeaderField:@"Authorization"];
	_task = [_session webSocketTaskWithRequest:req];
	[_task resume];
	[self receiveOn:_task];
}

- (void)dropTask {
	[_pingTimer invalidate];
	[_pongTimer invalidate];
	_pingTimer = _pongTimer = nil;
	[_task cancelWithCloseCode:NSURLSessionWebSocketCloseCodeNormalClosure reason:nil];
	_task	   = nil;
	_connected = NO;
}

// the connection failed or went quiet: another one after a pause that grows
- (void)failed {
	if (!_running || _retryTimer)
		return;
	[self dropTask];
	__weak BRSRelayListener *weak = self;
	_retryTimer					  = [NSTimer scheduledTimerWithTimeInterval:_retryDelay
																	repeats:NO
																	  block:^(NSTimer *t) {
													  [weak connect];
																	  }];
	_retryDelay					  = MIN(_retryDelay * 2, maxRetryDelay);
}

- (void)receiveOn:(NSURLSessionWebSocketTask *)task {
	__weak BRSRelayListener *weak = self;
	[task receiveMessageWithCompletionHandler:^(NSURLSessionWebSocketMessage *msg, NSError *error) {
	  dispatch_async(dispatch_get_main_queue(), ^{
		[weak received:msg error:error on:task];
	  });
	}];
}

- (void)received:(NSURLSessionWebSocketMessage *)msg error:(NSError *)error on:(NSURLSessionWebSocketTask *)task {
	if (task != _task)
		return;
	if (error || !msg) {
		[self failed];
		return;
	}
	NSString *text = msg.type == NSURLSessionWebSocketMessageTypeString
							 ? msg.string
							 : [[NSString alloc] initWithData:msg.data encoding:NSUTF8StringEncoding];
	if ([text isEqualToString:@"pong"]) {
		// a healthy connection: the next failure starts over with a short pause
		[_pongTimer invalidate];
		_pongTimer	= nil;
		_retryDelay = _firstRetryDelay;
	} else if (text) {
		NSString *from = [BRSRelayListener senderOfPoke:text];
		if (from && _onPoke)
			_onPoke(from);
	}
	// the callback may have stopped the listener
	if (task == _task)
		[self receiveOn:task];
}

- (void)ping {
	if (!_task || _pongTimer)
		return;
	NSURLSessionWebSocketTask *task = _task;
	__weak BRSRelayListener *weak	= self;
	[task sendMessage:[[NSURLSessionWebSocketMessage alloc] initWithString:@"ping"]
			completionHandler:^(NSError *error) {
			  if (error)
				  dispatch_async(dispatch_get_main_queue(), ^{
					BRSRelayListener *me = weak;
					if (me && me->_task == task)
						[me failed];
				  });
			}];
	_pongTimer = [NSTimer scheduledTimerWithTimeInterval:_pongTimeout
												 repeats:NO
												   block:^(NSTimer *t) {
													 BRSRelayListener *me = weak;
													 if (me && me->_task == task) {
														 me->_pongTimer = nil;
														 [me failed];
													 }
												   }];
}


/* ==== NSURLSessionWebSocketDelegate ==== */

- (void)URLSession:(NSURLSession *)session webSocketTask:(NSURLSessionWebSocketTask *)task didOpenWithProtocol:(NSString *)protocol {
	if (task != _task)
		return;
	_connected					  = YES;
	__weak BRSRelayListener *weak = self;
	_pingTimer					  = [NSTimer scheduledTimerWithTimeInterval:_pingInterval
																	repeats:YES
																	  block:^(NSTimer *t) {
													 [weak ping];
																	  }];
	_pingTimer.tolerance		  = _pingInterval / 10;
	if (_onConnect)
		_onConnect();
}

- (void)URLSession:(NSURLSession *)session
		   webSocketTask:(NSURLSessionWebSocketTask *)task
		didCloseWithCode:(NSURLSessionWebSocketCloseCode)code
				  reason:(NSData *)reason {
	if (task == _task)
		[self failed];
}

- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error {
	if (task == _task)
		[self failed];
}

@end
