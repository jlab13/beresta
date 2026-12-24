#import "Attachments/BRSAttachmentPresenter.h"

#import <ImageIO/ImageIO.h>
#import <Quartz/Quartz.h>

#import "Attachments/BRSAttachmentImport.h"
#import "Attachments/BRSAttachmentView.h"
#import "Editor/BRSEditorLayoutManager.h"

static const CGFloat kMaxImageHeight	 = 640; // a tall screenshot does not push the text a screen away
static const CGFloat kChipWidth			 = 320;
static const CGFloat kChipHeight		 = 48;
static const CGFloat kPlaceholderWidth	 = 240;
static const CGFloat kPlaceholderHeight	 = 160;
static const CGFloat kMinWidth			 = 24;
static const CGFloat kGapAbove			 = 4;		 // between the box and the line above
static const uint64_t kLargeFile		 = 16 << 20; // attaching or decrypting this much shows progress first
static const NSUInteger kFullImagePixels = 2048;	 // a cached image drawn sharper than its thumbnail


/* ==== an attachment link in the text ==== */

@interface BRSAttachmentRef : NSObject {
  @public
	NSRange range;
	NSString *aid;
	BOOL image;
	NSSize size; // of the box, as laid out last; zero until then
	BRSAttachmentView *view;
}
@end

@implementation BRSAttachmentRef
@end


/* ==== what the library says of an attachment ==== */

@interface BRSAttachmentInfo : NSObject
@property(nullable) BRSAttachment *attachment; // nil: not known here yet (another device's)
@property(nullable) NSImage *thumbnail;
@property(nullable) NSImage *full; // decoded from the cached file, sharper than the thumbnail
@property BOOL loadingFull;
@property(nullable) NSImage *icon;
@end

@implementation BRSAttachmentInfo
@end


/* ==== Quick Look ==== */

@interface BRSPreviewItem : NSObject <QLPreviewItem>
@property(nullable) NSURL *previewItemURL;
@property(nullable) NSString *previewItemTitle;
@property(weak, nullable) BRSAttachmentView *view; // the zoom starts there
@end

@implementation BRSPreviewItem
@end


@interface BRSAttachmentPresenter () <NSLayoutManagerDelegate, BRSAttachmentViewOwner, QLPreviewPanelDataSource, QLPreviewPanelDelegate>
@end

@implementation BRSAttachmentPresenter {
	BRSLibrary *_library;
	NSTextView *_textView;
	NSMutableArray<BRSAttachmentRef *> *_refs; // in text order, never overlapping
	// ranges of links an edit broke: shown as text again at the next update
	NSMutableArray<NSValue *> *_broken;
	NSMutableDictionary<NSString *, BRSAttachmentInfo *> *_infos;

	// files being attached, one per turn
	NSMutableArray<BRSAttachmentFile *> *_queue;
	NSUInteger _generation;		 // bumped whenever the editor is set: a pointer may be reused by the next note
	NSUInteger _queueGeneration; // of the note the queue is for
	BOOL _waitingForComposition;
	brs_cursor_t _queueCursor; // where the next one goes: follows edits made between the turns
	BOOL _queueInserted;
	NSMutableArray<NSString *> *_failedNames;
	NSError *_failure;
	NSWindow *_progressSheet;
	NSTextField *_progressLabel;

	BOOL _placing, _placeAgain;

	BRSPreviewItem *_preview;
	QLPreviewPanel *_panel; // while we control it
}

- (instancetype)initWithLibrary:(BRSLibrary *)library textView:(NSTextView *)textView {
	if ((self = [super init])) {
		_library						= library;
		_textView						= textView;
		_refs							= [NSMutableArray array];
		_broken							= [NSMutableArray array];
		_infos							= [NSMutableDictionary dictionary];
		_queue							= [NSMutableArray array];
		textView.layoutManager.delegate = self;
		NSNotificationCenter *nc		= NSNotificationCenter.defaultCenter;
		[nc addObserver:self
				selector:@selector(textDidProcessEditing:)
					name:NSTextStorageDidProcessEditingNotification
				  object:textView.textStorage];
		[nc addObserver:self selector:@selector(selectionDidChange:) name:NSTextViewDidChangeSelectionNotification object:textView];
		[nc addObserver:self selector:@selector(libraryDidChange:) name:BRSLibraryDidChangeNotification object:library];
		[nc addObserver:self selector:@selector(compositionDidEnd:) name:BRSLibraryCompositionDidEndNotification object:library];
	}
	return self;
}

- (void)dealloc {
	[NSNotificationCenter.defaultCenter removeObserver:self];
	[NSObject cancelPreviousPerformRequestsWithTarget:self];
	if (_textView.layoutManager.delegate == self)
		_textView.layoutManager.delegate = nil;
	[self releasePreviewPanel];
	for (BRSAttachmentRef *r in _refs)
		[r->view removeFromSuperview];
	[self removeTemporaryFiles];
}

- (void)setEditor:(brs_editor_t *)editor {
	if (editor == _editor)
		return;
	_editor = editor;
	_generation++;
	[self releasePreviewPanel];
	// another note: its links come with the next update
	for (BRSAttachmentRef *r in _refs) {
		[r->view removeFromSuperview];
		[_broken addObject:[NSValue valueWithRange:r->range]];
	}
	[_refs removeAllObjects];
	[_infos removeAllObjects];
	[self invalidateBroken];
	if (_queue.count)
		[self abandonQueue];
}


/* ==== the links ==== */

