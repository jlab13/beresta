#import "App/BRSAppDelegate.h"

#import "App/BRSSeed.h"
#import "Core/BRSKeychain.h"

// decrypted attachments kept in the cache (docs/api.md §8)
static const uint64_t cacheLimit = 1ull << 30;


@implementation BRSAppDelegate

+ (BRSAppDelegate *)shared {
	id delegate = UIApplication.sharedApplication.delegate;
	return [delegate isKindOfClass:BRSAppDelegate.class] ? delegate : nil;
}


/* ==== launch ==== */

- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)options {
	// unit tests load the app's classes without the app: no library, no window
	if (NSProcessInfo.processInfo.environment[@"XCTestConfigurationFilePath"])
		return YES;
	[self openLibrary];
	if (_library) {
		[BRSSeed seedIfRequested:_library];
		[_library trimCacheToBytes:cacheLimit];
		[self maintainIfDue];
	}

	NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
	[nc addObserver:self selector:@selector(didEnterBackground:) name:UIApplicationDidEnterBackgroundNotification object:nil];
	[nc addObserver:self selector:@selector(willEnterForeground:) name:UIApplicationWillEnterForegroundNotification object:nil];
	return YES;
}

- (void)openLibrary {
	NSError *error = nil;
	NSData *key	   = [BRSKeychain loadKeyWithError:&error];
	if (!key && !error) {
		// the first run makes a library of this device; the welcome screens (recovery key, joining a
		// library of another device) come with sync (docs/design.md §15)
		NSMutableData *fresh = [NSMutableData dataWithLength:BRS_KEY_LEN];
		brs_key_generate(fresh.mutableBytes);
		if ([BRSKeychain saveKey:fresh error:&error])
			key = fresh;
	}
	if (key)
		_library = [BRSLibrary openAtPath:BRSLibrary.defaultPath key:key deviceName:UIDevice.currentDevice.name error:&error];
	if (!_library)
		_libraryError = error ?: BRSErrorMake(BRS_ERR_STATE);
}

- (UISceneConfiguration *)application:(UIApplication *)app
		configurationForConnectingSceneSession:(UISceneSession *)session
									   options:(UISceneConnectionOptions *)options {
	return [[UISceneConfiguration alloc] initWithName:@"Default" sessionRole:session.role];
}


/* ==== housekeeping (docs/api.md §14) ==== */

- (void)maintainIfDue {
	NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
	NSDate *last			 = [defaults objectForKey:@"BRSLastMaintain"];
	if (last && -last.timeIntervalSinceNow < 24 * 3600)
		return;
	[_library maintain];
	[defaults setObject:[NSDate date] forKey:@"BRSLastMaintain"];
}

- (void)didEnterBackground:(NSNotification *)note {
	// the derived data of big notes is written lazily: the system may end the app in the
	// background without another word
	[_library flush];
	[_library trimCacheToBytes:cacheLimit];
}

- (void)willEnterForeground:(NSNotification *)note {
	[self maintainIfDue];
}

- (void)applicationWillTerminate:(UIApplication *)app {
	[_library close];
}

@end
