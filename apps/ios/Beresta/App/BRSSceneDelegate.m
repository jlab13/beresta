#import "App/BRSSceneDelegate.h"

#import "App/BRSActions.h"
#import "App/BRSAppDelegate.h"
#import "App/BRSWindows.h"
#import "NoteList/BRSNoteListViewController.h"
#import "Sidebar/BRSSidebarViewController.h"
#import "Sync/BRSOnboardingViewController.h"
#import "Window/BRSNoteWindowController.h"
#import "Window/BRSSplitViewController.h"

#define T(s) NSLocalizedStringFromTable(s, @"App", nil)

NSString *const BRSShortcutNewNote	= @"net.jlab13.beresta.new-note";
NSString *const BRSShortcutSearch	= @"net.jlab13.beresta.search";
NSString *const BRSShortcutOpenNote = @"net.jlab13.beresta.open-note";


@interface BRSSceneDelegate () <BRSNoteWindowDelegate>
@end

@implementation BRSSceneDelegate {
	BRSLibrary *_library;
	BRSSplitViewController *_split;			// a main window
	BRSNoteWindowController *_noteWindow;	// a note window
	NSDictionary<NSString *, id> *_pending; // what to do once the window is on screen
	UISceneSession *_session;
}

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options {
	if (![scene isKindOfClass:UIWindowScene.class])
		return;
	UIWindowScene *windowScene = (UIWindowScene *)scene;
	self.window				   = [[UIWindow alloc] initWithWindowScene:windowScene];
	BRSAppDelegate *app		   = BRSAppDelegate.shared;
	_library				   = app.library;
	_session				   = session;
	if (!_library && app.needsOnboarding) {
		// the first run: the welcome pages in place of the notes, in every window, until one of them
		// gives the key
		BRSOnboardingViewController *welcome = [[BRSOnboardingViewController alloc] initWithCompletion:^(NSData *key) {
		  [BRSAppDelegate.shared finishOnboardingWithKey:key];
		}];
		self.window.rootViewController		 = welcome;
		[NSNotificationCenter.defaultCenter addObserver:self
											   selector:@selector(libraryDidOpen:)
												   name:BRSLibraryDidOpenNotification
												 object:app];
		[self.window makeKeyAndVisible];
		return;
	}
	if (!_library) {
		self.window.rootViewController =
				app.libraryError ? [self failureWithError:app.libraryError] : [[UIViewController alloc] init]; // unit tests: no library
		[self.window makeKeyAndVisible];
		return;
	}

	// a note window: asked for (Open in New Window, a row dragged out of the list) or restored;
	// one whose note is gone (purged meanwhile, a window of another library) comes back as a main
	// window, not as nothing: it may be the only window the system brings back
	NSUserActivity *activity = options.userActivities.anyObject ?: session.stateRestorationActivity;
	NSString *noteID = [BRSWindows noteIDOfActivity:activity library:_library] ?: [BRSWindows noteOfSession:session library:_library];
	if (noteID && [_library noteWithID:noteID]) {
		_noteWindow					   = [[BRSNoteWindowController alloc] initWithLibrary:_library noteID:noteID];
		_noteWindow.windowDelegate	   = self;
		self.window.rootViewController = _noteWindow;
		windowScene.title			   = _noteWindow.windowTitle;
		[BRSWindows session:session showsNote:noteID library:_library];
		[self.window makeKeyAndVisible];
		return;
	}

	[self showMainWindow];
	NSDictionary *state = [BRSWindows stateOfMainWindowActivity:activity library:_library];
	if (state[BRSWindowActionKey])
		_pending = state;
	else if (state)
		[self restoreState:state];
	if (options.shortcutItem)
		_pending = [self stateForShortcut:options.shortcutItem];
	[self.window makeKeyAndVisible];
}

- (void)showMainWindow {
	_split						   = [[BRSSplitViewController alloc] initWithLibrary:_library];
	_split.sidebar.syncController  = BRSAppDelegate.shared.syncController;
	self.window.rootViewController = _split;
	[BRSWindows session:_session showsNote:nil library:_library];
}

// the first run is over (here or in another window): the notes in place of the welcome pages
- (void)libraryDidOpen:(NSNotification *)note {
	[NSNotificationCenter.defaultCenter removeObserver:self name:BRSLibraryDidOpenNotification object:nil];
	BRSAppDelegate *app = BRSAppDelegate.shared;
	_library			= app.library;
	[UIView transitionWithView:self.window
					  duration:0.3
					   options:UIViewAnimationOptionTransitionCrossDissolve
					animations:^{
					  if (self->_library)
						  [self showMainWindow];
					  else
						  self.window.rootViewController = [self failureWithError:app.libraryError];
					}
					completion:nil];
}

