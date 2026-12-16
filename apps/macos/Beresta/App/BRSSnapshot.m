#import "App/BRSSnapshot.h"

#import <QuartzCore/QuartzCore.h>

#import "Editor/BRSEditorTextView.h"

@implementation BRSSnapshot {
	NSString *_dir;
	NSUInteger _count;
	dispatch_source_t _signal;
	NSRect _crop; // of the next picture, in points from the top left; empty: all of it
}

+ (void)startIfRequested {
	static BRSSnapshot *shared;
	NSString *dir = [NSUserDefaults.standardUserDefaults stringForKey:@"BRSSnapshot"];
	if (!dir.length || shared)
		return;
	shared		 = [BRSSnapshot new];
	shared->_dir = dir.stringByStandardizingPath;
	[NSFileManager.defaultManager createDirectoryAtPath:shared->_dir withIntermediateDirectories:YES attributes:nil error:NULL];
	[shared start];
}

- (void)start {
	signal(SIGUSR1, SIG_IGN);
	_signal						 = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGUSR1, 0, dispatch_get_main_queue());
	__weak BRSSnapshot *weakSelf = self;
	// from a run loop timer, not this block: the main queue runs nothing else while a block of it
	// does, and the library's change events come through it
	dispatch_source_set_event_handler(_signal, ^{
	  [weakSelf performSelector:@selector(runAndTake) withObject:nil afterDelay:0];
	});
	dispatch_resume(_signal);
	[self performSelector:@selector(first) withObject:nil afterDelay:2];
}

- (void)first {
	[self runAndTake];
	if ([NSUserDefaults.standardUserDefaults boolForKey:@"BRSSnapshotQuit"])
		[NSApp terminate:nil];
}


/* ==== commands ==== */

static void spin(NSTimeInterval seconds) { [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]]; }

- (NSWindow *)window {
	return NSApp.keyWindow ?: NSApp.mainWindow ?: NSApp.orderedWindows.firstObject;
}

- (void)key:(NSString *)name {
	static NSDictionary<NSString *, NSArray *> *keys;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  keys = @{
		  @"return" : @[ @"\r", @36, @0 ],
		  @"tab" : @[ @"\t", @48, @0 ],
		  @"backtab" : @[ @"\x19", @48, @(NSEventModifierFlagShift) ],
		  @"escape" : @[ @"\x1b", @53, @0 ],
		  @"delete" : @[ @"\x7f", @51, @0 ],
		  @"up" : @[ [NSString stringWithFormat:@"%C", (unichar)NSUpArrowFunctionKey], @126, @(NSEventModifierFlagFunction) ],
		  @"down" : @[ [NSString stringWithFormat:@"%C", (unichar)NSDownArrowFunctionKey], @125, @(NSEventModifierFlagFunction) ],
		  @"left" : @[ [NSString stringWithFormat:@"%C", (unichar)NSLeftArrowFunctionKey], @123, @(NSEventModifierFlagFunction) ],
		  @"right" : @[ [NSString stringWithFormat:@"%C", (unichar)NSRightArrowFunctionKey], @124, @(NSEventModifierFlagFunction) ],
	  };
	});
	NSArray *k = keys[name];
	if (!k) {
		NSLog(@"snapshot: no key %@", name);
		return;
	}
	NSWindow *w				  = self.window;
	const NSEventType types[] = {NSEventTypeKeyDown, NSEventTypeKeyUp};
	for (size_t i = 0; i < 2; i++) {
		const NSEventType type = types[i];
		NSEvent *e			   = [NSEvent keyEventWithType:type
												  location:NSZeroPoint
											 modifierFlags:[k[2] unsignedIntegerValue]
												 timestamp:NSProcessInfo.processInfo.systemUptime
											  windowNumber:w.windowNumber
												   context:nil
												characters:k[0]
							   charactersIgnoringModifiers:k[0]
												 isARepeat:NO
												   keyCode:[k[1] unsignedShortValue]];
		[w sendEvent:e];
	}
}

