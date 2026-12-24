#import "App/BRSMainMenu.h"

#import "App/BRSActions.h"
#import "App/BRSWindows.h"
#import "Editor/BRSEditorViewController.h"

#define T(s) NSLocalizedStringFromTable(s, @"Menu", nil)

UIMenuIdentifier const BRSMenuNote = @"net.jlab13.beresta.menu.note";
UIMenuIdentifier const BRSMenuSort = @"net.jlab13.beresta.menu.sort";

static const UIKeyModifierFlags cmd = UIKeyModifierCommand, shift = UIKeyModifierShift, alt = UIKeyModifierAlternate;


static UIKeyCommand *key(NSString *title, NSString *input, UIKeyModifierFlags mods, SEL action) {
	return [UIKeyCommand commandWithTitle:title image:nil action:action input:input modifierFlags:mods propertyList:nil];
}

static UICommand *command(NSString *title, SEL action) {
	return [UICommand commandWithTitle:title image:nil action:action propertyList:nil];
}

static UIMenu *group(UIMenuIdentifier _Nullable identifier, NSArray<UIMenuElement *> *children) {
	return [UIMenu menuWithTitle:@"" image:nil identifier:identifier options:UIMenuOptionsDisplayInline children:children];
}

static UIMenu *_Nullable childMenu(NSArray<UIMenuElement *> *children, UIMenuIdentifier identifier) {
	for (UIMenuElement *e in children)
		if ([e isKindOfClass:UIMenu.class] && [((UIMenu *)e).identifier isEqualToString:identifier])
			return (UIMenu *)e;
	return nil;
}


UIMainMenuSystemConfiguration *BRSMainMenuConfiguration(void) {
	UIMainMenuSystemConfiguration *c = [[UIMainMenuSystemConfiguration alloc] init];
	c.newScenePreference			 = UIMenuSystemElementGroupPreferenceRemoved;
	c.documentPreference			 = UIMenuSystemElementGroupPreferenceRemoved;
	c.printingPreference			 = UIMenuSystemElementGroupPreferenceRemoved;
	c.toolbarPreference				 = UIMenuSystemElementGroupPreferenceRemoved;
	c.inspectorPreference			 = UIMenuSystemElementGroupPreferenceRemoved;
	return c;
}


