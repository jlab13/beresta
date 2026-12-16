#import "NoteList/BRSNoteListViewController.h"

// placeholder: NoteList/ is written by its own agent

@implementation BRSNoteListViewController {
	BRSLibrary *_library;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	if ((self = [super initWithNibName:nil bundle:nil])) {
		_library = library;
		_source	 = [BRSSource all];
	}
	return self;
}

- (void)loadView {
	self.view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 300, 400)];
}

- (void)selectNoteID:(NSString *)noteID {
	_selectedNoteID = [noteID copy];
	[self.delegate noteList:self didSelectNote:noteID];
}

- (NSString *)createNote {
	NSString *noteID = [_library createNoteInFolder:_source.folderForNewNote text:nil error:NULL];
	if (noteID)
		[self selectNoteID:noteID];
	return noteID;
}

@end
