// the system's ways in: the menu bar (UIMainMenuSystem), a note in a window of its own, the
// activities that open and restore windows, the window's answers to a quick action

#import <XCTest/XCTest.h>
#import <objc/runtime.h>

#import "App/BRSActions.h"
#import "App/BRSAppDelegate.h"
#import "App/BRSMainMenu.h"
#import "App/BRSWindows.h"
#import "Core/BRSLibrary.h"
#import "Editor/BRSEditorViewController.h"
#import "NoteList/BRSNoteListViewController.h"
#import "Sidebar/BRSSidebarViewController.h"
#import "Window/BRSNoteWindowController.h"
#import "Window/BRSSplitViewController.h"


/* ==== a menu builder over a tree like the system's ==== */

// the parts of UIMenuBuilder that BRSBuildMainMenu uses, over a tree of menus kept by identifier
@interface BRSTestMenuBuilder : NSObject
@property(nonatomic) UIMenu *root;
@end

@implementation BRSTestMenuBuilder

static UIMenu *replaced(UIMenu *menu, UIMenuIdentifier identifier, UIMenu * (^change)(UIMenu *found)) {
	if ([menu.identifier isEqualToString:identifier])
		return change(menu);
	NSMutableArray *children = [NSMutableArray array];
	for (UIMenuElement *e in menu.children) {
		if ([e isKindOfClass:UIMenu.class]) {
			UIMenu *m = replaced((UIMenu *)e, identifier, change);
			if (m)
				[children addObject:m];
		} else
			[children addObject:e];
	}
	return [menu menuByReplacingChildren:children];
}

static UIMenu *_Nullable found(UIMenu *menu, UIMenuIdentifier identifier) {
	if ([menu.identifier isEqualToString:identifier])
		return menu;
	for (UIMenuElement *e in menu.children)
		if ([e isKindOfClass:UIMenu.class]) {
			UIMenu *m = found((UIMenu *)e, identifier);
			if (m)
				return m;
		}
	return nil;
}

- (UIMenuSystem *)system {
	return UIMenuSystem.mainSystem;
}

- (UIMenu *)menuForIdentifier:(UIMenuIdentifier)identifier {
	return found(_root, identifier);
}

- (void)replaceMenuForIdentifier:(UIMenuIdentifier)identifier withMenu:(UIMenu *)menu {
	_root = replaced(_root, identifier, ^UIMenu *(UIMenu *old) {
	  return menu;
	});
}

- (void)replaceChildrenOfMenuForIdentifier:(UIMenuIdentifier)identifier
						 fromChildrenBlock:(NSArray<UIMenuElement *> * (^)(NSArray<UIMenuElement *> *))block {
	_root = replaced(_root, identifier, ^UIMenu *(UIMenu *old) {
	  return [old menuByReplacingChildren:block(old.children)];
	});
}

- (void)insertSiblingMenu:(UIMenu *)sibling afterMenuForIdentifier:(UIMenuIdentifier)identifier {
	UIMenu *parent			 = [self parentOf:identifier in:_root];
	NSMutableArray *children = [parent.children mutableCopy];
	NSUInteger i			 = [children indexOfObjectPassingTest:^BOOL(UIMenuElement *e, NSUInteger idx, BOOL *stop) {
	  return [e isKindOfClass:UIMenu.class] && [((UIMenu *)e).identifier isEqualToString:identifier];
	}];
	[children insertObject:sibling atIndex:i + 1];
	_root = replaced(_root, parent.identifier, ^UIMenu *(UIMenu *old) {
	  return [old menuByReplacingChildren:children];
	});
}

- (void)insertChildMenu:(UIMenu *)child atStartOfMenuForIdentifier:(UIMenuIdentifier)identifier {
	_root = replaced(_root, identifier, ^UIMenu *(UIMenu *old) {
	  return [old menuByReplacingChildren:[@[ child ] arrayByAddingObjectsFromArray:old.children]];
	});
}

