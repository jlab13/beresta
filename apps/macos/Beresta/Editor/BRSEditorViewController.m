#import "Editor/BRSEditorViewController.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#import "App/BRSActions.h"
#import "Attachments/BRSAttachmentPresenter.h"
#import "Editor/BRSEditorLayoutManager.h"
#import "Editor/BRSEditorStyle.h"
#import "Editor/BRSEditorTextView.h"
#import "Editor/BRSPasteMarkdown.h"

#define T(s) NSLocalizedStringFromTable(s, @"Editor", nil)

// a note longer than this (UTF-16 units) is restyled after a pause in typing, not at every key:
// styling is a pass over the whole text
static const NSUInteger largeNote		   = 20000;
static const NSTimeInterval largeNoteDelay = 0.3;
// derived data of large notes (title, snippet, search) is written lazily: flush after a pause
static const NSTimeInterval flushDelay = 1.0;


/* ==== a remote edit held back ==== */

// a change of the core that came while the text storage could not take it (inside its own
// processing of the user's edit): applied, in order, right after
@interface BRSPendingEdit : NSObject {
  @public
	NSUInteger pos, del;
	NSString *ins;
}
@end

@implementation BRSPendingEdit
@end


/* ==== the editor ==== */

@interface BRSEditorViewController () <NSTextViewDelegate, NSTextStorageDelegate, BRSEditorTextViewHost, NSMenuItemValidation,
		NSToolbarItemValidation, BRSActions>
- (void)remoteEditAt:(size_t)pos delete:(size_t)del bytes:(const char *)ins length:(size_t)len;
- (void)undoStateCanUndo:(BOOL)canUndo canRedo:(BOOL)canRedo;
@end

static void remote_edit_cb(void *arg, size_t pos, size_t del, const char *ins, size_t len) {
	[(__bridge BRSEditorViewController *)arg remoteEditAt:pos delete:del bytes:ins length:len];
}

static void undo_state_cb(void *arg, bool can_undo, bool can_redo) {
	[(__bridge BRSEditorViewController *)arg undoStateCanUndo:can_undo canRedo:can_redo];
}

@implementation BRSEditorViewController {
	BRSLibrary *_library;
	brs_editor_t *_ed;
	BRSNote *_note;
	BOOL _entered; // the note opened has had the focus from the list
	BRSEditorStyle *_style;

	NSScrollView *_scroll;
	NSTextStorage *_storage; // owns the layout manager, which holds it weakly: kept here
	BRSEditorLayoutManager *_layout;
	BRSEditorTextView *_textView;
	NSTextField *_dateLabel;
	NSTextField *_emptyLabel;
	BRSAttachmentPresenter *_presenter;

	// changes not typed by the user are being applied to the view: not sent back
	NSUInteger _applyingRemote;
	// inside brs_editor_replace (from the storage's processing) or a command of the core
	BOOL _inReplace, _inCommand;
	// remote edits held back while the storage processed an edit, or the view must be reloaded
	NSMutableArray<BRSPendingEdit *> *_pending;
	BOOL _needsReload;

	// the end of a batch of changes, on the next turn of the run loop
	BOOL _batchScheduled, _restoreSelection, _restyleDue, _edited;
	NSUInteger _generation; // the open editor's; blocks of an earlier one do nothing
	NSTimer *_styleTimer, *_flushTimer;

	// the selection's ends, anchored in the text of the core
	brs_cursor_t _anchor[2];
	BOOL _anchored;

	BOOL _canUndo, _canRedo;
	// where the last edit made during a command ended (the caret after an inserted attachment)
	NSUInteger _lastRemoteEnd;
	BOOL _composing; // this editor told the library it has marked text
	// inside the remote-edit callback
	NSUInteger _inRemoteEdit;
}

@synthesize noteID = _noteID;

- (NSString *)noteID {
	return _noteID;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	if (!(self = [super initWithNibName:nil bundle:nil]))
		return nil;
	_library				 = library;
	_style					 = [[BRSEditorStyle alloc] initWithFontSize:BRSEditorStyle.fontSize formatted:BRSEditorStyle.formatted];
	_pending				 = [NSMutableArray array];
	NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
	[nc addObserver:self selector:@selector(libraryDidChange:) name:BRSLibraryDidChangeNotification object:library];
	[nc addObserver:self selector:@selector(libraryDidApplyRemoteChanges:) name:BRSLibraryDidApplyRemoteChangesNotification object:library];
	[nc addObserver:self selector:@selector(styleDidChange:) name:BRSEditorStyleDidChangeNotification object:nil];
	return self;
}

- (void)dealloc {
	[NSNotificationCenter.defaultCenter removeObserver:self];
	[self closeEditor];
	// NSTextView's and NSTextStorage's delegates are not weak: the views may outlive us
	_textView.delegate = nil;
	_textView.host	   = nil;
	_storage.delegate  = nil;
	_presenter.editor  = NULL;
}

- (NSTextView *)textView {
	(void)self.view;
	return _textView;
}


/* ==== the view ==== */

- (void)loadView {
	NSView *root = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 500, 400)];

	_scroll						  = [[NSScrollView alloc] initWithFrame:root.bounds];
	_scroll.autoresizingMask	  = NSViewWidthSizable | NSViewHeightSizable;
	_scroll.hasVerticalScroller	  = YES;
	_scroll.hasHorizontalScroller = NO;
	_scroll.autohidesScrollers	  = YES;
	_scroll.borderType			  = NSNoBorder;
	_scroll.findBarPosition		  = NSScrollViewFindBarPositionAboveContent;
	const NSSize size			  = _scroll.contentSize;

	// TextKit 1, built by hand: the attachment presenter and our checkboxes draw through the
	// NSLayoutManager (docs/api.md §8, attachments)
	_storage		  = [[NSTextStorage alloc] init];
	_storage.delegate = self;
	_layout			  = [[BRSEditorLayoutManager alloc] init];
	[_storage addLayoutManager:_layout];
	NSTextContainer *tc	   = [[NSTextContainer alloc] initWithSize:NSMakeSize(size.width, CGFLOAT_MAX)];
	tc.widthTracksTextView = YES;
	[_layout addTextContainer:tc];

	BRSEditorTextView *tv		   = [[BRSEditorTextView alloc] initWithFrame:NSMakeRect(0, 0, size.width, size.height) textContainer:tc];
	tv.minSize					   = NSMakeSize(0, size.height);
	tv.maxSize					   = NSMakeSize(CGFLOAT_MAX, CGFLOAT_MAX);
	tv.verticallyResizable		   = YES;
	tv.horizontallyResizable	   = NO;
	tv.autoresizingMask			   = NSViewWidthSizable;
	tv.textContainerInset		   = NSMakeSize(24, 40);
	tv.richText					   = NO; // Markdown: paste and typing are plain text, the look comes from spans
	tv.importsGraphics			   = NO;
	tv.usesFontPanel			   = NO;
	tv.usesRuler				   = NO;
	tv.allowsUndo				   = NO; // undo is the core's (docs/api.md §8, undo)
	tv.usesFindBar				   = YES;
	tv.incrementalSearchingEnabled = YES;
	tv.allowsDocumentBackgroundColorChange = NO;
	tv.drawsBackground					   = YES;
	tv.backgroundColor					   = NSColor.textBackgroundColor;
	// the Markdown is the text: no curly quotes in `code`, no em dash out of "---", no links or
	// corrections the user did not type
	tv.automaticQuoteSubstitutionEnabled  = NO;
	tv.automaticDashSubstitutionEnabled	  = NO;
	tv.automaticLinkDetectionEnabled	  = NO;
	tv.automaticDataDetectionEnabled	  = NO;
	tv.automaticSpellingCorrectionEnabled = NO;
	tv.smartInsertDeleteEnabled			  = NO;
	tv.continuousSpellCheckingEnabled	  = YES;
	tv.font								  = _style.bodyAttributes[NSFontAttributeName];
	tv.typingAttributes					  = _style.bodyAttributes;
	tv.delegate							  = self;
	tv.host								  = self;
	tv.editable							  = NO;
	_textView							  = tv;
	_scroll.documentView				  = tv;
	[root addSubview:_scroll];

	// the date of the last edit, small and grey above the text, scrolling with it (as in Notes)
	_dateLabel					= [NSTextField labelWithString:@""];
	_dateLabel.font				= [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
	_dateLabel.textColor		= NSColor.secondaryLabelColor;
	_dateLabel.alignment		= NSTextAlignmentCenter;
	_dateLabel.frame			= NSMakeRect(0, 14, size.width, 16);
	_dateLabel.autoresizingMask = NSViewWidthSizable;
	[tv addSubview:_dateLabel];

	_emptyLabel											  = [NSTextField labelWithString:@""];
	_emptyLabel.font									  = [NSFont systemFontOfSize:17];
	_emptyLabel.textColor								  = NSColor.secondaryLabelColor;
	_emptyLabel.translatesAutoresizingMaskIntoConstraints = NO;
	[root addSubview:_emptyLabel];
	[_emptyLabel.centerXAnchor constraintEqualToAnchor:root.centerXAnchor].active = YES;
	[_emptyLabel.centerYAnchor constraintEqualToAnchor:root.centerYAnchor].active = YES;

	self.view = root;

	// it makes itself the layout manager's delegate: after the text system is complete
	_presenter = [[BRSAttachmentPresenter alloc] initWithLibrary:_library textView:tv];
	// attachments it inserts later (one per turn) came as remote edits: restyle after each
	__weak BRSEditorViewController *weak = self;
	_presenter.noteDidChange			 = ^{
	  [weak libraryDidApplyRemoteChanges:nil];
	};
	[self updateEmptyState];
}

