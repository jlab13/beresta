#import "Attachments/BRSAttachmentPresenter.h"

#import <Photos/Photos.h>
#import <QuickLook/QuickLook.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#import "Attachments/BRSAttachmentImport.h"
#import "Attachments/BRSAttachmentSources.h"
#import "Attachments/BRSAttachmentView.h"
#import "Editor/BRSEditorLayoutManager.h"

#define T(s) NSLocalizedStringFromTable(s, @"Attachments", nil)

static const CGFloat kMaxImageHeight	 = 640; // a tall screenshot does not push the text a screen away
static const CGFloat kChipWidth			 = 320;
static const CGFloat kChipHeight		 = 48; // grows with Dynamic Type
static const CGFloat kPlaceholderWidth	 = 240;
static const CGFloat kPlaceholderHeight	 = 160;
static const CGFloat kMinWidth			 = 24;
static const CGFloat kGapAbove			 = 4;		 // between the box and the line above
static const uint64_t kLargeFile		 = 16 << 20; // attaching or decrypting this much shows progress first
static const NSUInteger kFullImagePixels = 2048;	 // a picture drawn sharper than its thumbnail


/* ==== an attachment link in the text ==== */

@interface BRSAttachmentRef : NSObject {
  @public
	NSRange range;
	NSString *aid;
	BOOL image;
	CGSize size; // of the box, as laid out last; zero until then
	BRSAttachmentView *view;
}
@end

@implementation BRSAttachmentRef
@end


/* ==== what the library says of an attachment ==== */

@interface BRSAttachmentInfo : NSObject
@property(nullable) BRSAttachment *attachment; // nil: not known here yet (another device's)
@property(nullable) UIImage *thumbnail;
@property(nullable) UIImage *full; // decoded from the file, sharper than the thumbnail
@property BOOL loadingFull;
@end

@implementation BRSAttachmentInfo
@end


/* ==== Quick Look ==== */

@interface BRSPreviewItem : NSObject <QLPreviewItem>
@property(nonatomic, nullable) NSURL *previewItemURL;
@property(nonatomic, nullable) NSString *previewItemTitle;
@property(copy) NSString *aid;
@property BOOL resolved; // the URL was asked for (a named copy made)
@end

@implementation BRSPreviewItem
@end


@interface BRSAttachmentPresenter () <NSLayoutManagerDelegate, UITextDropDelegate, UIContextMenuInteractionDelegate,
		UIDragInteractionDelegate, QLPreviewControllerDataSource, QLPreviewControllerDelegate, BRSAttachmentViewOwner>
@end

@implementation BRSAttachmentPresenter {
	BRSLibrary *_library;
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
	NSUInteger _loading; // pickers, pastes and drops still giving their files
	UIView *_progress;
	UILabel *_progressLabel;

	BOOL _placing, _placeAgain;

	NSArray<BRSPreviewItem *> *_previewItems;

	// pictures decrypted to be drawn sharper than their thumbnails, one per turn
	NSMutableArray<NSString *> *_toDecrypt;
	BOOL _decrypting;
}

// where the named copies for other apps go: decrypted files, so they never outlive the app for long
+ (NSString *)copiesDirectory {
	return [NSTemporaryDirectory() stringByAppendingPathComponent:@"Beresta Open"];
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	if (!(self = [super init]))
		return nil;
	_library = library;
	_refs	 = [NSMutableArray array];
	_broken	 = [NSMutableArray array];
	_infos	 = [NSMutableDictionary dictionary];
	_queue	 = [NSMutableArray array];
	// copies and pasted files of an earlier run: the first presenter (at launch) removes them,
	// before anything of this run is there
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  [NSFileManager.defaultManager removeItemAtPath:BRSAttachmentPresenter.copiesDirectory error:NULL];
	  [NSFileManager.defaultManager removeItemAtPath:BRSPastedFilesDirectory() error:NULL];
	});
	NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
	[nc addObserver:self selector:@selector(libraryDidChange:) name:BRSLibraryDidChangeNotification object:library];
	[nc addObserver:self selector:@selector(compositionDidEnd:) name:BRSLibraryCompositionDidEndNotification object:library];
	return self;
}

- (void)dealloc {
	[NSNotificationCenter.defaultCenter removeObserver:self];
	[NSObject cancelPreviousPerformRequestsWithTarget:self];
	UITextView *tv = _textView;
	if (tv.layoutManager.delegate == self)
		tv.layoutManager.delegate = nil;
	if (tv.textDropDelegate == self)
		tv.textDropDelegate = nil;
	for (BRSAttachmentRef *r in _refs)
		[r->view removeFromSuperview];
	[self removeTemporaryFiles];
}

- (void)setTextView:(UITextView *)textView {
	UITextView *old = _textView;
	if (textView == old)
		return;
	NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
	if (old) {
		if (old.layoutManager.delegate == self)
			old.layoutManager.delegate = nil;
		if (old.textDropDelegate == self)
			old.textDropDelegate = nil;
		[nc removeObserver:self name:NSTextStorageDidProcessEditingNotification object:old.textStorage];
	}
	for (BRSAttachmentRef *r in _refs) {
		[r->view removeFromSuperview];
		r->view = nil;
	}
	_textView = textView;
	if (!textView)
		return;
	textView.layoutManager.delegate = self;
	textView.textDropDelegate		= self;
	// the text view takes the drops of the types it is configured to paste: files, images and
	// links of attachments too (the delegate then decides; ⌘V and the edit menu still go
	// through paste:)
	UIPasteConfiguration *paste = textView.pasteConfiguration ?: [[UIPasteConfiguration alloc] init];
	[paste addAcceptableTypeIdentifiers:@[ BRSAttachmentLinkPasteboardType, UTTypeItem.identifier ]];
	textView.pasteConfiguration = paste;
	[nc addObserver:self
			selector:@selector(textDidProcessEditing:)
				name:NSTextStorageDidProcessEditingNotification
			  object:textView.textStorage];
	for (BRSAttachmentRef *r in _refs)
		[self configure:r];
	[self placeViews];
}