// the note was purged: its window goes; in front, a main window takes its place first
- (void)noteWindowShouldClose:(BRSNoteWindowController *)window {
	UIWindowScene *scene = self.window.windowScene;
	if (!scene)
		return;
	if (scene.activationState == UISceneActivationStateForegroundActive)
		[BRSWindows activateMainWindowWithActivity:nil from:scene];
	[UIApplication.sharedApplication requestSceneSessionDestruction:scene.session options:nil errorHandler:nil];
}

- (void)noteWindowTitleDidChange:(BRSNoteWindowController *)window {
	self.window.windowScene.title = window.windowTitle;
}

// the library did not open: say so where the notes would be
- (UIViewController *)failureWithError:(nullable NSError *)error {
	UIViewController *vc					  = [[UIViewController alloc] init];
	UIContentUnavailableConfiguration *config = [UIContentUnavailableConfiguration emptyConfiguration];
	config.image							  = [UIImage systemImageNamed:@"exclamationmark.triangle"];
	config.text								  = T(@"Beresta cannot open the library.");
	config.secondaryText					  = error.localizedDescription;
	vc.contentUnavailableConfiguration		  = config;
	vc.view.backgroundColor					  = UIColor.systemBackgroundColor;
	return vc;
}


/* ==== restoration: each window as it was ==== */

- (NSUserActivity *)stateRestorationActivityForScene:(UIScene *)scene {
	if (_noteWindow)
		return [BRSWindows activityForNote:_noteWindow.noteID library:_library];
	if (!_split)
		return nil;
	BRSSource *source		   = _split.sidebar.selectedSource;
	NSMutableDictionary *state = [@{BRSWindowSourceKindKey : @(source.kind), BRSWindowSourceValueKey : source.value ?: @""} mutableCopy];
	if (_split.noteList.selectedNoteID)
		state[BRSWindowNoteKey] = _split.noteList.selectedNoteID;
	return [BRSWindows mainWindowActivityWithState:state library:_library];
}

- (void)restoreState:(NSDictionary *)state {
	NSNumber *kind	  = state[BRSWindowSourceKindKey];
	NSString *value	  = state[BRSWindowSourceValueKey];
	NSString *note	  = state[BRSWindowNoteKey];
	BRSSource *source = nil;
	switch ([kind isKindOfClass:NSNumber.class] ? kind.integerValue : -1) {
	case BRSSourceAll:
		source = BRSSource.all;
		break;
	case BRSSourceFolder:
		source = [value isKindOfClass:NSString.class] ? [BRSSource folder:value] : nil;
		break;
	case BRSSourceTag:
		source = [value isKindOfClass:NSString.class] && value.length ? [BRSSource tag:value] : nil;
		break;
	case BRSSourceTrash:
		source = BRSSource.trash;
		break;
	}
	// a folder deleted or a tag gone since: the window shows what the sidebar chose
	if (source && [_split.sidebar titleOfSource:source])
		[_split showSource:source note:[note isKindOfClass:NSString.class] ? note : nil open:NO];
}


/* ==== quick actions ==== */

- (NSDictionary *)stateForShortcut:(UIApplicationShortcutItem *)item {
	NSMutableDictionary *state = [NSMutableDictionary dictionaryWithObject:item.type forKey:BRSWindowActionKey];
	NSDictionary *info		   = item.userInfo;
	NSString *noteID		   = info[@"noteID"];
	if ([item.type isEqualToString:BRSShortcutOpenNote] && [noteID isKindOfClass:NSString.class] &&
			[info[@"library"] isEqual:_library.path])
		state[BRSWindowNoteKey] = noteID;
	return state;
}

- (void)windowScene:(UIWindowScene *)scene
		performActionForShortcutItem:(UIApplicationShortcutItem *)item
				   completionHandler:(void (^)(BOOL))done {
	if (!_library) {
		done(NO);
		return;
	}
	NSDictionary *state = [self stateForShortcut:item];
	if (_split)
		[self perform:state];
	else
		// a note window: the main window does it
		[BRSWindows activateMainWindowWithActivity:[BRSWindows mainWindowActivityWithState:state library:_library] from:scene];
	done(YES);
}

- (void)scene:(UIScene *)scene continueUserActivity:(NSUserActivity *)activity {
	NSDictionary *state = _split ? [BRSWindows stateOfMainWindowActivity:activity library:_library] : nil;
	if (state[BRSWindowActionKey])
		[self perform:state];
}

- (void)sceneDidBecomeActive:(UIScene *)scene {
	if (_pending) {
		NSDictionary *state = _pending;
		_pending			= nil;
		[self perform:state];
	}
}

- (void)perform:(NSDictionary *)state {
	NSString *action = state[BRSWindowActionKey];
	if ([action isEqualToString:BRSShortcutNewNote])
		[_split newNoteAnywhere];
	else if ([action isEqualToString:BRSShortcutSearch])
		[(id<BRSActions>)_split focusSearch:nil];
	else if ([action isEqualToString:BRSShortcutOpenNote] && state[BRSWindowNoteKey])
		[_split revealNote:state[BRSWindowNoteKey]];
}

@end
