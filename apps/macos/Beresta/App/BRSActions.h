#ifndef BRS_APP_BRSACTIONS_H
#define BRS_APP_BRSACTIONS_H

/* =========================================================
 * the actions of the menus and the toolbar: sent to the first responder, so whoever handles one
 * (the text view, the list, the window, the app delegate) implements it and validates its item
 * (NSMenuItemValidation). Declared here once for every part of the app.
 * ========================================================= */

#import <AppKit/AppKit.h>

@protocol BRSActions <NSObject>
@optional

/* AppKit's own, not declared in its headers */
- (IBAction)undo:(id)sender;
- (IBAction)redo:(id)sender;
- (IBAction)makeTextBigger:(id)sender;
- (IBAction)makeTextSmaller:(id)sender;
- (IBAction)makeTextStandardSize:(id)sender;

/* app (BRSAppDelegate, Sync/) */
- (IBAction)showSettings:(id)sender;
- (IBAction)syncNow:(id)sender;
- (IBAction)showRecoveryKey:(id)sender;
- (IBAction)showPairing:(id)sender;

/* file */
- (IBAction)newNote:(id)sender;				// the main window
- (IBAction)newFolder:(id)sender;			// the sidebar
- (IBAction)openNoteInNewWindow:(id)sender; // the list (the selected note)
- (IBAction)attachFile:(id)sender;			// the editor
- (IBAction)importAppleNotes:(id)sender;	// the main window
- (IBAction)importMarkdown:(id)sender;		// the list
- (IBAction)exportMarkdown:(id)sender;		// the list or the editor

/* edit */
- (IBAction)focusSearch:(id)sender; // the main window: the search field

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
- (IBAction)insertNoteTable:(id)sender;		// not insertTable:, which NSTextView has (rich text tables)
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

/* note (the list, or the editor for its note) */
- (IBAction)togglePinned:(id)sender;
- (IBAction)trashNote:(id)sender;
- (IBAction)restoreNote:(id)sender;
- (IBAction)purgeNote:(id)sender;

/* view (the list) */
- (IBAction)sortByUpdated:(id)sender;
- (IBAction)sortByCreated:(id)sender;
- (IBAction)sortByTitle:(id)sender;

/* view (the app delegate): the formatted view of every editor (docs/ui.md §5.1) */
- (IBAction)toggleMarkdown:(id)sender; // ⌘/

/* view (the main window): the focus between its columns */
- (IBAction)focusFolders:(id)sender;  // ⌘1; Shift-Tab in the list
- (IBAction)focusNoteList:(id)sender; // ⌘2; ⌘Return or Shift-Tab in the note, Return or Tab in the sidebar
- (IBAction)focusNote:(id)sender;	  // ⌘3; Return or Tab in the list

@end

#endif // BRS_APP_BRSACTIONS_H