- (void)insertChildMenu:(UIMenu *)child atEndOfMenuForIdentifier:(UIMenuIdentifier)identifier {
	_root = replaced(_root, identifier, ^UIMenu *(UIMenu *old) {
	  return [old menuByReplacingChildren:[old.children arrayByAddingObject:child]];
	});
}

- (nullable UIMenu *)parentOf:(UIMenuIdentifier)identifier in:(UIMenu *)menu {
	for (UIMenuElement *e in menu.children)
		if ([e isKindOfClass:UIMenu.class]) {
			if ([((UIMenu *)e).identifier isEqualToString:identifier])
				return menu;
			UIMenu *m = [self parentOf:identifier in:(UIMenu *)e];
			if (m)
				return m;
		}
	return nil;
}

@end


static UIKeyCommand *systemKey(NSString *title, NSString *input, UIKeyModifierFlags mods, SEL action) {
	return [UIKeyCommand commandWithTitle:title image:nil action:action input:input modifierFlags:mods propertyList:nil];
}

static UIMenu *menu(NSString *title, UIMenuIdentifier identifier, UIMenuOptions options, NSArray *children) {
	return [UIMenu menuWithTitle:title image:nil identifier:identifier options:options children:children];
}

// iPadOS 26's menu bar with the configuration of BRSMainMenuConfiguration (what it keeps)
static UIMenu *systemMenuBar(void) {
	const UIKeyModifierFlags cmd = UIKeyModifierCommand, shift = UIKeyModifierShift, alt = UIKeyModifierAlternate,
							 ctrl = UIKeyModifierControl;
	const UIMenuOptions inl		  = UIMenuOptionsDisplayInline;
	return menu(@"", UIMenuRoot, 0,
			@[
				menu(@"Beresta", UIMenuApplication, 0,
						@[ menu(@"", UIMenuPreferences, inl,
								@[ systemKey(@"Settings…", @",", cmd, NSSelectorFromString(@"orderFrontPreferencesPanel:")) ]) ]),
				menu(@"File", UIMenuFile, 0,
						@[
							menu(@"", UIMenuNewItem, inl, @[]),
							menu(@"", UIMenuClose, inl, @[ systemKey(@"Close", @"w", cmd, NSSelectorFromString(@"performClose:")) ]),
						]),
				menu(@"Edit", UIMenuEdit, 0,
						@[
							menu(@"", UIMenuUndoRedo, inl,
									@[
										systemKey(@"Undo", @"z", cmd, NSSelectorFromString(@"undo:")),
										systemKey(@"Redo", @"z", cmd | shift, NSSelectorFromString(@"redo:"))
									]),
							menu(@"", UIMenuStandardEdit, inl,
									@[
										systemKey(@"Cut", @"x", cmd, @selector(cut:)),
										systemKey(@"Copy", @"c", cmd, @selector(copy:)),
										systemKey(@"Paste", @"v", cmd, @selector(paste:)),
										systemKey(@"Paste and Match Style", @"v", cmd | alt | shift, @selector(pasteAndMatchStyle:)),
										systemKey(@"Select All", @"a", cmd, @selector(selectAll:)),
									]),
							menu(@"Find", UIMenuFind, 0,
									@[
										menu(@"", UIMenuFindPanel, inl,
												@[
													systemKey(@"Find…", @"f", cmd, @selector(find:)),
													systemKey(@"Find and Replace…", @"f", cmd | alt, @selector(findAndReplace:)),
													systemKey(@"Find Next", @"g", cmd, @selector(findNext:)),
													systemKey(@"Find Previous", @"g", cmd | shift, @selector(findPrevious:)),
												]),
										systemKey(@"Use Selection for Find", @"e", cmd, @selector(useSelectionForFind:)),
									]),
						]),
				menu(@"Format", UIMenuFormat, 0, @[ menu(@"Font", UIMenuFont, 0,
														 @[
															 systemKey(@"Bold", @"b", cmd, @selector(toggleBoldface:)),
															 systemKey(@"Italic", @"i", cmd, @selector(toggleItalics:)),
															 systemKey(@"Underline", @"u", cmd, @selector(toggleUnderline:)),
														 ]) ]),
				menu(@"View", UIMenuView, 0, @[ menu(@"", UIMenuSidebar, inl, @[ systemKey(@"Show Sidebar", @"s", cmd | ctrl,
																					  NSSelectorFromString(@"toggleSidebar:")) ]) ]),
				menu(@"Window", UIMenuWindow, 0, @[]),
				menu(@"Help", UIMenuHelp, 0, @[ systemKey(@"Help", @"?", cmd, NSSelectorFromString(@"showHelp:")) ]),
			]);
}

