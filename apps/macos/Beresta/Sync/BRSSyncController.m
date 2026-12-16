#import "Sync/BRSSyncController.h"

#import <AppKit/AppKit.h>

#import "Sync/BRSRelayListener.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)

NSNotificationName const BRSSyncStatusDidChangeNotification = @"BRSSyncStatusDidChange";

// a round of every day: pull, push, blobs; compaction is added once a day (docs/api.md §10)
static const unsigned roundFlags = BRS_SYNC_PULL | BRS_SYNC_PUSH | BRS_SYNC_BLOBS;
// what a poke or a new relay connection asks for: another device wrote
static const unsigned pullFlags			  = BRS_SYNC_PULL | BRS_SYNC_BLOBS;
static const NSTimeInterval compactEvery  = 24 * 3600;
static const NSTimeInterval maxRetryDelay = 300;


/* ==== errors ==== */

// a secret on the stack, wiped so the compiler cannot drop the stores
static void wipe(void *p, size_t n) {
	volatile unsigned char *v = p;
	while (n--)
		*v++ = 0;
}

NSError *BRSSyncErrorMake(int rc) {
	NSString *msg = nil;
	switch (rc) {
	case BRS_ERR_CRYPTO:
		msg = T(@"This storage belongs to another library: its notes were encrypted with another key.");
		break;
	case BRS_ERR_AUTH:
		msg = T(@"The storage refused the credentials. Check them in Settings.");
		break;
	case BRS_ERR_NET:
		msg = T(@"The storage cannot be reached. Beresta will try again.");
		break;
	case BRS_ERR_CONFLICT:
		msg = T(@"The history of this Mac forked while syncing. Beresta will try again later.");
		break;
	case BRS_ERR_CORRUPT:
		msg = T(@"A note restored from a backup could not be rebuilt. Nothing was changed.");
		break;
	case BRS_ERR_VERSION:
		msg = T(@"The storage was written by a newer version of Beresta. Update the app.");
		break;
	case BRS_ERR_INVALID:
		msg = T(@"The storage settings are not valid.");
		break;
	default:
		return BRSErrorMake(rc);
	}
	return [NSError errorWithDomain:BRSErrorDomain
							   code:rc
						   userInfo:@{
							   NSLocalizedDescriptionKey : msg,
							   NSDebugDescriptionErrorKey : [NSString stringWithUTF8String:brs_strerror(rc)],
						   }];
}


/* ==== the wake of the worker ==== */

@class BRSSyncController;

// the context of a round's wake: the worker thread holds it, never the controller itself, so a
// controller that goes away leaves no dangling pointer (it is released only after the worker
// stopped: the round ended or was cancelled)
@interface BRSSyncWake : NSObject
@property(weak) BRSSyncController *controller;
@end

@implementation BRSSyncWake
@end

@interface BRSSyncController ()
- (void)wakeFrom:(BRSSyncWake *)wake;
@end

// on the worker thread
static void wake_cb(void *arg) {
	BRSSyncWake *wake = (__bridge BRSSyncWake *)arg;
	dispatch_async(dispatch_get_main_queue(), ^{
	  [wake.controller wakeFrom:wake];
	});
}


/* ==== the controller ==== */