void BRSBuildMainMenu(id<UIMenuBuilder> builder) {
	/* file: New Note, New Folder, the windows — Close (the system's) — attach, import, export */
	NSMutableArray *make = [NSMutableArray arrayWithArray:@[
		key(T(@"New Note"), @"n", cmd, @selector(newNote:)),
		key(T(@"New Folder"), @"n", cmd | shift, @selector(newFolder:)),
	]];
	if (BRSWindows.canOpenWindows) {
		[make addObject:key(T(@"New Window"), @"n", cmd | alt, @selector(newWindow:))];
		[make addObject:key(T(@"Open Note in New Window"), @"o", cmd | alt, @selector(openNoteInNewWindow:))];
	}
	NSArray *files = @[
		key(T(@"Attach File…"), @"a", cmd | shift, @selector(attachFile:)),
		command(T(@"Import Markdown…"), @selector(importMarkdown:)),
		command(T(@"Export as Markdown…"), @selector(exportMarkdown:)),
	];
	NSArray *sync = @[
		key(T(@"Sync Now"), @"r", cmd, @selector(syncNow:)),
		command(T(@"Show Recovery Key…"), @selector(showRecoveryKey:)),
		command(T(@"Add Another Device…"), @selector(showPairing:)),
	];
	[builder replaceChildrenOfMenuForIdentifier:UIMenuFile
							  fromChildrenBlock:^NSArray<UIMenuElement *> *(NSArray<UIMenuElement *> *system) {
								NSMutableArray *out = [NSMutableArray arrayWithObject:group(UIMenuNewItem, make)];
								UIMenu *close		= childMenu(system, UIMenuClose);
								if (close)
									[out addObject:close];
								[out addObject:group(nil, files)];
								[out addObject:group(nil, sync)];
								return out;
							  }];

	/* the app's menu: Settings… (⌘,), as on the Mac */
	UIMenu *settings = group(UIMenuPreferences, @[ key(T(@"Settings…"), @",", cmd, @selector(showSettings:)) ]);
	if ([builder menuForIdentifier:UIMenuPreferences])
		[builder replaceMenuForIdentifier:UIMenuPreferences withMenu:settings];
	else if ([builder menuForIdentifier:UIMenuAbout])
		[builder insertSiblingMenu:settings afterMenuForIdentifier:UIMenuAbout];
	else
		[builder insertChildMenu:settings atStartOfMenuForIdentifier:UIMenuApplication];

	/* edit: Search Notes atop the system's Find (⌘F, ⌥⌘F Find and Replace, ⌘G, ⇧⌘G, ⌘E): a
	   text view takes ⌥⌘F for its Find and Replace before any menu, so Search Notes is ⇧⌘F here */
	UIMenu *search = group(nil, @[ key(T(@"Search Notes"), @"f", cmd | shift, @selector(focusSearch:)) ]);
	if ([builder menuForIdentifier:UIMenuFind])
		[builder insertChildMenu:search atStartOfMenuForIdentifier:UIMenuFind];
	else
		[builder insertChildMenu:[UIMenu menuWithTitle:T(@"Find")
												 image:nil
											identifier:UIMenuFind
											   options:0
											  children:@[
												  search,
												  key(T(@"Find…"), @"f", cmd, @selector(find:)),
												  key(T(@"Find and Replace…"), @"f", cmd | alt, @selector(findAndReplace:)),
												  key(T(@"Find Next"), @"g", cmd, @selector(findNext:)),
												  key(T(@"Find Previous"), @"g", cmd | shift, @selector(findPrevious:)),
											  ]]
				atEndOfMenuForIdentifier:UIMenuEdit];

	/* format: the editor's, instead of the system's fonts, alignment and writing direction */
	UIMenu *format = [UIMenu menuWithTitle:T(@"Format")
									 image:nil
								identifier:UIMenuFormat
								   options:0
								  children:BRSEditorViewController.formatMenu.children];
	if ([builder menuForIdentifier:UIMenuFormat])
		[builder replaceMenuForIdentifier:UIMenuFormat withMenu:format];
	else
		[builder insertSiblingMenu:format afterMenuForIdentifier:UIMenuEdit];

	/* note: no key for Delete (⌘⌫ deletes to the line's start in a text field, §7.1) */
	UIMenu *note = [UIMenu menuWithTitle:T(@"Note")
								   image:nil
							  identifier:BRSMenuNote
								 options:0
								children:@[
									key(T(@"Pin Note"), @"p", cmd | alt, @selector(togglePinned:)),
									command(T(@"Delete Note"), @selector(trashNote:)),
									command(T(@"Recover Note"), @selector(restoreNote:)),
									command(T(@"Delete Permanently"), @selector(purgeNote:)),
								]];
	[builder insertSiblingMenu:note afterMenuForIdentifier:UIMenuFormat];

	/* view: the formatted view, sort, the columns, then the system's sidebar */
	[builder insertChildMenu:group(nil, @[ key(T(@"Hide Markdown"), @"/", cmd, @selector(toggleMarkdown:)) ])
			atStartOfMenuForIdentifier:UIMenuView];
	[builder insertChildMenu:group(nil,
									 @[
										 key(T(@"Go to Folders"), @"1", cmd, @selector(focusFolders:)),
										 key(T(@"Go to Notes List"), @"2", cmd, @selector(focusNoteList:)),
										 key(T(@"Go to Note"), @"3", cmd, @selector(focusNote:)),
									 ])
			atStartOfMenuForIdentifier:UIMenuView];
	// its own key: "Title" is Format's too, translated otherwise
	NSString *byTitle = NSLocalizedStringWithDefaultValue(@"Sort by Title", @"Menu", NSBundle.mainBundle, @"Title", nil);
	UIMenu *sort	  = [UIMenu menuWithTitle:T(@"Sort Notes By")
										image:nil
								   identifier:BRSMenuSort
									  options:0
									 children:@[
										 command(T(@"Date Edited"), @selector(sortByUpdated:)),
										 command(T(@"Date Created"), @selector(sortByCreated:)),
										 command(byTitle, @selector(sortByTitle:)),
									 ]];
	[builder insertChildMenu:group(nil, @[ sort ]) atStartOfMenuForIdentifier:UIMenuView];
}


void BRSInstallMainMenu(void) {
	// the Format menu's keys are the menu bar's now: an editor declaring them too would double them
	BRSEditorViewController.keyCommandsInMenuBar = YES;
	[UIMainMenuSystem.sharedSystem setBuildConfiguration:BRSMainMenuConfiguration()
											buildHandler:^(id<UIMenuBuilder> builder) {
											  BRSBuildMainMenu(builder);
											}];
}