- (void)setEditor:(brs_editor_t *)editor {
	if (editor == _editor)
		return;
	_editor = editor;
	_generation++;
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

- (BRSAttachmentRef *)refForView:(UIView *)view {
	for (BRSAttachmentRef *r in _refs)
		if (r->view == view)
			return r;
	return nil;
}

- (NSRange)attachmentRangeAtIndex:(NSUInteger)index {
	BRSAttachmentRef *r = [self refAtIndex:index];
	return r ? r->range : NSMakeRange(NSNotFound, 0);
}

- (CGRect)frameOfAttachmentAtIndex:(NSUInteger)index {
	BRSAttachmentRef *r = [self refAtIndex:index];
	return r && r->view && !r->view.hidden ? r->view.frame : CGRectZero;
}

// an insertion point inside a link goes to its nearer edge
- (NSUInteger)indexOutsideAttachments:(NSUInteger)index {
	BRSAttachmentRef *r = [self refAtIndex:index];
	if (!r || index == r->range.location)
		return index;
	return index - r->range.location <= NSMaxRange(r->range) - index ? r->range.location : NSMaxRange(r->range);
}

// the text of a link as it is in the view
- (NSString *)linkText:(BRSAttachmentRef *)r {
	NSString *text = _textView.textStorage.string;
	return NSMaxRange(r->range) <= text.length ? [text substringWithRange:r->range] : nil;
}

// glyphs and layout of a range again (clamped to the text)
- (void)invalidateRange:(NSRange)range glyphs:(BOOL)glyphs {
	UITextView *tv = _textView;
	NSUInteger len = tv.textStorage.length;
	range		   = NSIntersectionRange(range, NSMakeRange(0, len));
	if (!tv || !range.length)
		return;
	NSLayoutManager *lm = tv.layoutManager;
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

static NSString *refKey(NSRange range, NSString *aid, BOOL image) {
	return [NSString stringWithFormat:@"%lu:%lu:%@:%d", (unsigned long)range.location, (unsigned long)range.length, aid, image];
}

- (void)updateWithRefs:(const struct brs_attachment_ref_t *)refs count:(size_t)n {
	NSUInteger len = _textView.textStorage.length;
	// the links still where they were keep their views and glyphs: only what changed is laid out again
	NSMutableDictionary<NSString *, BRSAttachmentRef *> *old = [NSMutableDictionary dictionaryWithCapacity:_refs.count];
	for (BRSAttachmentRef *r in _refs)
		old[refKey(r->range, r->aid, r->image)] = r;
	NSMutableArray<BRSAttachmentRef *> *next = [NSMutableArray arrayWithCapacity:n];
	NSMutableArray<NSValue *> *dirty		 = [NSMutableArray array];
	NSUInteger end							 = 0;
	for (size_t i = 0; refs && i < n; i++) {
		const struct brs_attachment_ref_t *c = &refs[i];
		NSString *aid						 = c->id ? [NSString stringWithUTF8String:c->id] : nil;
		if (!aid.length || c->end <= c->start || c->end > len || c->start < end)
			continue;
		NSRange range		= NSMakeRange(c->start, c->end - c->start);
		NSString *key		= refKey(range, aid, c->image);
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
			info.thumbnail = [UIImage imageWithContentsOfFile:info.attachment.thumbPath];
		_infos[aid] = info;
	}
	return info;
}

// how a link shows: an image's picture, a PDF's first page (when it came with one), else a chip
- (BRSAttachmentViewKind)kindOf:(BRSAttachmentRef *)r {
	if (r->image)
		return BRSAttachmentViewImage;
	BRSAttachmentInfo *info = [self infoFor:r->aid];
	BRSAttachment *a		= info.attachment;
	if (info.thumbnail && a.width && a.height && [a.mime isEqualToString:@"application/pdf"])
		return BRSAttachmentViewPage;
	return BRSAttachmentViewChip;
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
		now.thumbnail = [UIImage imageWithContentsOfFile:a.thumbPath];
	// a picture made from the file stays as long as it is the same file
	now.full	= was.full;
	_infos[aid] = now;
	BOOL resize = !was.attachment != !a || was.attachment.width != a.width || was.attachment.height != a.height ||
				  !was.thumbnail != !now.thumbnail;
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
	NSString *link = [self linkText:r];
	if (!link)
		return @"";
	NSRange open = [link rangeOfString:@"["], close = [link rangeOfString:@"]"];
	if (open.location == NSNotFound || close.location == NSNotFound || close.location <= open.location)
		return @"";
	return [link substringWithRange:NSMakeRange(NSMaxRange(open), close.location - NSMaxRange(open))];
}

- (void)configure:(BRSAttachmentRef *)r {
	UITextView *tv = _textView;
	if (!tv)
		return;
	BRSAttachmentView *v = r->view;
	if (!v) {
		v		 = [[BRSAttachmentView alloc] initWithFrame:CGRectZero];
		v.owner	 = self;
		v.hidden = YES; // until it is laid out
		[v addInteraction:[[UIContextMenuInteraction alloc] initWithDelegate:self]];
		// dragged to another place of the note, another note, another app or window
		[v addInteraction:[[UIDragInteraction alloc] initWithDelegate:self]];
		r->view = v;
		[tv addSubview:v];
	}
	v.attachmentID			= r->aid;
	BRSAttachmentInfo *info = [self infoFor:r->aid];
	BRSAttachment *a		= info.attachment;
	if (!a) {
		NSString *name = [self linkNameOf:r];
		v.kind		   = r->image ? BRSAttachmentViewImage : BRSAttachmentViewChip;
		v.state		   = BRSAttachmentViewUnknown;
		v.name		   = name.length ? name : T(@"Attachment");
		v.detail	   = T(@"Waiting for sync");
		v.picture	   = nil;
		v.symbol	   = nil;
		return;
	}
	NSString *size = [NSByteCountFormatter stringFromByteCount:(long long)a.size countStyle:NSByteCountFormatterCountStyleFile];
	v.kind		   = [self kindOf:r];
	v.state		   = a.local ? BRSAttachmentViewReady : BRSAttachmentViewMissing;
	v.name		   = a.name.length ? a.name : [self linkNameOf:r];
	v.detail	   = a.local ? size : [NSString stringWithFormat:@"%@ — %@", size, T(@"Not downloaded yet")];
	v.symbol	   = BRSSymbolForFile(a.name, a.mime);
	v.picture	   = v.kind == BRSAttachmentViewChip ? nil : (info.full ?: info.thumbnail);
	if (v.kind != BRSAttachmentViewChip)
		[self loadFullImage:info forWidth:r->size.width from:nil then:nil];
}

- (CGFloat)displayScale {
	CGFloat scale = _textView.traitCollection.displayScale;
	return scale > 0 ? scale : 3;
}

// the thumbnail (~400 px) is blurry across a phone's width: from the file (decrypted for another
// reason, or one just attached) a sharper picture is made off the main thread. Then is called
// when it is done (or at once if nothing is to be done)
- (void)loadFullImage:(BRSAttachmentInfo *)info forWidth:(CGFloat)width from:(NSString *)source then:(void (^)(void))then {
	BRSAttachment *a = info.attachment;
	NSString *path	 = source ?: (a.cached ? a.path : nil);
	CGFloat pixels	 = info.thumbnail ? info.thumbnail.size.width * info.thumbnail.scale : 0;
	CGFloat wanted	 = width * self.displayScale;
	BOOL page		 = [a.mime isEqualToString:@"application/pdf"];
	// an image no larger than its thumbnail has nothing sharper to give
	BOOL enough = pixels >= wanted || (!page && a.width && pixels >= a.width);
	if (!path && !info.full && !info.loadingFull && width > 0 && !enough && a.local && a.size < kLargeFile) {
		// not decrypted yet: on a phone's screen the thumbnail is blurry across the width, so a
		// picture that is here and not large is decrypted to be drawn (docs/ui.md §5.10, iOS)
		[self decryptForDisplay:a.attachmentID];
		if (then)
			then();
		return;
	}
	if (info.full || info.loadingFull || !path || width <= 0 || enough) {
		if (then)
			then();
		return;
	}
	info.loadingFull					= YES;
	CGFloat aspect						= a.width && a.height ? (CGFloat)MAX(a.width, a.height) / a.width : 1;
	NSUInteger max						= (NSUInteger)MIN((CGFloat)kFullImagePixels, ceil(wanted * MAX(1, aspect)));
	NSString *aid						= a.attachmentID;
	__weak BRSAttachmentPresenter *weak = self;
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
	  CGImageRef cg	 = BRSCreateDownsampledImage(path, max);
	  UIImage *image = cg ? [UIImage imageWithCGImage:cg] : nil;
	  if (cg)
		  CGImageRelease(cg);
	  dispatch_async(dispatch_get_main_queue(), ^{
		info.loadingFull			   = NO;
		info.full					   = image;
		BRSAttachmentPresenter *strong = weak;
		if (image && strong && strong->_infos[aid] == info)
			for (BRSAttachmentRef *r in strong->_refs)
				if ([r->aid isEqualToString:aid] && r->view.kind != BRSAttachmentViewChip)
					r->view.picture = image;
		if (then)
			then();
	  });
	});
}


