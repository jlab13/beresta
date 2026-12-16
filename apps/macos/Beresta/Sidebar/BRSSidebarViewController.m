#import "Sidebar/BRSSidebarViewController.h"

// placeholder: Sidebar/ is written by its own agent

@implementation BRSSidebarViewController {
	BRSLibrary *_library;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	if ((self = [super initWithNibName:nil bundle:nil])) {
		_library		= library;
		_selectedSource = [BRSSource all];
	}
	return self;
}

- (void)loadView {
	self.view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 220, 400)];
}

- (void)selectSource:(BRSSource *)source {
	_selectedSource = [source copy];
}

@end
