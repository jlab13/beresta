#import "Import/BRSAppleNotesImportController.h"

#import <stdatomic.h>

#import "Import/BRSAppleNotesImporter.h"

#define T(s) NSLocalizedStringFromTable(s, @"Import", nil)


/* ==== the reader ==== */

@implementation BRSAppleNotesReader {
	NSString *_launchPath;
	NSArray<NSString *> *_arguments;
	NSTask *_task;
	atomic_bool _cancelled;
}

- (instancetype)initWithLaunchPath:(NSString *)launchPath arguments:(NSArray<NSString *> *)arguments {
	if ((self = [super init])) {
		_launchPath = [launchPath copy];
		_arguments	= [arguments copy];
	}
	return self;
}

+ (instancetype)notesReader {
	NSString *script = [[NSBundle bundleForClass:self] pathForResource:@"notes-export" ofType:@"js"];
	return [[self alloc] initWithLaunchPath:@"/usr/bin/osascript" arguments:@[ @"-l", @"JavaScript", script ?: @"" ]];
}

- (void)cancel {
	atomic_store(&_cancelled, true);
	if (_task.running)
		[_task terminate];
}

- (BOOL)cancelled {
	return atomic_load(&_cancelled);
}

// what went wrong, for the user: Notes refused (Privacy & Security > Automation), or the script's own words
static NSError *readError(int status, NSString *stderrText) {
	NSString *message = T(@"Beresta could not read Notes.");
	NSString *detail  = stderrText.length ? stderrText : [NSString stringWithFormat:@"osascript: %d", status];
	if ([stderrText containsString:@"-1743"] || [stderrText containsString:@"Not authorized"]) {
		message = T(@"Beresta may not read Notes.");
		detail	= T(@"Allow it in System Settings > Privacy & Security > Automation: Beresta > Notes, then import again.");
	}
	return [NSError errorWithDomain:BRSErrorDomain
							   code:-1
						   userInfo:@{NSLocalizedDescriptionKey : message, NSLocalizedRecoverySuggestionErrorKey : detail}];
}

- (void)start {
	NSTask *task	= [[NSTask alloc] init];
	task.launchPath = _launchPath;
	task.arguments	= _arguments;
	NSPipe *outPipe = [NSPipe pipe], *errPipe = [NSPipe pipe];
	task.standardOutput = outPipe;
	task.standardError	= errPipe;
	_task				= task;
	// stderr as it comes: a full pipe would stop the script
	NSMutableData *errData							= [NSMutableData data];
	errPipe.fileHandleForReading.readabilityHandler = ^(NSFileHandle *h) {
	  NSData *d = h.availableData;
	  @synchronized(errData) {
		  if (errData.length < 65536)
			  [errData appendData:d];
	  }
	};
	NSError *launchError = nil;
	if (![task launchAndReturnError:&launchError]) {
		void (^done)(NSError *) = self.onDone;
		if (done)
			done(launchError);
		return;
	}
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
	  NSFileHandle *h	   = outPipe.fileHandleForReading;
	  NSMutableData *buf   = [NSMutableData data];
	  __block BOOL sawDone = NO;
	  for (;;) {
		  NSData *d = h.availableData;
		  if (!d.length)
			  break;
		  [buf appendData:d];
		  for (;;) {
			  const char *bytes = buf.bytes;
			  const void *nl	= memchr(bytes, '\n', buf.length);
			  if (!nl)
				  break;
			  const NSUInteger n = (NSUInteger)((const char *)nl - bytes);
			  NSData *line		 = [buf subdataWithRange:NSMakeRange(0, n)];
			  [buf replaceBytesInRange:NSMakeRange(0, n + 1) withBytes:NULL length:0];
			  id json = [NSJSONSerialization JSONObjectWithData:line options:0 error:NULL];
			  if (![json isKindOfClass:NSDictionary.class] || self.cancelled)
				  continue;
			  if (json[@"total"]) {
				  const NSUInteger total = [json[@"total"] unsignedIntegerValue];
				  dispatch_async(dispatch_get_main_queue(), ^{
					if (!self.cancelled && self.onTotal)
						self.onTotal(total);
				  });
			  } else if (json[@"note"]) {
				  // one at a time: the reading waits for the import (the bodies may be large)
				  dispatch_sync(dispatch_get_main_queue(), ^{
					if (!self.cancelled && self.onNote)
						self.onNote(json);
				  });
			  } else if (json[@"done"])
				  sawDone = YES;
		  }
	  }
	  [task waitUntilExit];
	  errPipe.fileHandleForReading.readabilityHandler = nil;
	  NSString *errText;
	  @synchronized(errData) {
		  errText = [[[NSString alloc] initWithData:errData encoding:NSUTF8StringEncoding]
				  stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
	  }
	  const int status = task.terminationStatus;
	  dispatch_async(dispatch_get_main_queue(), ^{
		if (self.cancelled || !self.onDone)
			return;
		self.onDone(sawDone && status == 0 ? nil : readError(status, errText));
	  });
	});
}

@end


/* ==== the sheet ==== */

@implementation BRSAppleNotesImportController {
	BRSLibrary *_library;
	NSWindow *_parent;
	NSPanel *_sheet;
	NSTextField *_label;
	NSProgressIndicator *_bar;
	BRSAppleNotesReader *_reader;
	BRSAppleNotesImporter *_importer;
	NSUInteger _total, _seen;
	NSError *_firstError;
}