- (void)decryptForDisplay:(NSString *)aid {
	if (!_toDecrypt)
		_toDecrypt = [NSMutableArray array];
	if ([_toDecrypt containsObject:aid])
		return;
	[_toDecrypt addObject:aid];
	[self decryptNextForDisplay];
}

// one file per turn of the run loop, so a note of many pictures does not hold the typing
- (void)decryptNextForDisplay {
	if (_decrypting || !_toDecrypt.count)
		return;
	_decrypting							= YES;
	__weak BRSAttachmentPresenter *weak = self;
	dispatch_async(dispatch_get_main_queue(), ^{
	  BRSAttachmentPresenter *strong = weak;
	  if (!strong)
		  return;
	  strong->_decrypting = NO;
	  NSString *aid		  = strong->_toDecrypt.firstObject;
	  [strong->_toDecrypt removeObjectAtIndex:0];
	  [strong sharpenAttachment:aid];
	  [strong decryptNextForDisplay];
	});
}

- (void)sharpenAttachment:(NSString *)aid {
	BRSAttachmentInfo *info = _infos[aid];
	BRSAttachmentRef *ref	= nil;
	for (BRSAttachmentRef *r in _refs)
		if ([r->aid isEqualToString:aid] && r->view.kind != BRSAttachmentViewChip)
			ref = r;
	// gone from the note, or sharp already
	if (!info.attachment || !ref || info.full || info.loadingFull)
		return;
	NSString *path = [_library openAttachment:aid error:NULL];
	if (path)
		[self loadFullImage:info forWidth:ref->size.width from:path then:nil];
}


/* ==== the size of a box ==== */

- (CGSize)sizeForRef:(BRSAttachmentRef *)r available:(CGFloat)available {
	available				   = floor(MAX(available, kMinWidth));
	BRSAttachmentViewKind kind = [self kindOf:r];
	if (kind == BRSAttachmentViewChip) {
		CGFloat h = [[UIFontMetrics metricsForTextStyle:UIFontTextStyleSubheadline] scaledValueForValue:kChipHeight
																		  compatibleWithTraitCollection:_textView.traitCollection];
		return CGSizeMake(MIN(kChipWidth, available), round(MIN(h, 2 * kChipHeight)));
	}
	BRSAttachment *a = [self infoFor:r->aid].attachment;
	CGFloat w = a.width, h = a.height;
	if (w < 1 || h < 1)
		return CGSizeMake(MIN(kPlaceholderWidth, available), kPlaceholderHeight);
	CGFloat scale = MIN(1.0, MIN(available / w, kMaxImageHeight / h));
	return CGSizeMake(MAX(1, round(w * scale)), MAX(1, round(h * scale)));
}


/* ==== the layout manager: the link's characters give one glyph, as big as the box ==== */

// (it is the editor's layout manager's only delegate: the formatted view's glyphs and hidden
// lines are decided here too, by BRSEditorLayoutManager's functions)

- (NSUInteger)layoutManager:(NSLayoutManager *)lm
		shouldGenerateGlyphs:(const CGGlyph *)glyphs
				  properties:(const NSGlyphProperty *)props
			characterIndexes:(const NSUInteger *)charIndexes
						font:(UIFont *)font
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

- (CGRect)layoutManager:(NSLayoutManager *)lm
		boundingBoxForControlGlyphAtIndex:(NSUInteger)glyphIndex
						 forTextContainer:(NSTextContainer *)tc
					 proposedLineFragment:(CGRect)proposed
							glyphPosition:(CGPoint)position
						   characterIndex:(NSUInteger)charIndex {
	BRSAttachmentRef *r = [self refAtIndex:charIndex];
	if (!r || r->range.location != charIndex) {
		// another control character the text system made whitespace: as wide as a space
		UIFont *font = [lm.textStorage attribute:NSFontAttributeName atIndex:charIndex effectiveRange:NULL] ?: [UIFont systemFontOfSize:17];
		return CGRectMake(position.x, position.y, [@" " sizeWithAttributes:@{NSFontAttributeName : font}].width, 0);
	}
	// the room left on the line (position.x counts from inside the padding): a box after text on
	// its line gets narrower, never past the edge
	CGFloat available = proposed.size.width - 2 * tc.lineFragmentPadding - position.x;
	r->size			  = [self sizeForRef:r available:available];
	return CGRectMake(position.x, position.y, r->size.width, r->size.height);
}

// a line with a box is as tall as the box: its baseline goes down to the box's bottom
- (BOOL)layoutManager:(NSLayoutManager *)lm
		shouldSetLineFragmentRect:(inout CGRect *)rect
			 lineFragmentUsedRect:(inout CGRect *)usedRect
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
	UITextView *tv = _textView;
	if (!tv)
		return;
	NSLayoutManager *lm = tv.layoutManager;
	NSUInteger len		= lm.textStorage.length;
	NSUInteger unlaid	= lm.hasNonContiguousLayout ? NSUIntegerMax : lm.firstUnlaidCharacterIndex;
	CGPoint origin		= CGPointMake(tv.textContainerInset.left, tv.textContainerInset.top);
	for (BRSAttachmentRef *r in _refs) {
		BRSAttachmentView *v = r->view;
		if (!v)
			continue;
		CGRect lf	 = CGRectZero;
		NSUInteger g = 0;
		if (NSMaxRange(r->range) <= len && r->range.location < unlaid && r->size.width > 0) {
			g  = [lm glyphIndexForCharacterAtIndex:r->range.location];
			lf = [lm lineFragmentRectForGlyphAtIndex:g effectiveRange:NULL withoutAdditionalLayout:YES];
		}
		if (CGRectIsEmpty(lf)) {
			v.hidden = YES;
			continue;
		}
		CGPoint at = [lm locationForGlyphAtIndex:g];
		// on whole points, the box's size kept (CGRectIntegral would grow it by one)
		CGRect frame = CGRectMake(round(origin.x + lf.origin.x + at.x), round(origin.y + lf.origin.y + at.y - r->size.height),
				r->size.width, r->size.height);
		if (!CGRectEqualToRect(frame, v.frame)) {
			v.frame = frame;
			if (v.kind != BRSAttachmentViewChip)
				[self loadFullImage:[self infoFor:r->aid] forWidth:r->size.width from:nil then:nil];
		}
		v.hidden = NO;
	}
}

- (void)selectionDidChange {
	[self updateSelection];
}

- (void)updateSelection {
	NSRange sel = _textView.selectedRange;
	for (BRSAttachmentRef *r in _refs)
		r->view.selected = sel.length && NSIntersectionRange(sel, r->range).length;
}

- (NSArray *)attachmentAccessibilityElements {
	NSMutableArray *views = [NSMutableArray array];
	for (BRSAttachmentRef *r in _refs)
		if (r->view && !r->view.hidden)
			[views addObject:r->view];
	return views;
}


