#ifndef BRS_CORE_BRSTRASHUNDO_H
#define BRS_CORE_BRSTRASHUNDO_H

/* =========================================================
 * undo of deleting notes (docs/ui.md §4.8): one per window, shared by its sidebar, list and
 * editor, which delete through it
 *
 * NSUndoManager's face over a stack of deletions, a step for each: UIKit's shake and gestures
 * find it as any undo manager. Nothing else registers here (typing has the core's undo). A step
 * none of whose notes is in the trash any more (recovered or purged by hand or on another device)
 * is forgotten.
 * ========================================================= */

#import <Foundation/Foundation.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@class BRSTrashUndo;

@protocol BRSTrashUndoDelegate <NSObject>
// notes went to the trash (deleted, or by Redo): the window takes the focus out of the text, so
// that the next ⌘Z brings them back
- (void)trashUndoDidTrash:(BRSTrashUndo *)undo;
// Undo brought the notes back: the window shows them
- (void)trashUndo:(BRSTrashUndo *)undo didRestoreNotes:(NSArray<NSString *> *)noteIDs;
// Undo or Redo could not change a note
- (void)trashUndo:(BRSTrashUndo *)undo didFailWithError:(NSError *)error;
@end

@interface BRSTrashUndo : NSUndoManager
- (instancetype)initWithLibrary:(BRSLibrary *)library NS_DESIGNATED_INITIALIZER;
- (instancetype)init NS_UNAVAILABLE;
@property(weak, nullable) id<BRSTrashUndoDelegate> delegate;
// one step to undo; notes in the trash already are skipped. NO: the first error, the other notes
// are deleted all the same
- (BOOL)trashNotes:(NSArray<NSString *> *)noteIDs error:(NSError **)error;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_CORE_BRSTRASHUNDO_H
