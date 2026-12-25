#ifndef BRS_EDITOR_BRSEDITORVIEWCONTROLLER_H
#define BRS_EDITOR_BRSEDITORVIEWCONTROLLER_H

/* =========================================================
 * the editor of one note: a UITextView (TextKit 1) kept in step with brs_editor_t
 *
 * The one rule of docs/api.md §8: the view changes its text itself and then tells the core
 * (brs_editor_replace); everything it did not type (sync, undo, commands, checkboxes,
 * attachments, another window of the note) comes through the remote-edit callback, already made
 * in the core, and is applied to the view without being sent back. Styles and attachment links
 * are asked for after each batch of changes.
 *
 * Its bar items are its own (navigationItem, toolbarItems, the keyboard's bar): Format ("Aa"),
 * Checklist, Table, Attach File, undo and redo, Done, the note's menu. Its Markdown commands are
 * the actions of App/BRSActions.h, validated by -canPerformAction:withSender:, with the keys of
 * docs/ui.md §6.2 for a hardware keyboard.
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Core/BRSLibrary.h"
#import "Core/BRSTrashUndo.h"
#import "Editor/BRSEditorAttachments.h"

NS_ASSUME_NONNULL_BEGIN

@class BRSEditorViewController;

@protocol BRSEditorViewControllerDelegate <NSObject>
@optional
// the note shown was purged (here or on another device): the editor is empty now
- (void)editorViewControllerNoteDidGoAway:(BRSEditorViewController *)editor;
@end

@interface BRSEditorViewController : UIViewController

- (instancetype)initWithLibrary:(BRSLibrary *)library;

// the note shown; nil: none (an empty view). Setting it closes the previous editor
@property(nonatomic, copy, nullable) NSString *noteID;
// shown in the middle while no note is (several notes selected); nil: "No Note Selected"
@property(nonatomic, copy, nullable) NSString *emptyText;
// the text view takes the focus (the keyboard comes up); a new note (empty, or "\n#tag ") gets
// the caret at its start
- (void)focusText;
// the focus from the list (Return, Tab, ⌘3 with a keyboard): the caret where it was in this
// note, at its end the first time
- (void)enterText;

@property(weak, nullable) id<BRSEditorViewControllerDelegate> delegate;
// what deletes the note and brings it back (the window's)
@property(nonatomic) BRSTrashUndo *trashUndo;
// the text view (tests); its accessibility identifier is "editor"
@property(readonly) UITextView *textView;

// the attachments stage (BRSEditorAttachments.h): set once the view is loaded; nil: the links of
// attachments show as text and Attach File is off
@property(nonatomic, nullable) id<BRSEditorAttachmentPresenter> attachmentPresenter;

// the Format menu with the keys of docs/ui.md §6.2, for the menu bar of iPadOS (UIMenuBuilder):
// its commands go to the focused editor. Once the app puts it there, it sets
// keyCommandsInMenuBar, and editors stop declaring the same keys themselves
+ (UIMenu *)formatMenu;
@property(class, nonatomic) BOOL keyCommandsInMenuBar;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORVIEWCONTROLLER_H
