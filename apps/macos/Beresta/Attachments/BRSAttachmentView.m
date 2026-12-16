#import "Attachments/BRSAttachmentView.h"

static const CGFloat kImageRadius = 6;
static const CGFloat kChipRadius  = 8;
static const CGFloat kIconSize	  = 32;

@interface BRSAttachmentView () <NSMenuItemValidation>
@end

@implementation BRSAttachmentView {
	NSProgressIndicator *_spinner;
}

- (instancetype)initWithFrame:(NSRect)frame {
	if ((self = [super initWithFrame:frame])) {
		_name			   = @"";
		_detail			   = @"";
		self.focusRingType = NSFocusRingTypeExterior;
	}
	return self;
}

- (BOOL)isFlipped {
	return YES;
}

- (BOOL)isOpaque {
	return NO;
}


/* ==== state ==== */

- (void)setState:(BRSAttachmentViewState)state {
	_state			  = state;
	self.needsDisplay = YES;
}

- (void)setName:(NSString *)name {
	_name			  = [name copy];
	self.toolTip	  = name.length ? name : nil;
	self.needsDisplay = YES;
}

- (void)setDetail:(NSString *)detail {
	_detail			  = [detail copy];
	self.needsDisplay = YES;
}

- (void)setPicture:(NSImage *)picture {
	_picture		  = picture;
	self.needsDisplay = YES;
}

- (void)setIcon:(NSImage *)icon {
	_icon			  = icon;
	self.needsDisplay = YES;
}

- (void)setSelected:(BOOL)selected {
	if (_selected == selected)
		return;
	_selected		  = selected;
	self.needsDisplay = YES;
}

- (void)setBusy:(BOOL)busy {
	_busy = busy;
	if (busy && !_spinner) {
		_spinner					  = [NSProgressIndicator new];
		_spinner.style				  = NSProgressIndicatorStyleSpinning;
		_spinner.controlSize		  = NSControlSizeSmall;
		_spinner.displayedWhenStopped = NO;
		[_spinner sizeToFit];
		[self addSubview:_spinner];
	}
	[self layoutSpinner];
	if (busy)
		[_spinner startAnimation:nil];
	else
		[_spinner stopAnimation:nil];
	// the window shows the spinner before the main thread blocks in the decryption
	[self displayIfNeeded];
}

- (void)layoutSpinner {
	if (!_spinner)
		return;
	NSSize s = _spinner.frame.size;
	if (self.image)
		[_spinner setFrameOrigin:NSMakePoint(round((NSWidth(self.bounds) - s.width) / 2), round((NSHeight(self.bounds) - s.height) / 2))];
	else
		[_spinner setFrameOrigin:NSMakePoint(NSWidth(self.bounds) - s.width - 10, round((NSHeight(self.bounds) - s.height) / 2))];
}

- (void)setFrameSize:(NSSize)size {
	[super setFrameSize:size];
	[self layoutSpinner];
}

- (void)viewDidChangeEffectiveAppearance {
	[super viewDidChangeEffectiveAppearance];
	self.needsDisplay = YES;
}


/* ==== drawing ==== */

- (NSBezierPath *)shape {
	CGFloat r = self.image ? kImageRadius : kChipRadius;
	return [NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:r yRadius:r];
}

// an SF Symbol in a colour of the current appearance
static NSImage *symbol(NSString *name, CGFloat size, NSColor *color) {
	NSImage *image					   = [NSImage imageWithSystemSymbolName:name accessibilityDescription:nil];
	NSImageSymbolConfiguration *config = [[NSImageSymbolConfiguration configurationWithPointSize:size weight:NSFontWeightRegular]
			configurationByApplyingConfiguration:[NSImageSymbolConfiguration configurationWithHierarchicalColor:color]];
	return [image imageWithSymbolConfiguration:config];
}

- (void)drawText:(NSString *)text inRect:(NSRect)rect font:(NSFont *)font color:(NSColor *)color center:(BOOL)center {
	NSMutableParagraphStyle *para = [NSMutableParagraphStyle new];
	para.lineBreakMode			  = NSLineBreakByTruncatingMiddle;
	para.alignment				  = center ? NSTextAlignmentCenter : NSTextAlignmentLeft;
	[text drawWithRect:rect
			   options:NSStringDrawingUsesLineFragmentOrigin | NSStringDrawingTruncatesLastVisibleLine
			attributes:@{NSFontAttributeName : font, NSForegroundColorAttributeName : color, NSParagraphStyleAttributeName : para}
			   context:nil];
}

- (void)drawPlaceholder {
	NSRect b = self.bounds;
	[NSColor.quaternarySystemFillColor setFill];
	[self.shape fill];
	NSString *name = self.state == BRSAttachmentViewReady ? @"photo" : @"icloud.and.arrow.down";
	NSImage *icon  = symbol(name, MIN(28, NSHeight(b) / 3), NSColor.tertiaryLabelColor);
	NSSize s	   = icon.size;
	BOOL caption   = NSHeight(b) >= 80 && NSWidth(b) >= 80;
	CGFloat y	   = round((NSHeight(b) - s.height - (caption ? 36 : 0)) / 2);
	if (!self.busy)
		[icon drawInRect:NSMakeRect(round((NSWidth(b) - s.width) / 2), y, s.width, s.height)];
	if (caption) {
		NSFont *font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
		NSRect r	 = NSMakeRect(12, y + s.height + 6, NSWidth(b) - 24, 16);
		[self drawText:self.name inRect:r font:font color:NSColor.secondaryLabelColor center:YES];
		r.origin.y += 15;
		[self drawText:self.detail inRect:r font:font color:NSColor.tertiaryLabelColor center:YES];
	}
}

