#import "Editor/BRSEditorViewController.h"

// placeholder: Editor/ is written by its own agent

@implementation BRSEditorViewController {
	BRSLibrary *_library;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	if ((self = [super initWithNibName:nil bundle:nil]))
		_library = library;
	return self;
}

- (void)loadView {
	self.view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 500, 400)];
}

- (void)focusText {
}

@end