// the index of the first link that ends after index, or _refs.count
- (NSUInteger)firstRefEndingAfter:(NSUInteger)index {
	NSUInteger lo = 0, hi = _refs.count;
	while (lo < hi) {
		NSUInteger mid = (lo + hi) / 2;
		if (NSMaxRange(_refs[mid]->range) <= index)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

- (BRSAttachmentRef *)refAtIndex:(NSUInteger)index {
	NSUInteger k = [self firstRefEndingAfter:index];
	if (k < _refs.count && NSLocationInRange(index, _refs[k]->range))
		return _refs[k];
	return nil;
}

- (BRSAttachmentRef *)refForView:(BRSAttachmentView *)view {
	for (BRSAttachmentRef *r in _refs)
		if (r->view == view)
			return r;
	return nil;
}

- (NSRange)attachmentRangeAtIndex:(NSUInteger)index {
	BRSAttachmentRef *r = [self refAtIndex:index];
	return r ? r->range : NSMakeRange(NSNotFound, 0);
}

- (NSRect)frameOfAttachmentAtIndex:(NSUInteger)index {
	BRSAttachmentRef *r = [self refAtIndex:index];
	return r && r->view && !r->view.hidden ? r->view.frame : NSZeroRect;
}

// glyphs and layout of a range again (clamped to the text)
- (void)invalidateRange:(NSRange)range glyphs:(BOOL)glyphs {
	NSUInteger len = _textView.textStorage.length;
	range		   = NSIntersectionRange(range, NSMakeRange(0, len));
	if (!range.length)
		return;
	NSLayoutManager *lm = _textView.layoutManager;
	if (glyphs)
		[lm invalidateGlyphsForCharacterRange:range changeInLength:0 actualCharacterRange:NULL];
	[lm invalidateLayoutForCharacterRange:range actualCharacterRange:NULL];
	[lm invalidateDisplayForCharacterRange:range];
}

- (void)invalidateBroken {
	for (NSValue *v in _broken)
		[self invalidateRange:v.rangeValue glyphs:YES];
	[_broken removeAllObjects];
}

- (void)updateWithRefs:(const struct brs_attachment_ref_t *)refs count:(size_t)n {
	NSUInteger len = _textView.textStorage.length;
	// the links still where they were keep their views and glyphs: only what changed is laid out again
	NSMutableDictionary<NSString *, BRSAttachmentRef *> *old = [NSMutableDictionary dictionaryWithCapacity:_refs.count];
	for (BRSAttachmentRef *r in _refs)
		old[[NSString
				stringWithFormat:@"%lu:%lu:%@:%d", (unsigned long)r->range.location, (unsigned long)r->range.length, r->aid, r->image]] = r;
	NSMutableArray<BRSAttachmentRef *> *next = [NSMutableArray arrayWithCapacity:n];
	NSMutableArray<NSValue *> *dirty		 = [NSMutableArray array];
	NSUInteger end							 = 0;
	for (size_t i = 0; refs && i < n; i++) {
		const struct brs_attachment_ref_t *c = &refs[i];
		NSString *aid						 = c->id ? [NSString stringWithUTF8String:c->id] : nil;
		if (!aid.length || c->end <= c->start || c->end > len || c->start < end)
			continue;
		NSRange range = NSMakeRange(c->start, c->end - c->start);
		NSString *key =
				[NSString stringWithFormat:@"%lu:%lu:%@:%d", (unsigned long)range.location, (unsigned long)range.length, aid, c->image];
		BRSAttachmentRef *r = old[key];
		if (r)
			[old removeObjectForKey:key];
		else {
			r		 = [BRSAttachmentRef new];
			r->range = range;
			r->aid	 = aid;
			r->image = c->image;
			[dirty addObject:[NSValue valueWithRange:range]];
		}
		[next addObject:r];
		end = c->end;
	}
	for (BRSAttachmentRef *r in old.objectEnumerator) {
		[r->view removeFromSuperview];
		[dirty addObject:[NSValue valueWithRange:r->range]];
	}
	_refs = next;

	// what was not here before may have arrived since
	NSMutableSet<NSString *> *settle = [NSMutableSet set];
	for (BRSAttachmentRef *r in _refs) {
		BRSAttachmentInfo *info = _infos[r->aid];
		if (info && (!info.attachment || !info.attachment.local))
			[settle addObject:r->aid];
	}
	for (NSString *aid in settle)
		[self refreshAttachment:aid];

	for (NSValue *v in dirty)
		[self invalidateRange:v.rangeValue glyphs:YES];
	[self invalidateBroken];
	for (BRSAttachmentRef *r in _refs)
		if (!r->view)
			[self configure:r];
	[self updateSelection];
	[self placeViews];
}

// what the core has now, when the presenter changed the text itself
- (void)takeRefs {
	const struct brs_attachment_ref_t *refs = NULL;
	size_t n								= 0;
	if (_editor && brs_editor_attachments(_editor, &refs, &n) >= 0)
		[self updateWithRefs:refs count:n];
}

// a range after an edit of the text: moved if the edit was before it, else grown over the edit
static NSRange followEdit(NSRange r, NSRange edited, NSInteger delta, BOOL *touched) {
	NSUInteger loc = edited.location, oldEnd = NSMaxRange(edited) - delta;
	*touched = NO;
	if (oldEnd <= r.location) {
		r.location += delta;
		return r;
	}
	if (loc >= NSMaxRange(r))
		return r;
	*touched		 = YES;
	NSInteger stop	 = MAX((NSInteger)NSMaxRange(r) + delta, (NSInteger)NSMaxRange(edited));
	NSUInteger start = MIN(r.location, loc);
	return NSMakeRange(start, (NSUInteger)MAX(stop - (NSInteger)start, 0));
}

// an edit moves the links after it at once, so the glyphs made before the next update are right
- (void)textDidProcessEditing:(NSNotification *)note {
	NSTextStorage *ts = note.object;
	if (!(ts.editedMask & NSTextStorageEditedCharacters) || (!_refs.count && !_broken.count))
		return;
	NSRange edited			= ts.editedRange;
	NSInteger delta			= ts.changeInLength;
	NSMutableIndexSet *gone = nil;
	for (NSUInteger i = 0; i < _refs.count; i++) {
		BRSAttachmentRef *r = _refs[i];
		BOOL touched;
		NSRange moved = followEdit(r->range, edited, delta, &touched);
		if (!touched) {
			r->range = moved;
			continue;
		}
		// the link itself changed: what is left of it shows as text until the core says more
		[_broken addObject:[NSValue valueWithRange:moved]];
		[r->view removeFromSuperview];
		gone = gone ?: [NSMutableIndexSet indexSet];
		[gone addIndex:i];
	}
	if (gone)
		[_refs removeObjectsAtIndexes:gone];
	for (NSUInteger i = 0; i < _broken.count; i++) {
		BOOL touched;
		_broken[i] = [NSValue valueWithRange:followEdit(_broken[i].rangeValue, edited, delta, &touched)];
	}
}


/* ==== attachments ==== */

static BOOL sameString(NSString *a, NSString *b) { return a == b || [a isEqualToString:b]; }

static BOOL sameAttachment(BRSAttachment *a, BRSAttachment *b) {
	if (!a || !b)
		return a == b;
	return a.local == b.local && a.cached == b.cached && a.width == b.width && a.height == b.height && a.size == b.size &&
		   sameString(a.thumbPath, b.thumbPath) && sameString(a.path, b.path);
}

- (BRSAttachmentInfo *)infoFor:(NSString *)aid {
	BRSAttachmentInfo *info = _infos[aid];
	if (!info) {
		info			= [BRSAttachmentInfo new];
		info.attachment = [_library attachmentWithID:aid error:NULL];
		if (info.attachment.thumbPath)
			info.thumbnail = [[NSImage alloc] initWithContentsOfFile:info.attachment.thumbPath];
		_infos[aid] = info;
	}
	return info;
}

// asks the library again (a query, no file read unless something changed); the boxes of the
// attachment are laid out again if their size may change
- (void)refreshAttachment:(NSString *)aid {
	BRSAttachmentInfo *was = _infos[aid];
	if (!was)
		return;
	BRSAttachment *a = [_library attachmentWithID:aid error:NULL];
	if (sameAttachment(was.attachment, a))
		return;
	BRSAttachmentInfo *now = [BRSAttachmentInfo new];
	now.attachment		   = a;
	if (was.thumbnail && sameString(a.thumbPath, was.attachment.thumbPath))
		now.thumbnail = was.thumbnail;
	else if (a.thumbPath)
		now.thumbnail = [[NSImage alloc] initWithContentsOfFile:a.thumbPath];
	if (a.cached && sameString(a.path, was.attachment.path))
		now.full = was.full;
	now.icon	= was.icon;
	_infos[aid] = now;
	BOOL resize = !was.attachment != !a || was.attachment.width != a.width || was.attachment.height != a.height;
	for (BRSAttachmentRef *r in _refs) {
		if (![r->aid isEqualToString:aid])
			continue;
		if (resize)
			[self invalidateRange:r->range glyphs:NO];
		[self configure:r];
	}
}

- (void)libraryDidChange:(NSNotification *)note {
	for (NSString *aid in note.userInfo[BRSChangedAttachmentsKey])
		[self refreshAttachment:aid];
}

// the name written in the link, for an attachment not known here yet: ![name](..), [name](..)
- (NSString *)linkNameOf:(BRSAttachmentRef *)r {
	NSString *text = _textView.textStorage.string;
	if (NSMaxRange(r->range) > text.length)
		return @"";
	NSString *link = [text substringWithRange:r->range];
	NSRange open = [link rangeOfString:@"["], close = [link rangeOfString:@"]"];
	if (open.location == NSNotFound || close.location == NSNotFound || close.location <= open.location)
		return @"";
	return [link substringWithRange:NSMakeRange(NSMaxRange(open), close.location - NSMaxRange(open))];
}

- (void)configure:(BRSAttachmentRef *)r {
	BRSAttachmentView *v = r->view;
	if (!v) {
		v		 = [[BRSAttachmentView alloc] initWithFrame:NSZeroRect];
		v.owner	 = self;
		v.hidden = YES; // until it is laid out
		r->view	 = v;
		[_textView addSubview:v];
	}
	v.attachmentID			= r->aid;
	v.image					= r->image;
	BRSAttachmentInfo *info = [self infoFor:r->aid];
	BRSAttachment *a		= info.attachment;
	if (!a) {
		NSString *name = [self linkNameOf:r];
		v.state		   = BRSAttachmentViewUnknown;
		v.name		   = name.length ? name : NSLocalizedStringFromTable(@"Attachment", @"Attachments", nil);
		v.detail	   = NSLocalizedStringFromTable(@"Waiting for sync", @"Attachments", nil);
		v.picture	   = nil;
		v.icon		   = nil;
		return;
	}
	NSString *size = [NSByteCountFormatter stringFromByteCount:(long long)a.size countStyle:NSByteCountFormatterCountStyleFile];
	v.state		   = a.local ? BRSAttachmentViewReady : BRSAttachmentViewMissing;
	v.name		   = a.name.length ? a.name : [self linkNameOf:r];
	v.detail =
			a.local ? size
					: [NSString stringWithFormat:@"%@ — %@", size, NSLocalizedStringFromTable(@"Not downloaded yet", @"Attachments", nil)];
	if (r->image) {
		v.picture = info.full ?: info.thumbnail;
		v.icon	  = nil;
		[self loadFullImage:info forWidth:r->size.width];
	} else {
		if (!info.icon)
			info.icon = BRSIconForFile(a.name, a.mime);
		v.icon	  = info.icon;
		v.picture = nil;
	}
}

// a downsampled image from the cached file, off the main thread
static NSImage *downsample(NSString *path, NSUInteger maxPixels) {
	CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:path], NULL);
	if (!src)
		return nil;
	NSDictionary *opts = @{
		(__bridge NSString *)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
		(__bridge NSString *)kCGImageSourceCreateThumbnailWithTransform : @YES,
		(__bridge NSString *)kCGImageSourceThumbnailMaxPixelSize : @(maxPixels),
		(__bridge NSString *)kCGImageSourceShouldCacheImmediately : @YES,
	};
	CGImageRef cg = CGImageSourceGetCount(src) ? CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)opts) : NULL;
	CFRelease(src);
	if (!cg)
		return nil;
	NSImage *image = [[NSImage alloc] initWithCGImage:cg size:NSMakeSize(CGImageGetWidth(cg), CGImageGetHeight(cg))];
	CGImageRelease(cg);
	return image;
}

