#import "Editor/BRSEditorViewController.h"

#import "App/BRSActions.h"
#import "Editor/BRSEditorFormatPanel.h"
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
// the touch target of a checkbox (Human Interface Guidelines: 44 pt)
static const CGFloat checkboxTarget = 44;

static BOOL keysInMenuBar;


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


/* ==== the editor's parts that its helpers below use ==== */

@interface BRSEditorViewController ()
- (CGRect)checkboxFrameAt:(NSUInteger)location;
- (nullable NSNumber *)checkboxStateAt:(NSUInteger)location;
- (void)toggleTaskAt:(NSUInteger)pos;
- (nullable NSArray *)rootAccessibilityElements;
@end


/* ==== accessibility: the checkboxes ==== */

// a checkbox of the text as an element of its own: VoiceOver toggles it, UI tests tap it
@interface BRSCheckboxElement : UIAccessibilityElement
@property(weak) BRSEditorViewController *editor;
@property NSUInteger location; // of its "["
@end

@implementation BRSCheckboxElement

- (CGRect)accessibilityFrame {
	BRSEditorViewController *e = _editor;
	return e ? [e checkboxFrameAt:_location] : CGRectZero;
}

- (UIAccessibilityTraits)accessibilityTraits {
	BRSEditorViewController *e = _editor;
	const BOOL checked		   = e && [e checkboxStateAt:_location].boolValue;
	return UIAccessibilityTraitButton | UIAccessibilityTraitToggleButton | (checked ? UIAccessibilityTraitSelected : 0);
}

- (NSString *)accessibilityValue {
	BRSEditorViewController *e = _editor;
	return e && [e checkboxStateAt:_location].boolValue ? @"1" : @"0";
}

- (BOOL)accessibilityActivate {
	BRSEditorViewController *e = _editor;
	if (!e || ![e checkboxStateAt:_location])
		return NO;
	[e toggleTaskAt:_location + 1];
	return YES;
}

@end

// the editor's view: the text, then its checkboxes, to accessibility
@interface BRSEditorRootView : UIView
@property(weak) BRSEditorViewController *editor;
@end

@implementation BRSEditorRootView

- (NSArray *)accessibilityElements {
	BRSEditorViewController *e = _editor;
	return [e rootAccessibilityElements] ?: [super accessibilityElements];
}

@end


/* ==== the editor ==== */

@interface BRSEditorViewController () <UITextViewDelegate, NSTextStorageDelegate, BRSEditorTextViewHost, UIGestureRecognizerDelegate,
		UIPopoverPresentationControllerDelegate, BRSActions>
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

	NSTextStorage *_storage; // owns the layout manager, which holds it weakly: kept here
	BRSEditorLayoutManager *_layout;
	BRSEditorTextView *_textView;
	UILabel *_dateLabel;

	// changes not typed by the user are being applied to the view: not sent back
	NSUInteger _applyingRemote;
	// inside brs_editor_replace (from the storage's processing) or a command of the core
	BOOL _inReplace, _inCommand;
	// remote edits held back while the storage processed an edit, or the view must be reloaded
	NSMutableArray<BRSPendingEdit *> *_pending;
	BOOL _needsReload;
	// text typed by the editor itself (a line break, a tab): the view's own, not a command again
	BOOL _typingPlain;
	// the user's edit moved the selection: that move is no other step of undo
	BOOL _userEdited;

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

	// taps the text view must not see: checkboxes, links out of editing, attachments
	UITapGestureRecognizer *_tap;
	UIKeyModifierFlags _tapModifiers;
	NSArray<BRSCheckboxElement *> *_checkboxElements;

	// the bars: every item of a kind (one per bar it is in)
	NSMutableDictionary<NSString *, NSMutableArray<UIBarButtonItem *> *> *_items;
	// the navigation bar's item of each kind (an item is in one bar only)
	NSMutableDictionary<NSString *, UIBarButtonItem *> *_navItems;
	// the navigation controller's toolbar is this editor's while it is on screen: shown or hidden
	// as it was when the editor came, when it goes
	BOOL _ownsToolbar, _toolbarWasHidden;
	// the Format panel: the keyboard's place on iPhone, a popover on iPad
	BRSEditorFormatPanel *_panel;
	UIInputView *_panelInput;
	UIViewController *_panelPopover;
}

@synthesize noteID = _noteID;

+ (BOOL)keyCommandsInMenuBar {
	return keysInMenuBar;
}

+ (void)setKeyCommandsInMenuBar:(BOOL)inMenuBar {
	keysInMenuBar = inMenuBar;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	if (!(self = [super initWithNibName:nil bundle:nil]))
		return nil;
	_library				 = library;
	_pending				 = [NSMutableArray array];
	_items					 = [NSMutableDictionary dictionary];
	_navItems				 = [NSMutableDictionary dictionary];
	NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
	[nc addObserver:self selector:@selector(libraryDidChange:) name:BRSLibraryDidChangeNotification object:library];
	[nc addObserver:self selector:@selector(libraryDidApplyRemoteChanges:) name:BRSLibraryDidApplyRemoteChangesNotification object:library];
	[nc addObserver:self selector:@selector(styleDidChange:) name:BRSEditorStyleDidChangeNotification object:nil];
	return self;
}

- (void)dealloc {
	[NSNotificationCenter.defaultCenter removeObserver:self];
	[self closeEditor];
	// the text view and the storage may outlive us: their delegates are not all weak
	_textView.delegate				   = nil;
	_textView.host					   = nil;
	_storage.delegate				   = nil;
	_attachmentPresenter.editor		   = NULL;
	_attachmentPresenter.noteDidChange = nil;
}

- (UITextView *)textView {
	[self loadViewIfNeeded];
	return _textView;
}

- (NSString *)noteID {
	return _noteID;
}


/* ==== the view ==== */

