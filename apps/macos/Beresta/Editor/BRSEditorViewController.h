#ifndef BRS_EDITOR_BRSEDITORVIEWCONTROLLER_H
#define BRS_EDITOR_BRSEDITORVIEWCONTROLLER_H

/* =========================================================
 * the editor of one note: an NSTextView (TextKit 1) kept in step with brs_editor_t
 *
 * The one rule of docs/api.md §8: the view changes its text itself and then tells the core
 * (brs_editor_replace); everything it did not type (sync, undo, commands, checkboxes,
 * attachments, another window of the note) comes through the remote-edit callback, already made
 * in the core, and is applied to the view without being sent back. Styles and attachment links
 * are asked for after each batch of changes.
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Core/BRSLibrary.h"
#import "Core/BRSTrashUndo.h"

NS_ASSUME_NONNULL_BEGIN

@class BRSEditorViewController;

@protocol BRSEditorViewControllerDelegate <NSObject>
@optional
// the note shown was purged (here or on another device): the editor is empty now
- (void)editorViewControllerNoteDidGoAway:(BRSEditorViewController *)editor;
@end

@interface BRSEditorViewController : NSViewController
- (instancetype)initWithLibrary:(BRSLibrary *)library;
// the note shown; nil: none (an empty view). Setting it closes the previous editor
@property(copy, nullable) NSString *noteID;
// shown in the middle while no note is (several notes selected); nil: nothing
@property(copy, nullable) NSString *emptyText;
// make the text view the first responder; a new note (empty, or "\n#tag ") gets the caret at its start
- (void)focusText;
// the focus from the list (Return, Tab, ⌘3): the caret where it was in this note, at its end the
// first time
- (void)enterText;

@property(weak, nullable) id<BRSEditorViewControllerDelegate> delegate;
// what deletes the note and brings it back: the main window's, or (a note's own window) its own
@property(nonatomic) BRSTrashUndo *trashUndo;
// the text view (its window's first responder when the editor has the focus; tests)
@property(readonly) NSTextView *textView;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORVIEWCONTROLLER_H