- (void)updateEmptyState {
	_scroll.hidden			= _ed == NULL;
	_emptyLabel.stringValue = _emptyText ?: @"";
	_emptyLabel.hidden		= _ed != NULL || !_emptyText.length;
}

- (void)setEmptyText:(NSString *)emptyText {
	_emptyText = [emptyText copy];
	if (self.isViewLoaded)
		[self updateEmptyState];
}

- (void)focusText {
	if (!_ed)
		return;
	[self.view.window makeFirstResponder:_textView];
	// a new note: empty, or "\n#tag " made in a tag's list, waits for its title on the first line
	if (!_storage.length || [_storage.string characterAtIndex:0] == '\n')
		[self selectQuietly:NSMakeRange(0, 0)];
}


- (void)enterText {
	if (!_ed)
		return;
	const BOOL first = !_entered;
	_entered		 = YES;
	[self focusText];
	const NSRange sel = _textView.selectedRange;
	if (first && sel.location == 0 && sel.length == 0 && _storage.length && [_storage.string characterAtIndex:0] != '\n') {
		[self selectQuietly:NSMakeRange(_storage.length, 0)];
		[_textView scrollRangeToVisible:_textView.selectedRange];
		[self saveAnchors];
	}
}


/* ==== opening and closing ==== */

- (void)setNoteID:(NSString *)noteID {
	(void)self.view;
	if (_ed && noteID && [noteID isEqualToString:_noteID])
		return;
	[self closeEditor];
	_noteID = [noteID copy];
	if (_noteID && ![self openEditor]) {
		// purged meanwhile (or the library closed): whoever selected it hears so, on the next
		// turn rather than inside its own selection change
		_noteID								 = nil;
		const NSUInteger gen				 = _generation;
		__weak BRSEditorViewController *weak = self;
		dispatch_async(dispatch_get_main_queue(), ^{
		  BRSEditorViewController *me = weak;
		  if (me && me->_generation == gen && !me->_noteID)
			  [me tellNoteWentAway];
		});
	}
	[self updateEmptyState];
}

- (BOOL)openEditor {
	brs_lib_t *lib	 = _library.handle;
	brs_editor_t *ed = NULL;
	if (!lib || brs_editor_open(lib, _noteID.UTF8String, BRS_UNIT_UTF16, &ed) < 0)
		return NO;
	_ed = ed;
	_generation++;
	_entered = NO;
	brs_editor_on_remote_edit(ed, remote_edit_cb, (__bridge void *)self);
	brs_editor_on_undo_state(ed, undo_state_cb, (__bridge void *)self);
	_canUndo = brs_editor_can_undo(ed);
	_canRedo = brs_editor_can_redo(ed);
	[self reloadFromCore];
	[self selectQuietly:NSMakeRange(0, 0)];
	[self saveAnchors];
	[_textView scrollPoint:NSZeroPoint];
	_presenter.editor = ed;
	[self refreshNote];
	[self refreshStyles];
	return YES;
}

- (void)closeEditor {
	// a composition ends with its editor: the library must not hold sync for it any longer
	[self endMarkedText];
	[_styleTimer invalidate];
	_styleTimer = nil;
	if (_flushTimer) {
		[_flushTimer invalidate];
		_flushTimer = nil;
		[_library flush];
	}
	if (!_ed)
		return;
	_presenter.editor = NULL;
	[_presenter updateWithRefs:NULL count:0];
	brs_editor_on_remote_edit(_ed, NULL, NULL);
	brs_editor_on_undo_state(_ed, NULL, NULL);
	brs_editor_close(_ed);
	_ed = NULL;
	_generation++;
	_note	  = nil;
	_anchored = _needsReload = _batchScheduled = _restoreSelection = _restyleDue = _edited = NO;
	_canUndo = _canRedo = NO;
	[_pending removeAllObjects];
	_applyingRemote++;
	[_storage replaceCharactersInRange:NSMakeRange(0, _storage.length) withString:@""];
	_applyingRemote--;
	_textView.editable	   = NO;
	_dateLabel.stringValue = @"";
}

// the note was purged (or the library closed): nothing to show any more
- (void)noteWentAway {
	if (!_noteID)
		return;
	[self closeEditor];
	_noteID = nil;
	[self updateEmptyState];
	[self tellNoteWentAway];
}

- (void)tellNoteWentAway {
	id<BRSEditorViewControllerDelegate> d = self.delegate;
	if ([d respondsToSelector:@selector(editorViewControllerNoteDidGoAway:)])
		[d editorViewControllerNoteDidGoAway:self];
}

// a call said BRS_ERR_STATE: never tear the editor down in the middle of the text view's work
- (void)noteWentAwayLater {
	const NSUInteger gen				 = _generation;
	__weak BRSEditorViewController *weak = self;
	dispatch_async(dispatch_get_main_queue(), ^{
	  BRSEditorViewController *me = weak;
	  if (me && me->_generation == gen)
		  [me noteWentAway];
	});
}

- (void)refreshNote {
	BRSNote *n = _ed ? [_library noteWithID:_noteID] : nil;
	_note	   = n;
	// the trash is read-only: a note is restored before it is edited
	const BOOL editable = n && !n.trashed;
	if (_textView.editable != editable)
		_textView.editable = editable;
	static NSDateFormatter *fmt;
	if (!fmt) {
		fmt			  = [[NSDateFormatter alloc] init];
		fmt.dateStyle = NSDateFormatterLongStyle;
		fmt.timeStyle = NSDateFormatterShortStyle;
	}
	_dateLabel.stringValue = n ? [fmt stringFromDate:n.updated] : @"";
}


/* ==== notifications ==== */

- (void)libraryDidChange:(NSNotification *)note {
	if (!_noteID)
		return;
	if ([note.userInfo[BRSGoneNotesKey] containsObject:_noteID])
		[self noteWentAway];
	else if ([note.userInfo[BRSChangedNotesKey] containsObject:_noteID])
		[self refreshNote];
}

- (void)libraryDidApplyRemoteChanges:(NSNotification *)note {
	if (!_ed)
		return;
	_restyleDue = YES;
	[self endBatch];
}

