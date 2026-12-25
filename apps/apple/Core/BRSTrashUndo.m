#import "Core/BRSTrashUndo.h"

#define T(s) NSLocalizedStringFromTable(s, @"Core", nil)

typedef NSMutableArray<NSArray<NSString *> *> BRSSteps;


@implementation BRSTrashUndo {
	BRSLibrary *_library;
	BRSSteps *_undo, *_redo; // the notes of each deletion, the latest last
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	if (!(self = [super init]))
		return nil;
	_library = library;
	_undo	 = [NSMutableArray array];
	_redo	 = [NSMutableArray array];
	[super disableUndoRegistration];
	return self;
}

- (void)enableUndoRegistration {
	// UIKit pairs its own disable and enable calls: ours stays
}


/* ==== deleting ==== */

- (NSArray<NSString *> *)notes:(NSArray<NSString *> *)noteIDs trashed:(BOOL)trashed {
	NSMutableArray *out = [NSMutableArray array];
	for (NSString *noteID in noteIDs) {
		BRSNote *note = [_library noteWithID:noteID];
		if (note && note.trashed == trashed)
			[out addObject:noteID];
	}
	return out;
}

// moves the notes in or out of the trash; the ones moved, the first error kept
- (NSArray<NSString *> *)move:(NSArray<NSString *> *)noteIDs toTrash:(BOOL)trash error:(NSError **)error {
	NSMutableArray *done = [NSMutableArray array];
	NSError *first		 = nil;
	for (NSString *noteID in [self notes:noteIDs trashed:!trash]) {
		NSError *e = nil;
		if (trash ? [_library trashNote:noteID error:&e] : [_library restoreNote:noteID error:&e])
			[done addObject:noteID];
		else
			first = first ?: e ?: BRSErrorMake(BRS_ERR_STATE);
	}
	if (first && error)
		*error = first;
	return done;
}

- (BOOL)trashNotes:(NSArray<NSString *> *)noteIDs error:(NSError **)error {
	NSError *first				 = nil;
	NSArray<NSString *> *trashed = [self move:noteIDs toTrash:YES error:&first];
	if (trashed.count) {
		[_undo addObject:trashed];
		[_redo removeAllObjects];
		[self changed];
		[self.delegate trashUndoDidTrash:self];
	}
	if (first && error)
		*error = first;
	return first == nil;
}

- (void)changed {
	// what UIKit listens to for the state of its undo buttons
	[NSNotificationCenter.defaultCenter postNotificationName:NSUndoManagerCheckpointNotification object:self];
}


/* ==== NSUndoManager ==== */

// the notes of the latest step that still has something to do; the stale ones above it are dropped
- (nullable NSArray<NSString *> *)topOf:(BRSSteps *)steps trashed:(BOOL)trashed {
	while (steps.count) {
		NSArray *notes = [self notes:steps.lastObject trashed:trashed];
		if (notes.count)
			return notes;
		[steps removeLastObject];
	}
	return nil;
}

- (BOOL)canUndo {
	return [self topOf:_undo trashed:YES] != nil;
}

- (BOOL)canRedo {
	return [self topOf:_redo trashed:NO] != nil;
}

- (void)step:(BOOL)redo {
	BRSSteps *from = redo ? _redo : _undo, *to = redo ? _undo : _redo;
	NSArray<NSString *> *notes = [self topOf:from trashed:!redo];
	if (!notes)
		return;
	[from removeLastObject];
	NSError *error			   = nil;
	NSArray<NSString *> *moved = [self move:notes toTrash:redo error:&error];
	if (moved.count)
		[to addObject:moved];
	[self changed];
	if (moved.count && redo)
		[self.delegate trashUndoDidTrash:self];
	else if (moved.count)
		[self.delegate trashUndo:self didRestoreNotes:moved];
	if (error)
		[self.delegate trashUndo:self didFailWithError:error];
}

- (void)undo {
	[self step:NO];
}

- (void)undoNestedGroup {
	[self step:NO];
}

- (void)redo {
	[self step:YES];
}

- (void)removeAllActions {
	[_undo removeAllObjects];
	[_redo removeAllObjects];
	[self changed];
}


/* ==== the names in the menus and in the shake's alert ==== */

static NSString *nameOf(NSArray *_Nullable notes) { return !notes ? @"" : notes.count == 1 ? T(@"Delete Note") : T(@"Delete Notes"); }

- (NSString *)undoActionName {
	return nameOf([self topOf:_undo trashed:YES]);
}

- (NSString *)redoActionName {
	return nameOf([self topOf:_redo trashed:NO]);
}

- (NSString *)undoMenuTitleForUndoActionName:(NSString *)name {
	return name.length ? [NSString stringWithFormat:T(@"Undo %@"), name] : T(@"Undo");
}

- (NSString *)redoMenuTitleForUndoActionName:(NSString *)name {
	return name.length ? [NSString stringWithFormat:T(@"Redo %@"), name] : T(@"Redo");
}

- (NSString *)undoMenuItemTitle {
	return [self undoMenuTitleForUndoActionName:self.undoActionName];
}

- (NSString *)redoMenuItemTitle {
	return [self redoMenuTitleForUndoActionName:self.redoActionName];
}

@end
