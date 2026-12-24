#import "App/BRSMainMenu.h"
#import "App/BRSActions.h"

#define T(s) NSLocalizedStringFromTable(s, @"Menu", nil)


static NSString *arrow(unichar key) { return [NSString stringWithFormat:@"%C", key]; }

static NSMenuItem *item(NSMenu *menu, NSString *title, SEL action, NSString *key, NSEventModifierFlags mods) {
	NSMenuItem *it				 = [menu addItemWithTitle:title action:action keyEquivalent:key];
	it.keyEquivalentModifierMask = mods;
	return it;
}

static NSMenu *submenu(NSMenu *bar, NSString *title) {
	NSMenuItem *it = [bar addItemWithTitle:title action:NULL keyEquivalent:@""];
	NSMenu *menu   = [[NSMenu alloc] initWithTitle:title];
	it.submenu	   = menu;
	return menu;
}

static const NSEventModifierFlags cmd = NSEventModifierFlagCommand, shift = NSEventModifierFlagShift, opt = NSEventModifierFlagOption,
								  ctrl = NSEventModifierFlagControl;


NSMenu *BRSMakeMainMenu(void) {
	NSMenu *bar	   = [[NSMenu alloc] initWithTitle:@"Main"];
	NSString *name = @"Beresta";

	/* the app menu */
	NSMenu *m = submenu(bar, name);
	item(m, [NSString stringWithFormat:T(@"About %@"), name], @selector(orderFrontStandardAboutPanel:), @"", 0);
	[m addItem:NSMenuItem.separatorItem];
	item(m, T(@"Settings…"), @selector(showSettings:), @",", cmd);
	[m addItem:NSMenuItem.separatorItem];
	NSMenu *services							  = [[NSMenu alloc] initWithTitle:T(@"Services")];
	item(m, T(@"Services"), NULL, @"", 0).submenu = services;
	NSApp.servicesMenu							  = services;
	[m addItem:NSMenuItem.separatorItem];
	item(m, [NSString stringWithFormat:T(@"Hide %@"), name], @selector(hide:), @"h", cmd);
	item(m, T(@"Hide Others"), @selector(hideOtherApplications:), @"h", cmd | opt);
	item(m, T(@"Show All"), @selector(unhideAllApplications:), @"", 0);
	[m addItem:NSMenuItem.separatorItem];
	item(m, [NSString stringWithFormat:T(@"Quit %@"), name], @selector(terminate:), @"q", cmd);

	/* file */
	m = submenu(bar, T(@"File"));
	item(m, T(@"New Note"), @selector(newNote:), @"n", cmd);
	item(m, T(@"New Folder"), @selector(newFolder:), @"n", cmd | shift);
	item(m, T(@"Open Note in New Window"), @selector(openNoteInNewWindow:), @"o", cmd | opt);
	item(m, T(@"Close"), @selector(performClose:), @"w", cmd);
	[m addItem:NSMenuItem.separatorItem];
	item(m, T(@"Attach File…"), @selector(attachFile:), @"a", cmd | shift);
	item(m, T(@"Import from Notes…"), @selector(importAppleNotes:), @"", 0);
	item(m, T(@"Import Markdown…"), @selector(importMarkdown:), @"", 0);
	item(m, T(@"Export as Markdown…"), @selector(exportMarkdown:), @"", 0);
	[m addItem:NSMenuItem.separatorItem];
	item(m, T(@"Sync Now"), @selector(syncNow:), @"r", cmd);
	item(m, T(@"Show Recovery Key…"), @selector(showRecoveryKey:), @"", 0);
	item(m, T(@"Add Another Device…"), @selector(showPairing:), @"", 0);

	/* edit */
	m = submenu(bar, T(@"Edit"));
	item(m, T(@"Undo"), @selector(undo:), @"z", cmd);
	item(m, T(@"Redo"), @selector(redo:), @"z", cmd | shift);
	[m addItem:NSMenuItem.separatorItem];
	item(m, T(@"Cut"), @selector(cut:), @"x", cmd);
	item(m, T(@"Copy"), @selector(copy:), @"c", cmd);
	item(m, T(@"Paste"), @selector(paste:), @"v", cmd);
	item(m, T(@"Paste and Match Style"), @selector(pasteAsPlainText:), @"v", cmd | shift | opt);
	item(m, T(@"Delete"), @selector(delete:), @"", 0);
	item(m, T(@"Select All"), @selector(selectAll:), @"a", cmd);
	[m addItem:NSMenuItem.separatorItem];
	NSMenu *find							  = [[NSMenu alloc] initWithTitle:T(@"Find")];
	item(m, T(@"Find"), NULL, @"", 0).submenu = find;
	item(find, T(@"Search Notes"), @selector(focusSearch:), @"f", cmd | opt);
	NSMenuItem *it;
	it				 = item(find, T(@"Find…"), @selector(performTextFinderAction:), @"f", cmd);
	it.tag			 = NSTextFinderActionShowFindInterface;
	it				 = item(find, T(@"Find and Replace…"), @selector(performTextFinderAction:), @"f", cmd | opt | ctrl);
	it.tag			 = NSTextFinderActionShowReplaceInterface;
	it				 = item(find, T(@"Find Next"), @selector(performTextFinderAction:), @"g", cmd);
	it.tag			 = NSTextFinderActionNextMatch;
	it				 = item(find, T(@"Find Previous"), @selector(performTextFinderAction:), @"g", cmd | shift);
	it.tag			 = NSTextFinderActionPreviousMatch;
	it				 = item(find, T(@"Use Selection for Find"), @selector(performTextFinderAction:), @"e", cmd);
	it.tag			 = NSTextFinderActionSetSearchString;
	NSMenu *spelling = [[NSMenu alloc] initWithTitle:T(@"Spelling and Grammar")];
	item(m, T(@"Spelling and Grammar"), NULL, @"", 0).submenu = spelling;
	item(spelling, T(@"Show Spelling and Grammar"), @selector(showGuessPanel:), @":", cmd);
	item(spelling, T(@"Check Document Now"), @selector(checkSpelling:), @";", cmd);
	item(spelling, T(@"Check Spelling While Typing"), @selector(toggleContinuousSpellChecking:), @"", 0);

	/* format: the keys of Notes */
	m = submenu(bar, T(@"Format"));
	item(m, T(@"Title"), @selector(formatTitle:), @"t", cmd | shift);
	item(m, T(@"Heading"), @selector(formatHeading:), @"h", cmd | shift);
	item(m, T(@"Subheading"), @selector(formatSubheading:), @"j", cmd | shift);
	item(m, T(@"Body"), @selector(formatBody:), @"b", cmd | shift);
	item(m, T(@"Monostyle"), @selector(formatMonostyle:), @"m", cmd | shift);
	[m addItem:NSMenuItem.separatorItem];
	// Notes' two lists: bulleted is "* " (shown •), dashed "- " (shown –)
	item(m, T(@"Bulleted List"), @selector(formatBulletList:), @"7", cmd | shift);
	item(m, T(@"Dashed List"), @selector(formatDashedList:), @"8", cmd | shift);
	item(m, T(@"Numbered List"), @selector(formatNumberedList:), @"9", cmd | shift);
	item(m, T(@"Checklist"), @selector(formatChecklist:), @"l", cmd | shift);
	item(m, T(@"Mark as Checked"), @selector(toggleTaskAtCaret:), @"u", cmd | shift);
	item(m, T(@"Quote"), @selector(formatQuote:), @"'", cmd);
	[m addItem:NSMenuItem.separatorItem];
	item(m, T(@"Bold"), @selector(formatBold:), @"b", cmd);
	item(m, T(@"Italic"), @selector(formatItalic:), @"i", cmd);
	item(m, T(@"Strikethrough"), @selector(formatStrikethrough:), @"x", cmd | shift);
	[m addItem:NSMenuItem.separatorItem];
	item(m, T(@"Add Link"), @selector(addLink:), @"k", cmd);
	item(m, T(@"Insert Divider"), @selector(insertDivider:), @"l", cmd);
	NSMenu *table							   = [[NSMenu alloc] initWithTitle:T(@"Table")];
	item(m, T(@"Table"), NULL, @"", 0).submenu = table;
	item(table, T(@"Insert Table"), @selector(insertNoteTable:), @"t", cmd | opt);
	[table addItem:NSMenuItem.separatorItem];
	item(table, T(@"Add Row Above"), @selector(tableAddRowAbove:), arrow(NSUpArrowFunctionKey), cmd | opt);
	item(table, T(@"Add Row Below"), @selector(tableAddRowBelow:), arrow(NSDownArrowFunctionKey), cmd | opt);
	item(table, T(@"Add Column Before"), @selector(tableAddColumnLeft:), arrow(NSLeftArrowFunctionKey), cmd | opt);
	item(table, T(@"Add Column After"), @selector(tableAddColumnRight:), arrow(NSRightArrowFunctionKey), cmd | opt);
	[table addItem:NSMenuItem.separatorItem];
	item(table, T(@"Delete Row"), @selector(tableDeleteRow:), @"", 0);
	item(table, T(@"Delete Column"), @selector(tableDeleteColumn:), @"", 0);
	[table addItem:NSMenuItem.separatorItem];
	item(table, T(@"Align Columns"), @selector(tableAlign:), @"", 0);
	[m addItem:NSMenuItem.separatorItem];
	item(m, T(@"Increase Indent"), @selector(indentLines:), @"]", cmd);
	item(m, T(@"Decrease Indent"), @selector(outdentLines:), @"[", cmd);
	item(m, T(@"Move Item Up"), @selector(moveItemUp:), arrow(NSUpArrowFunctionKey), cmd | ctrl);
	item(m, T(@"Move Item Down"), @selector(moveItemDown:), arrow(NSDownArrowFunctionKey), cmd | ctrl);
	[m addItem:NSMenuItem.separatorItem];
	NSMenu *font							  = [[NSMenu alloc] initWithTitle:T(@"Font")];
	item(m, T(@"Font"), NULL, @"", 0).submenu = font;
	item(font, T(@"Bigger"), @selector(makeTextBigger:), @"+", cmd);
	item(font, T(@"Smaller"), @selector(makeTextSmaller:), @"-", cmd);
	item(font, T(@"Default Size"), @selector(makeTextStandardSize:), @"0", cmd);

	/* note */
	m = submenu(bar, T(@"Note"));
	item(m, T(@"Pin Note"), @selector(togglePinned:), @"p", cmd | opt);
	// no ⌘⌫: in a text field (search, rename, find) it deletes to the line start; the list
	// takes ⌫ and ⌘⌫ itself
	item(m, T(@"Delete Note"), @selector(trashNote:), @"", 0);
	item(m, T(@"Recover Note"), @selector(restoreNote:), @"", 0);
	item(m, T(@"Delete Permanently"), @selector(purgeNote:), @"", 0);

	/* view */
	m												   = submenu(bar, T(@"View"));
	NSMenu *sort									   = [[NSMenu alloc] initWithTitle:T(@"Sort Notes By")];
	item(m, T(@"Sort Notes By"), NULL, @"", 0).submenu = sort;
	item(sort, T(@"Date Edited"), @selector(sortByUpdated:), @"", 0);
	item(sort, T(@"Date Created"), @selector(sortByCreated:), @"", 0);
	// its own key: "Title" is the Format menu's too, translated otherwise
	item(sort, NSLocalizedStringWithDefaultValue(@"Sort by Title", @"Menu", NSBundle.mainBundle, @"Title", nil), @selector(sortByTitle:),
			@"", 0);
	[m addItem:NSMenuItem.separatorItem];
	item(m, T(@"Go to Folders"), @selector(focusFolders:), @"1", cmd);
	item(m, T(@"Go to Notes List"), @selector(focusNoteList:), @"2", cmd);
	item(m, T(@"Go to Note"), @selector(focusNote:), @"3", cmd);
	[m addItem:NSMenuItem.separatorItem];
	item(m, T(@"Show Sidebar"), @selector(toggleSidebar:), @"s", cmd | ctrl);
	item(m, T(@"Show Toolbar"), @selector(toggleToolbarShown:), @"", 0); // ⌥⌘T is Insert Table, as in Notes
	item(m, T(@"Enter Full Screen"), @selector(toggleFullScreen:), @"f", cmd | ctrl);
	[m addItem:NSMenuItem.separatorItem];
	item(m, T(@"Hide Markdown"), @selector(toggleMarkdown:), @"/", cmd); // "Show Markdown" in the formatted view

	/* window */
	m = submenu(bar, T(@"Window"));
	item(m, T(@"Minimize"), @selector(performMiniaturize:), @"m", cmd);
	item(m, T(@"Zoom"), @selector(performZoom:), @"", 0);
	[m addItem:NSMenuItem.separatorItem];
	item(m, T(@"Bring All to Front"), @selector(arrangeInFront:), @"", 0);
	NSApp.windowsMenu = m;

	/* help */
	m			   = submenu(bar, T(@"Help"));
	NSApp.helpMenu = m;

	return bar;
}