- (void)styleDidChange:(NSNotification *)note {
	const BOOL was			   = _style.formatted;
	_style					   = [[BRSEditorStyle alloc] initWithFontSize:BRSEditorStyle.fontSize formatted:BRSEditorStyle.formatted];
	_textView.typingAttributes = _style.bodyAttributes;
	if (!_ed)
		return;
	[self refreshStyles];
	if (was != _style.formatted) {
		// the glyphs of hidden text change with the view, and the caret goes where it may stand
		[_layout invalidateGlyphsForCharacterRange:NSMakeRange(0, _storage.length) changeInLength:0 actualCharacterRange:NULL];
		[_textView setSelectedRange:_textView.selectedRange];
	}
}


/* ==== the view and the core: the user's edits ==== */

- (void)textStorage:(NSTextStorage *)storage
		didProcessEditing:(NSTextStorageEditActions)mask
					range:(NSRange)range
		   changeInLength:(NSInteger)delta {
	if (!(mask & NSTextStorageEditedCharacters) || _applyingRemote || !_ed)
		return;
	if (_pending.count || _needsReload) {
		// the view is already apart from the core and is about to be put back: this edit goes too
		_needsReload = YES;
		[self scheduleBatchEnd];
		return;
	}
	const NSInteger del = (NSInteger)range.length - delta;
	NSData *ins			= [[storage.string substringWithRange:range] dataUsingEncoding:NSUTF8StringEncoding];
	if (del < 0 || !ins) {
		// half of a surrogate pair typed alone: no UTF-8 for it, and the core never holds half a character
		_needsReload = YES;
		[self scheduleBatchEnd];
		return;
	}
	_inReplace	 = YES;
	const int rc = brs_editor_replace(_ed, range.location, (size_t)del, ins.bytes, ins.length);
	_inReplace	 = NO;
	if (rc >= 0) {
		if (_inCommand)
			_lastRemoteEnd = NSMaxRange(range); // a link the presenter typed: the caret goes after it
		[self userDidEdit];
		return;
	}
	// the core kept its text and (unless the arguments were wrong) sent the view back to it
	// through the remote-edit callback, held in _pending until the storage is done
	if (!_pending.count)
		_needsReload = YES; // BRS_ERR_INVALID, BRS_ERR_RANGE past the end: the view went apart before
	if (rc == BRS_ERR_STATE)
		[self noteWentAwayLater];
	else
		[self reportError:rc];
	[self scheduleBatchEnd];
}

- (void)userDidEdit {
	_edited = YES;
	if (_storage.length < largeNote)
		_restyleDue = YES;
	else {
		[_styleTimer invalidate];
		__weak BRSEditorViewController *weak = self;
		_styleTimer							 = [NSTimer scheduledTimerWithTimeInterval:largeNoteDelay
																			   repeats:NO
																				 block:^(NSTimer *t) {
														  [weak styleTimerFired];
																				 }];
	}
	[self scheduleBatchEnd];
	[self scheduleFlush];
}

- (void)styleTimerFired {
	_styleTimer = nil;
	_restyleDue = YES;
	[self endBatch];
}

- (void)scheduleFlush {
	[_flushTimer invalidate];
	__weak BRSEditorViewController *weak = self;
	_flushTimer							 = [NSTimer scheduledTimerWithTimeInterval:flushDelay
																		   repeats:NO
																			 block:^(NSTimer *t) {
													  BRSEditorViewController *me = weak;
													  if (me) {
														  me->_flushTimer = nil;
														  [me->_library flush];
													  }
																			 }];
}


/* ==== the view and the core: changes from elsewhere ==== */

- (void)remoteEditAt:(size_t)pos delete:(size_t)del bytes:(const char *)ins length:(size_t)len {
	_inRemoteEdit++;
	[self remoteEditInCallbackAt:pos delete:del bytes:ins length:len];
	_inRemoteEdit--;
}

- (void)remoteEditInCallbackAt:(size_t)pos delete:(size_t)del bytes:(const char *)ins length:(size_t)len {
	NSString *s = len ? [[NSString alloc] initWithBytes:ins length:len encoding:NSUTF8StringEncoding] : @"";
	if (_inReplace || _pending.count || _needsReload) {
		// the storage is processing the user's edit and cannot change its characters now
		if (!s)
			_needsReload = YES;
		else {
			BRSPendingEdit *e = [[BRSPendingEdit alloc] init];
			e->pos			  = pos;
			e->del			  = del;
			e->ins			  = s;
			[_pending addObject:e];
		}
		[self scheduleBatchEnd];
		return;
	}
	if (!s || ![self applyEditAt:pos delete:del text:s])
		_needsReload = YES;
	else
		_lastRemoteEnd = pos + s.length;
	if (_inCommand)
		return; // the command sets the selection and restyles when it returns
	_restoreSelection = YES;
	_restyleDue		  = YES;
	[self scheduleBatchEnd];
}

- (BOOL)applyEditAt:(NSUInteger)pos delete:(NSUInteger)del text:(NSString *)text {
	if (pos > _storage.length || del > _storage.length - pos)
		return NO;
	// only another window of this note edits it while this one composes (sync is held): rare
	// enough that the composition is simply committed, not the edit deferred
	[self endMarkedText];
	NSAttributedString *a = [[NSAttributedString alloc] initWithString:text attributes:_style.bodyAttributes];
	_applyingRemote++;
	[_storage replaceCharactersInRange:NSMakeRange(pos, del) withAttributedString:a];
	_applyingRemote--;
	return YES;
}

// the view gets the core's text whole (it went apart, or a note was opened)
- (void)reloadFromCore {
	const char *p = NULL;
	size_t n	  = 0;
	if (!_ed || brs_editor_text(_ed, &p, &n) < 0 || !p)
		return;
	NSString *text = [[NSString alloc] initWithBytes:p length:n encoding:NSUTF8StringEncoding] ?: @"";
	[self endMarkedText];
	NSAttributedString *a = [[NSAttributedString alloc] initWithString:text attributes:_style.bodyAttributes];
	_applyingRemote++;
	[_storage replaceCharactersInRange:NSMakeRange(0, _storage.length) withAttributedString:a];
	_applyingRemote--;
}

- (BOOL)applyPending {
	if (!_pending.count && !_needsReload)
		return NO;
	BOOL reload = _needsReload;
	for (BRSPendingEdit *e in _pending)
		if (!reload && ![self applyEditAt:e->pos delete:e->del text:e->ins])
			reload = YES;
	[_pending removeAllObjects];
	_needsReload = NO;
	if (reload)
		[self reloadFromCore];
	_restoreSelection = YES;
	_restyleDue		  = YES;
	return YES;
}

- (void)scheduleBatchEnd {
	if (_batchScheduled)
		return;
	_batchScheduled						 = YES;
	const NSUInteger gen				 = _generation;
	__weak BRSEditorViewController *weak = self;
	dispatch_async(dispatch_get_main_queue(), ^{
	  BRSEditorViewController *me = weak;
	  if (me && me->_generation == gen)
		  [me endBatch];
	});
}

// after a batch of changes: what was held back goes in, the selection comes back to its anchors,
// and the styles and attachment links are asked for (never inside a callback: docs/api.md §8)
- (void)endBatch {
	_batchScheduled = NO;
	if (!_ed)
		return;
	[self applyPending];
	if (_restoreSelection) {
		_restoreSelection = NO;
		[self restoreAnchors];
	}
	if (_edited) {
		_edited = NO;
		[_library noteDidEdit];
	}
	if (_restyleDue)
		[self refreshStyles];
}


/* ==== styles and attachments ==== */