/* ==== taps ==== */

- (BOOL)tapAtCharacterIndex:(NSUInteger)index {
	BRSAttachmentRef *r = [self refAtIndex:index];
	if (!r || !r->view || r->view.hidden)
		return NO;
	[self quickLookRef:r];
	return YES;
}

- (void)activateAttachmentView:(BRSAttachmentView *)view {
	BRSAttachmentRef *r = [self refForView:view];
	if (r)
		[self quickLookRef:r];
}


/* ==== presenting ==== */

// the view controller to present from: the editor's, or what it presents now
- (UIViewController *)host {
	UIResponder *r = _textView;
	while (r && ![r isKindOfClass:UIViewController.class])
		r = r.nextResponder;
	UIViewController *vc = (UIViewController *)r;
	if (!vc.viewIfLoaded.window)
		return nil;
	while (vc.presentedViewController && !vc.presentedViewController.isBeingDismissed)
		vc = vc.presentedViewController;
	return vc;
}

- (void)showError:(NSError *)error title:(NSString *)title {
	_failure			 = error;
	UIViewController *vc = self.host;
	if (!vc)
		return; // nowhere to show it (tests); kept in _failure
	UIAlertController *alert = [UIAlertController alertControllerWithTitle:title
																   message:error.localizedDescription ?: @""
															preferredStyle:UIAlertControllerStyleAlert];
	[alert addAction:[UIAlertAction actionWithTitle:NSLocalizedStringFromTable(@"OK", @"Editor", nil)
											  style:UIAlertActionStyleDefault
											handler:nil]];
	[vc presentViewController:alert animated:YES completion:nil];
}

// the decrypted file of an attachment; a large one is decrypted on the next turn, after a spinner
- (void)withFileOf:(BRSAttachmentRef *)r then:(void (^)(NSString *path, BRSAttachment *a))block {
	NSString *aid = r->aid;
	[self refreshAttachment:aid];
	BRSAttachment *a = [self infoFor:aid].attachment;
	NSString *title	 = T(@"The attachment could not be opened.");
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
	[CATransaction flush];
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC), dispatch_get_main_queue(), decrypt);
}

// copies a day old: the app that took one has long read it by then
- (void)removeOldCopies {
	NSFileManager *fm = NSFileManager.defaultManager;
	NSString *root	  = BRSAttachmentPresenter.copiesDirectory;
	NSDate *limit	  = [NSDate dateWithTimeIntervalSinceNow:-24 * 3600];
	for (NSString *name in [fm contentsOfDirectoryAtPath:root error:NULL]) {
		NSString *dir = [root stringByAppendingPathComponent:name];
		NSDate *made  = [fm attributesOfItemAtPath:dir error:NULL].fileModificationDate;
		if (made && [made compare:limit] == NSOrderedAscending)
			[fm removeItemAtPath:dir error:NULL];
	}
}

// a copy named as the attachment (the cache names files by id), for Quick Look and other apps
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

// the named copy of an attachment that is here (decrypted now unless cached)
- (NSURL *)namedCopyOfAttachment:(NSString *)aid error:(NSError **)error {
	BRSAttachment *a = [_library attachmentWithID:aid error:error];
	if (!a)
		return nil;
	if (!a.local) {
		if (error)
			*error = BRSErrorMake(BRS_ERR_MISSING);
		return nil;
	}
	NSString *path = a.cached && a.path && [NSFileManager.defaultManager fileExistsAtPath:a.path]
							 ? a.path
							 : [_library openAttachment:aid error:error];
	return path ? [self namedCopyOf:path attachment:a error:error] : nil;
}


/* ==== Quick Look ==== */

- (void)quickLookRef:(BRSAttachmentRef *)r {
	[self withFileOf:r
				then:^(NSString *path, BRSAttachment *a) {
				  [self showPreviewOf:r path:path attachment:a];
				}];
}

- (void)showPreviewOf:(BRSAttachmentRef *)r path:(NSString *)path attachment:(BRSAttachment *)a {
	UIViewController *host = self.host;
	if (!host || ![_refs containsObject:r])
		return;
	NSError *error = nil;
	NSURL *url	   = [self namedCopyOf:path attachment:a error:&error];
	if (!url) {
		[self showError:error title:T(@"The attachment could not be opened.")];
		return;
	}
	// a swipe goes to the note's other attachments that are here and quick to open (a large one
	// not decrypted yet would hold the swipe)
	NSMutableArray<BRSPreviewItem *> *items = [NSMutableArray array];
	NSInteger current						= 0;
	for (BRSAttachmentRef *o in _refs) {
		BRSPreviewItem *item = [BRSPreviewItem new];
		item.aid			 = o->aid;
		if (o == r) {
			current				  = (NSInteger)items.count;
			item.previewItemURL	  = url;
			item.previewItemTitle = a.name;
			item.resolved		  = YES;
		} else {
			BRSAttachment *oa = [self infoFor:o->aid].attachment;
			if (!oa.local || !(oa.cached || oa.size < kLargeFile))
				continue;
			item.previewItemTitle = oa.name;
		}
		[items addObject:item];
	}
	_previewItems					= items;
	QLPreviewController *ql			= [[QLPreviewController alloc] init];
	ql.dataSource					= self;
	ql.delegate						= self;
	ql.currentPreviewItemIndex		= current;
	ql.view.accessibilityIdentifier = @"quickLook";
	[host presentViewController:ql animated:YES completion:nil];
}

- (NSInteger)numberOfPreviewItemsInPreviewController:(QLPreviewController *)controller {
	return (NSInteger)_previewItems.count;
}

- (id<QLPreviewItem>)previewController:(QLPreviewController *)controller previewItemAtIndex:(NSInteger)index {
	if (index < 0 || index >= (NSInteger)_previewItems.count)
		return [BRSPreviewItem new];
	BRSPreviewItem *item = _previewItems[(NSUInteger)index];
	if (!item.resolved) {
		// small or decrypted already: at once
		item.resolved		= YES;
		item.previewItemURL = [self namedCopyOfAttachment:item.aid error:NULL];
	}
	return item;
}

// the zoom starts and ends at the attachment in the text
- (UIView *)previewController:(QLPreviewController *)controller transitionViewForPreviewItem:(id<QLPreviewItem>)item {
	NSString *aid = [(BRSPreviewItem *)item aid];
	for (BRSAttachmentRef *r in _refs)
		if ([r->aid isEqualToString:aid] && r->view.window && !r->view.hidden)
			return r->view;
	return nil;
}

- (void)previewControllerDidDismiss:(QLPreviewController *)controller {
	_previewItems = nil;
}


/* ==== the context menu ==== */

- (UIContextMenuConfiguration *)contextMenuInteraction:(UIContextMenuInteraction *)interaction
						configurationForMenuAtLocation:(CGPoint)location {
	BRSAttachmentRef *r = [self refForView:interaction.view];
	if (!r)
		return nil;
	__weak BRSAttachmentPresenter *weak = self;
	return [UIContextMenuConfiguration configurationWithIdentifier:r->aid
												   previewProvider:nil
													actionProvider:^UIMenu *(NSArray<UIMenuElement *> *suggested) {
													  return [weak menuForRef:r];
													}];
}