- (void)clickAt:(NSPoint)topLeft {
	NSWindow *w						= self.window;
	const NSPoint p					= NSMakePoint(topLeft.x, w.frame.size.height - topLeft.y);
	NSEvent * (^event)(NSEventType) = ^(NSEventType type) {
	  return [NSEvent mouseEventWithType:type
								location:p
						   modifierFlags:0
							   timestamp:NSProcessInfo.processInfo.systemUptime
							windowNumber:w.windowNumber
								 context:nil
							 eventNumber:0
							  clickCount:1
								pressure:type == NSEventTypeLeftMouseDown ? 1 : 0];
	};
	// a control is clicked as such: an inactive app's window takes no first click
	NSView *frame = w.contentView.superview;
	NSView *hit	  = [frame hitTest:[frame convertPoint:p fromView:nil]];
	while (hit && ![hit isKindOfClass:NSControl.class] && hit != frame)
		hit = hit.superview;
	if ([hit isKindOfClass:NSButton.class] || [hit isKindOfClass:NSSegmentedControl.class] || [hit isKindOfClass:NSPopUpButton.class]) {
		[(NSControl *)hit performClick:nil];
		return;
	}
	// the up first in the queue: a view that tracks the mouse after the down finds it there
	[NSApp postEvent:event(NSEventTypeLeftMouseUp) atStart:NO];
	[w sendEvent:event(NSEventTypeLeftMouseDown)];
}

- (void)paste:(NSString *)type file:(NSString *)path {
	NSData *data = [NSData dataWithContentsOfFile:path.stringByStandardizingPath];
	id fr		 = self.window.firstResponder;
	if (!data || ![fr respondsToSelector:@selector(pasteFromPasteboard:plain:)]) {
		NSLog(@"snapshot: cannot paste %@ into %@", path, fr);
		return;
	}
	NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
	[pb declareTypes:@[ type ] owner:nil];
	[pb setData:data forType:type];
	[(BRSEditorTextView *)fr pasteFromPasteboard:pb plain:NO];
	[pb releaseGlobally];
}

// along the window's responder chain: an inactive app has no key window for sendAction:to:nil
- (void)perform:(SEL)action {
	NSWindow *w = self.window;
	id target	= nil;
	for (NSResponder *r = w.firstResponder; r && !target; r = r.nextResponder)
		target = [r respondsToSelector:action] ? r : [r supplementalTargetForAction:action sender:nil];
	for (id o in @[ (id)w.delegate ?: NSNull.null, w.windowController ?: NSNull.null, NSApp, (id)NSApp.delegate ?: NSNull.null ])
		if (!target && [o respondsToSelector:action])
			target = o;
	if (!target || ![NSApp sendAction:action to:target from:nil])
		NSLog(@"snapshot: no target for %@", NSStringFromSelector(action));
}

static void dumpLayers(CALayer *l, NSUInteger depth, NSMutableString *out) {
	[out appendFormat:@"%@  layer %@ %@%@\n", [@"" stringByPaddingToLength:depth * 2 withString:@" " startingAtIndex:0],
			NSStringFromClass(l.class), NSStringFromRect(l.frame), l.hidden ? @" hidden" : @""];
}

static void dumpTree(NSView *v, NSUInteger depth, NSMutableString *out) {
	[out appendFormat:@"%@%@ %@%@\n", [@"" stringByPaddingToLength:depth * 2 withString:@" " startingAtIndex:0], NSStringFromClass(v.class),
			NSStringFromRect(v.frame), v.hidden ? @" hidden" : @""];
	if (v.layer)
		dumpLayers(v.layer, depth, out);
	for (NSView *s in v.subviews)
		dumpTree(s, depth + 1, out);
}