// the thumbnail (~400 px) is blurry across a wide window: when the file is decrypted anyway, a
// sharper picture is made from it
- (void)loadFullImage:(BRSAttachmentInfo *)info forWidth:(CGFloat)width {
	BRSAttachment *a = info.attachment;
	if (info.full || info.loadingFull || !a.cached || !a.path || width <= 0)
		return;
	CGFloat scale  = _textView.window.backingScaleFactor ?: 2;
	CGFloat pixels = info.thumbnail.representations.firstObject.pixelsWide;
	if (pixels >= width * scale || (a.width && pixels >= a.width))
		return;
	info.loadingFull = YES;
	NSString *path = a.path, *aid = a.attachmentID;
	NSUInteger max						= MIN(kFullImagePixels, MAX(MAX(a.width, a.height), (NSUInteger)(width * scale)));
	__weak BRSAttachmentPresenter *weak = self;
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
	  NSImage *image = downsample(path, max);
	  dispatch_async(dispatch_get_main_queue(), ^{
		info.loadingFull			   = NO;
		info.full					   = image;
		BRSAttachmentPresenter *strong = weak;
		if (!image || !strong || strong->_infos[aid] != info)
			return;
		for (BRSAttachmentRef *r in strong->_refs)
			if ([r->aid isEqualToString:aid])
				r->view.picture = image;
	  });
	});
}


/* ==== the size of a box ==== */

- (NSSize)sizeForRef:(BRSAttachmentRef *)r available:(CGFloat)available {
	available = floor(MAX(available, kMinWidth));
	if (!r->image)
		return NSMakeSize(MIN(kChipWidth, available), kChipHeight);
	BRSAttachment *a = [self infoFor:r->aid].attachment;
	CGFloat w = a.width, h = a.height;
	if (w < 1 || h < 1)
		return NSMakeSize(MIN(kPlaceholderWidth, available), kPlaceholderHeight);
	CGFloat scale = MIN(1.0, MIN(available / w, kMaxImageHeight / h));
	return NSMakeSize(MAX(1, round(w * scale)), MAX(1, round(h * scale)));
}


/* ==== the layout manager: the link's characters give one glyph, as big as the box ==== */

// (it is the editor's layout manager's only delegate: the formatted view's glyphs and hidden
// lines are decided here too, by BRSEditorLayoutManager's functions)