- (UITargetedPreview *)previewOfView:(UIView *)view {
	if (![view isKindOfClass:BRSAttachmentView.class] || !view.window)
		return nil;
	UIPreviewParameters *p = [[UIPreviewParameters alloc] init];
	p.visiblePath		   = [(BRSAttachmentView *)view shape];
	p.backgroundColor	   = UIColor.clearColor;
	return [[UITargetedPreview alloc] initWithView:view parameters:p];
}

- (UITargetedPreview *)contextMenuInteraction:(UIContextMenuInteraction *)interaction
								configuration:(UIContextMenuConfiguration *)configuration
		highlightPreviewForItemWithIdentifier:(id<NSCopying>)identifier {
	return [self previewOfView:interaction.view];
}

- (UITargetedPreview *)contextMenuInteraction:(UIContextMenuInteraction *)interaction
								configuration:(UIContextMenuConfiguration *)configuration
		dismissalPreviewForItemWithIdentifier:(id<NSCopying>)identifier {
	return [self previewOfView:interaction.view];
}

- (UIAction *)action:(NSString *)title symbol:(NSString *)symbol enabled:(BOOL)enabled ref:(BRSAttachmentRef *)r do:(SEL)selector {
	__weak BRSAttachmentPresenter *weak = self;
	UIAction *a							= [UIAction actionWithTitle:title
															  image:[UIImage systemImageNamed:symbol]
														 identifier:nil
															handler:^(UIAction *action) {
									  BRSAttachmentPresenter *me = weak;
									  if (me && [me->_refs containsObject:r])
										  ((void (*)(id, SEL, id))[me methodForSelector:selector])(me, selector, r);
															}];
	// for UI tests: "attachment.quickLook" for quickLookRef:
	a.accessibilityIdentifier = [@"attachment."
			stringByAppendingString:[NSStringFromSelector(selector) stringByReplacingOccurrencesOfString:@"Ref:" withString:@""]];
	if (!enabled)
		a.attributes = UIMenuElementAttributesDisabled;
	return a;
}

- (UIMenu *)menuForRef:(BRSAttachmentRef *)r {
	if (![_refs containsObject:r])
		return nil;
	BOOL ready							   = r->view.state == BRSAttachmentViewReady;
	NSMutableArray<UIMenuElement *> *items = [NSMutableArray array];
	[items addObject:[self action:T(@"Quick Look") symbol:@"eye" enabled:ready ref:r do:@selector(quickLookRef:)]];
	[items addObject:[self action:T(@"Share") symbol:@"square.and.arrow.up" enabled:ready ref:r do:@selector(shareRef:)]];
	[items addObject:[self action:T(@"Copy") symbol:@"doc.on.doc" enabled:ready ref:r do:@selector(copyRef:)]];
	if (r->image)
		[items addObject:[self action:T(@"Save Image") symbol:@"square.and.arrow.down" enabled:ready ref:r do:@selector(saveImageRef:)]];
	[items addObject:[self action:T(@"Save to Files") symbol:@"folder" enabled:ready ref:r do:@selector(saveToFilesRef:)]];
	NSMutableArray<UIMenuElement *> *groups = [NSMutableArray arrayWithObject:[UIMenu menuWithTitle:@""
																							  image:nil
																						 identifier:nil
																							options:UIMenuOptionsDisplayInline
																						   children:items]];
	if (self.canEdit) {
		UIAction *del  = [self action:T(@"Delete") symbol:@"trash" enabled:YES ref:r do:@selector(deleteRef:)];
		del.attributes = UIMenuElementAttributesDestructive;
		[groups addObject:[UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline children:@[ del ]]];
	}
	return [UIMenu menuWithChildren:groups];
}

- (void)shareRef:(BRSAttachmentRef *)r {
	[self withFileOf:r
				then:^(NSString *path, BRSAttachment *a) {
				  NSError *error		 = nil;
				  NSURL *url			 = [self namedCopyOf:path attachment:a error:&error];
				  UIViewController *host = self.host;
				  if (!url) {
					  [self showError:error title:T(@"The attachment could not be opened.")];
					  return;
				  }
				  if (!host)
					  return;
				  UIActivityViewController *vc				  = [[UIActivityViewController alloc] initWithActivityItems:@[ url ]
																								  applicationActivities:nil];
				  vc.popoverPresentationController.sourceView = r->view.window ? r->view : self->_textView;
				  vc.popoverPresentationController.sourceRect = r->view.window ? r->view.bounds : CGRectZero;
				  [host presentViewController:vc animated:YES completion:nil];
				}];
}

- (void)copyRef:(BRSAttachmentRef *)r {
	NSString *link = [self linkText:r];
	[self withFileOf:r
				then:^(NSString *path, BRSAttachment *a) {
				  NSError *error = nil;
				  NSData *data	 = [NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:&error];
				  if (!data) {
					  [self showError:error title:T(@"The attachment could not be copied.")];
					  return;
				  }
				  // the file for other apps; the link for a note, which then shows the same attachment
				  NSMutableDictionary<NSString *, id> *item				= [NSMutableDictionary dictionary];
				  item[BRSTypeForAttachment(a.name, a.mime).identifier] = data;
				  if (link)
					  item[BRSAttachmentLinkPasteboardType] = [link dataUsingEncoding:NSUTF8StringEncoding];
				  [UIPasteboard.generalPasteboard setItems:@[ item ] options:@{}];
				}];
}

- (void)saveToFilesRef:(BRSAttachmentRef *)r {
	[self withFileOf:r
				then:^(NSString *path, BRSAttachment *a) {
				  NSError *error		 = nil;
				  NSURL *url			 = [self namedCopyOf:path attachment:a error:&error];
				  UIViewController *host = self.host;
				  if (!url) {
					  [self showError:error title:T(@"The attachment could not be saved.")];
					  return;
				  }
				  if (host)
					  [host presentViewController:[[UIDocumentPickerViewController alloc] initForExportingURLs:@[ url ] asCopy:YES]
										 animated:YES
									   completion:nil];
				}];
}

- (void)saveImageRef:(BRSAttachmentRef *)r {
	[self withFileOf:r
				then:^(NSString *path, BRSAttachment *a) {
				  NSError *error = nil;
				  NSURL *url	 = [self namedCopyOf:path attachment:a error:&error];
				  if (url)
					  [self addToPhotos:url name:a.name];
				  else
					  [self showError:error title:T(@"The image could not be saved.")];
				}];
}

// asks only for the right to add, not to read the library
- (void)addToPhotos:(NSURL *)url name:(NSString *)name {
	__weak BRSAttachmentPresenter *weak = self;
	void (^failed)(NSError *)			= ^(NSError *e) {
	  dispatch_async(dispatch_get_main_queue(), ^{
		[weak showError:e title:T(@"The image could not be saved.")];
	  });
	};
	void (^add)(void) = ^{
	  PHAssetResourceCreationOptions *o = [[PHAssetResourceCreationOptions alloc] init];
	  o.originalFilename				= name;
	  [[PHAssetCreationRequest creationRequestForAsset] addResourceWithType:PHAssetResourceTypePhoto fileURL:url options:o];
	};
	NSString *denied = T(@"Allow Beresta to add to your photos in Settings.");
	[PHPhotoLibrary requestAuthorizationForAccessLevel:PHAccessLevelAddOnly
											   handler:^(PHAuthorizationStatus status) {
												 if (status == PHAuthorizationStatusAuthorized || status == PHAuthorizationStatusLimited)
													 [PHPhotoLibrary.sharedPhotoLibrary performChanges:add
																					 completionHandler:^(BOOL success, NSError *e) {
																					   if (!success)
																						   failed(e);
																					 }];
												 else
													 failed([NSError errorWithDomain:BRSErrorDomain
																				code:BRS_ERR_INVALID
																			userInfo:@{NSLocalizedDescriptionKey : denied}]);
											   }];
}