- (void)refreshStyles {
	if (!_ed)
		return;
	if (_textView.hasMarkedText) {
		// the marked text has attributes of its own: restyle when the composition ends
		_restyleDue = YES;
		return;
	}
	_restyleDue = NO;
	if (brs_editor_length(_ed) != _storage.length) {
		// never expected: the view went apart from the core; the core's text wins
		[self reloadFromCore];
		[self restoreAnchors];
	}
	const struct brs_span_t *spans = NULL;
	size_t n					   = 0;
	const int rc				   = brs_editor_spans(_ed, &spans, &n);
	if (rc == BRS_ERR_STATE) {
		[self noteWentAwayLater];
		return;
	}
	if (rc < 0)
		return;
	// the spans live until the next call: the hidden ranges are copied before them
	NSData *hidden = nil;
	if (_style.formatted) {
		const struct brs_concealed_t *h = NULL;
		size_t nh						= 0;
		if (brs_editor_concealed(_ed, &h, &nh) == BRS_OK && nh)
			hidden = [NSData dataWithBytes:h length:nh * sizeof *h];
		if (brs_editor_spans(_ed, &spans, &n) < 0)
			return;
	}
	NSAttributedString *styled = [_style styledString:_storage.string
												spans:spans
												count:n
											concealed:hidden.bytes
												count:hidden.length / sizeof(struct brs_concealed_t)];
	[BRSEditorStyle applyStyled:styled toStorage:_storage];
	const struct brs_attachment_ref_t *refs = NULL;
	size_t m								= 0;
	if (brs_editor_attachments(_ed, &refs, &m) < 0) {
		refs = NULL;
		m	 = 0;
	}
	[_presenter updateWithRefs:refs count:m];
}


/* ==== selection ==== */

- (void)selectQuietly:(NSRange)range {
	_applyingRemote++;
	[_textView setSelectedRange:range];
	_applyingRemote--;
}

- (void)saveAnchors {
	if (!_ed)
		return;
	const NSRange r = _textView.selectedRange;
	_anchored		= brs_editor_cursor_save(_ed, r.location, &_anchor[0]) == BRS_OK &&
					  brs_editor_cursor_save(_ed, NSMaxRange(r), &_anchor[1]) == BRS_OK;
}

- (void)restoreAnchors {
	size_t a = 0, b = 0;
	if (!_ed || !_anchored || brs_editor_cursor_pos(_ed, &_anchor[0], &a) < 0 || brs_editor_cursor_pos(_ed, &_anchor[1], &b) < 0)
		return;
	const NSUInteger len = _storage.length;
	a					 = MIN(a, len);
	b					 = MIN(MAX(a, b), len);
	[self selectQuietly:NSMakeRange(a, b - a)];
}

- (void)textViewDidChangeSelection:(NSNotification *)note {
	// only the user's moves: those of remote edits and commands are put right by the anchors
	if (!_ed || _applyingRemote || _inReplace || _inCommand || _pending.count || _needsReload)
		return;
	[self saveAnchors];
}

- (void)textViewDidTrackMouse:(BRSEditorTextView *)textView {
	// the caret moved by mouse: what is typed next is another step of undo
	if (_ed)
		brs_editor_break_undo(_ed);
}

// the link of an attachment that has pos strictly inside it
- (NSRange)attachmentAround:(NSUInteger)pos {
	if (!_ed || pos == 0 || pos >= _storage.length)
		return NSMakeRange(NSNotFound, 0);
	const NSRange r = [_presenter attachmentRangeAtIndex:pos];
	if (r.location == NSNotFound || r.location >= pos || NSMaxRange(r) <= pos)
		return NSMakeRange(NSNotFound, 0);
	return r;
}

// an attachment link is one thing on screen: the caret and the selection's ends never fall inside it
- (NSArray<NSValue *> *)textView:(NSTextView *)tv
		willChangeSelectionFromCharacterRanges:(NSArray<NSValue *> *)old
							 toCharacterRanges:(NSArray<NSValue *> *)ranges {
	if (!_ed || tv.hasMarkedText)
		return ranges;
	const NSRange was	= old.firstObject.rangeValue;
	NSMutableArray *out = [NSMutableArray arrayWithCapacity:ranges.count];
	for (NSValue *v in ranges) {
		NSRange r	 = v.rangeValue;
		NSUInteger a = r.location, b = NSMaxRange(r);
		const NSRange as = [self attachmentAround:a];
		if (r.length == 0) {
			if (as.location != NSNotFound) {
				// moving right lands after the link, left before; a click goes to the nearer end
				if (a > was.location)
					a = NSMaxRange(as);
				else if (a < was.location)
					a = as.location;
				else
					a = a - as.location <= NSMaxRange(as) - a ? as.location : NSMaxRange(as);
			}
			b = a;
		} else {
			if (as.location != NSNotFound)
				a = as.location;
			const NSRange bs = [self attachmentAround:b];
			if (bs.location != NSNotFound)
				b = NSMaxRange(bs);
		}
		if (r.length == 0)
			a = b = [self caretPoint:a];
		else {
			a = [self hiddenStart:a];
			b = MAX(a, [self hiddenEnd:b]);
		}
		[out addObject:[NSValue valueWithRange:NSMakeRange(a, b - a)]];
	}
	return out;
}

/* ==== the formatted view (docs/ui.md §5.1) ==== */

// whether the character at i is hidden text (or a list marker, a box: the caret does not stand in those either)
- (BOOL)concealedAt:(NSUInteger)i {
	return _style.formatted && i < _storage.length && [_storage attribute:BRSConcealAttribute atIndex:i effectiveRange:NULL] != nil;
}

// a caret that touches hidden text stands at its insertion point
- (NSUInteger)caretPoint:(NSUInteger)pos {
	size_t p = pos;
	if (!_style.formatted || !_ed || brs_editor_insert_point(_ed, pos, &p) < 0)
		return pos;
	return MIN(p, _storage.length);
}

// the ends of a selection inside hidden text go out of it: the start back, the end on
- (NSUInteger)hiddenStart:(NSUInteger)a {
	if (a == 0 || ![self concealedAt:a] || ![self concealedAt:a - 1])
		return a;
	while (a > 0 && [self concealedAt:a - 1])
		a--;
	return a;
}

- (NSUInteger)hiddenEnd:(NSUInteger)b {
	if (b == 0 || ![self concealedAt:b] || ![self concealedAt:b - 1])
		return b;
	while ([self concealedAt:b])
		b++;
	return b;
}

// Left and Right: over the hidden text and one character, as on the screen
- (BOOL)stepCaretRight:(BOOL)right {
	const NSRange sel = _textView.selectedRange;
	if (!_style.formatted || !_ed || sel.length || _textView.hasMarkedText)
		return NO;
	NSString *str		 = _storage.string;
	const NSUInteger len = str.length;
	NSUInteger q		 = sel.location;
	if (right) {
		while (q < len && [self concealedAt:q])
			q++;
		if (q < len)
			q = NSMaxRange([str rangeOfComposedCharacterSequenceAtIndex:q]);
	} else {
		while (q > 0 && [self concealedAt:q - 1])
			q--;
		if (q > 0)
			q = [str rangeOfComposedCharacterSequenceAtIndex:q - 1].location;
	}
	// an attachment link is one thing: past it in the direction of the move
	const NSRange as = [self attachmentAround:q];
	if (as.location != NSNotFound)
		q = right ? NSMaxRange(as) : as.location;
	[_textView setSelectedRange:NSMakeRange([self caretPoint:q], 0)];
	[_textView scrollRangeToVisible:_textView.selectedRange];
	return YES;
}

// the core made an edit the view asked for: the caret goes where it said
- (void)formattedEditDone:(int)rc caret:(size_t)caret {
	if (rc == BRS_DONE) {
		[self selectQuietly:NSMakeRange(MIN(caret, _storage.length), 0)];
		return;
	}
	[self commandDone:rc start:caret end:caret];
}

// Backspace: a block's markers go first, else the character before the hidden text
- (BOOL)textView:(BRSEditorTextView *)tv deleteForward:(BOOL)forward {
	return forward ? [self deleteForwardFormatted] : [self deleteBackwardFormatted];
}