- (void)run:(NSString *)line {
	NSRange sp	   = [line rangeOfString:@" "];
	NSString *verb = sp.location == NSNotFound ? line : [line substringToIndex:sp.location];
	NSString *rest = sp.location == NSNotFound ? @"" : [line substringFromIndex:NSMaxRange(sp)];
	NSArray *words = [rest componentsSeparatedByString:@" "];
	if ([verb isEqualToString:@"action"])
		[self perform:NSSelectorFromString(rest)];
	else if ([verb isEqualToString:@"type"])
		[self.window.firstResponder insertText:rest];
	else if ([verb isEqualToString:@"click"] && words.count == 2)
		[self clickAt:NSMakePoint([words[0] doubleValue], [words[1] doubleValue])];
	else if ([verb isEqualToString:@"key"])
		[self key:rest];
	else if ([verb isEqualToString:@"paste"] && words.count >= 2)
		[self paste:words[0] file:[[words subarrayWithRange:NSMakeRange(1, words.count - 1)] componentsJoinedByString:@" "]];
	else if ([verb isEqualToString:@"tree"]) {
		NSMutableString *out = [NSMutableString string];
		dumpTree(self.window.contentView.superview, 0, out);
		[out writeToFile:[_dir stringByAppendingPathComponent:@"tree.txt"] atomically:YES encoding:NSUTF8StringEncoding error:NULL];
	} else if ([verb isEqualToString:@"text"]) {
		// the first responder's text with its selection, to check what a picture shows
		NSResponder *r = self.window.firstResponder;
		NSString *out  = @"(no text view)\n";
		if ([r isKindOfClass:NSTextView.class]) {
			NSTextView *tv = (NSTextView *)r;
			out			   = [NSString stringWithFormat:@"%@\n%@", NSStringFromRange(tv.selectedRange), tv.string];
		}
		[out writeToFile:[_dir stringByAppendingPathComponent:@"text.txt"] atomically:YES encoding:NSUTF8StringEncoding error:NULL];
	} else if ([verb isEqualToString:@"crop"] && words.count == 4)
		_crop = NSMakeRect([words[0] doubleValue], [words[1] doubleValue], [words[2] doubleValue], [words[3] doubleValue]);
	else if ([verb isEqualToString:@"wait"])
		spin(rest.doubleValue);
	else if (line.length)
		NSLog(@"snapshot: unknown command %@", line);
}


/* ==== pictures ==== */

- (void)runAndTake {
	NSString *commands = [_dir stringByAppendingPathComponent:@"commands"];
	NSString *script   = [NSString stringWithContentsOfFile:commands encoding:NSUTF8StringEncoding error:NULL];
	[NSFileManager.defaultManager removeItemAtPath:commands error:NULL];
	for (NSString *line in [script componentsSeparatedByString:@"\n"]) {
		[self run:[line stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet]];
		spin(0.15);
	}
	spin(0.3);
	[self take];
}

/* glass (NSGlassEffectView, Liquid Glass) and vibrancy (NSVisualEffectView) render white out of
 * the window server: they are filled here, the views on them drawn over */

static NSMutableString *renderLog;

static BOOL isEffect(NSView *v) {
	return [v isKindOfClass:NSVisualEffectView.class] || [NSStringFromClass(v.class) containsString:@"GlassEffectView"];
}

static BOOL hasEffect(NSView *v) {
	if (isEffect(v))
		return YES;
	for (NSView *s in v.subviews)
		if (hasEffect(s))
			return YES;
	return NO;
}

static void renderView(NSView *v, CGContextRef ctx) {
	if (v.isHidden || v.alphaValue <= 0.01 || NSIsEmptyRect(v.frame))
		return;
	NSString *cls = NSStringFromClass(v.class);
	if ([cls containsString:@"PortalView"] || [cls containsString:@"NSCoreHostingView"] || [cls containsString:@"TitlebarDecorationView"])
		return; // the glass's own drawing and the scroll edge effect
	const NSRect r = [v convertRect:v.bounds toView:nil];
	if (isEffect(v)) {
		const BOOL glass	 = [cls containsString:@"Glass"];
		const CGFloat radius = glass ? MIN(r.size.height / 2, 14) : 0;
		[v.window.effectiveAppearance performAsCurrentDrawingAppearance:^{
		  NSColor *fill = NSColor.windowBackgroundColor;
		  if (glass)
			  fill = [fill blendedColorWithFraction:0.07 ofColor:NSColor.labelColor];
		  [fill setFill];
		  [[NSBezierPath bezierPathWithRoundedRect:r xRadius:radius yRadius:radius] fill];
		}];
		for (NSView *s in v.subviews)
			renderView(s, ctx);
		return;
	}
	if (!v.layer)
		return;
	// a view over glass: only its subviews, each on its own (its own layer holds a white fill)
	if (hasEffect(v)) {
		for (NSView *s in v.subviews)
			renderView(s, ctx);
		return;
	}
	if ([NSStringFromClass(v.layer.class) containsString:@"Backdrop"])
		return; // a blur of what is behind: it renders as white over everything
	// the view draws itself (AppKit knows which way up), the picture placed where it is
	NSBitmapImageRep *rep = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
	if (!rep)
		return;
	[v cacheDisplayInRect:v.bounds toBitmapImageRep:rep];
	[rep drawInRect:r fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1 respectFlipped:NO hints:nil];
	if (renderLog && r.size.width * r.size.height > 20000)
		[renderLog appendFormat:@"%@ %@ %@\n", cls, NSStringFromRect(r), NSStringFromClass(v.layer.class)];
}