- (void)deleteRef:(BRSAttachmentRef *)r {
	if (!self.canEdit)
		return;
	brs_editor_break_undo(_editor);
	[self replaceRange:r->range with:@""];
	brs_editor_break_undo(_editor);
}


/* ==== editing the text as the user ==== */

// a note shown and open to edits (not in the trash)
- (BOOL)canEdit {
	return _editor && _textView.isEditable;
}

// the change goes through the text view, as typing does: the editor tells the core
- (void)replaceRange:(NSRange)range with:(NSString *)text {
	UITextView *tv = _textView;
	if (!tv || NSMaxRange(range) > tv.textStorage.length)
		return;
	UITextPosition *a = [tv positionFromPosition:tv.beginningOfDocument offset:(NSInteger)range.location];
	UITextPosition *b = [tv positionFromPosition:tv.beginningOfDocument offset:(NSInteger)NSMaxRange(range)];
	UITextRange *tr	  = a && b ? [tv textRangeFromPosition:a toPosition:b] : nil;
	if (!tr)
		return;
	[tv replaceRange:tr withText:text];
	tv.selectedRange = NSMakeRange(MIN(range.location + text.length, tv.textStorage.length), 0);
}


/* ==== dragging out ==== */

- (NSArray<UIDragItem *> *)dragInteraction:(UIDragInteraction *)interaction itemsForBeginningSession:(id<UIDragSession>)session {
	BRSAttachmentRef *r = [self refForView:interaction.view];
	BRSAttachment *a	= r ? [self infoFor:r->aid].attachment : nil;
	NSString *link		= r ? [self linkText:r] : nil;
	if (!a.local || !link)
		return @[];
	NSItemProvider *p = [[NSItemProvider alloc] init];
	p.suggestedName	  = a.name;
	// another note of this app takes the link: the same attachment, no copy
	[p registerDataRepresentationForTypeIdentifier:BRSAttachmentLinkPasteboardType
										visibility:NSItemProviderRepresentationVisibilityOwnProcess
									   loadHandler:^NSProgress *(void (^done)(NSData *, NSError *)) {
										 done([link dataUsingEncoding:NSUTF8StringEncoding], nil);
										 return nil;
									   }];
	// another app the file, decrypted (on the main thread, as every call of the core) when it asks
	NSString *aid						= r->aid;
	__weak BRSAttachmentPresenter *weak = self;
	[p registerFileRepresentationForTypeIdentifier:BRSTypeForAttachment(a.name, a.mime).identifier
									   fileOptions:0
										visibility:NSItemProviderRepresentationVisibilityAll
									   loadHandler:^NSProgress *(void (^done)(NSURL *, BOOL, NSError *)) {
										 dispatch_async(dispatch_get_main_queue(), ^{
										   NSError *error = nil;
										   NSURL *url	  = [weak namedCopyOfAttachment:aid error:&error];
										   done(url, NO, url ? nil : error ?: BRSErrorMake(BRS_ERR_STATE));
										 });
										 return nil;
									   }];
	UIDragItem *item = [[UIDragItem alloc] initWithItemProvider:p];
	item.localObject = r; // dropped in this note: moved
	return @[ item ];
}

- (UITargetedDragPreview *)dragInteraction:(UIDragInteraction *)interaction
					 previewForLiftingItem:(UIDragItem *)item
								   session:(id<UIDragSession>)session {
	UIView *v = interaction.view;
	if (![v isKindOfClass:BRSAttachmentView.class] || !v.window)
		return nil;
	UIDragPreviewParameters *p = [[UIDragPreviewParameters alloc] init];
	p.visiblePath			   = [(BRSAttachmentView *)v shape];
	return [[UITargetedDragPreview alloc] initWithView:v parameters:p];
}


/* ==== dropping in ==== */

// a drop of files, images or attachments of Beresta, and no text (text drops are the text view's)
- (BOOL)isAttachmentDrop:(id<UIDropSession>)session {
	BOOL any = NO;
	for (UIDragItem *item in session.items) {
		NSItemProvider *p = item.itemProvider;
		if (!BRSItemProviderIsAttachmentLink(p) && !BRSItemProviderIsAttachment(p))
			return NO;
		any = YES;
	}
	return any;
}

// an attachment of this note dragged within it
- (BRSAttachmentRef *)localRefOf:(id<UIDropSession>)session {
	if (session.items.count != 1)
		return nil;
	id o = session.items.firstObject.localObject;
	return [o isKindOfClass:BRSAttachmentRef.class] && [_refs containsObject:o] ? o : nil;
}

- (UITextDropProposal *)textDroppableView:(UIView<UITextDroppable> *)view proposalForDrop:(id<UITextDropRequest>)drop {
	if (![self isAttachmentDrop:drop.dropSession])
		return drop.suggestedProposal;
	// nothing goes into the trash
	if (!self.canEdit)
		return [[UITextDropProposal alloc] initWithDropOperation:UIDropOperationForbidden];
	BOOL move			  = [self localRefOf:drop.dropSession] != nil;
	UITextDropProposal *p = [[UITextDropProposal alloc] initWithDropOperation:move ? UIDropOperationMove : UIDropOperationCopy];
	p.dropAction		  = UITextDropActionInsert;
	p.dropPerformer		  = UITextDropPerformerDelegate;
	return p;
}

- (void)textDroppableView:(UIView<UITextDroppable> *)view willPerformDrop:(id<UITextDropRequest>)drop {
	UITextView *tv = _textView;
	if (!tv || !self.canEdit || ![self isAttachmentDrop:drop.dropSession])
		return;
	NSInteger at		= [tv offsetFromPosition:tv.beginningOfDocument toPosition:drop.dropPosition];
	NSUInteger index	= [self indexOutsideAttachments:(NSUInteger)MAX(0, MIN(at, (NSInteger)tv.textStorage.length))];
	BRSAttachmentRef *r = [self localRefOf:drop.dropSession];
	if (r) {
		[self move:r to:index];
		return;
	}
	NSMutableArray<NSItemProvider *> *providers = [NSMutableArray array];
	for (UIDragItem *item in drop.dropSession.items)
		[providers addObject:item.itemProvider];
	brs_editor_break_undo(_editor);
	[self insertItemProviders:providers atPosition:index];
}

// an attachment dragged to another place of its note: one step of undo
- (void)move:(BRSAttachmentRef *)r to:(NSUInteger)index {
	NSRange range  = r->range;
	NSString *link = [self linkText:r];
	if (!link || (index >= range.location && index <= NSMaxRange(range)))
		return;
	brs_editor_break_undo(_editor);
	[self replaceRange:range with:@""];
	if (index > range.location)
		index -= range.length;
	[self replaceRange:NSMakeRange(index, 0) with:link];
	brs_editor_break_undo(_editor);
}


/* ==== inserting ==== */