- (BOOL)deleteBackwardFormatted {
	if (!_style.formatted || !_ed || _textView.selectedRange.length)
		return NO;
	if (![self commandsAllowed]) {
		NSBeep();
		return YES;
	}
	const NSUInteger at = _textView.selectedRange.location;
	size_t out			= at;
	_inCommand			= YES;
	int rc				= brs_editor_backspace(_ed, at, &out);
	_inCommand			= NO;
	if (rc != BRS_DONE) {
		[self formattedEditDone:rc caret:out];
		return YES;
	}
	if (out == 0 || out > _storage.length) {
		NSBeep();
		return YES;
	}
	NSRange ch	 = [_storage.string rangeOfComposedCharacterSequenceAtIndex:out - 1];
	ch			 = [self textView:_textView rangeForEditOfRange:NSMakeRange(ch.location, out - ch.location)];
	size_t caret = ch.location;
	_inCommand	 = YES;
	rc			 = brs_editor_type(_ed, ch.location, NSMaxRange(ch), "", 0, &caret);
	_inCommand	 = NO;
	[self formattedEditDone:rc caret:caret];
	return YES;
}

// Delete: the character after the hidden text after the caret
- (BOOL)deleteForwardFormatted {
	if (!_style.formatted || !_ed || _textView.selectedRange.length)
		return NO;
	if (![self commandsAllowed]) {
		NSBeep();
		return YES;
	}
	NSString *str		 = _storage.string;
	const NSUInteger len = str.length;
	NSUInteger q		 = _textView.selectedRange.location;
	while (q < len && [self concealedAt:q])
		q++;
	if (q >= len) {
		NSBeep();
		return YES;
	}
	NSRange ch	 = [self textView:_textView rangeForEditOfRange:[str rangeOfComposedCharacterSequenceAtIndex:q]];
	size_t caret = _textView.selectedRange.location;
	_inCommand	 = YES;
	const int rc = brs_editor_type(_ed, ch.location, NSMaxRange(ch), "", 0, &caret);
	_inCommand	 = NO;
	[self formattedEditDone:rc caret:caret];
	return YES;
}

- (BOOL)textView:(BRSEditorTextView *)tv takeEditOfRange:(NSRange)range string:(NSString *)string {
	if (!_style.formatted || !_ed || !range.length || ![self commandsAllowed])
		return NO;
	NSData *d = [string dataUsingEncoding:NSUTF8StringEncoding];
	if (!d)
		return NO;
	const NSRange r = [self textView:tv rangeForEditOfRange:range];
	size_t caret	= r.location;
	_inCommand		= YES;
	const int rc	= brs_editor_type(_ed, r.location, NSMaxRange(r), d.bytes, d.length, &caret);
	_inCommand		= NO;
	[self formattedEditDone:rc caret:caret];
	return YES;
}

- (NSRange)textView:(BRSEditorTextView *)textView rangeForEditOfRange:(NSRange)range {
	if (!range.length)
		return NSMakeRange([self insertionIndexOutsideAttachments:range.location], 0);
	NSUInteger a = range.location, b = NSMaxRange(range);
	NSRange as = [self attachmentAround:a], bs = [self attachmentAround:b];
	if (as.location != NSNotFound)
		a = as.location;
	if (bs.location != NSNotFound)
		b = NSMaxRange(bs);
	return NSMakeRange(a, b - a);
}

- (NSDictionary<NSAttributedStringKey, id> *)textView:(NSTextView *)tv
						 shouldChangeTypingAttributes:(NSDictionary<NSAttributedStringKey, id> *)old
										 toAttributes:(NSDictionary<NSAttributedStringKey, id> *)attrs {
	// what is typed looks like plain text until its spans come (the next turn)
	return _style.bodyAttributes;
}


/* ==== commands of the core ==== */

- (BOOL)commandsAllowed {
	return _ed && _textView.editable && !_textView.hasMarkedText && !_pending.count && !_needsReload;
}

// a command made its change in the core (it came through the remote-edit callback): select what
// it gave, restyle, and tell sync
- (void)commandDone:(int)rc start:(size_t)start end:(size_t)end {
	if (_needsReload)
		[self applyPending];
	if (rc == BRS_ERR_STATE) {
		[self noteWentAwayLater];
		return;
	}
	if (rc < 0) {
		[self reportError:rc];
		return;
	}
	if (rc == BRS_DONE)
		return;
	const NSUInteger len = _storage.length;
	start				 = MIN(start, len);
	end					 = MIN(MAX(start, end), len);
	[self selectQuietly:NSMakeRange(start, end - start)];
	[self saveAnchors];
	[_textView scrollRangeToVisible:_textView.selectedRange];
	[self ownChangeDone];
}

- (void)ownChangeDone {
	[self refreshStyles];
	[_library noteDidEdit];
	[self scheduleFlush];
}

- (void)runCommand:(int (^)(brs_editor_t *ed, size_t *start, size_t *end))command {
	if (![self commandsAllowed]) {
		NSBeep();
		return;
	}
	const NSRange sel = _textView.selectedRange;
	size_t s = sel.location, e = NSMaxRange(sel);
	_inCommand	 = YES;
	const int rc = command(_ed, &s, &e);
	_inCommand	 = NO;
	if (rc == BRS_DONE)
		NSBeep(); // not for here: a list command outside a list, a link over lines
	[self commandDone:rc start:s end:e];
}

- (void)format:(enum brs_format_t)format {
	[self runCommand:^int(brs_editor_t *ed, size_t *s, size_t *e) {
	  return brs_editor_format(ed, *s, *e, format, s, e);
	}];
}

- (BOOL)textView:(NSTextView *)tv doCommandBySelector:(SEL)sel {
	// Shift-Return: a line break inside the list item or quote, as in Notes
	const BOOL shift = (NSApp.currentEvent.type == NSEventTypeKeyDown) && (NSApp.currentEvent.modifierFlags & NSEventModifierFlagShift);
	// in a table first (Return, Tab: the next cell or row, as in Notes), else the list commands
	const BOOL up = sel == @selector(insertLineBreak:) || (sel == @selector(insertNewline:) && shift);
	if (sel == @selector(insertNewline:) && [self tableKey:up ? BRS_TABLE_ROW_UP : BRS_TABLE_ROW_DOWN])
		return YES;
	if (sel == @selector(insertLineBreak:) && [self tableKey:BRS_TABLE_ROW_UP])
		return YES;
	if (sel == @selector(insertNewlineIgnoringFieldEditor:) && [self tableKey:BRS_TABLE_LINE_BREAK])
		return YES;
	if (sel == @selector(insertTab:) && [self tableKey:BRS_TABLE_NEXT_CELL])
		return YES;
	if (sel == @selector(insertBacktab:) && [self tableKey:BRS_TABLE_PREV_CELL])
		return YES;
	if (up)
		return [self returnKey:YES];
	if (sel == @selector(insertNewline:))
		return [self returnKey:NO];
	// Option-Tab: a tab character even in a list item, as in Notes
	if (sel == @selector(insertTabIgnoringFieldEditor:)) {
		[_textView insertText:@"\t" replacementRange:_textView.selectedRange];
		return YES;
	}
	if (sel == @selector(insertTab:) || sel == @selector(insertBacktab:))
		return [self tabKey:sel == @selector(insertTab:)];
	// the formatted view: the keys that would land in hidden text (Backspace and Delete: the text view's)
	if (sel == @selector(moveLeft:) || sel == @selector(moveBackward:))
		return [self stepCaretRight:NO];
	if (sel == @selector(moveRight:) || sel == @selector(moveForward:))
		return [self stepCaretRight:YES];
	return NO;
}

// Return: the core continues a list or a quote (soft: stays in the item, no new marker);
// BRS_DONE: the view breaks the line itself
- (BOOL)returnKey:(BOOL)soft {
	if (![self commandsAllowed])
		return NO;
	NSRange sel = _textView.selectedRange;
	if (sel.length) {
		// the selection goes first, as the user's edit
		if ([_textView shouldChangeTextInRange:sel replacementString:@""]) {
			[_storage replaceCharactersInRange:sel withString:@""];
			[_textView didChangeText];
		}
		if (_pending.count || _needsReload)
			return YES; // the core refused it and the view is being put back: no line break either
		[self selectQuietly:NSMakeRange(MIN(_textView.selectedRange.location, _storage.length), 0)];
	}
	size_t caret = _textView.selectedRange.location;
	_inCommand	 = YES;
	const int rc = soft ? brs_editor_line_break(_ed, caret, &caret) : brs_editor_newline(_ed, caret, &caret);
	_inCommand	 = NO;
	if (rc == BRS_DONE && soft) {
		[_textView insertText:@"\n" replacementRange:_textView.selectedRange]; // NSTextView's would be insertNewline: again
		return YES;
	}
	if (rc == BRS_DONE)
		return NO;
	[self commandDone:rc start:caret end:caret];
	return YES;
}