- (void)drawPicture {
	NSRect b = self.bounds;
	[NSGraphicsContext saveGraphicsState];
	[self.shape addClip];
	[self.picture drawInRect:b fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1 respectFlipped:YES hints:nil];
	[NSGraphicsContext restoreGraphicsState];
	// a hairline, so a white picture on a white page still has an edge
	[NSColor.separatorColor setStroke];
	NSBezierPath *edge = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(b, 0.25, 0.25) xRadius:kImageRadius yRadius:kImageRadius];
	edge.lineWidth	   = 0.5;
	[edge stroke];
}

- (void)drawChip {
	NSRect b = self.bounds;
	[NSColor.quaternarySystemFillColor setFill];
	[self.shape fill];
	[NSColor.separatorColor setStroke];
	NSBezierPath *edge = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(b, 0.5, 0.5) xRadius:kChipRadius yRadius:kChipRadius];
	[edge stroke];

	CGFloat x	  = 8;
	NSImage *icon = self.state == BRSAttachmentViewReady ? self.icon : symbol(@"icloud.and.arrow.down", 20, NSColor.tertiaryLabelColor);
	if (icon && NSWidth(b) >= kIconSize + 16) {
		NSSize s = self.state == BRSAttachmentViewReady ? NSMakeSize(kIconSize, kIconSize) : icon.size;
		NSRect r = NSMakeRect(x + round((kIconSize - s.width) / 2), round((NSHeight(b) - s.height) / 2), s.width, s.height);
		[icon drawInRect:r fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1 respectFlipped:YES hints:nil];
		x += kIconSize + 8;
	}
	CGFloat right = self.busy ? 34 : 10;
	CGFloat w	  = NSWidth(b) - x - right;
	if (w <= 8)
		return;
	NSFont *nameFont   = [NSFont systemFontOfSize:NSFont.systemFontSize weight:NSFontWeightMedium];
	NSFont *detailFont = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
	CGFloat top		   = round((NSHeight(b) - 32) / 2);
	[self drawText:self.name inRect:NSMakeRect(x, top, w, 17) font:nameFont color:NSColor.labelColor center:NO];
	[self drawText:self.detail inRect:NSMakeRect(x, top + 17, w, 15) font:detailFont color:NSColor.secondaryLabelColor center:NO];
}

- (void)drawRect:(NSRect)dirty {
	if (!self.image)
		[self drawChip];
	else if (self.picture) {
		[self drawPicture];
		if (self.state != BRSAttachmentViewReady && NSWidth(self.bounds) >= 40 && NSHeight(self.bounds) >= 40) {
			// the thumbnail came with sync, the file not yet: a badge says so
			NSRect r = NSMakeRect(NSWidth(self.bounds) - 30, NSHeight(self.bounds) - 30, 24, 24);
			[[NSColor.windowBackgroundColor colorWithAlphaComponent:0.8] setFill];
			[[NSBezierPath bezierPathWithOvalInRect:r] fill];
			NSImage *badge = symbol(@"icloud.and.arrow.down", 12, NSColor.secondaryLabelColor);
			NSSize s	   = badge.size;
			[badge drawInRect:NSMakeRect(NSMidX(r) - s.width / 2, NSMidY(r) - s.height / 2, s.width, s.height)];
		}
	} else
		[self drawPlaceholder];
	if (self.selected) {
		// the text's selection colour over it, as a selected character would get
		[[NSColor.selectedContentBackgroundColor colorWithAlphaComponent:0.25] setFill];
		[self.shape fill];
		[NSColor.selectedContentBackgroundColor setStroke];
		NSBezierPath *edge = self.shape;
		edge.lineWidth	   = 3;
		[edge addClip];
		[edge stroke];
	}
}

- (void)drawFocusRingMask {
	[self.shape fill];
}

- (NSRect)focusRingMaskBounds {
	return self.bounds;
}


/* ==== events ==== */

- (BOOL)acceptsFirstResponder {
	return YES;
}

- (BOOL)acceptsFirstMouse:(NSEvent *)event {
	return YES;
}

- (BOOL)becomeFirstResponder {
	self.needsDisplay = YES;
	return YES;
}

- (BOOL)resignFirstResponder {
	self.needsDisplay = YES;
	return YES;
}

- (void)resetCursorRects {
	[self addCursorRect:self.bounds cursor:NSCursor.arrowCursor];
}

- (void)mouseDown:(NSEvent *)event {
	[self.owner attachmentView:self mouseDown:event];
}

- (NSMenu *)menuForEvent:(NSEvent *)event {
	return [self.owner menuForAttachmentView:self];
}

- (void)keyDown:(NSEvent *)event {
	[self.owner attachmentView:self keyDown:event];
}

- (void)copy:(id)sender {
	[self.owner copyAttachmentView:self];
}

- (BOOL)validateMenuItem:(NSMenuItem *)item {
	if (item.action == @selector(copy:))
		return self.state == BRSAttachmentViewReady;
	return YES;
}


/* ==== Quick Look (the panel looks for its controller along the responder chain) ==== */

- (BOOL)acceptsPreviewPanelControl:(QLPreviewPanel *)panel {
	return [self.owner attachmentViewAcceptsPreviewPanelControl:self];
}

- (void)beginPreviewPanelControl:(QLPreviewPanel *)panel {
	[self.owner attachmentView:self beginPreviewPanelControl:panel];
}

- (void)endPreviewPanelControl:(QLPreviewPanel *)panel {
	[self.owner attachmentView:self endPreviewPanelControl:panel];
}


/* ==== accessibility ==== */

- (BOOL)isAccessibilityElement {
	return YES;
}

- (NSAccessibilityRole)accessibilityRole {
	return self.image ? NSAccessibilityImageRole : NSAccessibilityButtonRole;
}

- (NSString *)accessibilityLabel {
	return self.name;
}

@end