- (NSUInteger)layoutManager:(NSLayoutManager *)lm
		shouldGenerateGlyphs:(const CGGlyph *)glyphs
				  properties:(const NSGlyphProperty *)props
			characterIndexes:(const NSUInteger *)charIndexes
						font:(NSFont *)font
			   forGlyphRange:(NSRange)glyphRange {
	NSUInteger n = glyphRange.length;
	if (!n)
		return 0;
	NSGlyphProperty *p = malloc(n * sizeof *p);
	CGGlyph *g		   = malloc(n * sizeof *g);
	if (!p || !g) {
		free(p);
		free(g);
		return 0;
	}
	memcpy(p, props, n * sizeof *p);
	memcpy(g, glyphs, n * sizeof *g);
	// the formatted view's hidden markup first (the editor's), then the attachment links over it
	BOOL changed = BRSEditorConcealGlyphs(lm.textStorage, charIndexes, n, font, g, p);
	NSUInteger k = _refs.count ? [self firstRefEndingAfter:charIndexes[0]] : 0;
	for (NSUInteger i = 0; k < _refs.count && i < n; i++) {
		NSUInteger c = charIndexes[i];
		while (k < _refs.count && NSMaxRange(_refs[k]->range) <= c)
			k++;
		if (k == _refs.count)
			break;
		NSRange r = _refs[k]->range;
		if (c < r.location)
			continue;
		// the first character stands for the box; the rest take no room
		p[i]	= c == r.location && (i == 0 || charIndexes[i - 1] != c) ? NSGlyphPropertyControlCharacter : NSGlyphPropertyNull;
		changed = YES;
	}
	if (changed)
		[lm setGlyphs:g properties:p characterIndexes:charIndexes font:font forGlyphRange:glyphRange];
	free(p);
	free(g);
	return changed ? n : 0;
}

- (NSControlCharacterAction)layoutManager:(NSLayoutManager *)lm
						  shouldUseAction:(NSControlCharacterAction)action
			   forControlCharacterAtIndex:(NSUInteger)charIndex {
	BRSAttachmentRef *r = [self refAtIndex:charIndex];
	if (r && r->range.location == charIndex)
		return NSControlCharacterActionWhitespace;
	// the formatted view's hidden markup takes no room
	return BRSEditorHiddenAction(lm.textStorage, charIndex) ? NSControlCharacterActionZeroAdvancement : action;
}

- (NSRect)layoutManager:(NSLayoutManager *)lm
		boundingBoxForControlGlyphAtIndex:(NSUInteger)glyphIndex
						 forTextContainer:(NSTextContainer *)tc
					 proposedLineFragment:(NSRect)proposed
							glyphPosition:(NSPoint)position
						   characterIndex:(NSUInteger)charIndex {
	BRSAttachmentRef *r = [self refAtIndex:charIndex];
	if (!r || r->range.location != charIndex) {
		// another control character the text system made whitespace: as wide as a space
		NSFont *font = [lm.textStorage attribute:NSFontAttributeName atIndex:charIndex effectiveRange:NULL] ?: [NSFont systemFontOfSize:0];
		return NSMakeRect(position.x, position.y, [@" " sizeWithAttributes:@{NSFontAttributeName : font}].width, 0);
	}
	// the room left on the line (position.x counts from inside the padding): a box after text on
	// its line gets narrower, never past the edge
	CGFloat available = NSWidth(proposed) - 2 * tc.lineFragmentPadding - position.x;
	r->size			  = [self sizeForRef:r available:available];
	return NSMakeRect(position.x, position.y, r->size.width, r->size.height);
}

// a line with a box is as tall as the box: its baseline goes down to the box's bottom
- (BOOL)layoutManager:(NSLayoutManager *)lm
		shouldSetLineFragmentRect:(inout NSRect *)rect
			 lineFragmentUsedRect:(inout NSRect *)usedRect
				   baselineOffset:(inout CGFloat *)baseline
				  inTextContainer:(NSTextContainer *)tc
					forGlyphRange:(NSRange)glyphRange {
	// a line the formatted view hides whole takes no room
	if (BRSEditorCollapsesLine(lm, glyphRange)) {
		rect->size.height	  = 0;
		usedRect->size.height = 0;
		*baseline			  = 0;
		return YES;
	}
	if (!_refs.count)
		return NO;
	NSRange chars	= [lm characterRangeForGlyphRange:glyphRange actualGlyphRange:NULL];
	CGFloat tallest = 0;
	for (NSUInteger k = [self firstRefEndingAfter:chars.location]; k < _refs.count; k++) {
		BRSAttachmentRef *r = _refs[k];
		if (r->range.location >= NSMaxRange(chars))
			break;
		if (NSLocationInRange(r->range.location, chars))
			tallest = MAX(tallest, r->size.height);
	}
	CGFloat wanted = tallest + kGapAbove;
	if (tallest <= 0 || *baseline >= wanted)
		return NO;
	CGFloat grow = wanted - *baseline;
	*baseline	 = wanted;
	rect->size.height += grow;
	usedRect->size.height += grow;
	return YES;
}

- (void)layoutManager:(NSLayoutManager *)lm didCompleteLayoutForTextContainer:(NSTextContainer *)tc atEnd:(BOOL)atEnd {
	[self placeViews];
}


/* ==== the views over the boxes ==== */

// puts each view over its box where the box is laid out. It never lays out itself (it runs from
// the layout manager's callback, and a layout inside would call it again): a box not laid out yet
// is hidden until its turn comes
- (void)placeViews {
	if (_placing) {
		_placeAgain = YES;
		return;
	}
	_placing = YES;
	// a layout made meanwhile (non-contiguous layout may lay out a glyph asked for) is placed again
	for (int pass = 0; pass < 3; pass++) {
		_placeAgain = NO;
		[self placeViewsOnce];
		if (!_placeAgain)
			break;
	}
	_placing = NO;
}

- (void)placeViewsOnce {
	NSLayoutManager *lm = _textView.layoutManager;
	NSUInteger len		= lm.textStorage.length;
	NSUInteger unlaid	= lm.hasNonContiguousLayout ? NSUIntegerMax : lm.firstUnlaidCharacterIndex;
	NSPoint origin		= _textView.textContainerOrigin;
	for (BRSAttachmentRef *r in _refs) {
		BRSAttachmentView *v = r->view;
		if (!v)
			continue;
		NSRect lf	 = NSZeroRect;
		NSUInteger g = 0;
		if (NSMaxRange(r->range) <= len && r->range.location < unlaid && r->size.width > 0) {
			g  = [lm glyphIndexForCharacterAtIndex:r->range.location];
			lf = [lm lineFragmentRectForGlyphAtIndex:g effectiveRange:NULL withoutAdditionalLayout:YES];
		}
		if (NSIsEmptyRect(lf)) {
			v.hidden = YES;
			continue;
		}
		NSPoint at = [lm locationForGlyphAtIndex:g];
		NSRect frame =
				NSMakeRect(origin.x + NSMinX(lf) + at.x, origin.y + NSMinY(lf) + at.y - r->size.height, r->size.width, r->size.height);
		frame = NSIntegralRect(frame);
		if (!NSEqualRects(frame, v.frame)) {
			v.frame = frame;
			if (r->image)
				[self loadFullImage:[self infoFor:r->aid] forWidth:r->size.width];
		}
		v.hidden = NO;
	}
}