@implementation BRSSyncController {
	BRSLibrary *_library;
	NSUserDefaults *_defaults;
	id<BRSSecretStore> _secrets;
	BRSSyncSettings *_settings;
	brs_storage_t *_storage; // the worker's: used for nothing else
	BRSRelayListener *_relay;
	NSString *_tag; // this device's, to know own pokes
	NSMutableArray *_observers;
	NSTimer *_editTimer, *_pollTimer, *_retryTimer;
	NSTimeInterval _retryDelay;
	BOOL _started;
	BOOL _running;		   // a round of brs_lib_sync_start
	void *_wakeArg;		   // its BRSSyncWake, retained
	unsigned _flags;	   // its flags
	unsigned _pending;	   // a round asked for while one ran
	BOOL _held;			   // a wake came while an editor composed (IME): pump after it ends
	BOOL _blocked;		   // the last error waits for the user: no automatic rounds
	NSDate *_lastRoundEnd; // when a round last ended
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


/* ==== start and stop ==== */

- (void)start {
	if (_started)
		return;
	_started	= YES;
	_retryDelay = _firstRetryDelay;
	_settings	= [BRSSyncSettings loadFromDefaults:_defaults secrets:_secrets];
	[self observe];

	brs_lib_t *lib = _library.handle;
	if (_settings.kind == BRSStorageKindNone || !lib) {
		self.status = BRSSyncStatusOff;
		return;
	}
	NSString *uri = _settings.storageURI;
	char secret[BRS_RELAY_SECRET_LEN + 1];
	brs_lib_relay_secret(lib, secret);
	int rc = uri ? brs_storage_open(uri.UTF8String, secret, &_storage) : BRS_ERR_INVALID;
	if (rc >= 0 && _settings.kind == BRSStorageKindRelay) {
		NSURL *ws = [BRSRelayListener webSocketURLForStorageURI:uri];
		if (ws)
			[self listenAt:ws secret:[NSString stringWithUTF8String:secret]];
	}
	wipe(secret, sizeof secret);
	if (rc < 0) {
		_storage	= NULL;
		_lastError	= BRSSyncErrorMake(rc);
		self.status = BRSSyncStatusFailed;
		return;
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
	if (_running) {
		// waits for the request in flight (the transport's timeouts bound it)
		brs_lib_t *lib = _library.handle;
		if (lib)
			brs_lib_sync_cancel(lib);
		[self releaseWake];
		_running = NO;
	}
	brs_storage_free(_storage);
	_storage  = NULL;
	_pending  = 0;
	_held	  = NO;
	_settings = nil;
	_status	  = BRSSyncStatusOff;
}

- (BOOL)applySettings:(BRSSyncSettings *)settings error:(NSError **)error {
	if (settings.kind != BRSStorageKindNone) {
		NSString *uri  = settings.storageURI;
		int rc		   = BRS_ERR_INVALID;
		brs_lib_t *lib = _library.handle;
		if (uri && lib) {
			// the core takes the URI (its syntax, the http rule) before anything is saved
			char secret[BRS_RELAY_SECRET_LEN + 1];
			brs_lib_relay_secret(lib, secret);
			brs_storage_t *st = NULL;
			rc				  = brs_storage_open(uri.UTF8String, secret, &st);
			wipe(secret, sizeof secret);
			brs_storage_free(st);
		}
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
	[_observers addObject:[nc addObserverForName:NSApplicationDidBecomeActiveNotification
										  object:nil
										   queue:nil
									  usingBlock:^(NSNotification *n) {
										[weak activeDidChange:YES];
									  }]];
	[_observers addObject:[nc addObserverForName:NSApplicationDidResignActiveNotification
										  object:nil
										   queue:nil
									  usingBlock:^(NSNotification *n) {
										[weak activeDidChange:NO];
									  }]];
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
		  [me requestRound:pullFlags automatic:YES];
	};
	[_relay start];
}

- (void)relayDidConnect {
	// the network is back: no need to wait for the retry
	if (_retryTimer) {
		[_retryTimer invalidate];
		_retryTimer = nil;
		_retryDelay = _firstRetryDelay;
	}
	// pokes may have been missed while it was away
	[self requestRound:pullFlags automatic:YES];
}

- (void)schedulePolling {
	[_pollTimer invalidate];
	_pollTimer = nil;
	if (!_storage)
		return;
	// the app in front polls often; behind it only now and then (the relay pokes anyway)
	const NSTimeInterval every	   = NSApp.isActive ? _activeInterval : _backgroundInterval;
	__weak BRSSyncController *weak = self;
	_pollTimer					   = [NSTimer scheduledTimerWithTimeInterval:every
																	 repeats:YES
																	   block:^(NSTimer *t) {
													 [weak requestRound:roundFlags automatic:YES];
																	   }];
	_pollTimer.tolerance		   = every / 10;
}

- (void)activeDidChange:(BOOL)active {
	[self schedulePolling];
	// back in front after a while: catch up at once
	if (active && (!_lastRoundEnd || -_lastRoundEnd.timeIntervalSinceNow > _activeInterval / 3))
		[self requestRound:roundFlags automatic:YES];
}

- (void)didEdit {
	if (!_storage)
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
	if (!_started || !_storage || (automatic && (_blocked || _retryTimer)))
		return;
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
	[_editTimer invalidate];
	_editTimer = nil;
	// the daily round is a whole one (BRS_SYNC_ALL): it also compacts
	if ((flags & BRS_SYNC_PUSH) && [self compactionDue])
		flags |= BRS_SYNC_COMPACT;
	BRSSyncWake *wake = [[BRSSyncWake alloc] init];
	wake.controller	  = self;
	_wakeArg		  = (void *)CFBridgingRetain(wake);
	_running		  = YES;
	_flags			  = flags;
	self.status		  = BRSSyncStatusRunning;
	const int rc	  = brs_lib_sync_start(lib, _storage, flags, wake_cb, _wakeArg);
	if (rc != BRS_WAIT)
		[self roundEnded:rc];
}

- (void)releaseWake {
	if (_wakeArg)
		CFBridgingRelease(_wakeArg);
	_wakeArg = NULL;
}

- (void)wakeFrom:(BRSSyncWake *)wake {
	// a wake of a round that is over (cancelled) says nothing
	if (!_running || (__bridge void *)wake != _wakeArg)
		return;
	// a response in the middle of a composition would break the input method: later
	if (_library.isComposing) {
		_held = YES;
		return;
	}
	[self pump];
}

- (void)compositionDidEnd {
	if (!_held)
		return;
	_held = NO;
	if (_running)
		[self pump];
}

- (void)pump {
	brs_lib_t *lib = _library.handle;
	if (!lib) {
		// the library closed under the round: its worker is gone
		[self releaseWake];
		_running = NO;
		return;
	}
	const int rc = brs_lib_sync_pump(lib);
	// open editors ask for their styles and attachments again
	[_library didApplyRemoteChanges];
	if (rc == BRS_WAIT)
		return;
	[self roundEnded:rc];
}

- (void)roundEnded:(int)rc {
	[self releaseWake];
	_running	  = NO;
	_held		  = NO;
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
		const unsigned flags		   = _pending;
		_pending					   = 0;
		__weak BRSSyncController *weak = self;
		dispatch_async(dispatch_get_main_queue(), ^{
		  [weak requestRound:flags automatic:YES];
		});
	}
}

- (void)retry:(unsigned)flags {
	[_retryTimer invalidate];
	__weak BRSSyncController *weak = self;
	_retryTimer					   = [NSTimer scheduledTimerWithTimeInterval:_retryDelay
																	 repeats:NO
																	   block:^(NSTimer *t) {
													  BRSSyncController *me = weak;
													  if (!me)
														  return;
													  me->_retryTimer = nil;
													  [me requestRound:flags automatic:YES];
																	   }];
	_retryDelay					   = MIN(_retryDelay * 2, maxRetryDelay);
}

@end