- (BOOL)canInsertFromPasteboard:(UIPasteboard *)pasteboard {
	return self.canEdit && BRSPasteboardHasAttachments(pasteboard);
}

- (BOOL)isInserting {
	return _queue.count > 0 || _loading > 0;
}

- (BOOL)insertFromPasteboard:(UIPasteboard *)pasteboard atPosition:(NSUInteger)position {
	if (!self.canEdit)
		return NO;
	NSString *link = BRSAttachmentLinkFromPasteboard(pasteboard);
	if (link) {
		// a copied attachment: its link again, typed like any text, shows the same file
		[self replaceRange:NSMakeRange(MIN(position, _textView.textStorage.length), 0) with:link];
		return YES;
	}
	return [self insertItemProviders:pasteboard.itemProviders atPosition:position];
}

- (BOOL)insertItemProviders:(NSArray<NSItemProvider *> *)providers atPosition:(NSUInteger)position {
	if (!self.canEdit)
		return NO;
	NSMutableArray<NSItemProvider *> *links = [NSMutableArray array], *files = [NSMutableArray array];
	for (NSItemProvider *p in providers) {
		if (BRSItemProviderIsAttachmentLink(p))
			[links addObject:p];
		else if (BRSItemProviderIsAttachment(p))
			[files addObject:p];
	}
	if (!links.count && !files.count)
		return NO;
	// the items load on other threads: the place follows the edits made meanwhile
	brs_cursor_t cursor;
	BOOL anchored								 = brs_editor_cursor_save(_editor, MIN(position, brs_editor_length(_editor)), &cursor) >= 0;
	NSUInteger generation						 = _generation;
	NSMutableArray<NSString *> *texts			 = [NSMutableArray array];
	__block NSArray<BRSAttachmentFile *> *loaded = @[];
	__block NSUInteger folders					 = 0;
	__block NSError *failure					 = nil;
	dispatch_group_t group						 = dispatch_group_create();
	for (NSItemProvider *p in links) {
		dispatch_group_enter(group);
		[p loadDataRepresentationForTypeIdentifier:BRSAttachmentLinkPasteboardType
								 completionHandler:^(NSData *data, NSError *error) {
								   NSString *s = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : nil;
								   dispatch_async(dispatch_get_main_queue(), ^{
									 if (s.length)
										 [texts addObject:s];
									 dispatch_group_leave(group);
								   });
								 }];
	}
	if (files.count) {
		dispatch_group_enter(group);
		BRSLoadAttachmentFiles(files, ^(NSArray<BRSAttachmentFile *> *f, NSUInteger skipped, NSError *error) {
		  loaded  = f;
		  folders = skipped;
		  failure = error;
		  dispatch_group_leave(group);
		});
	}
	_loading++;
	dispatch_group_notify(group, dispatch_get_main_queue(), ^{
	  self->_loading--;
	  [self insertLinks:texts
				   files:loaded
				 folders:folders
				   error:failure
			  generation:generation
				  cursor:anchored ? &cursor : NULL
				position:position];
	});
	return YES;
}

// what a paste, a drop or a picker gave, if the note it was for is still shown and editable
// (another note may have the same editor pointer by now: the generation tells)
- (void)insertLinks:(NSArray<NSString *> *)links
			  files:(NSArray<BRSAttachmentFile *> *)files
			folders:(NSUInteger)folders
			  error:(NSError *)error
		 generation:(NSUInteger)generation
			 cursor:(const brs_cursor_t *)cursor
		   position:(NSUInteger)position {
	if (generation != _generation || !self.canEdit) {
		for (BRSAttachmentFile *f in files)
			if (f.temporary)
				[NSFileManager.defaultManager removeItemAtPath:f.path.stringByDeletingLastPathComponent error:NULL];
		return;
	}
	NSString *title = T(@"The file could not be attached.");
	if (folders)
		[self showError:[NSError errorWithDomain:BRSErrorDomain
											code:BRS_ERR_INVALID
										userInfo:@{NSLocalizedDescriptionKey : T(@"Folders cannot be attached.")}]
				  title:title];
	else if (!files.count && !links.count && error)
		[self showError:error title:title];
	size_t pos = position;
	if (cursor)
		brs_editor_cursor_pos(_editor, cursor, &pos);
	pos = MIN(pos, _textView.textStorage.length);
	if (links.count) {
		NSString *text = [links componentsJoinedByString:@""];
		[self replaceRange:NSMakeRange(pos, 0) with:text];
		pos += text.length;
	}
	if (files.count)
		[self insertFiles:files atPosition:pos];
	else if (self.noteDidChange)
		// nothing comes after: the editor validates its buttons again
		self.noteDidChange();
}