// the window's views on its background
- (nullable NSBitmapImageRep *)pictureOf:(NSView *)v window:(NSWindow *)w {
	const CGFloat scale	  = w.backingScaleFactor ?: 2;
	const NSSize size	  = v.bounds.size;
	NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
																	pixelsWide:(NSInteger)(size.width * scale)
																	pixelsHigh:(NSInteger)(size.height * scale)
																 bitsPerSample:8
															   samplesPerPixel:4
																	  hasAlpha:YES
																	  isPlanar:NO
																colorSpaceName:NSDeviceRGBColorSpace
																   bytesPerRow:0
																  bitsPerPixel:0];
	if (!rep)
		return nil;
	rep.size			  = size;
	NSGraphicsContext *gc = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep]; // scaled: the rep has a size in points
	[NSGraphicsContext saveGraphicsState];
	NSGraphicsContext.currentContext = gc;
	[CATransaction begin];
	[CATransaction setDisableActions:YES];
	[w.effectiveAppearance performAsCurrentDrawingAppearance:^{
	  [NSColor.windowBackgroundColor setFill];
	  NSRectFill(NSMakeRect(0, 0, size.width, size.height));
	}];
	renderLog = [NSMutableString string];
	renderView(v, gc.CGContext);
	[renderLog writeToFile:[_dir stringByAppendingPathComponent:@"render.txt"] atomically:YES encoding:NSUTF8StringEncoding error:NULL];
	renderLog = nil;
	[CATransaction commit];
	[NSGraphicsContext restoreGraphicsState];
	return rep;
}

- (void)take {
	_count++;
	NSMutableArray<NSString *> *written = [NSMutableArray array];
	NSUInteger n						= 0;
	for (NSWindow *w in NSApp.orderedWindows) {
		if (!w.isVisible)
			continue;
		NSView *v			  = w.contentView.superview ?: w.contentView; // the frame: title bar and toolbar too
		NSBitmapImageRep *rep = [self pictureOf:v window:w];
		if (!rep)
			continue;
		if (!NSIsEmptyRect(_crop) && n == 0) {
			const CGFloat k = rep.pixelsWide / rep.size.width;
			CGImageRef part = CGImageCreateWithImageInRect(rep.CGImage,
					CGRectMake(_crop.origin.x * k, _crop.origin.y * k, _crop.size.width * k, _crop.size.height * k));
			if (part) {
				rep = [[NSBitmapImageRep alloc] initWithCGImage:part];
				CGImageRelease(part);
			}
		}
		NSString *title = [[w.title componentsSeparatedByCharactersInSet:NSCharacterSet.alphanumericCharacterSet.invertedSet]
				componentsJoinedByString:@"_"];
		NSString *name	= [NSString stringWithFormat:@"%03lu-%lu-%@.png", (unsigned long)_count, (unsigned long)n++, title];
		NSString *path	= [_dir stringByAppendingPathComponent:name];
		if ([[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:path atomically:YES])
			[written addObject:path];
	}
	_crop = NSZeroRect;
	// the files of this picture, last: a script waits for it to change
	[[[written componentsJoinedByString:@"\n"] stringByAppendingString:@"\n"] writeToFile:[_dir stringByAppendingPathComponent:@"last"]
																			   atomically:YES
																				 encoding:NSUTF8StringEncoding
																					error:NULL];
}

@end