- (void)loadView {
	BRSEditorRootView *root = [[BRSEditorRootView alloc] initWithFrame:CGRectMake(0, 0, 390, 600)];
	root.editor				= self;
	root.backgroundColor	= UIColor.systemBackgroundColor;
	_style					= [self newStyleFor:root];

	// TextKit 1, built by hand: the attachment presenter and our checkboxes draw through the
	// NSLayoutManager (docs/api.md §8, attachments; docs/design.md §11)
	_storage		  = [[NSTextStorage alloc] init];
	_storage.delegate = self;
	_layout			  = [[BRSEditorLayoutManager alloc] init];
	[_storage addLayoutManager:_layout];
	NSTextContainer *tc	   = [[NSTextContainer alloc] initWithSize:CGSizeMake(0, CGFLOAT_MAX)];
	tc.widthTracksTextView = YES;
	[_layout addTextContainer:tc];

	BRSEditorTextView *tv						 = [[BRSEditorTextView alloc] initWithFrame:root.bounds textContainer:tc];
	tv.translatesAutoresizingMaskIntoConstraints = NO;
	tv.alwaysBounceVertical						 = YES;
	tv.keyboardDismissMode						 = UIScrollViewKeyboardDismissModeInteractive;
	tv.backgroundColor							 = UIColor.systemBackgroundColor;
	// the Markdown is the text: no curly quotes in `code`, no em dash out of "---", no links or
	// corrections the user did not type, no text the keyboard guesses ahead
	tv.allowsEditingTextAttributes		= NO;
	tv.autocorrectionType				= UITextAutocorrectionTypeNo;
	tv.smartQuotesType					= UITextSmartQuotesTypeNo;
	tv.smartDashesType					= UITextSmartDashesTypeNo;
	tv.smartInsertDeleteType			= UITextSmartInsertDeleteTypeNo;
	tv.inlinePredictionType				= UITextInlinePredictionTypeNo;
	tv.spellCheckingType				= UITextSpellCheckingTypeYes;
	tv.dataDetectorTypes				= UIDataDetectorTypeNone;
	tv.allowedWritingToolsResultOptions = UIWritingToolsResultPlainText;
	tv.findInteractionEnabled			= YES;
	tv.font								= _style.bodyAttributes[NSFontAttributeName];
	tv.typingAttributes					= _style.bodyAttributes;
	tv.delegate							= self;
	tv.host								= self;
	tv.editable							= NO;
	tv.accessibilityIdentifier			= @"editor";
	_layout.accentColor					= tv.tintColor;
	_textView							= tv;
	[root addSubview:tv];
	// the keyboard takes the bottom of the view; out of editing the text runs to the bottom
	// edge, under the bars
	root.keyboardLayoutGuide.usesBottomSafeArea		 = NO;
	root.keyboardLayoutGuide.followsUndockedKeyboard = YES;
	[NSLayoutConstraint activateConstraints:@[
		[tv.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
		[tv.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
		[tv.topAnchor constraintEqualToAnchor:root.topAnchor],
		[tv.bottomAnchor constraintEqualToAnchor:root.keyboardLayoutGuide.topAnchor],
	]];

	// the date of the last edit, small and grey above the text, scrolling with it (as in Notes)
	_dateLabel									 = [[UILabel alloc] init];
	_dateLabel.font								 = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
	_dateLabel.adjustsFontForContentSizeCategory = YES;
	_dateLabel.textColor						 = UIColor.secondaryLabelColor;
	_dateLabel.textAlignment					 = NSTextAlignmentCenter;
	_dateLabel.accessibilityIdentifier			 = @"noteDate";
	[tv addSubview:_dateLabel];

	// checkboxes, links and attachments take their taps before the text view does
	_tap		  = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(tapped:)];
	_tap.delegate = self;
	[tv addGestureRecognizer:_tap];

	self.view								  = root;
	self.navigationItem.largeTitleDisplayMode = UINavigationItemLargeTitleDisplayModeNever;
	[self makeBars];

	__weak BRSEditorViewController *weak = self;
	[self registerForTraitChanges:@[ UITraitPreferredContentSizeCategory.class ]
					  withHandler:^(id<UITraitEnvironment> env, UITraitCollection *previous) {
						[weak styleDidChange:nil];
					  }];
	[self registerForTraitChanges:@[ UITraitUserInterfaceStyle.class, UITraitAccessibilityContrast.class ]
					  withHandler:^(id<UITraitEnvironment> env, UITraitCollection *previous) {
						[weak redrawText];
					  }];
	[self registerForTraitChanges:@[ UITraitHorizontalSizeClass.class ]
					  withHandler:^(id<UITraitEnvironment> env, UITraitCollection *previous) {
						[weak updateNavigation];
					  }];
	[self updateEmptyState];
}

- (BRSEditorStyle *)newStyleFor:(UIView *)view {
	return [[BRSEditorStyle alloc] initWithFontSize:BRSEditorStyle.fontSize
											 traits:view.traitCollection
											   tint:view.tintColor
										  formatted:BRSEditorStyle.formatted];
}

- (void)viewDidLayoutSubviews {
	[super viewDidLayoutSubviews];
	// the text's margins: 24 pt beside it (16 on a narrow screen), room above for the date
	const BOOL compact		  = self.traitCollection.horizontalSizeClass == UIUserInterfaceSizeClassCompact;
	const CGFloat side		  = compact ? 16 : 24;
	const CGFloat dateHeight  = ceil(_dateLabel.font.lineHeight);
	const UIEdgeInsets insets = UIEdgeInsetsMake(MAX(40, 14 + dateHeight + 10), side, 40, side);
	if (!UIEdgeInsetsEqualToEdgeInsets(_textView.textContainerInset, insets))
		_textView.textContainerInset = insets;
	_dateLabel.frame = CGRectMake(0, 14, _textView.bounds.size.width, dateHeight);
}

- (void)viewWillAppear:(BOOL)animated {
	[super viewWillAppear:animated];
	UINavigationController *nav = self.navigationController;
	_ownsToolbar				= nav != nil;
	_toolbarWasHidden			= nav.toolbarHidden;
	[self updateNavigation];
}

- (void)viewWillDisappear:(BOOL)animated {
	[super viewWillDisappear:animated];
	[self closeFormatPanel:nil];
	UINavigationController *nav = self.navigationController;
	if (_ownsToolbar && nav && nav.toolbarHidden != _toolbarWasHidden)
		[nav setToolbarHidden:_toolbarWasHidden animated:animated];
	_ownsToolbar = NO;
}

- (void)viewDidDisappear:(BOOL)animated {
	[super viewDidDisappear:animated];
	if (_flushTimer) {
		[_flushTimer invalidate];
		_flushTimer = nil;
		[_library flush];
	}
}

- (void)updateEmptyState {
	if (!self.isViewLoaded)
		return;
	_textView.hidden = _ed == NULL;
	if (_ed)
		self.contentUnavailableConfiguration = nil;
	else {
		UIContentUnavailableConfiguration *c = [UIContentUnavailableConfiguration emptyConfiguration];
		c.text								 = _emptyText ?: T(@"No Note Selected");
		c.textProperties.color				 = UIColor.secondaryLabelColor;
		self.contentUnavailableConfiguration = c;
	}
	[self updateNavigation];
}

- (void)setEmptyText:(NSString *)emptyText {
	_emptyText = [emptyText copy];
	[self updateEmptyState];
}

- (void)redrawText {
	if (_storage.length)
		[_layout invalidateDisplayForCharacterRange:NSMakeRange(0, _storage.length)];
	[_textView setNeedsDisplay];
}

- (void)focusText {
	if (!_ed)
		return;
	[_textView becomeFirstResponder];
	// a new note: empty, or "\n#tag " made in a tag's list, waits for its title on the first line
	if (!_storage.length || [_storage.string characterAtIndex:0] == '\n') {
		[self selectQuietly:NSMakeRange(0, 0)];
		[self saveAnchors];
	}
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
	[self loadViewIfNeeded];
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
	[_textView setContentOffset:CGPointMake(0, -_textView.adjustedContentInset.top) animated:NO];
	_attachmentPresenter.editor = ed;
	[self refreshNote];
	[self refreshStyles];
	[_textView undoStateDidChange];
	return YES;
}

- (void)closeEditor {
	// a composition ends with its editor: the library must not hold sync for it any longer
	[self endMarkedText];
	[self closeFormatPanel:nil];
	[_styleTimer invalidate];
	_styleTimer = nil;
	if (_flushTimer) {
		[_flushTimer invalidate];
		_flushTimer = nil;
		[_library flush];
	}
	if (!_ed)
		return;
	_attachmentPresenter.editor = NULL;
	[_attachmentPresenter updateWithRefs:NULL count:0];
	brs_editor_on_remote_edit(_ed, NULL, NULL);
	brs_editor_on_undo_state(_ed, NULL, NULL);
	brs_editor_close(_ed);
	_ed = NULL;
	_generation++;
	_note	  = nil;
	_anchored = _needsReload = _batchScheduled = _restoreSelection = _restyleDue = _edited = _userEdited = NO;
	_canUndo = _canRedo = NO;
	[_pending removeAllObjects];
	_checkboxElements = nil;
	if (_textView.isFirstResponder)
		[_textView resignFirstResponder];
	_applyingRemote++;
	[_storage replaceCharactersInRange:NSMakeRange(0, _storage.length) withString:@""];
	_applyingRemote--;
	_textView.editable = NO;
	_dateLabel.text	   = @"";
	[_textView undoStateDidChange];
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
	// the trash is read-only: a note is restored before it is edited (its text can still be
	// selected and copied); spelling corrections would change it, so they are off there
	const BOOL editable = n && !n.trashed;
	if (_textView.editable != editable) {
		if (!editable && _textView.isFirstResponder)
			[_textView resignFirstResponder];
		_textView.editable			= editable;
		_textView.spellCheckingType = editable ? UITextSpellCheckingTypeYes : UITextSpellCheckingTypeNo;
	}
	static NSDateFormatter *fmt;
	if (!fmt) {
		fmt			  = [[NSDateFormatter alloc] init];
		fmt.dateStyle = NSDateFormatterLongStyle;
		fmt.timeStyle = NSDateFormatterShortStyle;
	}
	_dateLabel.text = n ? [fmt stringFromDate:n.updated] : @"";
	[self updateBarItems];
}

// Attach File: a tap shows the presenter's menu of sources, if it has one
- (void)setUpAttachItem:(UIBarButtonItem *)b {
	UIMenu *menu = [_attachmentPresenter respondsToSelector:@selector(attachMenu)] ? [_attachmentPresenter attachMenu] : nil;
	b.menu		 = menu;
	b.target	 = menu ? nil : self;
	b.action	 = menu ? NULL : @selector(attachFile:);
}

- (void)setAttachmentPresenter:(id<BRSEditorAttachmentPresenter>)presenter {
	_attachmentPresenter.editor		   = NULL;
	_attachmentPresenter.noteDidChange = nil;
	_attachmentPresenter			   = presenter;
	presenter.textView				   = self.textView;
	presenter.editor				   = _ed;
	// attachments it inserts later (one per turn) came as remote edits: restyle after each
	__weak BRSEditorViewController *weak = self;
	presenter.noteDidChange				 = ^{
	  [weak libraryDidApplyRemoteChanges:nil];
	};
	for (UIBarButtonItem *b in _items[@"attach"])
		[self setUpAttachItem:b];
	if (_ed)
		[self refreshStyles];
	[self updateBarItems];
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
	if (!self.isViewLoaded)
		return;
	const BOOL was			   = _style.formatted;
	_style					   = [self newStyleFor:self.view];
	_textView.typingAttributes = _style.bodyAttributes;
	if (!_ed)
		return;
	[self refreshStyles];
	if (was != _style.formatted) {
		// the glyphs of hidden text change with the view, and the caret goes where it may stand
		[_layout invalidateGlyphsForCharacterRange:NSMakeRange(0, _storage.length) changeInLength:0 actualCharacterRange:NULL];
		[_layout invalidateLayoutForCharacterRange:NSMakeRange(0, _storage.length) actualCharacterRange:NULL];
		[self keepSelectionOutOfHiddenText];
		[self saveAnchors];
		[self updateNavigation];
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
	_edited		= YES;
	_userEdited = YES;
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

// text typed at the selection as the keyboard would, through the text view (so the core hears
// of it as the user's edit), without a command of the core
- (void)typePlain:(NSString *)text {
	_typingPlain = YES;
	[_textView insertText:text];
	_typingPlain = NO;
}

// the user's edit of a range made by the editor (paste, an edit widened to an attachment link):
// the storage changes, its processing tells the core
- (void)userReplace:(NSRange)range with:(NSString *)text {
	if (NSMaxRange(range) > _storage.length)
		return;
	NSAttributedString *a = [[NSAttributedString alloc] initWithString:text attributes:_style.bodyAttributes];
	[_storage replaceCharactersInRange:range withAttributedString:a];
	if (!_pending.count && !_needsReload)
		_textView.selectedRange = NSMakeRange(MIN(range.location + text.length, _storage.length), 0);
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
	[self updateBarItems];
}


/* ==== styles and attachments ==== */

- (void)refreshStyles {
	if (!_ed)
		return;
	if (_textView.markedTextRange) {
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
	_applyingRemote++;
	[BRSEditorStyle applyStyled:styled toStorage:_storage];
	_applyingRemote--;
	_checkboxElements						= nil;
	const struct brs_attachment_ref_t *refs = NULL;
	size_t m								= 0;
	if (brs_editor_attachments(_ed, &refs, &m) < 0) {
		refs = NULL;
		m	 = 0;
	}
	[_attachmentPresenter updateWithRefs:refs count:m];
	[self updateFormatState];
}


/* ==== selection ==== */

- (void)selectQuietly:(NSRange)range {
	_applyingRemote++;
	_textView.selectedRange = range;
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

- (void)textViewDidChangeSelection:(UITextView *)tv {
	if ([_attachmentPresenter respondsToSelector:@selector(selectionDidChange)])
		[_attachmentPresenter selectionDidChange];
	// only the user's moves: those of remote edits and commands are put right by the anchors
	if (!_ed || _applyingRemote || _inReplace || _inCommand || _pending.count || _needsReload)
		return;
	if (!tv.markedTextRange) {
		[self keepSelectionOutOfAttachments];
		[self keepSelectionOutOfHiddenText];
		// what is typed looks like plain text until its spans come (the next turn)
		tv.typingAttributes = _style.bodyAttributes;
	}
	// the caret moved by touch or keys, not by typing: what is typed next is another step of undo
	if (_userEdited)
		_userEdited = NO;
	else
		brs_editor_break_undo(_ed);
	[self saveAnchors];
	[self updateBarItems];
	[self updateFormatState];
}

// the link of an attachment that has pos strictly inside it
- (NSRange)attachmentAround:(NSUInteger)pos {
	if (!_ed || !_attachmentPresenter || pos == 0 || pos >= _storage.length)
		return NSMakeRange(NSNotFound, 0);
	const NSRange r = [_attachmentPresenter attachmentRangeAtIndex:pos];
	if (r.location == NSNotFound || r.location >= pos || NSMaxRange(r) <= pos)
		return NSMakeRange(NSNotFound, 0);
	return r;
}

// an insertion point inside an attachment link goes to its nearer edge
- (NSUInteger)insertionIndexOutsideAttachments:(NSUInteger)index {
	const NSRange a = [self attachmentAround:index];
	if (a.location == NSNotFound)
		return index;
	return index - a.location <= NSMaxRange(a) - index ? a.location : NSMaxRange(a);
}

// an attachment link is one thing on screen: the caret and the selection's ends never fall inside it
- (void)keepSelectionOutOfAttachments {
	if (!_attachmentPresenter)
		return;
	const NSRange r = _textView.selectedRange;
	NSUInteger a = r.location, b = NSMaxRange(r);
	if (!r.length)
		a = b = [self insertionIndexOutsideAttachments:a];
	else {
		const NSRange as = [self attachmentAround:a], bs = [self attachmentAround:b];
		if (as.location != NSNotFound)
			a = as.location;
		if (bs.location != NSNotFound)
			b = NSMaxRange(bs);
	}
	if (a != r.location || b != NSMaxRange(r))
		[self selectQuietly:NSMakeRange(a, b - a)];
}

// the range an edit of range must change instead (a part of an attachment link takes the whole)
- (NSRange)rangeForEditOfRange:(NSRange)range {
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

// the caret never stands in hidden text, nor the ends of a selection
- (void)keepSelectionOutOfHiddenText {
	if (!_style.formatted || !_ed || _textView.markedTextRange)
		return;
	const NSRange r = _textView.selectedRange;
	NSUInteger a = r.location, b = NSMaxRange(r);
	if (!r.length)
		a = b = [self caretPoint:a];
	else {
		a = [self hiddenStart:a];
		b = MAX(a, [self hiddenEnd:b]);
	}
	if (a != r.location || b != NSMaxRange(r))
		[self selectQuietly:NSMakeRange(a, b - a)];
}

// ← and → of a keyboard: over the hidden text and one character, as on the screen; NO if the
// text view moves the caret itself
- (BOOL)stepCaretRight:(BOOL)right {
	const NSRange sel = _textView.selectedRange;
	if (!_style.formatted || !_ed || sel.length || _textView.markedTextRange)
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
	// as a move by the user: undo breaks, the anchors follow
	_textView.selectedRange = NSMakeRange([self caretPoint:q], 0);
	[_textView scrollRangeToVisible:_textView.selectedRange];
	return YES;
}

- (void)caretLeftKey:(id)sender {
	[self stepCaretRight:NO];
}

- (void)caretRightKey:(id)sender {
	[self stepCaretRight:YES];
}

// the core made an edit the view asked for: the caret goes where it said
- (void)formattedEditDone:(int)rc caret:(size_t)caret {
	if (rc == BRS_DONE) {
		[self selectQuietly:NSMakeRange(MIN(caret, _storage.length), 0)];
		[self saveAnchors];
		return;
	}
	[self commandDone:rc start:caret end:caret];
}

// a range typed over or deleted through the core: it decides what of the hidden markup goes
- (void)typeFormatted:(NSRange)range string:(NSString *)string {
	NSData *d	 = [string dataUsingEncoding:NSUTF8StringEncoding] ?: [NSData data];
	range		 = [self rangeForEditOfRange:range];
	size_t caret = range.location;
	_inCommand	 = YES;
	const int rc = brs_editor_type(_ed, range.location, NSMaxRange(range), d.bytes, d.length, &caret);
	_inCommand	 = NO;
	[self formattedEditDone:rc caret:caret];
}

// Backspace: a block's markers go first, else the character before the hidden text
- (void)deleteBackwardFormatted {
	const NSUInteger at = _textView.selectedRange.location;
	size_t out			= at;
	_inCommand			= YES;
	const int rc		= brs_editor_backspace(_ed, at, &out);
	_inCommand			= NO;
	if (rc != BRS_DONE) {
		[self formattedEditDone:rc caret:out];
		return;
	}
	if (out == 0 || out > _storage.length) {
		[self beep];
		return;
	}
	const NSRange ch = [_storage.string rangeOfComposedCharacterSequenceAtIndex:out - 1];
	[self typeFormatted:NSMakeRange(ch.location, out - ch.location) string:@""];
}

// Delete (fn-Backspace): the character after the hidden text after the caret
- (void)deleteForwardFormatted {
	NSString *str		 = _storage.string;
	const NSUInteger len = str.length;
	NSUInteger q		 = _textView.selectedRange.location;
	while (q < len && [self concealedAt:q])
		q++;
	if (q >= len) {
		[self beep];
		return;
	}
	[self typeFormatted:[str rangeOfComposedCharacterSequenceAtIndex:q] string:@""];
}

// an edit the text view would make in the formatted view: YES if made here. A deletion of the
// character before the caret is Backspace, of the one after it Delete; an edit of more (the
// selection typed over or deleted, a word deleted, a replacement) goes through the core whole.
// Text typed at the caret is plain typing
- (BOOL)takeFormattedEditOfRange:(NSRange)range string:(NSString *)string {
	if (!_style.formatted || !range.length || ![self commandsAllowed])
		return NO;
	const NSRange sel = _textView.selectedRange;
	if (!string.length && !sel.length) {
		NSString *str = _storage.string;
		if (NSMaxRange(range) == sel.location &&
				range.location == [str rangeOfComposedCharacterSequenceAtIndex:sel.location - 1].location) {
			[self deleteBackwardFormatted];
			return YES;
		}
		if (range.location == sel.location && sel.location < str.length &&
				NSEqualRanges(range, [str rangeOfComposedCharacterSequenceAtIndex:sel.location])) {
			[self deleteForwardFormatted];
			return YES;
		}
	}
	[self typeFormatted:range string:string];
	return YES;
}


- (BOOL)textViewDeleteBackward:(BRSEditorTextView *)tv {
	if (!_ed || !_style.formatted || _typingPlain || _applyingRemote)
		return NO;
	if (![self commandsAllowed]) {
		[self beep];
		return YES;
	}
	const NSRange sel = tv.selectedRange;
	if (sel.length)
		[self typeFormatted:sel string:@""];
	else
		[self deleteBackwardFormatted];
	return YES;
}


/* ==== typing: Return and Tab are the core's commands ==== */

- (BOOL)textView:(BRSEditorTextView *)tv handleTypedText:(NSString *)text {
	if (!_ed)
		return YES;
	if (_typingPlain || _applyingRemote)
		return NO; // the editor's own typing
	if ([text isEqualToString:@"\n"])
		return [self returnKey:NO];
	if ([text isEqualToString:@"\t"])
		return [self tabKey:YES];
	if ([self takeFormattedEditOfRange:tv.selectedRange string:text])
		return YES;
	return [self widenEditOfRange:tv.selectedRange with:text];
}

// the edits the keyboard asks about (a deletion, a replacement by autocorrection)
- (BOOL)textView:(UITextView *)tv shouldChangeTextInRange:(NSRange)range replacementText:(NSString *)text {
	if (!_ed)
		return NO;
	// the input method owns its keys while it composes; the editor's own typing is plain
	if (_typingPlain || _applyingRemote || tv.markedTextRange)
		return YES;
	if ([self takeFormattedEditOfRange:range string:text])
		return NO;
	return ![self widenEditOfRange:range with:text];
}

// an edit that takes a part of an attachment link takes all of it: YES if made so here
- (BOOL)widenEditOfRange:(NSRange)range with:(NSString *)text {
	const NSRange wide = [self rangeForEditOfRange:range];
	if (NSEqualRanges(wide, range))
		return NO;
	[self userReplace:wide with:text];
	return YES;
}

// Return: in a table the cell below; else the core continues a list or a quote (soft:
// Shift-Return, stays in the item, no new marker). NO: the view breaks the line itself
- (BOOL)returnKey:(BOOL)soft {
	if (![self commandsAllowed])
		return NO;
	if ([self tableKey:soft ? BRS_TABLE_ROW_UP : BRS_TABLE_ROW_DOWN])
		return YES;
	const NSRange sel = _textView.selectedRange;
	if (sel.length) {
		// the selection goes first, as the user's edit
		[self userReplace:sel with:@""];
		if (_pending.count || _needsReload)
			return YES; // the core refused it and the view is being put back: no line break either
		[self selectQuietly:NSMakeRange(MIN(sel.location, _storage.length), 0)];
	}
	size_t caret = _textView.selectedRange.location;
	_inCommand	 = YES;
	const int rc = soft ? brs_editor_line_break(_ed, caret, &caret) : brs_editor_newline(_ed, caret, &caret);
	_inCommand	 = NO;
	if (rc == BRS_DONE) {
		if (!sel.length && !soft)
			return NO;
		[self typePlain:@"\n"];
		return YES;
	}
	[self commandDone:rc start:caret end:caret];
	return YES;
}

// Tab and Shift-Tab: in a table the next or previous cell; list items move in and out; NO
// (BRS_DONE, no list): the view's own tab
- (BOOL)tabKey:(BOOL)inward {
	if (![self commandsAllowed])
		return NO;
	if ([self tableKey:inward ? BRS_TABLE_NEXT_CELL : BRS_TABLE_PREV_CELL])
		return YES;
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

// the keys of a hardware keyboard that UITextView would only type (docs/ui.md §5.4)
- (void)shiftReturnKey:(id)sender {
	if (![self returnKey:YES])
		[self typePlain:@"\n"];
}

- (void)optionReturnKey:(id)sender {
	// a <br> in a table cell; elsewhere a plain line break, no list continued
	if (![self tableKey:BRS_TABLE_LINE_BREAK])
		[self typePlain:@"\n"];
}

- (void)shiftTabKey:(id)sender {
	// out of a list nothing, but the key stays the editor's (no focus moves)
	[self tabKey:NO];
}

- (void)optionTabKey:(id)sender {
	// a tab character even in a list item, as in Notes
	[self typePlain:@"\t"];
}

- (BOOL)textViewSelectAll:(BRSEditorTextView *)tv {
	return _ed && [self caretInTable] && [self tableKey:BRS_TABLE_SELECT];
}


/* ==== commands of the core ==== */

- (BOOL)commandsAllowed {
	return _ed && _textView.editable && !_textView.markedTextRange && !_pending.count && !_needsReload;
}

// a command that cannot apply: a short haptic (no system beep on iOS)
- (void)beep {
	if (self.isViewLoaded)
		[[UINotificationFeedbackGenerator feedbackGeneratorForView:self.view] notificationOccurred:UINotificationFeedbackTypeWarning];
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
	[self updateBarItems];
}

- (void)runCommand:(int (^)(brs_editor_t *ed, size_t *start, size_t *end))command {
	if (![self commandsAllowed]) {
		[self beep];
		return;
	}
	const NSRange sel = _textView.selectedRange;
	size_t s = sel.location, e = NSMaxRange(sel);
	_inCommand	 = YES;
	const int rc = command(_ed, &s, &e);
	_inCommand	 = NO;
	if (rc == BRS_DONE)
		[self beep]; // not for here: a list command outside a list, a link over lines
	[self commandDone:rc start:s end:e];
}

- (void)format:(enum brs_format_t)format {
	[self runCommand:^int(brs_editor_t *ed, size_t *s, size_t *e) {
	  return brs_editor_format(ed, *s, *e, format, s, e);
	}];
}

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
			[self beep];
		else
			[self reportError:rc];
		return;
	}
	// the box changed under the selection: it stays where it was
	[self restoreAnchors];
	[self ownChangeDone];
	UIAccessibilityPostNotification(UIAccessibilityLayoutChangedNotification, nil);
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
		[self beep];
		return;
	case BRS_ERR_RANGE:
	case BRS_ERR_INVALID:
	case BRS_ERR_STATE:
	case BRS_ERR_NOTFOUND:
		return;
	default:
		break;
	}
	[self presentFailure:BRSErrorMake(rc)];
}

- (void)presentFailure:(NSError *)error {
	if (!self.view.window || self.presentedViewController)
		return;
	UIAlertController *a = [UIAlertController alertControllerWithTitle:error.localizedDescription
															   message:nil
														preferredStyle:UIAlertControllerStyleAlert];
	[a addAction:[UIAlertAction actionWithTitle:T(@"OK") style:UIAlertActionStyleDefault handler:nil]];
	[self presentViewController:a animated:YES completion:nil];
}


/* ==== marked text (IME) ==== */

// while the view has marked text the library holds sync's responses (docs/api.md §8, IME)
- (void)textViewMarkedTextDidChange:(BRSEditorTextView *)tv {
	const BOOL marked = tv.markedTextRange != nil;
	if (marked && !_composing) {
		_composing = YES;
		[_library beginComposition];
		[self updateBarItems];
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
	if (_textView.markedTextRange) {
		// committing may retype the same characters: never sent to the core (this can run inside its
		// callback); if they did change, the view is reloaded from the core
		NSString *before		  = [_storage.string copy];
		id<UITextInputDelegate> d = _textView.inputDelegate;
		_applyingRemote++;
		[d textWillChange:_textView];
		[_textView unmarkText];
		[d textDidChange:_textView];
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


/* ==== taps: checkboxes, links, attachments ==== */

// the task whose checkbox a point (text view coordinates) is on: the location of its "[", or NSNotFound
- (NSUInteger)checkboxAtPoint:(CGPoint)p {
	if (!_storage.length)
		return NSNotFound;
	const CGPoint origin	 = CGPointMake(_textView.textContainerInset.left, _textView.textContainerInset.top);
	const CGPoint inTC		 = CGPointMake(p.x - origin.x, p.y - origin.y);
	const NSUInteger g		 = [_layout glyphIndexForPoint:inTC inTextContainer:_textView.textContainer];
	const NSUInteger i		 = MIN([_layout characterIndexForGlyphAtIndex:g], _storage.length - 1);
	const NSRange line		 = [_storage.string lineRangeForRange:NSMakeRange(i, 0)];
	__block NSUInteger found = NSNotFound;
	[_storage enumerateAttribute:BRSTaskAttribute
						 inRange:line
						 options:0
					  usingBlock:^(id v, NSRange r, BOOL *stop) {
						if (!v)
							return;
						const CGRect box = [self->_layout checkboxRectForCharacterRange:r origin:origin];
						// a target of 44 pt, but never over the text after the box
						CGRect hit	   = CGRectInset(box, -MAX(0, (checkboxTarget - box.size.width) / 2),
								-MAX(0, (checkboxTarget - box.size.height) / 2));
						hit.size.width = MIN(hit.size.width, CGRectGetMaxX(box) + 4 - hit.origin.x);
						if (CGRectContainsPoint(hit, p)) {
							found = r.location;
							*stop = YES;
						}
					  }];
	return found;
}

- (nullable NSURL *)linkAtPoint:(CGPoint)p {
	const NSUInteger i = [_textView characterIndexAtPoint:p];
	return i == NSNotFound || i >= _storage.length ? nil : [_storage attribute:BRSURLAttribute atIndex:i effectiveRange:NULL];
}

// what a tap at p does instead of placing the caret: 1 a checkbox, 2 an attachment, 3 a link
- (int)tapTargetAt:(CGPoint)p {
	if (!_ed)
		return 0;
	if ([self checkboxAtPoint:p] != NSNotFound)
		return 1;
	const NSUInteger i = [_textView characterIndexAtPoint:p];
	if (i != NSNotFound && [self attachmentAround:i].location != NSNotFound)
		return 2;
	if (_attachmentPresenter && i != NSNotFound && [_attachmentPresenter attachmentRangeAtIndex:i].location != NSNotFound)
		return 2;
	// a link opens when the note is only read (out of editing, as in Notes), or by Command-tap
	if ([self linkAtPoint:p] && (!_textView.isFirstResponder || (_tapModifiers & UIKeyModifierCommand)))
		return 3;
	return 0;
}

- (BOOL)gestureRecognizer:(UIGestureRecognizer *)g shouldReceiveEvent:(UIEvent *)event {
	if (g == _tap)
		_tapModifiers = event.modifierFlags;
	return YES;
}

- (BOOL)gestureRecognizer:(UIGestureRecognizer *)g shouldReceiveTouch:(UITouch *)touch {
	if (g != _tap)
		return YES;
	return [self tapTargetAt:[touch locationInView:_textView]] != 0;
}

// the text view's own gestures wait for this tap: a checkbox tapped does not move the caret
- (BOOL)gestureRecognizer:(UIGestureRecognizer *)g shouldBeRequiredToFailByGestureRecognizer:(UIGestureRecognizer *)other {
	return g == _tap && other.view == _textView;
}

- (void)tapped:(UITapGestureRecognizer *)g {
	if (g.state != UIGestureRecognizerStateEnded)
		return;
	const CGPoint p = [g locationInView:_textView];
	switch ([self tapTargetAt:p]) {
	case 1:
		// toggled through the core; the selection stays where it was, the keyboard does not come up
		[self toggleTaskAt:[self checkboxAtPoint:p] + 1];
		break;
	case 2:
		[_attachmentPresenter tapAtCharacterIndex:[_textView characterIndexAtPoint:p]];
		break;
	case 3:
		[self openURL:[self linkAtPoint:p]];
		break;
	default:
		break;
	}
}

- (void)openURL:(NSURL *)url {
	if (url)
		[UIApplication.sharedApplication openURL:url options:@{} completionHandler:nil];
}


/* ==== the edit menu ==== */

- (UIMenu *)textView:(UITextView *)tv editMenuForTextInRange:(NSRange)range suggestedActions:(NSArray<UIMenuElement *> *)suggested {
	NSMutableArray<UIMenuElement *> *items = [suggested mutableCopy];
	__weak BRSEditorViewController *weak   = self;
	NSURL *url = range.location < _storage.length ? [_storage attribute:BRSURLAttribute atIndex:range.location effectiveRange:NULL] : nil;
	if (url)
		[items insertObject:[UIAction actionWithTitle:T(@"Open Link")
												image:[UIImage systemImageNamed:@"safari"]
										   identifier:nil
											  handler:^(UIAction *a) {
												[weak openURL:url];
											  }]
					atIndex:0];
	if ([self commandsAllowed]) {
		if (range.length)
			[items addObject:[UIMenu menuWithTitle:T(@"Format")
											 image:[UIImage systemImageNamed:@"textformat"]
										identifier:nil
										   options:0
										  children:@[
											  [self action:T(@"Bold") image:@"bold" selector:@selector(formatBold:)],
											  [self action:T(@"Italic") image:@"italic" selector:@selector(formatItalic:)],
											  [self action:T(@"Strikethrough")
														 image:@"strikethrough"
													  selector:@selector(formatStrikethrough:)],
											  [self action:T(@"Monostyle")
														 image:@"chevron.left.forwardslash.chevron.right"
													  selector:@selector(formatMonostyle:)],
											  [self action:T(@"Add Link") image:@"link" selector:@selector(addLink:)],
										  ]]];
		if ([self caretInTable])
			[items addObject:[UIMenu menuWithTitle:T(@"Table")
											 image:[UIImage systemImageNamed:@"tablecells"]
										identifier:nil
										   options:0
										  children:[self tableMenuElements]]];
	}
	return [UIMenu menuWithChildren:items];
}

// an action of the editor's own, sent to it straight (not along the responder chain)
- (UIAction *)action:(NSString *)title image:(NSString *)image selector:(SEL)selector {
	__weak BRSEditorViewController *weak = self;
	return [UIAction actionWithTitle:title
							   image:image ? [UIImage systemImageNamed:image] : nil
						  identifier:nil
							 handler:^(UIAction *a) {
							   BRSEditorViewController *me = weak;
							   if (me && [me canPerformAction:selector withSender:a])
								   ((void (*)(id, SEL, id))[me methodForSelector:selector])(me, selector, a);
							 }];
}

- (NSArray<UIMenuElement *> *)tableMenuElements {
	UIAction *delRow  = [self action:T(@"Delete Row") image:@"minus" selector:@selector(tableDeleteRow:)];
	UIAction *delCol  = [self action:T(@"Delete Column") image:@"minus" selector:@selector(tableDeleteColumn:)];
	delRow.attributes = delCol.attributes = UIMenuElementAttributesDestructive;
	return @[
		[UIMenu menuWithTitle:@""
						image:nil
				   identifier:nil
					  options:UIMenuOptionsDisplayInline
					 children:@[
						 [self action:T(@"Add Row Above") image:@"arrow.up.to.line" selector:@selector(tableAddRowAbove:)],
						 [self action:T(@"Add Row Below") image:@"arrow.down.to.line" selector:@selector(tableAddRowBelow:)],
						 [self action:T(@"Add Column Before") image:@"arrow.left.to.line" selector:@selector(tableAddColumnLeft:)],
						 [self action:T(@"Add Column After") image:@"arrow.right.to.line" selector:@selector(tableAddColumnRight:)],
					 ]],
		[UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline children:@[ delRow, delCol ]],
		[self action:T(@"Align Columns") image:@"text.alignleft" selector:@selector(tableAlign:)],
	];
}


/* ==== paste ==== */

- (BOOL)canPaste {
	UIPasteboard *pb = UIPasteboard.generalPasteboard;
	return [self commandsAllowed] &&
		   (BRSPasteboardHasText(pb) || (_attachmentPresenter && [_attachmentPresenter canInsertFromPasteboard:pb]));
}

- (BOOL)textView:(BRSEditorTextView *)tv paste:(UIPasteboard *)pb plain:(BOOL)plain {
	if (![self commandsAllowed])
		return NO;
	brs_editor_break_undo(_ed);
	if (!plain && _attachmentPresenter && [_attachmentPresenter canInsertFromPasteboard:pb]) {
		const NSRange sel = tv.selectedRange;
		if (sel.length)
			[self userReplace:[self rangeForEditOfRange:sel] with:@""];
		if (!_pending.count && !_needsReload)
			[self insertAttachments:^BOOL {
			  return [self->_attachmentPresenter insertFromPasteboard:pb atPosition:tv.selectedRange.location];
			}];
		return YES;
	}
	NSString *text = BRSPasteTextFromPasteboard(pb, plain);
	if (!text)
		return NO;
	// as typing does: a part of an attachment link takes the whole
	const NSRange sel = [self rangeForEditOfRange:tv.selectedRange];
	if (!plain)
		text = BRSSeparatedTable(text, _storage.string, sel);
	[self userReplace:sel with:text];
	[tv scrollRangeToVisible:tv.selectedRange];
	brs_editor_break_undo(_ed);
	return YES;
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
		[self saveAnchors];
	return ok;
}


/* ==== the text view's host ==== */

- (BOOL)textViewCanUndo:(BRSEditorTextView *)tv {
	return [self commandsAllowed] && _canUndo;
}

- (BOOL)textViewCanRedo:(BRSEditorTextView *)tv {
	return [self commandsAllowed] && _canRedo;
}

- (void)textViewUndo:(BRSEditorTextView *)tv redo:(BOOL)redo {
	[self undoRedo:redo];
}

- (BOOL)textView:(BRSEditorTextView *)tv canPerformTextAction:(SEL)action {
	if (action == @selector(paste:) || action == @selector(pasteAndMatchStyle:))
		return [self canPaste];
	if (action == @selector(toggleBoldface:) || action == @selector(toggleItalics:))
		return [self commandsAllowed];
	if (action == @selector(increaseSize:) || action == @selector(decreaseSize:))
		return YES;
	return NO;
}

- (void)textView:(BRSEditorTextView *)tv performTextAction:(SEL)action sender:(id)sender {
	if (action == @selector(toggleBoldface:))
		[self formatBold:sender];
	else if (action == @selector(toggleItalics:))
		[self formatItalic:sender];
	else if (action == @selector(increaseSize:))
		[BRSEditorStyle stepFontSize:1];
	else if (action == @selector(decreaseSize:))
		[BRSEditorStyle stepFontSize:-1];
	else
		[self beep]; // a paste of nothing
}


/* ==== actions ==== */

- (void)undoRedo:(BOOL)redo {
	if (![self commandsAllowed]) {
		[self beep];
		return;
	}
	size_t s = 0, e = 0;
	_inCommand	 = YES;
	const int rc = redo ? brs_editor_redo(_ed, &s, &e) : brs_editor_undo(_ed, &s, &e);
	_inCommand	 = NO;
	if (rc == BRS_DONE)
		[self beep];
	[self commandDone:rc start:s end:e];
}

- (void)undoStateCanUndo:(BOOL)canUndo canRedo:(BOOL)canRedo {
	_canUndo = canUndo;
	_canRedo = canRedo;
	[_textView undoStateDidChange];
	[self updateBarItems];
}

- (void)undoButton:(id)sender {
	[self undoRedo:NO];
}

- (void)redoButton:(id)sender {
	[self undoRedo:YES];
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
		[self beep];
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
		[self beep];
		return;
	}
	const NSUInteger pos = [self checkboxOnCaretLine];
	if (pos == NSNotFound)
		[self beep];
	else
		[self toggleTaskAt:pos];
}

- (IBAction)attachFile:(id)sender {
	if (![self commandsAllowed] || !_attachmentPresenter)
		return;
	brs_editor_break_undo(_ed);
	[_attachmentPresenter chooseFilesAndInsertAtPosition:_textView.selectedRange.location sender:sender];
}

- (IBAction)makeTextStandardSize:(id)sender {
	[BRSEditorStyle stepFontSize:0];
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


/* ==== validation ==== */

static BOOL isFormatAction(SEL a) {
	return a == @selector(formatTitle:) || a == @selector(formatHeading:) || a == @selector(formatSubheading:) ||
		   a == @selector(formatBody:) || a == @selector(formatMonostyle:) || a == @selector(addLink:) || a == @selector(insertDivider:) ||
		   a == @selector(insertNoteTable:) || a == @selector(moveItemUp:) || a == @selector(moveItemDown:) ||
		   a == @selector(formatBold:) || a == @selector(formatItalic:) || a == @selector(formatStrikethrough:) ||
		   a == @selector(formatChecklist:) || a == @selector(formatBulletList:) || a == @selector(formatDashedList:) ||
		   a == @selector(formatNumberedList:) || a == @selector(formatQuote:) || a == @selector(indentLines:) ||
		   a == @selector(outdentLines:) || a == @selector(toggleTaskAtCaret:);
}

static BOOL isTableAction(SEL a) {
	return a == @selector(tableAddRowAbove:) || a == @selector(tableAddRowBelow:) || a == @selector(tableAddColumnLeft:) ||
		   a == @selector(tableAddColumnRight:) || a == @selector(tableDeleteRow:) || a == @selector(tableDeleteColumn:) ||
		   a == @selector(tableAlign:);
}

static BOOL isTypingKey(SEL a) {
	return a == @selector(shiftReturnKey:) || a == @selector(optionReturnKey:) || a == @selector(shiftTabKey:) ||
		   a == @selector(optionTabKey:);
}

- (BOOL)canPerformAction:(SEL)a withSender:(id)sender {
	if (isFormatAction(a))
		return [self commandsAllowed];
	// the table items only in a table: their keys (⌥⌘ arrows) stay the text view's elsewhere
	if (isTableAction(a))
		return [self commandsAllowed] && [self caretInTable];
	// the keys of typing are the text view's while it composes
	if (isTypingKey(a))
		return _textView.isFirstResponder && [self commandsAllowed];
	// ← and → step over hidden text in the formatted view; elsewhere they are the text view's
	if (a == @selector(caretLeftKey:) || a == @selector(caretRightKey:))
		return _style.formatted && _textView.isFirstResponder && !_textView.markedTextRange && !_textView.selectedRange.length;
	if (a == @selector(attachFile:))
		return [self commandsAllowed] && _attachmentPresenter && !_attachmentPresenter.inserting;
	if (a == @selector(togglePinned:) || a == @selector(trashNote:))
		return _note && !_note.trashed;
	if (a == @selector(restoreNote:))
		return _note.trashed;
	if (a == @selector(makeTextStandardSize:))
		return YES;
	return [super canPerformAction:a withSender:sender];
}

- (void)validateCommand:(UICommand *)command {
	[super validateCommand:command];
	if (command.action == @selector(togglePinned:))
		command.title = _note.pinned ? T(@"Unpin Note") : T(@"Pin Note");
}


/* ==== keys ==== */

static UIKeyCommand *key(NSString *title, NSString *input, UIKeyModifierFlags mods, SEL action) {
	UIKeyCommand *k = [UIKeyCommand commandWithTitle:title image:nil action:action input:input modifierFlags:mods propertyList:nil];
	// arrows, Tab and Return with modifiers are the text view's moves otherwise
	k.wantsPriorityOverSystemBehavior = YES;
	return k;
}

// the commands of the Format menu with their keys (docs/ui.md §6.2); Bold, Italic and the sizes
// are the system's actions (the default menus have them, the text view hands them on)
+ (NSArray<UIMenuElement *> *)formatGroups:(BOOL)system {
	const UIKeyModifierFlags cmd = UIKeyModifierCommand, shift = UIKeyModifierShift, alt = UIKeyModifierAlternate,
							 ctrl = UIKeyModifierControl;
	NSMutableArray *text		  = [NSMutableArray array];
	if (system) {
		[text addObject:key(T(@"Bold"), @"b", cmd, @selector(toggleBoldface:))];
		[text addObject:key(T(@"Italic"), @"i", cmd, @selector(toggleItalics:))];
	}
	[text addObject:key(T(@"Strikethrough"), @"x", cmd | shift, @selector(formatStrikethrough:))];
	NSMutableArray *font = [NSMutableArray array];
	if (system) {
		[font addObject:key(T(@"Bigger"), @"+", cmd, @selector(increaseSize:))];
		[font addObject:key(T(@"Smaller"), @"-", cmd, @selector(decreaseSize:))];
	}
	[font addObject:key(T(@"Default Size"), @"0", cmd, @selector(makeTextStandardSize:))];
	UIMenu * (^group)(NSString *, NSArray *) = ^(NSString *title, NSArray *children) {
	  return [UIMenu menuWithTitle:title image:nil identifier:nil options:title.length ? 0 : UIMenuOptionsDisplayInline children:children];
	};
	return
			@[
				group(@"",
						@[
							key(T(@"Title"), @"t", cmd | shift, @selector(formatTitle:)),
							key(T(@"Heading"), @"h", cmd | shift, @selector(formatHeading:)),
							key(T(@"Subheading"), @"j", cmd | shift, @selector(formatSubheading:)),
							key(T(@"Body"), @"b", cmd | shift, @selector(formatBody:)),
							key(T(@"Monostyle"), @"m", cmd | shift, @selector(formatMonostyle:)),
						]),
				group(@"",
						@[
							key(T(@"Bulleted List"), @"7", cmd | shift, @selector(formatBulletList:)),
							key(T(@"Dashed List"), @"8", cmd | shift, @selector(formatDashedList:)),
							key(T(@"Numbered List"), @"9", cmd | shift, @selector(formatNumberedList:)),
							key(T(@"Checklist"), @"l", cmd | shift, @selector(formatChecklist:)),
							key(T(@"Mark as Checked"), @"u", cmd | shift, @selector(toggleTaskAtCaret:)),
							key(T(@"Quote"), @"'", cmd, @selector(formatQuote:)),
						]),
				group(@"", text),
				group(@"",
						@[
							key(T(@"Add Link"), @"k", cmd, @selector(addLink:)),
							key(T(@"Insert Divider"), @"l", cmd, @selector(insertDivider:)),
							group(T(@"Table"),
									@[
										key(T(@"Insert Table"), @"t", cmd | alt, @selector(insertNoteTable:)),
										group(@"",
												@[
													key(T(@"Add Row Above"), UIKeyInputUpArrow, cmd | alt, @selector(tableAddRowAbove:)),
													key(T(@"Add Row Below"), UIKeyInputDownArrow, cmd | alt, @selector(tableAddRowBelow:)),
													key(T(@"Add Column Before"), UIKeyInputLeftArrow,
															cmd | alt, @selector(tableAddColumnLeft:)),
													key(T(@"Add Column After"), UIKeyInputRightArrow, cmd | alt,
															@selector(tableAddColumnRight:)),
												]),
										group(@"",
												@[
													[UICommand commandWithTitle:T(@"Delete Row")
																		  image:nil
																		 action:@selector(tableDeleteRow:)
																   propertyList:nil],
													[UICommand commandWithTitle:T(@"Delete Column")
																		  image:nil
																		 action:@selector(tableDeleteColumn:)
																   propertyList:nil],
												]),
										[UICommand commandWithTitle:T(@"Align Columns")
															  image:nil
															 action:@selector(tableAlign:)
													   propertyList:nil],
									]),
						]),
				group(@"",
						@[
							key(T(@"Increase Indent"), @"]", cmd, @selector(indentLines:)),
							key(T(@"Decrease Indent"), @"[", cmd, @selector(outdentLines:)),
							key(T(@"Move Item Up"), UIKeyInputUpArrow, cmd | ctrl, @selector(moveItemUp:)),
							key(T(@"Move Item Down"), UIKeyInputDownArrow, cmd | ctrl, @selector(moveItemDown:)),
						]),
				group(T(@"Font"), font),
			];
}

+ (UIMenu *)formatMenu {
	return [UIMenu menuWithTitle:T(@"Format") image:nil identifier:nil options:0 children:[self formatGroups:YES]];
}

static void collectKeys(NSArray<UIMenuElement *> *elements, NSMutableArray<UIKeyCommand *> *out) {
	for (UIMenuElement *e in elements) {
		if ([e isKindOfClass:UIKeyCommand.class])
			[out addObject:(UIKeyCommand *)e];
		else if ([e isKindOfClass:UIMenu.class])
			collectKeys(((UIMenu *)e).children, out);
	}
}

- (NSArray<UIKeyCommand *> *)keyCommands {
	static NSArray<UIKeyCommand *> *format, *typing;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  NSMutableArray *keys = [NSMutableArray array];
	  collectKeys([BRSEditorViewController formatGroups:NO], keys);
	  format = keys;
	  // the keys of typing (docs/ui.md §5.4) that UITextView would only type: no menu items
	  NSMutableArray *t = [NSMutableArray array];
	  for (NSArray *k in @[
			   @[ @"\r", @(UIKeyModifierShift), NSStringFromSelector(@selector(shiftReturnKey:)) ],
			   @[ @"\r", @(UIKeyModifierAlternate), NSStringFromSelector(@selector(optionReturnKey:)) ],
			   @[ @"\t", @(UIKeyModifierShift), NSStringFromSelector(@selector(shiftTabKey:)) ],
			   @[ @"\t", @(UIKeyModifierAlternate), NSStringFromSelector(@selector(optionTabKey:)) ],
			   @[ UIKeyInputLeftArrow, @0, NSStringFromSelector(@selector(caretLeftKey:)) ],
			   @[ UIKeyInputRightArrow, @0, NSStringFromSelector(@selector(caretRightKey:)) ],
		   ]) {
		  UIKeyCommand *c = [UIKeyCommand keyCommandWithInput:k[0] modifierFlags:[k[1] integerValue] action:NSSelectorFromString(k[2])];
		  c.wantsPriorityOverSystemBehavior = YES;
		  [t addObject:c];
	  }
	  typing = t;
	});
	if (!_textView.isFirstResponder)
		return @[];
	return keysInMenuBar ? typing : [typing arrayByAddingObjectsFromArray:format];
}


/* ==== the bars ==== */

- (UIBarButtonItem *)barItem:(NSString *)kind {
	UIBarButtonItem *b = nil;
	if ([kind isEqualToString:@"format"])
		b = [self symbolItem:@"textformat" label:T(@"Format") action:@selector(formatButton:)];
	else if ([kind isEqualToString:@"checklist"])
		b = [self symbolItem:@"checklist" label:T(@"Checklist") action:@selector(checklistButton:)];
	else if ([kind isEqualToString:@"table"])
		b = [self symbolItem:@"tablecells" label:T(@"Table") action:@selector(tableButton:)];
	else if ([kind isEqualToString:@"attach"]) {
		b = [self symbolItem:@"paperclip" label:T(@"Attach File") action:@selector(attachFile:)];
		[self setUpAttachItem:b];
	} else if ([kind isEqualToString:@"compose"])
		// the window makes the note (App/BRSActions.h): the identifier is the list's New Note's
		b = [self symbolItem:@"square.and.pencil" label:T(@"New Note") action:@selector(composeButton:)];
	else if ([kind isEqualToString:@"undo"])
		b = [self symbolItem:@"arrow.uturn.backward" label:T(@"Undo") action:@selector(undoButton:)];
	else if ([kind isEqualToString:@"redo"])
		b = [self symbolItem:@"arrow.uturn.forward" label:T(@"Redo") action:@selector(redoButton:)];
	else if ([kind isEqualToString:@"done"]) {
		b = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemDone target:self action:@selector(doneButton:)];
		b.accessibilityLabel = T(@"Done");
	} else if ([kind isEqualToString:@"hideKeyboard"])
		b = [self symbolItem:@"keyboard.chevron.compact.down" label:T(@"Hide Keyboard") action:@selector(doneButton:)];
	else if ([kind isEqualToString:@"more"]) {
		__weak BRSEditorViewController *weak = self;
		UIDeferredMenuElement *items = [UIDeferredMenuElement elementWithUncachedProvider:^(void (^done)(NSArray<UIMenuElement *> *)) {
		  done([weak noteMenuElements] ?: @[]);
		}];
		b = [[UIBarButtonItem alloc] initWithImage:[UIImage systemImageNamed:@"ellipsis"] menu:[UIMenu menuWithChildren:@[ items ]]];
		b.accessibilityLabel = T(@"More");
	}
	b.accessibilityIdentifier = [kind isEqualToString:@"compose"] ? @"newNote" : kind;
	NSMutableArray *all		  = _items[kind] ?: (_items[kind] = [NSMutableArray array]);
	[all addObject:b];
	return b;
}

- (UIBarButtonItem *)symbolItem:(NSString *)symbol label:(NSString *)label action:(SEL)action {
	UIBarButtonItem *b	 = [[UIBarButtonItem alloc] initWithImage:[UIImage systemImageNamed:symbol]
															style:UIBarButtonItemStylePlain
														   target:self
														   action:action];
	b.accessibilityLabel = label;
	return b;
}

- (void)makeBars {
	UIBarButtonItem * (^flex)(void) = ^{
	  return [UIBarButtonItem flexibleSpaceItem];
	};
	if (UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPhone) {
		// iPhone: the commands above the keyboard, as in Notes
		UIToolbar *bar = [[UIToolbar alloc] initWithFrame:CGRectMake(0, 0, 390, 44)];
		bar.items	   = @[
			[self barItem:@"format"], flex(), [self barItem:@"checklist"], flex(), [self barItem:@"table"], flex(),
			[self barItem:@"attach"], flex(), [self barItem:@"hideKeyboard"]
		];
		[bar sizeToFit];
		bar.accessibilityIdentifier	 = @"keyboardBar";
		_textView.inputAccessoryView = bar;
	} else {
		// iPad: the keyboard's shortcuts bar, beside its own undo, redo and paste
		UIBarButtonItemGroup *g								 = [[UIBarButtonItemGroup alloc] initWithBarButtonItems:@[
			[self barItem:@"format"], [self barItem:@"checklist"], [self barItem:@"table"], [self barItem:@"attach"]
		]
																								 representativeItem:nil];
		_textView.inputAssistantItem.trailingBarButtonGroups = @[ g ];
	}
	// the navigation bar's: made once, shown by updateNavigation
	for (NSString *kind in @[ @"format", @"checklist", @"table", @"attach", @"undo", @"redo", @"done", @"more" ])
		_navItems[kind] = [self barItem:kind];
	// iPhone out of editing: the bottom toolbar, New Note on its right, as in Notes (Format needs a
	// caret: it is above the keyboard)
	self.toolbarItems = @[
		[self barItem:@"checklist"], flex(), [self barItem:@"table"], flex(), [self barItem:@"attach"], flex(), [self barItem:@"compose"]
	];
}

// what the navigation bar and the toolbar show: by the width of the column and by editing
- (void)updateNavigation {
	if (!self.isViewLoaded)
		return;
	const BOOL compact	= self.traitCollection.horizontalSizeClass == UIUserInterfaceSizeClassCompact;
	const BOOL editing	= _textView.isFirstResponder;
	UINavigationItem *n = self.navigationItem;
	if (!_ed)
		n.rightBarButtonItems = @[];
	else if (compact)
		// iPhone: Done and undo beside the note's menu while editing; the rest in the toolbar
		n.rightBarButtonItems =
				editing ? @[ [self navKind:@"done"], [self navKind:@"more"], [self navKind:@"redo"], [self navKind:@"undo"] ]
						: @[ [self navKind:@"more"] ];
	else
		// iPad: Notes' commands in the bar (the keyboard has its own undo and Done)
		n.rightBarButtonItems = @[
			[self navKind:@"more"], [self navKind:@"attach"], [self navKind:@"table"], [self navKind:@"checklist"], [self navKind:@"format"]
		];
	// the toolbar of a compact column, out of editing (the keyboard's bar has its items then)
	UINavigationController *nav = self.navigationController;
	if (_ownsToolbar && nav.topViewController == self) {
		const BOOL hidden = !(compact && _ed && !editing);
		if (nav.toolbarHidden != hidden)
			[nav setToolbarHidden:hidden animated:YES];
	}
	[self updateBarItems];
}

- (UIBarButtonItem *)navKind:(NSString *)kind {
	return _navItems[kind];
}

- (void)updateBarItems {
	if (!self.isViewLoaded)
		return;
	// the menu bar's items and their keys (the table's only in a table) are validated again
	[UIMenuSystem.mainSystem setNeedsRevalidate];
	const BOOL allowed = [self commandsAllowed];
	const BOOL inTable = allowed && [self caretInTable];
	for (UIBarButtonItem *b in _items[@"format"])
		b.enabled = allowed;
	for (UIBarButtonItem *b in _items[@"checklist"])
		b.enabled = allowed;
	for (UIBarButtonItem *b in _items[@"attach"])
		b.enabled = allowed && _attachmentPresenter && !_attachmentPresenter.inserting;
	for (UIBarButtonItem *b in _items[@"undo"])
		b.enabled = allowed && _canUndo;
	for (UIBarButtonItem *b in _items[@"redo"])
		b.enabled = allowed && _canRedo;
	for (UIBarButtonItem *b in _items[@"more"])
		b.enabled = _ed != NULL;
	// Table: inserts one; in a table its menu of rows and columns
	for (UIBarButtonItem *b in _items[@"table"]) {
		b.enabled = allowed;
		if (inTable && !b.menu) {
			b.menu	 = [UIMenu menuWithTitle:T(@"Table") children:[self tableMenuElements]];
			b.target = nil;
			b.action = NULL;
		} else if (!inTable && b.menu) {
			b.menu	 = nil;
			b.target = self;
			b.action = @selector(tableButton:);
		}
	}
	for (UIBarButtonItem *b in _items[@"format"])
		b.selected = _panelInput && _textView.inputView == _panelInput;
}

- (NSArray<UIMenuElement *> *)noteMenuElements {
	if (!_ed)
		return @[];
	__weak BRSEditorViewController *weak = self;
	NSMutableArray *find				 = [NSMutableArray array];
	[find addObject:[UIAction actionWithTitle:T(@"Find in Note")
										image:[UIImage systemImageNamed:@"magnifyingglass"]
								   identifier:nil
									  handler:^(UIAction *a) {
										[weak.textView.findInteraction presentFindNavigatorShowingReplace:NO];
									  }]];
	if (_textView.editable)
		[find addObject:[UIAction actionWithTitle:T(@"Find and Replace")
											image:[UIImage systemImageNamed:@"arrow.left.arrow.right"]
									   identifier:nil
										  handler:^(UIAction *a) {
											[weak.textView.findInteraction presentFindNavigatorShowingReplace:YES];
										  }]];
	// the view of every note (docs/ui.md §5.1)
	const BOOL formatted = BRSEditorStyle.formatted;
	[find addObject:[UIAction actionWithTitle:formatted ? T(@"Show Markdown") : T(@"Hide Markdown")
										image:[UIImage systemImageNamed:formatted ? @"number" : @"textformat"]
								   identifier:nil
									  handler:^(UIAction *a) {
										BRSEditorStyle.formatted = !formatted;
									  }]];
	NSMutableArray *note = [NSMutableArray array];
	if (_note && !_note.trashed) {
		[note addObject:[self action:_note.pinned ? T(@"Unpin Note") : T(@"Pin Note")
								   image:_note.pinned ? @"pin.slash" : @"pin"
								selector:@selector(togglePinned:)]];
		UIAction *trash	 = [self action:T(@"Delete Note") image:@"trash" selector:@selector(trashNote:)];
		trash.attributes = UIMenuElementAttributesDestructive;
		[note addObject:trash];
	} else if (_note.trashed)
		[note addObject:[self action:T(@"Recover Note") image:@"arrow.uturn.backward" selector:@selector(restoreNote:)]];
	return @[
		[UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline children:find],
		[UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline children:note],
	];
}

- (void)textViewDidBeginEditing:(UITextView *)tv {
	[self updateNavigation];
}

- (void)textViewDidEndEditing:(UITextView *)tv {
	// the keyboard's place is the keyboard's again
	if (_textView.inputView) {
		_textView.inputView = nil;
		[self updateBarItems];
	}
	[self updateNavigation];
}

- (void)doneButton:(id)sender {
	[_textView resignFirstResponder];
}

// the bar's buttons out of editing go on at the end of the note, on a line of their own (as
// Notes' Checklist does); in editing, at the selection
- (BOOL)beginEditingAtEnd {
	if (_textView.isFirstResponder)
		return YES;
	if (![self commandsAllowed])
		return NO;
	[_textView becomeFirstResponder];
	[self selectQuietly:NSMakeRange(_storage.length, 0)];
	[self saveAnchors];
	if (_storage.length && [_storage.string characterAtIndex:_storage.length - 1] != '\n')
		[self typePlain:@"\n"];
	return YES;
}

- (void)checklistButton:(id)sender {
	if ([self beginEditingAtEnd])
		[self formatChecklist:sender];
}

- (void)tableButton:(id)sender {
	if ([self beginEditingAtEnd])
		[self insertNoteTable:sender];
}


// New Note is the window's: whoever above the editor takes it
- (id)newNoteTarget {
	return [self.nextResponder targetForAction:@selector(newNote:) withSender:self];
}

- (void)composeButton:(id)sender {
	id target = [self newNoteTarget];
	if (target)
		[UIApplication.sharedApplication sendAction:@selector(newNote:) to:target from:sender forEvent:nil];
}


/* ==== the Format panel ==== */

- (BRSEditorFormatPanel *)panel {
	if (!_panel)
		_panel = [[BRSEditorFormatPanel alloc] initWithTarget:self close:@selector(closeFormatPanel:)];
	return _panel;
}

- (void)formatButton:(id)sender {
	if (!_ed || !_textView.editable)
		return;
	if (!_textView.isFirstResponder)
		[self enterText];
	if (UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPhone)
		[self toggleFormatInputView];
	else
		[self presentFormatPopoverFrom:sender];
	[self updateFormatState];
}

// iPhone: the panel takes the keyboard's place, the selection stays in sight
- (void)toggleFormatInputView {
	if (_panelInput && _textView.inputView == _panelInput) {
		[self closeFormatPanel:nil];
		return;
	}
	if (!_panelInput) {
		_panelInput = [[UIInputView alloc] initWithFrame:CGRectMake(0, 0, 390, 250) inputViewStyle:UIInputViewStyleKeyboard];
		_panelInput.allowsSelfSizing					= YES;
		BRSEditorFormatPanel *panel						= [self panel];
		panel.translatesAutoresizingMaskIntoConstraints = NO;
		[_panelInput addSubview:panel];
		[NSLayoutConstraint activateConstraints:@[
			[panel.leadingAnchor constraintEqualToAnchor:_panelInput.leadingAnchor],
			[panel.trailingAnchor constraintEqualToAnchor:_panelInput.trailingAnchor],
			[panel.topAnchor constraintEqualToAnchor:_panelInput.topAnchor],
			[panel.bottomAnchor constraintEqualToAnchor:_panelInput.safeAreaLayoutGuide.bottomAnchor],
		]];
	}
	[self panel].showsHeader = YES;
	_textView.inputView		 = _panelInput;
	[_textView reloadInputViews];
	[self updateBarItems];
}

// iPad: a popover from the button
- (void)presentFormatPopoverFrom:(id)sender {
	if (_panelPopover.presentingViewController) {
		[self closeFormatPanel:nil];
		return;
	}
	UIViewController *vc		= [[UIViewController alloc] init];
	BRSEditorFormatPanel *panel = [self panel];
	[panel removeFromSuperview];
	panel.translatesAutoresizingMaskIntoConstraints = YES;
	panel.showsHeader								= NO; // the popover is its frame
	vc.view											= panel;
	vc.preferredContentSize							= [panel systemLayoutSizeFittingSize:CGSizeMake(400, 0)
														   withHorizontalFittingPriority:UILayoutPriorityRequired
																 verticalFittingPriority:UILayoutPriorityFittingSizeLevel];
	vc.modalPresentationStyle						= UIModalPresentationPopover;
	UIPopoverPresentationController *pop			= vc.popoverPresentationController;
	pop.delegate									= self;
	if ([sender isKindOfClass:UIBarButtonItem.class])
		pop.sourceItem = sender;
	else {
		pop.sourceView = _textView;
		pop.sourceRect = [_textView caretRectForPosition:_textView.selectedTextRange.end ?: _textView.beginningOfDocument];
	}
	_panelPopover = vc;
	[self presentViewController:vc animated:YES completion:nil];
}

- (UIModalPresentationStyle)adaptivePresentationStyleForPresentationController:(UIPresentationController *)controller
															   traitCollection:(UITraitCollection *)traits {
	return UIModalPresentationNone; // a popover even in a narrow window
}

// with a hardware keyboard the popover takes the focus: the text gets it back, typing goes on
- (void)presentationControllerDidDismiss:(UIPresentationController *)controller {
	if ([self commandsAllowed] && !_textView.isFirstResponder)
		[_textView becomeFirstResponder];
}

- (void)closeFormatPanel:(id)sender {
	if (_panelInput && _textView.inputView == _panelInput) {
		_textView.inputView = nil;
		[_textView reloadInputViews];
	}
	if (_panelPopover.presentingViewController)
		[_panelPopover dismissViewControllerAnimated:YES completion:nil];
	[self updateBarItems];
}

// what the selection has, for the panel's selected styles (the core's spans)
- (void)updateFormatState {
	if (!_panel || (!_panelPopover.presentingViewController && _textView.inputView != _panelInput))
		return;
	struct BRSFormatState st	   = {0};
	st.enabled					   = [self commandsAllowed];
	const struct brs_span_t *spans = NULL;
	size_t n					   = 0;
	if (st.enabled && brs_editor_spans(_ed, &spans, &n) == BRS_OK) {
		NSString *text	   = _storage.string;
		const NSRange sel  = _textView.selectedRange;
		const NSUInteger a = MIN(sel.location, text.length), b = MIN(NSMaxRange(sel), text.length);
		const NSRange line = [text lineRangeForRange:NSMakeRange(a, 0)];
		BOOL task		   = NO;
		for (size_t i = 0; i < n; i++) {
			const NSUInteger s = spans[i].start, e = spans[i].end;
			// a run of text holds the selection; a caret is inside it, not at its edge
			const BOOL holds  = sel.length ? (s <= a && e >= b) : (s < a && a < e);
			const BOOL onLine = s < NSMaxRange(line) && e > line.location;
			switch (spans[i].style) {
			case BRS_STYLE_HEADING:
				if (onLine)
					st.paragraph = spans[i].level == 1	 ? BRSParagraphTitle
								   : spans[i].level == 2 ? BRSParagraphHeading
														 : BRSParagraphSubheading;
				break;
			case BRS_STYLE_CODE_BLOCK:
				if (onLine)
					st.paragraph = BRSParagraphMonostyle;
				break;
			case BRS_STYLE_STRONG:
				st.bold |= holds;
				break;
			case BRS_STYLE_EMPHASIS:
				st.italic |= holds;
				break;
			case BRS_STYLE_STRIKE:
				st.strike |= holds;
				break;
			case BRS_STYLE_QUOTE:
				st.quote |= onLine;
				break;
			case BRS_STYLE_TASK:
				task |= onLine;
				break;
			case BRS_STYLE_LIST_MARKER:
				if (onLine && s < text.length) {
					const unichar c = [text characterAtIndex:s];
					st.list			= c == '-' ? BRSListDashed : (c == '*' || c == '+') ? BRSListBulleted : BRSListNumbered;
				}
				break;
			default:
				break;
			}
		}
		if (task)
			st.list = BRSListChecklist;
	}
	_panel.state = st;
}


/* ==== accessibility ==== */

- (CGRect)checkboxFrameAt:(NSUInteger)location {
	if (location + 3 > _storage.length || !self.view.window)
		return CGRectZero;
	const CGPoint origin = CGPointMake(_textView.textContainerInset.left, _textView.textContainerInset.top);
	CGRect r			 = [_layout checkboxRectForCharacterRange:NSMakeRange(location, 3) origin:origin];
	r					 = CGRectInset(r, -MAX(0, (checkboxTarget - r.size.width) / 2), -MAX(0, (checkboxTarget - r.size.height) / 2));
	return UIAccessibilityConvertFrameToScreenCoordinates(r, _textView);
}

- (NSNumber *)checkboxStateAt:(NSUInteger)location {
	return location < _storage.length ? [_storage attribute:BRSTaskAttribute atIndex:location effectiveRange:NULL] : nil;
}

- (NSArray *)rootAccessibilityElements {
	if (!_ed || _textView.hidden)
		return nil;
	if (!_checkboxElements) {
		NSMutableArray *boxes = [NSMutableArray array];
		NSString *text		  = _storage.string;
		[_storage enumerateAttribute:BRSTaskAttribute
							 inRange:NSMakeRange(0, _storage.length)
							 options:0
						  usingBlock:^(id v, NSRange r, BOOL *stop) {
							if (!v)
								return;
							BRSCheckboxElement *e = [[BRSCheckboxElement alloc] initWithAccessibilityContainer:self.view];
							e.editor			  = self;
							e.location			  = r.location;
							NSUInteger end		  = 0;
							[text getLineStart:NULL end:NULL contentsEnd:&end forRange:r];
							NSString *item =
									end > NSMaxRange(r) ? [text substringWithRange:NSMakeRange(NSMaxRange(r), end - NSMaxRange(r))] : @"";
							e.accessibilityLabel	  = [item stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
							e.accessibilityIdentifier = @"checkbox";
							[boxes addObject:e];
						  }];
		_checkboxElements = boxes;
	}
	NSMutableArray *all = [NSMutableArray array];
	if (_dateLabel.text.length)
		[all addObject:_dateLabel];
	[all addObject:_textView];
	[all addObjectsFromArray:_checkboxElements];
	if ([_attachmentPresenter respondsToSelector:@selector(attachmentAccessibilityElements)])
		[all addObjectsFromArray:[_attachmentPresenter attachmentAccessibilityElements]];
	return all;
}

@end
