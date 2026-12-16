#import "Sync/BRSSyncController.h"

// placeholder: Sync/ is written by its own agent

NSNotificationName const BRSSyncStatusDidChangeNotification = @"BRSSyncStatusDidChange";

@implementation BRSSyncController {
	BRSLibrary *_library;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	if ((self = [super init]))
		_library = library;
	return self;
}

- (void)start {
}

- (void)stop {
}

- (void)syncNow {
}

@end