- (void)selectionDidChange:(NSNotification *)note {
	[self updateSelection];
}

- (void)updateSelection {
	NSArray<NSValue *> *ranges = _textView.selectedRanges;
	for (BRSAttachmentRef *r in _refs) {
		BOOL selected = NO;
		for (NSValue *v in ranges)
			if (NSIntersectionRange(v.rangeValue, r->range).length)
				selected = YES;
		r->view.selected = selected;
	}
}


/* ==== clicks and keys ==== */

- (BOOL)clickAtCharacterIndex:(NSUInteger)index {
	BRSAttachmentRef *r = [self refAtIndex:index];
	if (!r || !r->view || r->view.hidden)
		return NO;
	// the index of a click beside the box on its line is the link's too: only the box counts
	NSEvent *event = NSApp.currentEvent;
	if (event.window && event.window == _textView.window) {
		NSPoint p = [_textView convertPoint:event.locationInWindow fromView:nil];
		if (!NSPointInRect(p, r->view.frame))
			return NO;
	}
	[self attachmentView:r->view mouseDown:event];
	return YES;
}

// the link selected in the text, and its view the first responder (Quick Look, keys)
- (void)select:(BRSAttachmentRef *)r {
	[_textView setSelectedRange:r->range];
	if (r->view.window)
		[r->view.window makeFirstResponder:r->view];
}

- (void)attachmentView:(BRSAttachmentView *)view mouseDown:(NSEvent *)event {
	BRSAttachmentRef *r = [self refForView:view];
	if (!r)
		return;
	NSEventModifierFlags mods = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
	if (mods & NSEventModifierFlagControl) {
		NSMenu *menu = [self menuForAttachmentView:view];
		if (menu && event)
			[NSMenu popUpContextMenu:menu withEvent:event forView:view];
		return;
	}
	if (mods & NSEventModifierFlagShift) {
		// extends the text's selection over the attachment, as for a character
		[_textView setSelectedRange:NSUnionRange(_textView.selectedRange, r->range)];
		return;
	}
	[NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(quickLookAfterClick:) object:nil];
	[self select:r];
	NSInteger clicks = event ? event.clickCount : 1;
	if (clicks >= 2)
		[self openRef:r];
	else if (clicks == 1)
		// a second click opens the file instead: Quick Look waits until it cannot come
		[self performSelector:@selector(quickLookAfterClick:) withObject:r afterDelay:MIN(NSEvent.doubleClickInterval, 0.3)];
}

- (void)quickLookAfterClick:(BRSAttachmentRef *)r {
	if ([_refs containsObject:r])
		[self quickLookRef:r];
}

- (void)attachmentView:(BRSAttachmentView *)view keyDown:(NSEvent *)event {
	BRSAttachmentRef *r = [self refForView:view];
	if (!r)
		return;
	NSEventModifierFlags mods = event.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl | NSEventModifierFlagOption);
	NSString *chars			  = event.charactersIgnoringModifiers;
	unichar c				  = chars.length ? [chars characterAtIndex:0] : 0;
	if (c == ' ' && !mods) {
		if (_panel && _panel.isVisible)
			[_panel orderOut:nil];
		else
			[self quickLookRef:r];
		return;
	}
	if ((c == '\r' || c == 3) && !mods) {
		[self openRef:r];
		return;
	}
	[_textView.window makeFirstResponder:_textView];
	if (c == 27) {
		[_textView setSelectedRange:NSMakeRange(NSMaxRange(r->range), 0)];
		return;
	}
	// typing, arrows, delete: the text view does them on the link, selected like a character
	[_textView setSelectedRange:r->range];
	[_textView keyDown:event];
}


/* ==== opening ==== */

- (NSWindow *)window {
	return _textView.window;
}

- (void)showError:(NSError *)error title:(NSString *)title {
	_failure		 = error;
	NSWindow *window = self.window;
	if (!window)
		return; // nowhere to show it (tests); kept in _failure
	NSAlert *alert		  = [NSAlert new];
	alert.messageText	  = title;
	alert.informativeText = error.localizedDescription ?: @"";
	[alert beginSheetModalForWindow:window completionHandler:nil];
}

// the decrypted file of an attachment; a large one is decrypted on the next turn, after a spinner
- (void)withFileOf:(BRSAttachmentRef *)r then:(void (^)(NSString *path, BRSAttachment *a))block {
	NSString *aid = r->aid;
	[self refreshAttachment:aid];
	BRSAttachment *a = [self infoFor:aid].attachment;
	NSString *title	 = NSLocalizedStringFromTable(@"The attachment could not be opened.", @"Attachments", nil);
	if (!a || !a.local) {
		[self showError:BRSErrorMake(a ? BRS_ERR_MISSING : BRS_ERR_NOTFOUND) title:title];
		return;
	}
	if (a.cached && a.path && [NSFileManager.defaultManager fileExistsAtPath:a.path]) {
		block(a.path, a);
		return;
	}
	BRSAttachmentView *view = r->view;
	void (^decrypt)(void)	= ^{
	  NSError *error = nil;
	  NSString *path = [self->_library openAttachment:aid error:&error];
	  view.busy		 = NO;
	  if (!path) {
		  [self showError:error title:title];
		  return;
	  }
	  [self refreshAttachment:aid];
	  block(path, a);
	};
	if (a.size < kLargeFile || !view.window) {
		decrypt();
		return;
	}
	view.busy = YES;
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC), dispatch_get_main_queue(), decrypt);
}

// where the named copies go: decrypted files, so they never outlive the app for long
+ (NSString *)copiesDirectory {
	return [NSTemporaryDirectory() stringByAppendingPathComponent:@"Beresta Open"];
}

+ (void)removeTemporaryCopies {
	NSFileManager *fm = NSFileManager.defaultManager;
	[fm removeItemAtPath:self.copiesDirectory error:NULL];
	[fm removeItemAtPath:BRSPastedFilesDirectory() error:NULL];
}

// copies made more than a day ago, unless the pasteboard still offers one: an app has long read
// what it opened by then
- (void)removeOldCopies {
	NSFileManager *fm = NSFileManager.defaultManager;
	NSString *root	  = BRSAttachmentPresenter.copiesDirectory;
	NSURL *offered	  = [NSURL URLWithString:[NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeFileURL] ?: @""];
	NSDate *limit	  = [NSDate dateWithTimeIntervalSinceNow:-24 * 3600];
	for (NSString *name in [fm contentsOfDirectoryAtPath:root error:NULL]) {
		NSString *dir = [root stringByAppendingPathComponent:name];
		NSDate *made  = [fm attributesOfItemAtPath:dir error:NULL].fileModificationDate;
		if (!made || [made compare:limit] != NSOrderedAscending)
			continue;
		if (offered.isFileURL && [offered.path.stringByStandardizingPath hasPrefix:dir.stringByStandardizingPath])
			continue;
		[fm removeItemAtPath:dir error:NULL];
	}
}

