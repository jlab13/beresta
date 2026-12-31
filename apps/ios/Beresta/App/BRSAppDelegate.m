#import "App/BRSAppDelegate.h"

#import "App/BRSActions.h"
#import "App/BRSMainMenu.h"
#import "App/BRSSceneDelegate.h"
#import "App/BRSSeed.h"
#import "App/BRSWindows.h"
#import "Core/BRSKeychain.h"
#import "Editor/BRSEditorStyle.h"
#import "Sync/BRSSettingsViewController.h"
#import "Sync/BRSSyncController+iOS.h"
#import "Sync/BRSSyncUI.h"

#define T(s) NSLocalizedStringFromTable(s, @"App", nil)

NSNotificationName const BRSLibraryDidOpenNotification = @"BRSLibraryDidOpen";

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

	NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
	[nc addObserver:self selector:@selector(didEnterBackground:) name:UIApplicationDidEnterBackgroundNotification object:nil];
	[nc addObserver:self selector:@selector(willEnterForeground:) name:UIApplicationWillEnterForegroundNotification object:nil];
	return YES;
}

- (void)openLibrary {
	NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
	NSError *error			 = nil;
	// UI tests: the first run's pages on a new library of their own
	if ([defaults boolForKey:@"BRSOnboarding"]) {
		_needsOnboarding = YES;
		return;
	}
	NSData *key = [BRSKeychain loadKeyWithError:&error];
	if (!key && !error) {
		if (![defaults stringForKey:@"BRSKeyFile"].length) {
			// the first run: the welcome pages make the key or take one of another device
			_needsOnboarding = YES;
			return;
		}
		// a test library (-BRSKeyFile) gets a key of its own at once; one that is there already
		// without its key file stays as it is
		NSMutableData *fresh = [NSMutableData dataWithLength:BRS_KEY_LEN];
		brs_key_generate(fresh.mutableBytes);
		_library = [BRSLibrary openAtPath:BRSLibrary.defaultPath keepingKey:fresh deviceName:UIDevice.currentDevice.name error:&error];
	} else if (key)
		_library = [BRSLibrary openAtPath:BRSLibrary.defaultPath key:key deviceName:UIDevice.currentDevice.name error:&error];
	if (_library)
		[self libraryOpened];
	else
		_libraryError = error ?: BRSErrorMake(BRS_ERR_STATE);
}

// the library is open: what works on it starts
- (void)libraryOpened {
	[BRSSeed seedIfRequested:_library];
	[_library trimCacheToBytes:cacheLimit];
	[self maintainIfDue];
	[self startSync];
}

- (BOOL)finishOnboardingWithKey:(NSData *)key error:(NSError **)error {
	// another window was first
	if (!_needsOnboarding)
		return YES;
	NSError *failed = nil;
	_library		= [BRSLibrary openAtPath:BRSLibrary.defaultPath keepingKey:key deviceName:UIDevice.currentDevice.name error:&failed];
	if (!_library) {
		if ([failed.domain isEqualToString:BRSErrorDomain] && failed.code == BRS_ERR_CRYPTO)
			failed = [NSError
					errorWithDomain:BRSErrorDomain
							   code:BRS_ERR_CRYPTO
						   userInfo:@{
							   NSLocalizedDescriptionKey :
									   BRSDeviceText(T(@"This iPhone already has a library, and this key does not open it. Join it with "
													   @"its own recovery key."),
											   T(@"This iPad already has a library, and this key does not open it. Join it with its own "
												 @"recovery key."))
						   }];
		if (error)
			*error = failed;
		return NO;
	}
	_needsOnboarding = NO;
	[self libraryOpened];
	[NSNotificationCenter.defaultCenter postNotificationName:BRSLibraryDidOpenNotification object:self];
	return YES;
}

/* ==== sync (Sync/BRSSyncController) ==== */

// once the library is open: the controller reads the settings (the first run saved them before the
// library opened) and plans the rounds, the first of them at once (a joined library's notes); no
// storage: it waits, Off, for applySettings:error:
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

// the window of a menu's command: the one in front
- (nullable UIViewController *)frontController {
	UIWindowScene *front = nil;
	for (UIScene *s in UIApplication.sharedApplication.connectedScenes)
		if ([s isKindOfClass:UIWindowScene.class] && (!front || s.activationState == UISceneActivationStateForegroundActive))
			front = (UIWindowScene *)s;
	return front.keyWindow.rootViewController ?: front.windows.firstObject.rootViewController;
}

- (void)showSettingsPage:(BRSSettingsPage)page {
	UIViewController *vc = [self frontController];
	if (vc && _library)
		[BRSSettingsViewController showFrom:vc library:_library sync:_syncController page:page];
}

- (IBAction)showSettings:(id)sender {
	[self showSettingsPage:BRSSettingsPageMain];
}

- (IBAction)showRecoveryKey:(id)sender {
	[self showSettingsPage:BRSSettingsPageRecoveryKey];
}

- (IBAction)showPairing:(id)sender {
	[self showSettingsPage:BRSSettingsPagePairing];
}

- (IBAction)syncNow:(id)sender {
	[_syncController syncNow];
}

// View > Hide Markdown / Show Markdown (⌘/): every editor, remembered on the device
- (IBAction)toggleMarkdown:(id)sender {
	BRSEditorStyle.formatted = !BRSEditorStyle.formatted;
}

- (void)validateCommand:(UICommand *)command {
	[super validateCommand:command];
	if (command.action == @selector(toggleMarkdown:))
		command.title = BRSEditorStyle.formatted ? NSLocalizedStringFromTable(@"Show Markdown", @"Menu", nil)
												 : NSLocalizedStringFromTable(@"Hide Markdown", @"Menu", nil);
}

- (BOOL)canPerformAction:(SEL)action withSender:(id)sender {
	if (action == @selector(toggleMarkdown:))
		return YES;
	if (action == @selector(newWindow:))
		return BRSWindows.canOpenWindows && _library;
	if (action == @selector(showSettings:) || action == @selector(showRecoveryKey:) || action == @selector(showPairing:))
		return _library != nil;
	if (action == @selector(syncNow:))
		return _syncController && _syncController.status != BRSSyncStatusOff && _syncController.status != BRSSyncStatusRunning;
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