- (void)insertFiles:(NSArray<BRSAttachmentFile *> *)files atPosition:(NSUInteger)position {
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


/* ==== Attach File ==== */

- (void)chooseFilesAndInsertAtPosition:(NSUInteger)position sender:(id)sender {
	[self attachFrom:BRSAttachmentSourceFiles atPosition:position];
}

- (void)attachFrom:(BRSAttachmentSource)source atPosition:(NSUInteger)position {
	UIViewController *host = self.host;
	if (!self.canEdit || self.inserting || !host)
		return;
	brs_editor_break_undo(_editor);
	// the text may change while the picker is up (sync): the place follows it
	brs_cursor_t cursor;
	BOOL anchored		  = brs_editor_cursor_save(_editor, MIN(position, brs_editor_length(_editor)), &cursor) >= 0;
	NSUInteger generation = _generation;
	_loading++;
	[[[BRSAttachmentSources alloc] init] show:source
										 from:host
										 done:^(NSArray<BRSAttachmentFile *> *files, NSUInteger folders, NSError *error) {
										   self->_loading--;
										   [self insertLinks:@[]
														files:files
													  folders:folders
														error:error
												   generation:generation
													   cursor:anchored ? &cursor : NULL
													 position:position];
										 }];
}

- (UIMenu *)attachMenu {
	__weak BRSAttachmentPresenter *weak = self;
	UIDeferredMenuElement *items		= [UIDeferredMenuElement elementWithUncachedProvider:^(void (^done)(NSArray<UIMenuElement *> *)) {
	  done([weak attachMenuElements] ?: @[]);
	}];
	return [UIMenu menuWithTitle:@"" children:@[ items ]];
}

- (NSArray<UIMenuElement *> *)attachMenuElements {
	NSArray *sources = @[
		@[ @(BRSAttachmentSourcePhotos), T(@"Choose Photo or Video"), @"photo.on.rectangle", @"attach.photos" ],
		@[ @(BRSAttachmentSourceCamera), T(@"Take Photo"), @"camera", @"attach.camera" ],
		@[ @(BRSAttachmentSourceScanner), T(@"Scan Documents"), @"doc.viewfinder", @"attach.scan" ],
		@[ @(BRSAttachmentSourceFiles), T(@"Choose File"), @"folder", @"attach.files" ],
	];
	NSMutableArray<UIMenuElement *> *items = [NSMutableArray array];
	__weak BRSAttachmentPresenter *weak	   = self;
	for (NSArray *s in sources) {
		BRSAttachmentSource source = (BRSAttachmentSource)[s[0] integerValue];
		if (![BRSAttachmentSources isAvailable:source])
			continue;
		UIAction *a				  = [UIAction actionWithTitle:s[1]
														image:[UIImage systemImageNamed:s[2]]
												   identifier:s[3]
													  handler:^(UIAction *action) {
										  BRSAttachmentPresenter *me = weak;
										  // at the caret (the editor keeps it out of links)
										  if (me)
											  [me attachFrom:source atPosition:me->_textView.selectedRange.location];
													  }];
		a.accessibilityIdentifier = s[3];
		if (!self.canEdit || self.inserting)
			a.attributes = UIMenuElementAttributesDisabled;
		[items addObject:a];
	}
	return items;
}


/* ==== the queue: one file per turn ==== */

- (void)scheduleNext {
	BRSAttachmentFile *f = _queue.firstObject;
	if (!f) {
		[self finishQueue];
		return;
	}
	NSNumber *size = [NSFileManager.defaultManager attributesOfItemAtPath:f.path error:NULL][NSFileSize];
	double delay   = 0;
	if (size.unsignedLongLongValue >= kLargeFile && _textView.window)
		// the spinner is on screen before the encryption holds the main thread
		delay = [self showProgressFor:f] ? 0.1 : 0.05;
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
	if (_textView.markedTextRange) {
		_waitingForComposition = YES;
		[self performSelector:@selector(checkComposition) withObject:nil afterDelay:0.5];
		return;
	}
	[_queue removeObjectAtIndex:0];
	[self attach:f];
	[self scheduleNext];
}

- (void)attach:(BRSAttachmentFile *)f {
	brs_editor_t *ed = _editor;
	size_t pos		 = 0;
	if (brs_editor_cursor_pos(ed, &_queueCursor, &pos) < 0)
		pos = brs_editor_length(ed);
	size_t len		= brs_editor_length(ed);
	pos				= MIN(pos, len);
	BOOL pdf		= [f.mime isEqualToString:@"application/pdf"];
	BRSImageInfo *i = [f.mime hasPrefix:@"image/"] ? BRSImageInfoFromImageIO(f.path) : pdf ? BRSImageInfoForPDF(f.path) : nil;
	uint32_t w = (uint32_t)MIN(i.width, (NSUInteger)UINT32_MAX), h = (uint32_t)MIN(i.height, (NSUInteger)UINT32_MAX);
	brs_editor_break_undo(ed);
	int rc = brs_editor_attach(ed, pos, f.path.fileSystemRepresentation, f.name.UTF8String, f.mime.UTF8String, i.thumbnail.bytes,
			i.thumbnail.length, w, h);
	if (rc < 0) {
		[_failedNames addObject:f.name];
		_failure = BRSErrorMake(rc);
		[self removeTemporaryFile:f];
		return;
	}
	brs_editor_break_undo(ed);
	// the link came through the remote-edit callback at pos: the next one goes after it
	size_t after = pos + (brs_editor_length(ed) - len);
	brs_editor_cursor_save(ed, after, &_queueCursor);
	_queueInserted = YES;
	[self takeRefs];
	// a picture sharper than the thumbnail, from the file itself while it is still here
	BRSAttachmentRef *r = [self refAtIndex:pos];
	if (r && i.thumbnail && (r->image || pdf)) {
		CGFloat width = _textView.textContainer.size.width - 2 * _textView.textContainer.lineFragmentPadding;
		[self loadFullImage:[self infoFor:r->aid]
				   forWidth:r->size.width > 0 ? r->size.width : width
					   from:f.path
					   then:^{
						 [self removeTemporaryFile:f];
					   }];
	} else
		[self removeTemporaryFile:f];
}

- (void)removeTemporaryFile:(BRSAttachmentFile *)f {
	if (f.temporary)
		[NSFileManager.defaultManager removeItemAtPath:f.path.stringByDeletingLastPathComponent error:NULL];
}

- (void)compositionDidEnd:(NSNotification *)note {
	[self checkComposition];
}

// resumes the queue once the composition is over (also polled, should the notification not come)
- (void)checkComposition {
	if (!_waitingForComposition)
		return;
	[NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(checkComposition) object:nil];
	if (_textView.markedTextRange && _queueGeneration == _generation) {
		[self performSelector:@selector(checkComposition) withObject:nil afterDelay:0.5];
		return;
	}
	_waitingForComposition = NO;
	[self attachNext];
}

- (void)finishQueue {
	[self hideProgress];
	brs_editor_t *ed = _editor;
	UITextView *tv	 = _textView;
	if (_queueInserted && _queueGeneration == _generation && ed) {
		size_t pos = 0;
		if (brs_editor_cursor_pos(ed, &_queueCursor, &pos) >= 0 && pos <= tv.textStorage.length) {
			tv.selectedRange = NSMakeRange(pos, 0);
			[tv scrollRangeToVisible:NSMakeRange(pos, 0)];
		}
		[_library noteDidEdit];
	}
	if (self.noteDidChange)
		self.noteDidChange();
	if (_failedNames.count) {
		NSString *title = _failedNames.count == 1 ? [NSString stringWithFormat:T(@"“%@” could not be attached."), _failedNames[0]]
												  : T(@"Some files could not be attached.");
		[self showError:_failure title:title];
	}
	_failedNames = nil;
}

- (void)removeTemporaryFiles {
	for (BRSAttachmentFile *f in _queue)
		[self removeTemporaryFile:f];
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

// a spinner over the editor while a large file is encrypted (the main thread is held, the
// animation is the render server's); YES if it was not up before
- (BOOL)showProgressFor:(BRSAttachmentFile *)f {
	UIView *over = _textView.superview;
	if (!over.window)
		return NO;
	NSString *text = [NSString stringWithFormat:T(@"Attaching “%@”…"), f.name];
	if (_progress) {
		_progressLabel.text = text;
		[CATransaction flush];
		return NO;
	}
	UIVisualEffectView *hud	   = [[UIVisualEffectView alloc] initWithEffect:[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemMaterial]];
	hud.layer.cornerRadius	   = 16;
	hud.layer.cornerCurve	   = kCACornerCurveContinuous;
	hud.clipsToBounds		   = YES;
	hud.isAccessibilityElement = YES;
	hud.accessibilityLabel	   = text;
	UIActivityIndicatorView *spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleLarge];
	[spinner startAnimating];
	UILabel *label		= [[UILabel alloc] init];
	label.text			= text;
	label.font			= [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
	label.textAlignment = NSTextAlignmentCenter;
	label.numberOfLines = 2;
	label.lineBreakMode = NSLineBreakByTruncatingMiddle;
	const CGFloat w = 240, lh = ceil(label.font.lineHeight * 2);
	hud.frame	   = CGRectMake(0, 0, w, 20 + spinner.bounds.size.height + 12 + lh + 20);
	spinner.center = CGPointMake(w / 2, 20 + spinner.bounds.size.height / 2);
	label.frame	   = CGRectMake(16, 20 + spinner.bounds.size.height + 12, w - 32, lh);
	[hud.contentView addSubview:spinner];
	[hud.contentView addSubview:label];
	hud.center			 = CGPointMake(CGRectGetMidX(over.bounds), CGRectGetMidY(over.bounds));
	hud.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
						   UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
	[over addSubview:hud];
	_progress	   = hud;
	_progressLabel = label;
	UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, text);
	[CATransaction flush];
	return YES;
}

- (void)hideProgress {
	[_progress removeFromSuperview];
	_progress	   = nil;
	_progressLabel = nil;
}

@end