// a copy named as the attachment (the cache names files by id), for other apps
- (NSURL *)namedCopyOf:(NSString *)path attachment:(BRSAttachment *)a error:(NSError **)error {
	[self removeOldCopies];
	NSString *name = [[a.name stringByReplacingOccurrencesOfString:@"/" withString:@"-"] stringByReplacingOccurrencesOfString:@":"
																												   withString:@"-"];
	if (!name.length || [name hasPrefix:@"."])
		name = [a.attachmentID stringByAppendingPathExtension:path.pathExtension];
	NSString *dir	  = [BRSAttachmentPresenter.copiesDirectory stringByAppendingPathComponent:a.attachmentID];
	NSString *dest	  = [dir stringByAppendingPathComponent:name];
	NSFileManager *fm = NSFileManager.defaultManager;
	if (![fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:@{NSFilePosixPermissions : @0700} error:error])
		return nil;
	// the folder's date says when the last copy was made (removeOldCopies)
	[fm setAttributes:@{NSFileModificationDate : [NSDate date]} ofItemAtPath:dir error:NULL];
	// a fresh copy each time (a clone on APFS): an app may have changed the last one
	[fm removeItemAtPath:dest error:NULL];
	if (![fm copyItemAtPath:path toPath:dest error:error])
		return nil;
	return [NSURL fileURLWithPath:dest];
}

- (void)openRef:(BRSAttachmentRef *)r {
	[NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(quickLookAfterClick:) object:nil];
	if (_panel.isVisible)
		[_panel orderOut:nil];
	[self withFileOf:r
				then:^(NSString *path, BRSAttachment *a) {
				  NSError *error = nil;
				  NSURL *url	 = [self namedCopyOf:path attachment:a error:&error];
				  if (!url)
					  [self showError:error title:NSLocalizedStringFromTable(@"The attachment could not be opened.", @"Attachments", nil)];
				  else
					  [NSWorkspace.sharedWorkspace openURL:url];
				}];
}

- (void)quickLookRef:(BRSAttachmentRef *)r {
	[self withFileOf:r
				then:^(NSString *path, BRSAttachment *a) {
				  BRSAttachmentView *view = r->view;
				  if (!view.window)
					  return;
				  BRSPreviewItem *item	= [BRSPreviewItem new];
				  item.previewItemURL	= [NSURL fileURLWithPath:path];
				  item.previewItemTitle = a.name;
				  item.view				= view;
				  self->_preview		= item;
				  // the panel finds its controller along the responder chain: the view
				  [view.window makeFirstResponder:view];
				  QLPreviewPanel *panel = [QLPreviewPanel sharedPreviewPanel];
				  if (self->_panel == panel && panel.isVisible)
					  [panel reloadData];
				  else
					  [panel makeKeyAndOrderFront:nil];
				}];
}

- (void)saveAsRef:(BRSAttachmentRef *)r {
	[self withFileOf:r
				then:^(NSString *path, BRSAttachment *a) {
				  NSSavePanel *panel			= [NSSavePanel savePanel];
				  panel.nameFieldStringValue	= a.name;
				  void (^done)(NSModalResponse) = ^(NSModalResponse response) {
					if (response != NSModalResponseOK || !panel.URL)
						return;
					NSFileManager *fm = NSFileManager.defaultManager;
					NSError *error	  = nil;
					// the panel has asked whether to replace it
					[fm removeItemAtURL:panel.URL error:NULL];
					if (![fm copyItemAtURL:[NSURL fileURLWithPath:path] toURL:panel.URL error:&error])
						[self showError:error title:NSLocalizedStringFromTable(@"The attachment could not be saved.", @"Attachments", nil)];
				  };
				  if (self.window)
					  [panel beginSheetModalForWindow:self.window completionHandler:done];
				  else
					  done([panel runModal]);
				}];
}

- (void)copyRef:(BRSAttachmentRef *)r {
	NSString *link =
			NSMaxRange(r->range) <= _textView.textStorage.length ? [_textView.textStorage.string substringWithRange:r->range] : nil;
	[self withFileOf:r
				then:^(NSString *path, BRSAttachment *a) {
				  NSError *error = nil;
				  NSURL *url	 = [self namedCopyOf:path attachment:a error:&error];
				  if (!url) {
					  [self showError:error title:NSLocalizedStringFromTable(@"The attachment could not be copied.", @"Attachments", nil)];
					  return;
				  }
				  // the file for other apps; the link for a note, which then shows the same attachment
				  NSPasteboardItem *item = [NSPasteboardItem new];
				  [item setString:url.absoluteString forType:NSPasteboardTypeFileURL];
				  if (link)
					  [item setString:link forType:BRSAttachmentLinkPasteboardType];
				  NSPasteboard *pb = NSPasteboard.generalPasteboard;
				  [pb clearContents];
				  [pb writeObjects:@[ item ]];
				}];
}

- (void)copyAttachmentView:(BRSAttachmentView *)view {
	BRSAttachmentRef *r = [self refForView:view];
	if (r)
		[self copyRef:r];
}


/* ==== the context menu ==== */

- (NSMenu *)menuForAttachmentView:(BRSAttachmentView *)view {
	BRSAttachmentRef *r = [self refForView:view];
	if (!r)
		return nil;
	[NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(quickLookAfterClick:) object:nil];
	[self select:r];
	BOOL ready			  = view.state == BRSAttachmentViewReady;
	NSMenu *menu		  = [[NSMenu alloc] initWithTitle:@""];
	menu.autoenablesItems = NO;
	NSArray *items		  = @[
		@[ NSLocalizedStringFromTable(@"Quick Look", @"Attachments", nil), NSStringFromSelector(@selector(quickLookItem:)) ],
		@[ NSLocalizedStringFromTable(@"Open", @"Attachments", nil), NSStringFromSelector(@selector(openItem:)) ],
		@[ NSLocalizedStringFromTable(@"Save As…", @"Attachments", nil), NSStringFromSelector(@selector(saveAsItem:)) ],
		@[],
		@[ NSLocalizedStringFromTable(@"Copy", @"Attachments", nil), NSStringFromSelector(@selector(copyItem:)) ],
	];
	for (NSArray *spec in items) {
		if (!spec.count) {
			[menu addItem:NSMenuItem.separatorItem];
			continue;
		}
		NSMenuItem *item	   = [[NSMenuItem alloc] initWithTitle:spec[0] action:NSSelectorFromString(spec[1]) keyEquivalent:@""];
		item.target			   = self;
		item.representedObject = r;
		item.enabled		   = ready;
		[menu addItem:item];
	}
	return menu;
}