static void commandsOf(UIMenu *menu, NSMutableArray<UICommand *> *out) {
	for (UIMenuElement *e in menu.children) {
		if ([e isKindOfClass:UIMenu.class])
			commandsOf((UIMenu *)e, out);
		else if ([e isKindOfClass:UICommand.class])
			[out addObject:(UICommand *)e];
	}
}

static BOOL isAction(SEL action) { return protocol_getMethodDescription(@protocol(BRSActions), action, NO, YES).name != NULL; }


@interface BRSRecordingNoteWindowDelegate : NSObject <BRSNoteWindowDelegate>
@property NSUInteger closes, titles;
@end

@implementation BRSRecordingNoteWindowDelegate
- (void)noteWindowShouldClose:(BRSNoteWindowController *)window {
	self.closes++;
}
- (void)noteWindowTitleDidChange:(BRSNoteWindowController *)window {
	self.titles++;
}
@end


@interface BRSSystemTests : XCTestCase
@end

@implementation BRSSystemTests {
	NSString *_dir;
	BRSLibrary *_library;
	NSUserDefaults *_defaults;
	NSString *_suite;
	NSMutableArray<UIWindow *> *_windows;
}

- (void)setUp {
	_dir			   = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	NSMutableData *key = [NSMutableData dataWithLength:BRS_KEY_LEN];
	brs_key_generate(key.mutableBytes);
	NSError *error = nil;
	_library	   = [BRSLibrary openAtPath:[_dir stringByAppendingPathComponent:@"library.db"] key:key deviceName:@"test" error:&error];
	XCTAssertNotNil(_library, @"%@", error);
	_suite	  = [@"BRSSystemTests." stringByAppendingString:NSUUID.UUID.UUIDString];
	_defaults = [[NSUserDefaults alloc] initWithSuiteName:_suite];
	_windows  = [NSMutableArray array];
}

- (void)tearDown {
	for (UIWindow *w in _windows)
		w.hidden = YES;
	[_library close];
	[_defaults removePersistentDomainForName:_suite];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}

- (UIWindow *)windowWith:(UIViewController *)root {
	// a window of the host app's scene (a window without a scene is deprecated)
	UIWindowScene *scene	  = (UIWindowScene *)UIApplication.sharedApplication.connectedScenes.anyObject;
	UIWindow *window		  = [[UIWindow alloc] initWithWindowScene:scene];
	window.rootViewController = root;
	[window makeKeyAndVisible];
	[root.view layoutIfNeeded];
	[_windows addObject:window];
	return window;
}