// Tab and Shift-Tab: list items move in and out; BRS_DONE (no list): the view's own tab
// the caret is in a pipe table (the style marks it; the core decides the rest)
- (BOOL)caretInTable {
	const NSRange sel	 = _textView.selectedRange;
	const NSUInteger len = _storage.length;
	if (!_ed || !len)
		return NO;
	NSUInteger i = MIN(sel.location, len - 1);
	if ([_storage attribute:BRSTableAttribute atIndex:i effectiveRange:NULL])
		return YES;
	// at the end of a table line: the character before
	return i > 0 && [_storage attribute:BRSTableAttribute atIndex:i - 1 effectiveRange:NULL] != nil;
}

// a key in a table: NO (nothing done) outside one, for the key's usual meaning
- (BOOL)tableKey:(enum brs_table_op_t)op {
	if (![self commandsAllowed] || ![self caretInTable])
		return NO;
	const NSRange sel = _textView.selectedRange;
	size_t s = sel.location, e = NSMaxRange(sel);
	_inCommand	 = YES;
	const int rc = brs_editor_table(_ed, s, e, op, &s, &e);
	_inCommand	 = NO;
	if (rc == BRS_DONE)
		return NO;
	[self commandDone:rc start:s end:e];
	return YES;
}

- (BOOL)textViewSelectAll:(BRSEditorTextView *)tv {
	return _ed && [self caretInTable] && [self tableKey:BRS_TABLE_SELECT];
}

- (BOOL)tabKey:(BOOL)inward {
	if (![self commandsAllowed])
		return NO;
	const NSRange sel = _textView.selectedRange;
	size_t s = sel.location, e = NSMaxRange(sel);
	_inCommand	 = YES;
	const int rc = inward ? brs_editor_indent(_ed, s, e, &s, &e) : brs_editor_outdent(_ed, s, e, &s, &e);
	_inCommand	 = NO;
	if (rc == BRS_DONE)
		return NO;
	[self commandDone:rc start:s end:e];
	return YES;
}

- (void)toggleTaskAt:(NSUInteger)pos {
	if (![self commandsAllowed])
		return;
	_inCommand	 = YES;
	const int rc = brs_editor_toggle_task(_ed, pos);
	_inCommand	 = NO;
	if (_needsReload)
		[self applyPending];
	if (rc == BRS_ERR_STATE) {
		[self noteWentAwayLater];
		return;
	}
	if (rc < 0) {
		if (rc == BRS_ERR_NOTFOUND)
			NSBeep();
		else
			[self reportError:rc];
		return;
	}
	// the box changed under the selection: it stays where it was
	[self restoreAnchors];
	[self ownChangeDone];
}

// the checkbox of the task on the caret's line, from the core's spans (always up to date)
- (NSUInteger)checkboxOnCaretLine {
	const struct brs_span_t *spans = NULL;
	size_t n					   = 0;
	if (!_ed || brs_editor_spans(_ed, &spans, &n) < 0)
		return NSNotFound;
	const NSRange line = [_storage.string lineRangeForRange:NSMakeRange(MIN(_textView.selectedRange.location, _storage.length), 0)];
	for (size_t i = 0; i < n; i++)
		if (spans[i].style == BRS_STYLE_TASK && NSLocationInRange(spans[i].start, line))
			return spans[i].start + 1;
	return NSNotFound;
}

- (void)reportError:(int)rc {
	switch (rc) {
	case BRS_ERR_BUSY:
		// another copy of the app holds the database: the view is back, typing again works
		NSBeep();
		return;
	case BRS_ERR_RANGE:
	case BRS_ERR_INVALID:
	case BRS_ERR_STATE:
	case BRS_ERR_NOTFOUND:
		return;
	default:
		break;
	}
	NSWindow *w = self.view.window;
	if (w.isVisible)
		[w presentError:BRSErrorMake(rc) modalForWindow:w delegate:nil didPresentSelector:NULL contextInfo:NULL];
}


/* ==== marked text (IME) ==== */

// while the view has marked text the library holds sync's responses (docs/api.md §8, IME)
- (void)textViewMarkedTextDidChange:(BRSEditorTextView *)tv {
	const BOOL marked = tv.hasMarkedText;
	if (marked && !_composing) {
		_composing = YES;
		[_library beginComposition];
	} else if (!marked && _composing) {
		_composing = NO;
		[self releaseComposition];
		_restyleDue = YES;
		[self scheduleBatchEnd];
	}
}

// the end of a composition lets sync hand its held responses to the core at once: never from
// inside a call of the core (a remote edit, a command), where that would nest in it
- (void)releaseComposition {
	if (!_inRemoteEdit && !_inReplace && !_inCommand) {
		[_library endComposition];
		return;
	}
	BRSLibrary *library = _library;
	dispatch_async(dispatch_get_main_queue(), ^{
	  [library endComposition];
	});
}

// the text is about to change under the marked text (a whole reload, an edit of another window
// of the note) or the editor closes: the composition is committed as it stands (its text is in
// the core already) and ends, so the input method starts afresh and the library's count balances
- (void)endMarkedText {
	if (_textView.hasMarkedText) {
		// committing may retype the same characters: never sent to the core (this can run inside its
		// callback); if they did change, the view is reloaded from the core
		NSString *before = [_storage.string copy];
		_applyingRemote++;
		[_textView.inputContext discardMarkedText];
		[_textView unmarkText];
		_applyingRemote--;
		if (![before isEqualToString:_storage.string]) {
			_needsReload = YES;
			[self scheduleBatchEnd];
		}
	}
	if (_composing) {
		_composing = NO;
		[self releaseComposition];
	}
}


/* ==== mouse, paste, drop ==== */

- (BOOL)textView:(BRSEditorTextView *)tv mouseDown:(NSEvent *)event {
	if (!_ed)
		return NO;
	const NSPoint p	   = [tv convertPoint:event.locationInWindow fromView:nil];
	const NSUInteger i = [tv characterIndexAtPoint:p];
	if (i == NSNotFound || i >= _storage.length)
		return NO;
	if ([_presenter clickAtCharacterIndex:i])
		return YES;
	NSRange box;
	NSNumber *task = [_storage attribute:BRSTaskAttribute atIndex:i effectiveRange:&box];
	if (task && event.clickCount == 1 && [self commandsAllowed]) {
		NSRect r = [_layout checkboxRectForCharacterRange:box origin:tv.textContainerOrigin];
		if (NSPointInRect(p, NSInsetRect(r, -3, -3))) {
			[tv.window makeFirstResponder:tv];
			[self toggleTaskAt:box.location + 1];
			return YES;
		}
	}
	NSURL *url = [_storage attribute:BRSURLAttribute atIndex:i effectiveRange:NULL];
	if (url && (event.modifierFlags & NSEventModifierFlagCommand)) {
		[NSWorkspace.sharedWorkspace openURL:url];
		return YES;
	}
	return NO;
}

- (void)deleteSelectionAsUserEdit {
	const NSRange sel = _textView.selectedRange;
	if (sel.length && [_textView shouldChangeTextInRange:sel replacementString:@""]) {
		[_storage replaceCharactersInRange:sel withString:@""];
		[_textView didChangeText];
	}
}

