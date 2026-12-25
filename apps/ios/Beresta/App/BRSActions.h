#ifndef BRS_APP_BRSACTIONS_H
#define BRS_APP_BRSACTIONS_H

/* =========================================================
 * the actions of the menus (the iPad's menu bar, UIMenuBuilder), the key commands, the toolbars
 * and the context menus: sent along the responder chain, so whoever handles one (the text view,
 * the list, the sidebar, the window, the app delegate) implements it and answers
 * -canPerformAction:withSender: / -validateCommand: for it. Declared here once for every part of
 * the app; the selectors are those of the macOS app (apps/macos/Beresta/App/BRSActions.h).
 * ========================================================= */

#import <UIKit/UIKit.h>

@protocol BRSActions <NSObject>
@optional

/* UIKit's own, not declared in its headers */
- (IBAction)undo:(id)sender;
- (IBAction)redo:(id)sender;

/* app (BRSAppDelegate, Sync/) */
- (IBAction)showSettings:(id)sender;
- (IBAction)syncNow:(id)sender;
- (IBAction)toggleMarkdown:(id)sender; // the formatted view of every editor (docs/ui.md §5.1)
- (IBAction)showRecoveryKey:(id)sender;
- (IBAction)showPairing:(id)sender;
- (IBAction)newWindow:(id)sender; // another main window (iPad; ⌥⌘N, ⌘N being New Note)

/* file */
- (IBAction)newNote:(id)sender;				// the window (the list makes it)
- (IBAction)newFolder:(id)sender;			// the sidebar
- (IBAction)openNoteInNewWindow:(id)sender; // the list (the selected notes); iPad
- (IBAction)attachFile:(id)sender;			// the editor
- (IBAction)importMarkdown:(id)sender;		// the list
- (IBAction)exportMarkdown:(id)sender;		// the list or the editor

/* edit */
- (IBAction)focusSearch:(id)sender; // the window: the list's search field

/* format (the editor); the keys are those of Notes */
- (IBAction)formatTitle:(id)sender;		 // "# "
- (IBAction)formatHeading:(id)sender;	 // "## "
- (IBAction)formatSubheading:(id)sender; // "### "
- (IBAction)formatBody:(id)sender;		 // no heading, list or quote
- (IBAction)formatMonostyle:(id)sender;	 // `x` for a part of a line, a ``` block for lines
- (IBAction)formatBold:(id)sender;
- (IBAction)formatItalic:(id)sender;
- (IBAction)formatStrikethrough:(id)sender;
- (IBAction)addLink:(id)sender;
- (IBAction)insertDivider:(id)sender;
- (IBAction)insertNoteTable:(id)sender;
- (IBAction)tableAddRowAbove:(id)sender;	// ⌥⌘↑ in a table
- (IBAction)tableAddRowBelow:(id)sender;	// ⌥⌘↓
- (IBAction)tableAddColumnLeft:(id)sender;	// ⌥⌘←
- (IBAction)tableAddColumnRight:(id)sender; // ⌥⌘→
- (IBAction)tableDeleteRow:(id)sender;
- (IBAction)tableDeleteColumn:(id)sender;
- (IBAction)tableAlign:(id)sender;
- (IBAction)moveItemUp:(id)sender;
- (IBAction)moveItemDown:(id)sender;
- (IBAction)formatChecklist:(id)sender;
- (IBAction)formatBulletList:(id)sender;
- (IBAction)formatDashedList:(id)sender;
- (IBAction)formatNumberedList:(id)sender;
- (IBAction)formatQuote:(id)sender;
- (IBAction)indentLines:(id)sender;
- (IBAction)outdentLines:(id)sender;
- (IBAction)toggleTaskAtCaret:(id)sender;
// the editor's text size, for every note: ⌘+ and ⌘− are UIKit's increaseSize: and decreaseSize:
// (UIResponderStandardEditActions), handed on by the text view
- (IBAction)makeTextStandardSize:(id)sender; // ⌘0

/* note (the list, or the editor for its note) */
- (IBAction)togglePinned:(id)sender;
- (IBAction)trashNote:(id)sender;
- (IBAction)restoreNote:(id)sender;
- (IBAction)purgeNote:(id)sender;

/* view (the list) */
- (IBAction)sortByUpdated:(id)sender;
- (IBAction)sortByCreated:(id)sender;
- (IBAction)sortByTitle:(id)sender;

/* view (the window): the focus between its columns, with a hardware keyboard */
- (IBAction)focusFolders:(id)sender;  // ⌘1
- (IBAction)focusNoteList:(id)sender; // ⌘2
- (IBAction)focusNote:(id)sender;	  // ⌘3

@end

#endif // BRS_APP_BRSACTIONS_H
