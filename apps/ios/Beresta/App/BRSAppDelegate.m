#import "App/BRSAppDelegate.h"

#import "App/BRSActions.h"
#import "App/BRSMainMenu.h"
#import "App/BRSSceneDelegate.h"
#import "App/BRSSeed.h"
#import "App/BRSWindows.h"
#import "Core/BRSKeychain.h"
#import "Sync/BRSSyncController+iOS.h"

#define T(s) NSLocalizedStringFromTable(s, @"App", nil)

// decrypted attachments kept in the cache (docs/api.md §8)
static const uint64_t cacheLimit = 1ull << 30;


@interface BRSAppDelegate () <BRSActions>
@end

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
	BRSInstallMainMenu();
	[self openLibrary];
	if (_library) {
		[BRSSeed seedIfRequested:_library];
		[_library trimCacheToBytes:cacheLimit];
		[self maintainIfDue];
		[self startSync];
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

/* ==== sync (Sync/BRSSyncController) ==== */

// once the library is open: the controller plans rounds with the storage of the settings (none:
// it waits, Off, for applySettings:error:)
- (void)startSync {
	if (_syncController || !_library)
		return;
	_syncController						= [[BRSSyncController alloc] initWithLibrary:_library];
	_syncController.backgroundTransfers = YES;
	[_syncController start];
}

// the system woke or relaunched the app for the transfers of sync's background session
- (void)application:(UIApplication *)app
		handleEventsForBackgroundURLSession:(NSString *)identifier
						  completionHandler:(void (^)(void))completionHandler {
	if (![BRSSyncController handleEventsForBackgroundURLSession:identifier completionHandler:completionHandler])
		completionHandler();
}

/* ==== actions ==== */

- (IBAction)newWindow:(id)sender {
	UIScene *from = nil;
	for (UIScene *s in UIApplication.sharedApplication.connectedScenes)
		if (s.activationState == UISceneActivationStateForegroundActive)
			from = s;
	[BRSWindows openMainWindowFrom:from];
}

- (BOOL)canPerformAction:(SEL)action withSender:(id)sender {
	if (action == @selector(newWindow:))
		return BRSWindows.canOpenWindows && _library;
	return [super canPerformAction:action withSender:sender];
}


/* ==== the quick actions of the app's icon ==== */

// the note edited last, after New Note and Search (Info.plist): back to it in one touch
- (void)updateShortcutItems {
	BRSNote *recent = nil;
	BRSNoteQuery *q = [BRSSource.all queryWithOrder:BRSNoteOrderUpdated];
	// the pinned notes come first: the latest of the first page
	for (BRSNote *n in [_library notesForQuery:q limit:50 offset:0])
		if (!recent || [n.updated compare:recent.updated] == NSOrderedDescending)
			recent = n;
	if (!recent) {
		UIApplication.sharedApplication.shortcutItems = @[];
		return;
	}
	UIApplicationShortcutIcon *icon = [UIApplicationShortcutIcon iconWithSystemImageName:@"note.text"];
	UIApplicationShortcutItem *item =
			[[UIApplicationShortcutItem alloc] initWithType:BRSShortcutOpenNote
											 localizedTitle:recent.title.length ? recent.title : T(@"New Note")
										  localizedSubtitle:nil
													   icon:icon
												   userInfo:@{@"noteID" : recent.noteID, @"library" : _library.path ?: @""}];
	UIApplication.sharedApplication.shortcutItems = @[ item ];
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
	if (_library)
		[self updateShortcutItems];
}

- (void)willEnterForeground:(NSNotification *)note {
	[self maintainIfDue];
}

- (void)applicationWillTerminate:(UIApplication *)app {
	// sync first: it gives its requests back to the library
	[_syncController stop];
	[_library close];
}

@end