static NSMutableSet *running; // the imports under way keep themselves

+ (void)importIntoLibrary:(BRSLibrary *)library window:(NSWindow *)window {
	BRSAppleNotesImportController *c = [[self alloc] init];
	c->_library						 = library;
	c->_parent						 = window;
	if (!running)
		running = [NSMutableSet set];
	[running addObject:c];
	[c start];
}

- (void)makeSheet {
	_sheet			   = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 380, 120)
													styleMask:NSWindowStyleMaskTitled
													  backing:NSBackingStoreBuffered
														defer:YES];
	NSTextField *title = [NSTextField labelWithString:T(@"Importing from Notes")];
	title.font		   = [NSFont boldSystemFontOfSize:NSFont.systemFontSize];
	_label			   = [NSTextField labelWithString:T(@"Waiting for Notes…")];
	_label.textColor   = NSColor.secondaryLabelColor;
	_bar			   = [[NSProgressIndicator alloc] init];
	_bar.indeterminate = YES;
	_bar.style		   = NSProgressIndicatorStyleBar;
	[_bar startAnimation:nil];
	NSButton *cancel	 = [NSButton buttonWithTitle:T(@"Stop") target:self action:@selector(stop:)];
	cancel.keyEquivalent = @"\e";
	NSStackView *stack	 = [NSStackView stackViewWithViews:@[ title, _label, _bar, cancel ]];
	stack.orientation	 = NSUserInterfaceLayoutOrientationVertical;
	stack.alignment		 = NSLayoutAttributeLeading;
	stack.spacing		 = 8;
	stack.edgeInsets	 = NSEdgeInsetsMake(20, 20, 20, 20);
	[stack setCustomSpacing:16 afterView:_bar];
	_sheet.contentView														   = stack;
	[_bar.widthAnchor constraintEqualToConstant:340].active					   = YES;
	[cancel.trailingAnchor constraintEqualToAnchor:_bar.trailingAnchor].active = YES;
}

- (void)start {
	_importer = [[BRSAppleNotesImporter alloc] initWithLibrary:_library];
	_reader	  = [BRSAppleNotesReader notesReader];
	[self makeSheet];
	[_parent beginSheet:_sheet completionHandler:nil];
	__weak BRSAppleNotesImportController *weak = self;
	_reader.onTotal							   = ^(NSUInteger total) {
	  BRSAppleNotesImportController *me = weak;
	  if (!me)
		  return;
	  me->_total			 = total;
	  me->_bar.indeterminate = NO;
	  me->_bar.maxValue		 = MAX(total, 1);
	  [me showProgress];
	};
	_reader.onNote = ^(NSDictionary *json) {
	  [weak importJSON:json];
	};
	_reader.onDone = ^(NSError *error) {
	  [weak finish:error];
	};
	[_reader start];
}

- (void)showProgress {
	_label.stringValue = [NSString stringWithFormat:T(@"%lu of %lu notes"), (unsigned long)_seen, (unsigned long)_total];
	_bar.doubleValue   = _seen;
}

- (void)importJSON:(NSDictionary *)json {
	BRSAppleNote *note = [BRSAppleNote noteWithJSON:json];
	if (!note)
		return;
	NSError *error = nil;
	@autoreleasepool {
		if (![_importer importNote:note error:&error] && error && !_firstError)
			_firstError = error;
	}
	_seen++;
	[self showProgress];
}

- (void)stop:(id)sender {
	[_reader cancel];
	[self finish:nil];
}

- (void)finish:(NSError *)error {
	if (!_sheet)
		return;
	[_parent endSheet:_sheet];
	_sheet		   = nil;
	NSAlert *alert = [[NSAlert alloc] init];
	if (error && !_importer.imported) {
		alert.messageText	  = error.localizedDescription;
		alert.informativeText = error.localizedRecoverySuggestion ?: @"";
		alert.alertStyle	  = NSAlertStyleWarning;
	} else {
		alert.messageText	  = [NSString stringWithFormat:T(@"Imported %lu notes from Notes."), (unsigned long)_importer.imported];
		NSMutableArray *lines = [NSMutableArray array];
		if (_importer.again)
			[lines addObject:[NSString stringWithFormat:T(@"%lu were imported before and were skipped."), (unsigned long)_importer.again]];
		if (_importer.locked)
			[lines addObject:[NSString stringWithFormat:T(@"%lu locked notes were skipped: Notes does not give their text. Unlock them in "
														  @"Notes to import them."),
									 (unsigned long)_importer.locked]];
		if (_importer.lostAttachments)
			[lines addObject:[NSString stringWithFormat:T(@"%lu attachments (PDFs, scans, drawings) stayed in Notes: Notes does not give "
														  @"their files."),
									 (unsigned long)_importer.lostAttachments]];
		if (_importer.failed)
			[lines addObject:[NSString stringWithFormat:T(@"%lu notes failed: %@"), (unsigned long)_importer.failed,
									 _firstError.localizedDescription ?: @""]];
		if (error)
			[lines addObject:[NSString stringWithFormat:@"%@ %@", error.localizedDescription, error.localizedRecoverySuggestion ?: @""]];
		alert.informativeText = [lines componentsJoinedByString:@"\n\n"];
	}
	[alert beginSheetModalForWindow:_parent
				  completionHandler:^(NSModalResponse r) {
					[running removeObject:self];
				  }];
}

@end