- (BOOL)textView:(BRSEditorTextView *)tv paste:(NSPasteboard *)pb plain:(BOOL)plain {
	if (!_ed || !tv.editable)
		return NO;
	brs_editor_break_undo(_ed);
	if (!plain && [_presenter canInsertFromPasteboard:pb]) {
		[self deleteSelectionAsUserEdit];
		if (!_pending.count && !_needsReload)
			[self insertAttachments:^BOOL {
			  return [self->_presenter insertFromPasteboard:pb atPosition:tv.selectedRange.location];
			}];
		return YES;
	}
	NSString *text = BRSPasteTextFromPasteboard(pb, plain);
	if (!text)
		return NO;
	// as typing does: through the text view, so a part of an attachment link takes the whole
	const NSRange sel = tv.selectedRange;
	if (!plain)
		text = BRSSeparatedTable(text, _storage.string, sel);
	if ([tv shouldChangeTextInRange:sel replacementString:text]) {
		[_storage replaceCharactersInRange:sel withString:text];
		[tv didChangeText];
		[tv setSelectedRange:NSMakeRange(sel.location + text.length, 0)];
	}
	[tv scrollRangeToVisible:tv.selectedRange];
	brs_editor_break_undo(_ed);
	return YES;
}

- (BOOL)textView:(BRSEditorTextView *)tv canTakeDrop:(id<NSDraggingInfo>)info {
	return [self commandsAllowed] && [_presenter canInsertFromPasteboard:info.draggingPasteboard];
}

- (BOOL)textView:(BRSEditorTextView *)tv takeDrop:(id<NSDraggingInfo>)info atIndex:(NSUInteger)index {
	if (![self commandsAllowed])
		return NO;
	brs_editor_break_undo(_ed);
	const NSUInteger at = [self insertionIndexOutsideAttachments:MIN(index, _storage.length)];
	return [self insertAttachments:^BOOL {
	  return [self->_presenter insertFromPasteboard:info.draggingPasteboard atPosition:at];
	}];
}

// the presenter adds attachments through the core (brs_editor_attach): the links come back as
// remote edits. Those made right away leave the caret after the last one, as a paste does; any
// made later follow the anchors like other remote edits
- (BOOL)insertAttachments:(BOOL (^)(void))insert {
	_lastRemoteEnd = NSNotFound;
	_inCommand	   = YES;
	const BOOL ok  = insert();
	_inCommand	   = NO;
	if (_lastRemoteEnd != NSNotFound && _ed)
		[self commandDone:BRS_OK start:_lastRemoteEnd end:_lastRemoteEnd];
	else if (_needsReload || _pending.count)
		[self scheduleBatchEnd];
	else
		// a copied link pasted as text is the user's edit, whose selection change was not anchored
		// under _inCommand: anchor it now, or the next remote change would put the caret back
		[self saveAnchors];
	return ok;
}

// an insertion point inside an attachment link goes to its nearer edge
- (NSUInteger)insertionIndexOutsideAttachments:(NSUInteger)index {
	const NSRange a = [self attachmentAround:index];
	if (a.location == NSNotFound)
		return index;
	return index - a.location <= NSMaxRange(a) - index ? a.location : NSMaxRange(a);
}

- (NSUInteger)textView:(BRSEditorTextView *)textView insertionIndexForIndex:(NSUInteger)index {
	return [self insertionIndexOutsideAttachments:index];
}


/* ==== actions ==== */

- (void)undo:(id)sender {
	// a note in the trash is read-only: there ⌘Z can only mean the deletion
	if (_note.trashed && self.trashUndo.canUndo)
		[self.trashUndo undo];
	else
		[self undoRedo:NO];
}

- (void)redo:(id)sender {
	[self undoRedo:YES];
}

- (void)undoRedo:(BOOL)redo {
	if (![self commandsAllowed]) {
		NSBeep();
		return;
	}
	size_t s = 0, e = 0;
	_inCommand	 = YES;
	const int rc = redo ? brs_editor_redo(_ed, &s, &e) : brs_editor_undo(_ed, &s, &e);
	_inCommand	 = NO;
	if (rc == BRS_DONE)
		NSBeep();
	[self commandDone:rc start:s end:e];
}

- (void)undoStateCanUndo:(BOOL)canUndo canRedo:(BOOL)canRedo {
	_canUndo = canUndo;
	_canRedo = canRedo;
}

- (IBAction)formatTitle:(id)sender {
	[self format:BRS_FORMAT_TITLE];
}

- (IBAction)formatHeading:(id)sender {
	[self format:BRS_FORMAT_HEADING2];
}

- (IBAction)formatSubheading:(id)sender {
	[self format:BRS_FORMAT_HEADING3];
}

- (IBAction)formatBody:(id)sender {
	[self format:BRS_FORMAT_BODY];
}

// Notes' Monostyle is a block: lines (or the caret's line) become a code block; a part of a line
// becomes inline code
- (IBAction)formatMonostyle:(id)sender {
	const NSRange sel = _textView.selectedRange;
	NSString *text	  = _storage.string;
	BOOL inlineCode	  = NO;
	if (sel.length && NSMaxRange(sel) <= text.length) {
		NSString *part	 = [text substringWithRange:sel];
		NSUInteger start = 0, contentsEnd = 0;
		[text getLineStart:&start end:NULL contentsEnd:&contentsEnd forRange:NSMakeRange(sel.location, 0)];
		NSCharacterSet *ws = NSCharacterSet.whitespaceCharacterSet;
		NSString *line	   = [[text substringWithRange:NSMakeRange(start, contentsEnd - start)] stringByTrimmingCharactersInSet:ws];
		const BOOL oneLine = [part rangeOfCharacterFromSet:NSCharacterSet.newlineCharacterSet].location == NSNotFound;
		inlineCode		   = oneLine && ![[part stringByTrimmingCharactersInSet:ws] isEqualToString:line];
	}
	[self format:inlineCode ? BRS_FORMAT_CODE : BRS_FORMAT_CODE_BLOCK];
}

- (IBAction)formatBold:(id)sender {
	[self format:BRS_FORMAT_BOLD];
}

- (IBAction)formatItalic:(id)sender {
	[self format:BRS_FORMAT_ITALIC];
}

- (IBAction)formatStrikethrough:(id)sender {
	[self format:BRS_FORMAT_STRIKE];
}

- (IBAction)addLink:(id)sender {
	[self runCommand:^int(brs_editor_t *ed, size_t *s, size_t *e) {
	  return brs_editor_link(ed, *s, *e, s, e);
	}];
}

- (IBAction)insertDivider:(id)sender {
	[self runCommand:^int(brs_editor_t *ed, size_t *s, size_t *e) {
	  const int rc = brs_editor_insert_rule(ed, *s, s);
	  *e		   = *s;
	  return rc;
	}];
}

// two columns, two rows, as Notes starts one
- (IBAction)insertNoteTable:(id)sender {
	[self runCommand:^int(brs_editor_t *ed, size_t *s, size_t *e) {
	  return brs_editor_insert_table(ed, *s, 2, 2, s, e);
	}];
}

- (void)tableCommand:(enum brs_table_op_t)op {
	if (![self tableKey:op])
		NSBeep();
}

- (IBAction)tableAddRowAbove:(id)sender {
	[self tableCommand:BRS_TABLE_ADD_ROW_ABOVE];
}

- (IBAction)tableAddRowBelow:(id)sender {
	[self tableCommand:BRS_TABLE_ADD_ROW_BELOW];
}

- (IBAction)tableAddColumnLeft:(id)sender {
	[self tableCommand:BRS_TABLE_ADD_COLUMN_LEFT];
}

- (IBAction)tableAddColumnRight:(id)sender {
	[self tableCommand:BRS_TABLE_ADD_COLUMN_RIGHT];
}

- (IBAction)tableDeleteRow:(id)sender {
	[self tableCommand:BRS_TABLE_DELETE_ROW];
}

- (IBAction)tableDeleteColumn:(id)sender {
	[self tableCommand:BRS_TABLE_DELETE_COLUMN];
}

- (IBAction)tableAlign:(id)sender {
	[self tableCommand:BRS_TABLE_ALIGN];
}