- (void)quickLookItem:(NSMenuItem *)item {
	[self quickLookRef:item.representedObject];
}

- (void)openItem:(NSMenuItem *)item {
	[self openRef:item.representedObject];
}

- (void)saveAsItem:(NSMenuItem *)item {
	[self saveAsRef:item.representedObject];
}

- (void)copyItem:(NSMenuItem *)item {
	[self copyRef:item.representedObject];
}


/* ==== the Quick Look panel ==== */

- (BOOL)attachmentViewAcceptsPreviewPanelControl:(BRSAttachmentView *)view {
	return _preview != nil;
}

- (void)attachmentView:(BRSAttachmentView *)view beginPreviewPanelControl:(QLPreviewPanel *)panel {
	_panel			 = panel;
	panel.dataSource = self;
	panel.delegate	 = self;
}

- (void)attachmentView:(BRSAttachmentView *)view endPreviewPanelControl:(QLPreviewPanel *)panel {
	_panel			 = nil;
	_preview		 = nil;
	panel.dataSource = nil;
	panel.delegate	 = nil;
}

// the panel's data source and delegate are not retained: it must not keep pointing here once the
// note is gone
- (void)releasePreviewPanel {
	_preview = nil;
	if (![QLPreviewPanel sharedPreviewPanelExists])
		return;
	QLPreviewPanel *panel = [QLPreviewPanel sharedPreviewPanel];
	if (_panel != panel && panel.dataSource != (id)self && panel.delegate != (id)self)
		return;
	_panel			 = nil;
	panel.dataSource = nil;
	panel.delegate	 = nil;
	if (panel.isVisible)
		[panel orderOut:nil];
}

- (NSInteger)numberOfPreviewItemsInPreviewPanel:(QLPreviewPanel *)panel {
	return _preview ? 1 : 0;
}

- (id<QLPreviewItem>)previewPanel:(QLPreviewPanel *)panel previewItemAtIndex:(NSInteger)index {
	return _preview;
}

- (NSRect)previewPanel:(QLPreviewPanel *)panel sourceFrameOnScreenForPreviewItem:(id<QLPreviewItem>)item {
	BRSAttachmentView *view = _preview.view;
	if (!view.window || view.hidden)
		return NSZeroRect;
	return [view.window convertRectToScreen:[view convertRect:view.bounds toView:nil]];
}

- (id)previewPanel:(QLPreviewPanel *)panel transitionImageForPreviewItem:(id<QLPreviewItem>)item contentRect:(NSRect *)contentRect {
	return _preview.view.picture;
}


/* ==== inserting ==== */

// a note shown and open to edits (not in the trash)
- (BOOL)canEdit {
	return _editor && _textView.isEditable;
}

- (BOOL)canInsertFromPasteboard:(NSPasteboard *)pasteboard {
	return self.canEdit && BRSPasteboardHasAttachments(pasteboard);
}

- (BOOL)isInserting {
	return _queue.count > 0;
}

- (BOOL)insertFromPasteboard:(NSPasteboard *)pasteboard atPosition:(NSUInteger)position {
	if (!self.canEdit)
		return NO;
	NSString *link = [pasteboard stringForType:BRSAttachmentLinkPasteboardType];
	if (link.length) {
		// a copied attachment: its link again, typed like any text, shows the same file
		position = MIN(position, _textView.textStorage.length);
		[_textView insertText:link replacementRange:NSMakeRange(position, 0)];
		return YES;
	}
	NSUInteger folders					= 0;
	NSError *error						= nil;
	NSArray<BRSAttachmentFile *> *files = BRSAttachmentFilesFromPasteboard(pasteboard, &folders, &error);
	NSString *title						= NSLocalizedStringFromTable(@"The file could not be attached.", @"Attachments", nil);
	if (folders) {
		NSString *text = NSLocalizedStringFromTable(@"Folders cannot be attached.", @"Attachments", nil);
		[self showError:[NSError errorWithDomain:BRSErrorDomain code:BRS_ERR_INVALID userInfo:@{NSLocalizedDescriptionKey : text}]
				  title:title];
	} else if (!files.count && error)
		[self showError:error title:title];
	if (!files.count)
		return folders > 0;
	[self enqueue:files atPosition:position];
	return YES;
}

- (void)chooseFilesAndInsertAtPosition:(NSUInteger)position {
	if (!self.canEdit)
		return;
	NSOpenPanel *panel			  = [NSOpenPanel openPanel];
	panel.allowsMultipleSelection = YES;
	panel.canChooseDirectories	  = NO;
	panel.canChooseFiles		  = YES;
	panel.prompt				  = NSLocalizedStringFromTable(@"Attach", @"Attachments", nil);
	panel.message				  = NSLocalizedStringFromTable(@"Choose files to attach to the note.", @"Attachments", nil);
	// the text may change while the panel is open (sync): the position follows it
	brs_cursor_t cursor;
	BOOL anchored				  = brs_editor_cursor_save(_editor, MIN(position, brs_editor_length(_editor)), &cursor) >= 0;
	NSUInteger generation		  = _generation;
	void (^done)(NSModalResponse) = ^(NSModalResponse response) {
	  if (response == NSModalResponseOK)
		  [self insertFiles:panel.URLs generation:generation cursor:anchored ? &cursor : NULL position:position];
	};
	if (self.window)
		[panel beginSheetModalForWindow:self.window completionHandler:done];
	else
		done([panel runModal]);
}

// chosen files, if the note they were chosen for is still shown and editable (another note may
// have the same editor pointer by now: the generation tells)
- (BOOL)insertFiles:(NSArray<NSURL *> *)urls
		 generation:(NSUInteger)generation
			 cursor:(const brs_cursor_t *)cursor
		   position:(NSUInteger)position {
	if (generation != _generation || !self.canEdit)
		return NO;
	size_t pos = position;
	if (cursor)
		brs_editor_cursor_pos(_editor, cursor, &pos);
	NSMutableArray<BRSAttachmentFile *> *files = [NSMutableArray array];
	for (NSURL *url in urls) {
		BRSAttachmentFile *f = [BRSAttachmentFile new];
		f.path				 = url.path;
		f.name				 = url.lastPathComponent;
		f.mime				 = BRSMimeTypeForFileName(f.name);
		[files addObject:f];
	}
	[self enqueue:files atPosition:pos];
	return files.count > 0;
}