- (void)spin {
	[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
}


/* ==== the menu bar ==== */

- (UIMenu *)builtMenuBar {
	BRSTestMenuBuilder *builder = [[BRSTestMenuBuilder alloc] init];
	builder.root				= systemMenuBar();
	BRSBuildMainMenu((id<UIMenuBuilder>)builder);
	return builder.root;
}

// the Mac's menus over the system's: no key twice (ours or the system's kept), New Note on ⌘N
// where the system had New Window
- (void)testTheMenuBarHasEveryKeyOnce {
	UIMenu *bar				 = [self builtMenuBar];
	NSMutableArray *commands = [NSMutableArray array];
	commandsOf(bar, commands);
	NSMutableDictionary<NSString *, NSString *> *keys = [NSMutableDictionary dictionary];
	for (UICommand *c in commands) {
		if (![c isKindOfClass:UIKeyCommand.class])
			continue;
		UIKeyCommand *k = (UIKeyCommand *)c;
		NSString *chord = [NSString stringWithFormat:@"%@ %lx", k.input.lowercaseString, (unsigned long)k.modifierFlags];
		XCTAssertNil(keys[chord], @"%@ and %@ on one key", keys[chord], k.title);
		keys[chord] = k.title;
	}
	XCTAssertEqualObjects(keys[@"n 100000"], [NSBundle.mainBundle localizedStringForKey:@"New Note" value:nil table:@"Menu"]);
	XCTAssertNotNil(keys[@"w 100000"], @"the system's Close stays");
	XCTAssertNotNil(keys[@"1 100000"]);
	XCTAssertNotNil(keys[@"2 100000"]);
	XCTAssertNotNil(keys[@"3 100000"]);
	XCTAssertNotNil(keys[@"f 120000"], @"Search Notes");
	XCTAssertNotNil(keys[@"f 100000"], @"the system's Find");
	XCTAssertNotNil(keys[@"t 120000"], @"Format: Title");
	XCTAssertNil(keys[@"u 100000"], @"no underline in Markdown");
}

// every command of ours is an action some part handles
- (void)testEveryMenuCommandHasAPart {
	NSArray<Class> *parts = @[
		BRSAppDelegate.class, BRSSplitViewController.class, BRSSidebarViewController.class, BRSNoteListViewController.class,
		BRSEditorViewController.class, BRSNoteWindowController.class
	];
	NSMutableArray<UICommand *> *commands = [NSMutableArray array];
	commandsOf([self builtMenuBar], commands);
	NSUInteger ours = 0;
	for (UICommand *c in commands) {
		if (!isAction(c.action))
			continue;
		ours++;
		BOOL handled = NO;
		for (Class part in parts)
			handled |= [part instancesRespondToSelector:c.action];
		XCTAssertTrue(handled, @"%@ (%@): no part handles it", c.title, NSStringFromSelector(c.action));
	}
	XCTAssertGreaterThan(ours, 30u);
	// the menus of ours, and the editor's Format in place of the system's
	BRSTestMenuBuilder *builder = [[BRSTestMenuBuilder alloc] init];
	builder.root				= [self builtMenuBar];
	XCTAssertNotNil([builder menuForIdentifier:BRSMenuNote]);
	XCTAssertNotNil([builder menuForIdentifier:BRSMenuSort]);
	XCTAssertNil([builder menuForIdentifier:UIMenuFont]);
	XCTAssertEqual([builder menuForIdentifier:UIMenuFormat].children.count, BRSEditorViewController.formatMenu.children.count);
}

// the windows' items only where there can be windows (iPad)
- (void)testTheWindowItemsOnlyWithWindows {
	NSMutableArray<UICommand *> *commands = [NSMutableArray array];
	commandsOf([self builtMenuBar], commands);
	BOOL newWindow = NO, openInWindow = NO;
	for (UICommand *c in commands) {
		newWindow |= c.action == @selector(newWindow:);
		openInWindow |= c.action == @selector(openNoteInNewWindow:);
	}
	XCTAssertEqual(newWindow, BRSWindows.canOpenWindows);
	XCTAssertEqual(openInWindow, BRSWindows.canOpenWindows);
	XCTAssertEqual(BRSWindows.canOpenWindows, UIApplication.sharedApplication.supportsMultipleScenes);
}


/* ==== the window's actions ==== */

// ⌘F out of the text is the search; Open in New Window goes to the list with a note selected
- (void)testTheWindowTakesFindAndOpenInNewWindow {
	NSString *noteID			  = [_library createNoteInFolder:nil text:@"one" error:NULL];
	BRSSplitViewController *split = [[BRSSplitViewController alloc] initWithLibrary:_library defaults:_defaults];
	[self windowWith:split];
	XCTAssertEqual([split targetForAction:@selector(find:) withSender:nil], split);
	XCTAssertEqual([split targetForAction:@selector(focusNoteList:) withSender:nil], split);
	[split.noteList selectNoteID:nil open:NO];
	XCTAssertNil([split targetForAction:@selector(openNoteInNewWindow:) withSender:nil]);
	[split.noteList selectNoteID:noteID open:NO];
	id expected = BRSWindows.canOpenWindows ? split.noteList : nil;
	XCTAssertEqual([split targetForAction:@selector(openNoteInNewWindow:) withSender:nil], expected);
	// the editor's own find in the text, before the window's
	[split.editor loadViewIfNeeded];
	XCTAssertTrue(split.editor.textView.findInteractionEnabled);
}

// a quick action's note: its source chosen if the list does not show it, the note opened
- (void)testRevealNote {
	NSString *work	= [_library createFolderNamed:@"Робота" error:NULL];
	NSString *plan	= [_library createNoteInFolder:work text:@"# План" error:NULL];
	NSString *other = [_library createNoteInFolder:nil text:@"# Інше #дім" error:NULL];
	NSString *gone	= [_library createNoteInFolder:nil text:@"# Кошик" error:NULL];
	XCTAssertTrue([_library trashNote:gone error:NULL]);
	BRSSplitViewController *split = [[BRSSplitViewController alloc] initWithLibrary:_library defaults:_defaults];
	[self windowWith:split];

	// All Notes lists it: the source stays
	[split showSource:BRSSource.all note:nil open:NO];
	XCTAssertTrue([split revealNote:plan]);
	XCTAssertEqualObjects(split.noteList.source, BRSSource.all);
	XCTAssertEqualObjects(split.editor.noteID, plan);
	// a tag that does not list it: its folder
	[split showSource:[BRSSource tag:@"дім"] note:nil open:NO];
	XCTAssertTrue([split revealNote:plan]);
	XCTAssertEqualObjects(split.noteList.source, [BRSSource folder:work]);
	XCTAssertEqualObjects(split.sidebar.selectedSource, [BRSSource folder:work]);
	XCTAssertEqualObjects(split.noteList.selectedNoteID, plan);
	// in the trash: Recently Deleted
	XCTAssertTrue([split revealNote:gone]);
	XCTAssertEqualObjects(split.noteList.source, BRSSource.trash);
	XCTAssertEqualObjects(split.editor.noteID, gone);
	XCTAssertTrue([split revealNote:other]);
	XCTAssertFalse([split revealNote:@"0123456789abcdef0123456789abcdef"]);
}

// the New Note quick action from Recently Deleted: in All Notes
- (void)testNewNoteAnywhere {
	NSString *gone = [_library createNoteInFolder:nil text:@"x" error:NULL];
	XCTAssertTrue([_library trashNote:gone error:NULL]);
	BRSSplitViewController *split = [[BRSSplitViewController alloc] initWithLibrary:_library defaults:_defaults];
	[self windowWith:split];
	[split showSource:BRSSource.trash note:nil open:NO];
	[split newNoteAnywhere];
	XCTAssertEqualObjects(split.noteList.source, BRSSource.all);
	NSString *made = split.noteList.selectedNoteID;
	XCTAssertNotNil(made);
	XCTAssertEqualObjects(split.editor.noteID, made);
	XCTAssertFalse([_library noteWithID:made].trashed);
}


/* ==== a note in a window of its own ==== */

- (void)testNoteWindowShowsTheNoteAndClosesWhenItIsPurged {
	NSString *noteID				  = [_library createNoteInFolder:nil text:@"# Ідеї\nтекст" error:NULL];
	BRSNoteWindowController *window	  = [[BRSNoteWindowController alloc] initWithLibrary:_library noteID:noteID];
	BRSRecordingNoteWindowDelegate *d = [[BRSRecordingNoteWindowDelegate alloc] init];
	window.windowDelegate			  = d;
	[self windowWith:window];
	XCTAssertEqual(window.topViewController, window.editor);
	XCTAssertEqualObjects(window.editor.noteID, noteID);
	XCTAssertTrue([window.editor.textView.text hasPrefix:@"# Ідеї"]);
	XCTAssertEqualObjects(window.windowTitle, @"Ідеї");
	XCTAssertEqual([window targetForAction:@selector(focusNote:) withSender:nil], window);
	XCTAssertEqual([window canPerformAction:@selector(newNote:) withSender:nil], BRSWindows.canOpenWindows);

	// a title of its own changes the window's
	XCTAssertTrue([window.editor.textView becomeFirstResponder]);
	window.editor.textView.selectedRange = NSMakeRange(6, 0);
	[window.editor.textView insertText:@"!"];
	[self spin];
	XCTAssertEqualObjects(window.windowTitle, @"Ідеї!");
	XCTAssertGreaterThan(d.titles, 0u);

	// in the trash it stays (it can be recovered), purged it goes
	XCTAssertTrue([_library trashNote:noteID error:NULL]);
	[self spin];
	XCTAssertEqual(d.closes, 0u);
	XCTAssertTrue([_library purgeNote:noteID error:NULL]);
	[self spin];
	XCTAssertEqual(d.closes, 1u);
}

- (void)testNoteWindowOfAnUntitledNote {
	NSString *noteID				= [_library createNoteInFolder:nil text:@"" error:NULL];
	BRSNoteWindowController *window = [[BRSNoteWindowController alloc] initWithLibrary:_library noteID:noteID];
	[self windowWith:window];
	XCTAssertEqualObjects(window.windowTitle, [NSBundle.mainBundle localizedStringForKey:@"New Note" value:nil table:@"Window"]);
}


/* ==== activities ==== */

- (void)testNoteActivityIsOfItsLibrary {
	NSString *noteID	   = [_library createNoteInFolder:nil text:@"x" error:NULL];
	NSUserActivity *window = [BRSWindows activityForNote:noteID library:_library];
	XCTAssertEqualObjects(window.activityType, BRSNoteWindowActivityType);
	XCTAssertFalse(window.eligibleForHandoff);
	XCTAssertFalse(window.eligibleForSearch);
	XCTAssertEqualObjects([BRSWindows noteIDOfActivity:window library:_library], noteID);
	XCTAssertNil([BRSWindows stateOfMainWindowActivity:window library:_library]);

	// a window of another library (a test's, the CLI's) is not this one's
	NSMutableDictionary *info = [window.userInfo mutableCopy];
	for (NSString *k in window.userInfo)
		if ([info[k] isEqual:_library.path])
			info[k] = @"/elsewhere/library.db";
	NSUserActivity *other = [[NSUserActivity alloc] initWithActivityType:BRSNoteWindowActivityType];
	other.userInfo		  = info;
	XCTAssertNil([BRSWindows noteIDOfActivity:other library:_library]);
	XCTAssertNil([BRSWindows noteIDOfActivity:nil library:_library]);
}

- (void)testMainWindowActivityKeepsItsState {
	NSDictionary *state	   = @{BRSWindowSourceKindKey : @(BRSSourceTag), BRSWindowSourceValueKey : @"дім", BRSWindowNoteKey : @"abc"};
	NSUserActivity *window = [BRSWindows mainWindowActivityWithState:state library:_library];
	XCTAssertEqualObjects(window.activityType, BRSMainWindowActivityType);
	XCTAssertEqualObjects([BRSWindows stateOfMainWindowActivity:window library:_library], state);
	XCTAssertNil([BRSWindows noteIDOfActivity:window library:_library]);
}

@end