- (IBAction)moveItemUp:(id)sender {
	[self runCommand:^int(brs_editor_t *ed, size_t *s, size_t *e) {
	  return brs_editor_move_item(ed, *s, *e, false, s, e);
	}];
}

- (IBAction)moveItemDown:(id)sender {
	[self runCommand:^int(brs_editor_t *ed, size_t *s, size_t *e) {
	  return brs_editor_move_item(ed, *s, *e, true, s, e);
	}];
}

- (IBAction)formatChecklist:(id)sender {
	[self format:BRS_FORMAT_TASK];
}

- (IBAction)formatBulletList:(id)sender {
	[self format:BRS_FORMAT_BULLET];
}

- (IBAction)formatDashedList:(id)sender {
	[self format:BRS_FORMAT_DASHED];
}

- (IBAction)formatNumberedList:(id)sender {
	[self format:BRS_FORMAT_NUMBERED];
}

- (IBAction)formatQuote:(id)sender {
	[self format:BRS_FORMAT_QUOTE];
}

- (IBAction)indentLines:(id)sender {
	[self runCommand:^int(brs_editor_t *ed, size_t *s, size_t *e) {
	  return brs_editor_indent(ed, *s, *e, s, e);
	}];
}

- (IBAction)outdentLines:(id)sender {
	[self runCommand:^int(brs_editor_t *ed, size_t *s, size_t *e) {
	  return brs_editor_outdent(ed, *s, *e, s, e);
	}];
}

- (IBAction)toggleTaskAtCaret:(id)sender {
	if (![self commandsAllowed]) {
		NSBeep();
		return;
	}
	const NSUInteger pos = [self checkboxOnCaretLine];
	if (pos == NSNotFound)
		NSBeep();
	else
		[self toggleTaskAt:pos];
}

- (IBAction)attachFile:(id)sender {
	if (![self commandsAllowed])
		return;
	brs_editor_break_undo(_ed);
	[_presenter chooseFilesAndInsertAtPosition:_textView.selectedRange.location];
}

- (IBAction)makeTextBigger:(id)sender {
	[BRSEditorStyle stepFontSize:1];
}

- (IBAction)makeTextSmaller:(id)sender {
	[BRSEditorStyle stepFontSize:-1];
}

- (IBAction)makeTextStandardSize:(id)sender {
	[BRSEditorStyle stepFontSize:0];
}

- (void)presentFailure:(NSError *)error {
	NSWindow *w = self.view.window;
	if (w)
		[w presentError:error modalForWindow:w delegate:nil didPresentSelector:NULL contextInfo:NULL];
	else
		[NSApp presentError:error];
}

- (IBAction)togglePinned:(id)sender {
	NSError *error = nil;
	if (_note && ![_library pinNote:_noteID pinned:!_note.pinned error:&error])
		[self presentFailure:error];
	[self refreshNote];
}

// the window gives its parts one; alone, a part has its own
- (BRSTrashUndo *)trashUndo {
	if (!_trashUndo)
		_trashUndo = [[BRSTrashUndo alloc] initWithLibrary:_library];
	return _trashUndo;
}

- (IBAction)trashNote:(id)sender {
	NSError *error = nil;
	if (_note && ![self.trashUndo trashNotes:@[ _noteID ] error:&error])
		[self presentFailure:error];
	[self refreshNote];
}

- (IBAction)restoreNote:(id)sender {
	NSError *error = nil;
	if (_note && ![_library restoreNote:_noteID error:&error])
		[self presentFailure:error];
	[self refreshNote];
}

- (IBAction)exportMarkdown:(id)sender {
	if (!_noteID)
		return;
	NSError *error = nil;
	NSString *text = [_library textOfNote:_noteID error:&error];
	if (!text) {
		[self presentFailure:error];
		return;
	}
	// the same name as the note list's export gives: no slashes or colons, at most 100 characters
	NSString *title = _note.title.length ? _note.title : T(@"New Note");
	title			= [[title componentsSeparatedByCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"/:"]]
			componentsJoinedByString:@"-"];
	if (title.length > 100)
		title = [title substringToIndex:[title rangeOfComposedCharacterSequenceAtIndex:100].location];
	NSSavePanel *panel					 = [NSSavePanel savePanel];
	panel.canCreateDirectories			 = YES;
	UTType *md							 = [UTType typeWithFilenameExtension:@"md"];
	panel.allowedContentTypes			 = md ? @[ md ] : @[];
	panel.nameFieldStringValue			 = [title stringByAppendingPathExtension:@"md"];
	__weak BRSEditorViewController *weak = self;
	void (^done)(NSModalResponse)		 = ^(NSModalResponse r) {
	  if (r != NSModalResponseOK || !panel.URL)
		  return;
	  NSError *e = nil;
	  if (![text writeToURL:panel.URL atomically:YES encoding:NSUTF8StringEncoding error:&e])
		  [weak presentFailure:e];
	};
	NSWindow *w = self.view.window;
	if (w)
		[panel beginSheetModalForWindow:w completionHandler:done];
	else
		done([panel runModal]);
}


/* ==== validation ==== */

- (BOOL)validateAction:(SEL)a menuItem:(NSMenuItem *)item {
	// the titles are plain again after a deletion's ("Undo Delete Note") in the list
	if (a == @selector(undo:)) {
		const BOOL deletion = _note.trashed && self.trashUndo.canUndo;
		item.title			= deletion ? self.trashUndo.undoMenuItemTitle : NSLocalizedStringFromTable(@"Undo", @"Menu", nil);
		return deletion || ([self commandsAllowed] && _canUndo);
	}
	if (a == @selector(redo:)) {
		item.title = NSLocalizedStringFromTable(@"Redo", @"Menu", nil);
		return [self commandsAllowed] && _canRedo;
	}
	if (a == @selector(togglePinned:)) {
		item.title = _note.pinned ? T(@"Unpin Note") : T(@"Pin Note");
		return _note && !_note.trashed;
	}
	if (a == @selector(trashNote:))
		return _note && !_note.trashed;
	if (a == @selector(restoreNote:))
		return _note.trashed;
	if (a == @selector(exportMarkdown:))
		return _ed != NULL;
	if (a == @selector(makeTextBigger:) || a == @selector(makeTextSmaller:) || a == @selector(makeTextStandardSize:))
		return YES;
	// the table items only in a table: their keys (⌥⌘ arrows) stay the text view's elsewhere
	if (a == @selector(tableAddRowAbove:) || a == @selector(tableAddRowBelow:) || a == @selector(tableAddColumnLeft:) ||
			a == @selector(tableAddColumnRight:) || a == @selector(tableDeleteRow:) || a == @selector(tableDeleteColumn:) ||
			a == @selector(tableAlign:))
		return [self commandsAllowed] && [self caretInTable];
	if (a == @selector(formatTitle:) || a == @selector(formatHeading:) || a == @selector(formatSubheading:) ||
			a == @selector(formatBody:) || a == @selector(formatMonostyle:) || a == @selector(addLink:) || a == @selector(insertDivider:) ||
			a == @selector(insertNoteTable:) || a == @selector(moveItemUp:) || a == @selector(moveItemDown:) ||
			a == @selector(formatBold:) || a == @selector(formatItalic:) || a == @selector(formatStrikethrough:) ||
			a == @selector(formatChecklist:) || a == @selector(formatBulletList:) || a == @selector(formatDashedList:) ||
			a == @selector(formatNumberedList:) || a == @selector(formatQuote:) || a == @selector(indentLines:) ||
			a == @selector(outdentLines:) || a == @selector(toggleTaskAtCaret:) || a == @selector(attachFile:))
		return [self commandsAllowed] && !(a == @selector(attachFile:) && _presenter.inserting);
	return YES;
}

- (BOOL)validateMenuItem:(NSMenuItem *)item {
	return [self validateAction:item.action menuItem:item];
}

- (BOOL)validateToolbarItem:(NSToolbarItem *)item {
	return [self validateAction:item.action menuItem:nil];
}

@end
