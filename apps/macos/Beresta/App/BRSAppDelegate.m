#import "App/BRSAppDelegate.h"

#import "App/BRSActions.h"
#import "App/BRSMainMenu.h"
#import "App/BRSSnapshot.h"
#import "Attachments/BRSAttachmentPresenter.h"
#import "Core/BRSKeychain.h"
#import "Editor/BRSEditorStyle.h"
#import "Editor/BRSNoteWindowController.h"
#import "Sync/BRSOnboardingWindowController.h"
#import "Sync/BRSSyncWindows.h"
#import "Window/BRSMainWindowController.h"

#define T(s) NSLocalizedStringFromTable(s, @"App", nil)

// decrypted attachments kept in the cache (docs/api.md §8)
static const uint64_t cacheLimit = 1ull << 30;
// how often to look whether the daily housekeeping is due
static const NSTimeInterval maintainCheck = 3600;


@interface BRSAppDelegate () <BRSActions, NSMenuItemValidation>
@end

@implementation BRSAppDelegate {
	BRSMainWindowController *_main;
	NSTimer *_maintainTimer;
}

/* ==== launch ==== */

- (void)applicationDidFinishLaunching:(NSNotification *)note {
	// XCTest loads the app's classes without the app
	if (NSProcessInfo.processInfo.environment[@"XCTestConfigurationFilePath"])
		return;

	// decrypted copies left by the last run (Open, Copy, a crash) must not outlive it
	[BRSAttachmentPresenter removeTemporaryCopies];
	[BRSSnapshot startIfRequested];

	NSError *error = nil;
	NSData *key	   = [BRSKeychain loadKeyWithError:&error];
	if (error) {
		[self fail:error];
		return;
	}
	if (key) {
		_library = [BRSLibrary openAtPath:BRSLibrary.defaultPath key:key deviceName:NSHost.currentHost.localizedName error:&error];
		if (_library)
			[self libraryOpened];
		else
			[self fail:error];
		return;
	}
	[BRSOnboardingWindowController runWithCompletion:^BOOL(NSData *newKey, NSError **failure) {
	  if (newKey)
		  return [self openFirstWithKey:newKey error:failure];
	  [NSApp terminate:nil];
	  return YES;
	}];
}

// the first run's key: kept only once it has opened the library
- (BOOL)openFirstWithKey:(NSData *)key error:(NSError **)error {
	NSError *failed = nil;
	_library = [BRSLibrary openAtPath:BRSLibrary.defaultPath keepingKey:key deviceName:NSHost.currentHost.localizedName error:&failed];
	if (_library) {
		[self libraryOpened];
		return YES;
	}
	if ([failed.domain isEqualToString:BRSErrorDomain] && failed.code == BRS_ERR_CRYPTO)
		failed = [NSError errorWithDomain:BRSErrorDomain
									 code:BRS_ERR_CRYPTO
								 userInfo:@{
									 NSLocalizedDescriptionKey : T(@"This computer already has a library, and this key does not open it. "
																   @"Join it with its own recovery key.")
								 }];
	if (error)
		*error = failed;
	return NO;
}

// the library is open: what works on it starts
- (void)libraryOpened {
	[_library trimCacheToBytes:cacheLimit];
	[self maintainIfDue];
	_maintainTimer = [NSTimer scheduledTimerWithTimeInterval:maintainCheck
													  target:self
													selector:@selector(maintainIfDue)
													userInfo:nil
													 repeats:YES];

	// sync first: the main window shows its state
	_sync = [[BRSSyncController alloc] initWithLibrary:_library];
	_main = [[BRSMainWindowController alloc] initWithLibrary:_library sync:_sync];
	[_main showWindow:nil];
	[_sync start];
}

- (void)fail:(NSError *)error {
	NSAlert *alert		  = [[NSAlert alloc] init];
	alert.alertStyle	  = NSAlertStyleCritical;
	alert.messageText	  = T(@"Beresta cannot open the library.");
	alert.informativeText = error.localizedDescription ?: @"";
	[alert addButtonWithTitle:T(@"Quit")];
	[alert runModal];
	[NSApp terminate:nil];
}

- (void)maintainIfDue {
	NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
	NSDate *last			 = [defaults objectForKey:@"BRSLastMaintain"];
	if (last && -last.timeIntervalSinceNow < 24 * 3600)
		return;
	[_library maintain];
	[defaults setObject:[NSDate date] forKey:@"BRSLastMaintain"];
}


/* ==== the app's life ==== */

- (BOOL)applicationShouldHandleReopen:(NSApplication *)app hasVisibleWindows:(BOOL)visible {
	if (!visible)
		[_main showWindow:nil];
	return YES;
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app {
	return NO;
}

- (BOOL)applicationSupportsSecureRestorableState:(NSApplication *)app {
	return YES;
}

- (void)applicationDidResignActive:(NSNotification *)note {
	[_library flush];
	[_library trimCacheToBytes:cacheLimit];
}

- (void)applicationWillTerminate:(NSNotification *)note {
	[_maintainTimer invalidate];
	[_sync stop];
	[BRSNoteWindowController closeAll];
	[_main close];
	[_library flush];
	[_library close];
	[BRSAttachmentPresenter removeTemporaryCopies];
}


/* ==== actions ==== */

- (IBAction)showSettings:(id)sender {
	if (_library)
		[BRSSyncWindows showSettingsWithLibrary:_library sync:_sync];
}

- (IBAction)syncNow:(id)sender {
	[_sync syncNow];
}

- (IBAction)showRecoveryKey:(id)sender {
	if (_library)
		[BRSSyncWindows showRecoveryKeyWithLibrary:_library];
}

- (IBAction)showPairing:(id)sender {
	if (_library)
		[BRSSyncWindows showPairingWithLibrary:_library sync:_sync];
}

- (IBAction)toggleMarkdown:(id)sender {
	BRSEditorStyle.formatted = !BRSEditorStyle.formatted;
}

- (BOOL)validateMenuItem:(NSMenuItem *)item {
	SEL a = item.action;
	if (a == @selector(toggleMarkdown:)) {
		item.title = BRSEditorStyle.formatted ? NSLocalizedStringFromTable(@"Show Markdown", @"Menu", nil)
											  : NSLocalizedStringFromTable(@"Hide Markdown", @"Menu", nil);
		return YES;
	}
	if (a == @selector(showSettings:) || a == @selector(showRecoveryKey:) || a == @selector(showPairing:))
		return _library != nil;
	if (a == @selector(syncNow:))
		return _sync && _sync.status != BRSSyncStatusOff && _sync.status != BRSSyncStatusRunning;
	return YES;
}

@end
