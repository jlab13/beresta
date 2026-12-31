#import "Sync/BRSSyncController.h"

#import <UIKit/UIKit.h>

#import "Sync/BRSRelayListener.h"
#import "Sync/BRSStorageClient.h"
#import "Sync/BRSSyncController+iOS.h"

/* =========================================================
 * the iOS sync controller: rounds of brs_lib_sync_begin, then brs_lib_sync_next hands out
 * requests that BRSStorageClient performs with URLSession, and their responses go back through
 * brs_lib_sync_complete on the main thread (docs/api.md §9). The planning is the macOS one
 * (apps/macos/Beresta/Sync/BRSSyncController.m): at start, ~2 s after edits, often while a
 * window is in front, on relay pokes, a whole round once a day; retries after BRS_ERR_NET.
 * ========================================================= */

// a round of every day: pull, push, blobs; compaction is added once a day (docs/api.md §9)
static const unsigned roundFlags = BRS_SYNC_PULL | BRS_SYNC_PUSH | BRS_SYNC_BLOBS;
// what a poke or a new relay connection asks for: another device wrote
static const unsigned pullFlags			  = BRS_SYNC_PULL | BRS_SYNC_BLOBS;
static const NSTimeInterval compactEvery  = 24 * 3600;
static const NSTimeInterval maxRetryDelay = 300;


/* ==== secrets ==== */

// a secret on the stack, wiped so the compiler cannot drop the stores
static void wipe(void *p, size_t n) {
	volatile unsigned char *v = p;
	while (n--)
		*v++ = 0;
}

static NSString *relaySecretOf(brs_lib_t *lib) {
	char secret[BRS_RELAY_SECRET_LEN + 1];
	brs_lib_relay_secret(lib, secret);
	NSString *s = [NSString stringWithUTF8String:secret];
	wipe(secret, sizeof secret);
	return s;
}


/* ==== the controller ==== */

// a response that came while an editor composed (IME): it goes to the core when that ends
@interface BRSHeldResponse : NSObject
@property uint32_t requestID;
@property BRSStorageResponse *response;
@end

@implementation BRSHeldResponse
@end

@implementation BRSSyncController {
	BRSLibrary *_library;
	NSUserDefaults *_defaults;
	id<BRSSecretStore> _secrets;
	BRSSyncSettings *_settings;
	BRSStorageClient *_client;
	BRSRelayListener *_relay;
	NSString *_tag; // this device's, to know own pokes
	NSMutableArray *_observers;
	NSTimer *_editTimer, *_pollTimer, *_retryTimer;
	NSTimeInterval _retryDelay;
	unsigned _retryFlags; // what the retry that waits asks for
	BOOL _started;
	BOOL _running;		   // a round of brs_lib_sync_begin
	unsigned _flags;	   // its flags
	unsigned _pending;	   // a round asked for while one ran
	BOOL _blocked;		   // the last error waits for the user: no automatic rounds
	BOOL _inFront;		   // a window of the app is in front
	NSDate *_lastRoundEnd; // when a round last ended
	// the requests handed out and not completed yet, also those of rounds that ended: every one
	// goes back to the core (docs/api.md §12)
	NSMutableSet<NSNumber *> *_out;
	NSMutableArray<BRSHeldResponse *> *_held;
	BOOL _changesPosted;
	UIBackgroundTaskIdentifier _backgroundTask;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	return [self initWithLibrary:library defaults:BRSSyncSettings.standardDefaults secrets:BRSSyncSettings.standardSecrets];
}

- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults secrets:(id<BRSSecretStore>)secrets {
	if ((self = [super init])) {
		_library			= library;
		_defaults			= defaults;
		_secrets			= secrets;
		_observers			= [NSMutableArray array];
		_out				= [NSMutableSet set];
		_held				= [NSMutableArray array];
		_backgroundTask		= UIBackgroundTaskInvalid;
		_editDelay			= 2;
		_activeInterval		= 45;
		_backgroundInterval = 300;
		_firstRetryDelay	= 5;
		_lastSync			= [defaults objectForKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastSync"]];
	}
	return self;
}

- (void)dealloc {
	// no notification about an object on its way out
	[self halt];
}

- (BRSSyncSettings *)settings {
	return [_settings ?: [BRSSyncSettings loadFromDefaults:_defaults secrets:_secrets] copy];
}

- (void)setStatus:(BRSSyncStatus)status {
	_status = status;
	[NSNotificationCenter.defaultCenter postNotificationName:BRSSyncStatusDidChangeNotification object:self];
}

+ (BOOL)handleEventsForBackgroundURLSession:(NSString *)identifier completionHandler:(void (^)(void))handler {
	return [BRSStorageClient handleEventsForBackgroundURLSession:identifier completionHandler:handler];
}


/* ==== start and stop ==== */

- (void)start {
	if (_started)
		return;
	_started	= YES;
	_retryDelay = _firstRetryDelay;
	_settings	= [BRSSyncSettings loadFromDefaults:_defaults secrets:_secrets];
	_inFront	= [self appInFront];
	[self observe];

	brs_lib_t *lib = _library.handle;
	if (_settings.kind == BRSStorageKindNone || !lib) {
		self.status = BRSSyncStatusOff;
		return;
	}
	NSString *uri	 = _settings.storageURI;
	NSString *secret = relaySecretOf(lib);
	int rc			 = BRS_ERR_INVALID;
	_client			 = uri ? [BRSStorageClient clientWithURI:uri relaySecret:secret error:&rc] : nil;
	if (!_client) {
		_lastError	= BRSSyncErrorMake(rc);
		self.status = BRSSyncStatusFailed;
		return;
	}
	_client.backgroundTransfers = _backgroundTransfers;
	_client.listPageSize		= _listPageSize;
	if (_settings.kind == BRSStorageKindRelay) {
		NSURL *ws = [BRSRelayListener webSocketURLForStorageURI:uri];
		if (ws)
			[self listenAt:ws secret:secret];
	}
	char tag[BRS_SYNC_TAG_LEN + 1];
	brs_lib_sync_tag(lib, tag);
	_tag = [NSString stringWithUTF8String:tag];
	[self schedulePolling];
	_status = BRSSyncStatusIdle;
	[self requestRound:roundFlags automatic:NO];
}

- (void)stop {
	if (!_started)
		return;
	[self halt];
	self.status = BRSSyncStatusOff;
}

- (void)halt {
	if (!_started)
		return;
	_started = NO;
	for (id o in _observers)
		[NSNotificationCenter.defaultCenter removeObserver:o];
	[_observers removeAllObjects];
	[_editTimer invalidate];
	[_pollTimer invalidate];
	[_retryTimer invalidate];
	_editTimer = _pollTimer = _retryTimer = nil;
	[_relay stop];
	_relay = nil;
	// no response comes after this: what is out goes back to the core as lost
	[_client cancel];
	_client		   = nil;
	brs_lib_t *lib = _library.handle;
	if (lib && _running)
		brs_lib_sync_cancel(lib);
	[self abandonRequests];
	_running  = NO;
	_pending  = 0;
	_settings = nil;
	_status	  = BRSSyncStatusOff;
	[self endBackgroundTask];
}

// completes every request out with a network error: the core frees them, and a round that
// moves to a new device id waits for them (docs/api.md §12)
- (void)abandonRequests {
	brs_lib_t *lib = _library.handle;
	if (lib) {
		const struct brs_resp_t lost = {.err = BRS_ERR_NET};
		for (NSNumber *n in _out.allObjects)
			brs_lib_sync_complete(lib, n.unsignedIntValue, &lost);
	}
	[_out removeAllObjects];
	[_held removeAllObjects];
}

- (BOOL)applySettings:(BRSSyncSettings *)settings error:(NSError **)error {
	if (settings.kind != BRSStorageKindNone) {
		NSString *uri  = settings.storageURI;
		int rc		   = BRS_ERR_INVALID;
		brs_lib_t *lib = _library.handle;
		// the URI must make a storage (its syntax, the http rule) before anything is saved
		if (uri && lib && [BRSStorageClient clientWithURI:uri relaySecret:relaySecretOf(lib) error:&rc])
			rc = BRS_OK;
		if (rc < 0) {
			if (error) {
				NSString *problem = [settings problem];
				*error			  = problem ? [NSError errorWithDomain:BRSErrorDomain
																  code:BRS_ERR_INVALID
															  userInfo:@{NSLocalizedDescriptionKey : problem}]
											: BRSSyncErrorMake(rc);
			}
			return NO;
		}
	}
	NSString *before = self.settings.publicURI;
	if (![settings saveToDefaults:_defaults secrets:_secrets error:error])
		return NO;
	// another storage: what was synced with the old one says nothing
	if (!(before == settings.publicURI || [before isEqual:settings.publicURI])) {
		_lastSync = nil;
		[_defaults removeObjectForKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastSync"]];
	}
	const BOOL started = _started;
	[self stop];
	_lastError = nil;
	_blocked   = NO;
	if (started)
		[self start];
	return YES;
}


/* ==== planning ==== */

- (void)observe {
	NSNotificationCenter *nc	   = NSNotificationCenter.defaultCenter;
	__weak BRSSyncController *weak = self;
	[_observers addObject:[nc addObserverForName:BRSLibraryDidEditNotification
										  object:_library
										   queue:nil
									  usingBlock:^(NSNotification *n) {
										[weak didEdit];
									  }]];
	[_observers addObject:[nc addObserverForName:BRSLibraryCompositionDidEndNotification
										  object:_library
										   queue:nil
									  usingBlock:^(NSNotification *n) {
										[weak compositionDidEnd];
									  }]];
	// a scene comes to the front or leaves it: the polling follows (several windows on iPad)
	for (NSNotificationName name in @[
			 UISceneDidActivateNotification, UISceneWillDeactivateNotification, UISceneDidEnterBackgroundNotification,
			 UIApplicationDidBecomeActiveNotification
		 ])
		[_observers addObject:[nc addObserverForName:name
											  object:nil
											   queue:nil
										  usingBlock:^(NSNotification *n) {
											// the state has changed once this turn is over
											dispatch_async(dispatch_get_main_queue(), ^{
											  [weak frontDidChange];
											});
										  }]];
	[_observers addObject:[nc addObserverForName:UIApplicationDidEnterBackgroundNotification
										  object:nil
										   queue:nil
									  usingBlock:^(NSNotification *n) {
										[weak didEnterBackground];
									  }]];
}

- (BOOL)appInFront {
	for (UIScene *s in UIApplication.sharedApplication.connectedScenes)
		if (s.activationState == UISceneActivationStateForegroundActive)
			return YES;
	return NO;
}

- (void)listenAt:(NSURL *)url secret:(NSString *)secret {
	__weak BRSSyncController *weak = self;
	_relay						   = [[BRSRelayListener alloc] initWithURL:url secret:secret];
	_relay.onConnect			   = ^{
	  [weak relayDidConnect];
	};
	_relay.onPoke = ^(NSString *from) {
	  BRSSyncController *me = weak;
	  if (me && ![from isEqualToString:me->_tag ?: @""])
		  [me relayDidPoke];
	};
	[_relay start];
}

- (void)relayDidConnect {
	// pokes may have been missed while it was away
	unsigned flags = pullFlags;
	// the network is back: no need to wait for the retry, and what it was to ask for is asked now
	// (the push of the round that failed: the edits made offline)
	if (_retryTimer) {
		[_retryTimer invalidate];
		_retryTimer = nil;
		_retryDelay = _firstRetryDelay;
		flags |= _retryFlags;
	}
	[self requestRound:flags automatic:YES];
}

- (void)relayDidPoke {
	[self requestRound:pullFlags automatic:YES];
}

- (void)schedulePolling {
	[_pollTimer invalidate];
	_pollTimer = nil;
	if (!_client)
		return;
	// in front it polls often; behind only now and then (the system suspends the app soon anyway,
	// and the relay pokes)
	const NSTimeInterval every	   = _inFront ? _activeInterval : _backgroundInterval;
	__weak BRSSyncController *weak = self;
	_pollTimer					   = [NSTimer scheduledTimerWithTimeInterval:every
																	 repeats:YES
																	   block:^(NSTimer *t) {
													 [weak requestRound:roundFlags automatic:YES];
																	   }];
	_pollTimer.tolerance		   = every / 10;
}

- (void)frontDidChange {
	if (!_started)
		return;
	const BOOL front = [self appInFront];
	if (front == _inFront)
		return;
	_inFront = front;
	[self schedulePolling];
	if (!front)
		return;
	// the socket died while the app was suspended: a new one now, not after its own pause
	if (_relay && !_relay.connected) {
		[_relay stop];
		[_relay start];
	}
	// back in front after a while: catch up at once
	if (!_lastRoundEnd || -_lastRoundEnd.timeIntervalSinceNow > _activeInterval / 3)
		[self requestRound:roundFlags automatic:YES];
}

- (void)didEdit {
	if (!_client)
		return;
	// debounced: a round ~2 s after typing stops
	[_editTimer invalidate];
	__weak BRSSyncController *weak = self;
	_editTimer					   = [NSTimer scheduledTimerWithTimeInterval:_editDelay
																	 repeats:NO
																	   block:^(NSTimer *t) {
													 [weak requestRound:roundFlags automatic:YES];
																	   }];
}

- (void)didEnterBackground {
	[self frontDidChange];
	// an edit that waits for its round goes out now, while the app still has a moment
	if (_editTimer) {
		[_editTimer invalidate];
		_editTimer = nil;
		[self requestRound:roundFlags automatic:YES];
	}
}

- (void)syncNow {
	_blocked	= NO;
	_retryDelay = _firstRetryDelay;
	[self requestRound:roundFlags automatic:NO];
}

- (BOOL)compactionDue {
	NSDate *last = [_defaults objectForKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastCompact"]];
	return !last || -last.timeIntervalSinceNow >= compactEvery;
}

- (void)requestRound:(unsigned)flags automatic:(BOOL)automatic {
	// automatic rounds wait while an error waits for the user, or for the retry after a failure
	if (!_started || !_client || (automatic && _blocked))
		return;
	if (automatic && _retryTimer) {
		// the retry asks for it too (a retry of a poke's round would not push an edit)
		_retryFlags |= flags;
		return;
	}
	if (_running) {
		// one more round after this one, with what both asked for
		_pending |= flags;
		return;
	}
	[self beginRound:flags];
}


/* ==== a round ==== */

- (void)beginRound:(unsigned)flags {
	brs_lib_t *lib = _library.handle;
	if (!lib)
		return;
	[_retryTimer invalidate];
	_retryTimer = nil;
	// a round that pushes takes the edits along; one that only pulls (a poke) leaves their round
	// to come, or they would wait for the next poll
	if (flags & BRS_SYNC_PUSH) {
		[_editTimer invalidate];
		_editTimer = nil;
	}
	// the daily round is a whole one (BRS_SYNC_ALL): it also compacts
	if ((flags & BRS_SYNC_PUSH) && [self compactionDue])
		flags |= BRS_SYNC_COMPACT;
	_running	= YES;
	_flags		= flags;
	self.status = BRSSyncStatusRunning;
	// a round the user leaves the app in may finish
	[self beginBackgroundTask];
	const int rc = brs_lib_sync_begin(lib, flags);
	if (rc < 0)
		return [self roundEnded:rc];
	[self pump];
}

// hands out the requests the engine has, until it waits for responses or the round is over
- (void)pump {
	brs_lib_t *lib = _library.handle;
	if (!lib) {
		// the library closed under the round
		_running = NO;
		return;
	}
	for (;;) {
		struct brs_req_t req;
		const int rc = brs_lib_sync_next(lib, &req);
		if (rc == BRS_WAIT)
			return;
		if (rc != BRS_OK)
			return [self roundEnded:rc];
		// a copy: the request is the core's until it is completed
		BRSStorageRequest *r = [BRSStorageRequest requestWithRequest:&req];
		const uint32_t rid	 = r.requestID;
		[_out addObject:@(rid)];
		__weak BRSSyncController *weak = self;
		[_client perform:r
				completion:^(BRSStorageResponse *resp) {
				  [weak request:rid answered:resp];
				}];
	}
}

- (void)request:(uint32_t)rid answered:(BRSStorageResponse *)resp {
	// abandoned when sync stopped
	if (![_out containsObject:@(rid)])
		return;
	// a remote change in the middle of a composition would break the input method: later
	if (_library.isComposing) {
		BRSHeldResponse *h = [[BRSHeldResponse alloc] init];
		h.requestID		   = rid;
		h.response		   = resp;
		[_held addObject:h];
		return;
	}
	[self complete:rid response:resp];
	if (_running)
		[self pump];
	[self remoteChangesApplied];
}

- (void)complete:(uint32_t)rid response:(BRSStorageResponse *)resp {
	[_out removeObject:@(rid)];
	brs_lib_t *lib = _library.handle;
	if (!lib)
		return;
	// changes of open notes reach their editors from here; an error ends the round, and the
	// next pump says so
	[resp withResponse:^int(const struct brs_resp_t *r) {
	  return brs_lib_sync_complete(lib, rid, r);
	}];
}

- (void)compositionDidEnd {
	if (!_held.count)
		return;
	NSArray<BRSHeldResponse *> *held = [_held copy];
	[_held removeAllObjects];
	for (BRSHeldResponse *h in held)
		[self complete:h.requestID response:h.response];
	if (_running)
		[self pump];
	[self remoteChangesApplied];
}

// open editors ask for their styles and attachments again: once a turn, however many responses
// came in it
- (void)remoteChangesApplied {
	if (_changesPosted)
		return;
	_changesPosted				   = YES;
	__weak BRSSyncController *weak = self;
	dispatch_async(dispatch_get_main_queue(), ^{
	  BRSSyncController *me = weak;
	  if (!me)
		  return;
	  me->_changesPosted = NO;
	  [me->_library didApplyRemoteChanges];
	});
}

- (void)roundEnded:(int)rc {
	_running	  = NO;
	_lastRoundEnd = [NSDate date];
	_roundCount++;
	brs_lib_t *lib = _library.handle;
	int result	   = rc;
	if (rc == BRS_DONE && lib)
		result = brs_lib_sync_result(lib, NULL);
	if (lib) {
		// a restored backup moves the library to a new device id: its pokes have a new tag
		char tag[BRS_SYNC_TAG_LEN + 1];
		brs_lib_sync_tag(lib, tag);
		_tag = [NSString stringWithUTF8String:tag];
	}

	if (result >= 0) {
		_lastSync	= [NSDate date];
		_lastError	= nil;
		_blocked	= NO;
		_retryDelay = _firstRetryDelay;
		[_defaults setObject:_lastSync forKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastSync"]];
		if ((_flags & BRS_SYNC_COMPACT) == BRS_SYNC_COMPACT)
			[_defaults setObject:_lastSync forKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastCompact"]];
		self.status = BRSSyncStatusIdle;
	} else {
		_lastError = BRSSyncErrorMake(result);
		switch (result) {
		case BRS_ERR_NET:
		case BRS_ERR_CONFLICT:
		case BRS_ERR_BUSY:
			// passing trouble: again by itself, with a pause that grows
			[self retry:_flags | _pending];
			_pending = 0;
			break;
		case BRS_ERR_AUTH:
		case BRS_ERR_CRYPTO:
		case BRS_ERR_VERSION:
		case BRS_ERR_INVALID:
			// only the user can mend these (Settings, a newer app): no rounds by themselves
			_blocked = YES;
			_pending = 0;
			break;
		default:
			break;
		}
		self.status = BRSSyncStatusFailed;
	}

	if (_pending && _started && !_blocked) {
		// the time in the background goes on for the round to come: it may be the push of an edit
		// that the app was left with
		const unsigned flags		   = _pending;
		_pending					   = 0;
		__weak BRSSyncController *weak = self;
		dispatch_async(dispatch_get_main_queue(), ^{
		  BRSSyncController *me = weak;
		  [me requestRound:flags automatic:YES];
		  if (me && !me->_running)
			  [me endBackgroundTask];
		});
	} else
		[self endBackgroundTask];
}

- (void)retry:(unsigned)flags {
	[_retryTimer invalidate];
	_retryFlags					   = flags;
	__weak BRSSyncController *weak = self;
	_retryTimer					   = [NSTimer scheduledTimerWithTimeInterval:_retryDelay
																	 repeats:NO
																	   block:^(NSTimer *t) {
													  BRSSyncController *me = weak;
													  if (!me)
														  return;
													  me->_retryTimer = nil;
													  [me requestRound:me->_retryFlags automatic:YES];
																	   }];
	_retryDelay					   = MIN(_retryDelay * 2, maxRetryDelay);
}


/* ==== time in the background ==== */

- (void)beginBackgroundTask {
	if (_backgroundTask != UIBackgroundTaskInvalid)
		return;
	__weak BRSSyncController *weak = self;
	_backgroundTask				   = [UIApplication.sharedApplication beginBackgroundTaskWithName:@"Sync"
																				expirationHandler:^{
																   // the round goes on when the app comes back
																   [weak endBackgroundTask];
																				}];
}

- (void)endBackgroundTask {
	if (_backgroundTask == UIBackgroundTaskInvalid)
		return;
	[UIApplication.sharedApplication endBackgroundTask:_backgroundTask];
	_backgroundTask = UIBackgroundTaskInvalid;
}

@end