- (void)enqueue:(NSArray<BRSAttachmentFile *> *)files atPosition:(NSUInteger)position {
	if (!files.count || !self.canEdit)
		return;
	if (_queue.count) {
		// still attaching others: these follow them
		[_queue addObjectsFromArray:files];
		return;
	}
	[_queue addObjectsFromArray:files];
	_queueGeneration = _generation;
	_queueInserted	 = NO;
	_failedNames	 = [NSMutableArray array];
	_failure		 = nil;
	if (brs_editor_cursor_save(_editor, MIN(position, brs_editor_length(_editor)), &_queueCursor) < 0) {
		[self abandonQueue];
		return;
	}
	[self scheduleNext];
}

- (void)scheduleNext {
	BRSAttachmentFile *f = _queue.firstObject;
	if (!f) {
		[self finishQueue];
		return;
	}
	NSNumber *size = [NSFileManager.defaultManager attributesOfItemAtPath:f.path error:NULL][NSFileSize];
	double delay   = 0;
	if (size.unsignedLongLongValue >= kLargeFile && self.window)
		// the sheet slides in on the main thread: it is down before the encryption blocks it
		delay = [self showProgressFor:f] ? 0.3 : 0.05;
	__weak BRSAttachmentPresenter *weak = self;
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delay * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
	  [weak attachNext];
	});
}

- (void)attachNext {
	BRSAttachmentFile *f = _queue.firstObject;
	if (!f || _waitingForComposition)
		return;
	// another note, or this one went read-only (the trash): the rest is not attached
	if (_queueGeneration != _generation || !self.canEdit) {
		[self abandonQueue];
		return;
	}
	// the link would come as a remote edit in the middle of a composition (docs/api.md §8): wait
	// for it to end
	if (_textView.hasMarkedText) {
		_waitingForComposition = YES;
		[self performSelector:@selector(checkComposition) withObject:nil afterDelay:0.5];
		return;
	}
	[_queue removeObjectAtIndex:0];
	[self attach:f];
	if (f.temporary)
		[NSFileManager.defaultManager removeItemAtPath:f.path.stringByDeletingLastPathComponent error:NULL];
	[self scheduleNext];
}

- (void)attach:(BRSAttachmentFile *)f {
	brs_editor_t *ed = _editor;
	size_t pos		 = 0;
	if (brs_editor_cursor_pos(ed, &_queueCursor, &pos) < 0)
		pos = brs_editor_length(ed);
	size_t len			= brs_editor_length(ed);
	pos					= MIN(pos, len);
	BRSImageInfo *image = [f.mime hasPrefix:@"image/"] ? BRSImageInfoForFile(f.path) : nil;
	uint32_t w = (uint32_t)MIN(image.width, (NSUInteger)UINT32_MAX), h = (uint32_t)MIN(image.height, (NSUInteger)UINT32_MAX);
	brs_editor_break_undo(ed);
	int rc = brs_editor_attach(ed, pos, f.path.fileSystemRepresentation, f.name.UTF8String, f.mime.UTF8String, image.thumbnail.bytes,
			image.thumbnail.length, w, h);
	if (rc < 0) {
		[_failedNames addObject:f.name];
		_failure = BRSErrorMake(rc);
		return;
	}
	brs_editor_break_undo(ed);
	// the link came through the remote-edit callback at pos: the next one goes after it
	size_t after = pos + (brs_editor_length(ed) - len);
	brs_editor_cursor_save(ed, after, &_queueCursor);
	_queueInserted = YES;
	[self takeRefs];
}

- (void)compositionDidEnd:(NSNotification *)note {
	[self checkComposition];
}

// resumes the queue once the composition is over (also polled, should the notification not come)
- (void)checkComposition {
	if (!_waitingForComposition)
		return;
	[NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(checkComposition) object:nil];
	if (_textView.hasMarkedText && _queueGeneration == _generation) {
		[self performSelector:@selector(checkComposition) withObject:nil afterDelay:0.5];
		return;
	}
	_waitingForComposition = NO;
	[self attachNext];
}

- (void)finishQueue {
	[self hideProgress];
	brs_editor_t *ed = _editor;
	if (_queueInserted && _queueGeneration == _generation && ed) {
		size_t pos = 0;
		if (brs_editor_cursor_pos(ed, &_queueCursor, &pos) >= 0 && pos <= _textView.textStorage.length) {
			[_textView setSelectedRange:NSMakeRange(pos, 0)];
			[_textView scrollRangeToVisible:NSMakeRange(pos, 0)];
		}
		[_library noteDidEdit];
		if (self.noteDidChange)
			self.noteDidChange();
	}
	if (_failedNames.count) {
		NSString *title =
				_failedNames.count == 1
						? [NSString stringWithFormat:NSLocalizedStringFromTable(@"“%@” could not be attached.", @"Attachments", nil),
								  _failedNames[0]]
						: NSLocalizedStringFromTable(@"Some files could not be attached.", @"Attachments", nil);
		[self showError:_failure title:title];
	}
	_failedNames = nil;
}

- (void)removeTemporaryFiles {
	for (BRSAttachmentFile *f in _queue)
		if (f.temporary)
			[NSFileManager.defaultManager removeItemAtPath:f.path.stringByDeletingLastPathComponent error:NULL];
}

// the note went away (closed, another one shown): the rest is not attached
- (void)abandonQueue {
	[self removeTemporaryFiles];
	[_queue removeAllObjects];
	_waitingForComposition = NO;
	[NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(checkComposition) object:nil];
	_failedNames = nil;
	[self hideProgress];
}

// YES if the sheet was not shown before
- (BOOL)showProgressFor:(BRSAttachmentFile *)f {
	NSWindow *window = self.window;
	if (!window)
		return NO;
	NSString *text = [NSString stringWithFormat:NSLocalizedStringFromTable(@"Attaching “%@”…", @"Attachments", nil), f.name];
	if (_progressSheet) {
		_progressLabel.stringValue = text;
		[_progressSheet displayIfNeeded];
		return NO;
	}
	NSPanel *sheet			  = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 360, 84)
														   styleMask:NSWindowStyleMaskTitled
															 backing:NSBackingStoreBuffered
															   defer:YES];
	NSTextField *label		  = [NSTextField labelWithString:text];
	label.lineBreakMode		  = NSLineBreakByTruncatingMiddle;
	label.frame				  = NSMakeRect(20, 46, 320, 18);
	NSProgressIndicator *bar  = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(20, 20, 320, 16)];
	bar.indeterminate		  = YES;
	bar.style				  = NSProgressIndicatorStyleBar;
	bar.usesThreadedAnimation = YES; // keeps moving while the main thread encrypts
	[sheet.contentView addSubview:label];
	[sheet.contentView addSubview:bar];
	[bar startAnimation:nil];
	_progressSheet = sheet;
	_progressLabel = label;
	[window beginSheet:sheet completionHandler:nil];
	return YES;
}

- (void)hideProgress {
	if (!_progressSheet)
		return;
	[_progressSheet.sheetParent endSheet:_progressSheet];
	[_progressSheet orderOut:nil];
	_progressSheet = nil;
	_progressLabel = nil;
}

@end
