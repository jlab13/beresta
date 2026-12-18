#import "Editor/BRSEditorFormatPanel.h"

#import "App/BRSActions.h"

#define T(s) NSLocalizedStringFromTable(s, @"Editor", nil)

// the controls are reached by their action's name (tests, the snapshot steps)
static NSString *identifierOf(SEL action) {
	NSString *s = NSStringFromSelector(action);
	return [s hasSuffix:@":"] ? [s substringToIndex:s.length - 1] : s;
}


@implementation BRSEditorFormatPanel {
	__weak id _target;
	UIView *_header;
	NSArray<UIButton *> *_paragraphs; // in BRSParagraphKind order
	UIButton *_bold, *_italic, *_strike, *_quote;
	NSArray<UIButton *> *_lists; // bulleted, dashed, numbered
	NSArray<UIButton *> *_all;
}

- (instancetype)initWithTarget:(id)target close:(SEL)close {
	if (!(self = [super initWithFrame:CGRectMake(0, 0, 390, 250)]))
		return nil;
	_target										   = target;
	self.accessibilityIdentifier				   = @"formatPanel";
	self.translatesAutoresizingMaskIntoConstraints = YES;

	// the title row: "Format" and the button that puts the keyboard back
	UILabel *title							= [[UILabel alloc] init];
	title.text								= T(@"Format");
	title.font								= [UIFont preferredFontForTextStyle:UIFontTextStyleHeadline];
	title.adjustsFontForContentSizeCategory = YES;
	title.accessibilityTraits				= UIAccessibilityTraitHeader;
	UIButtonConfiguration *closeCfg			= [UIButtonConfiguration plainButtonConfiguration];
	closeCfg.image							= [UIImage systemImageNamed:@"xmark.circle.fill"];
	closeCfg.preferredSymbolConfigurationForImage =
			[UIImageSymbolConfiguration configurationWithHierarchicalColor:UIColor.secondaryLabelColor];
	UIButton *done				 = [UIButton buttonWithConfiguration:closeCfg primaryAction:nil];
	done.accessibilityLabel		 = T(@"Close");
	done.accessibilityIdentifier = @"formatClose";
	[done addTarget:target action:close forControlEvents:UIControlEventTouchUpInside];
	[done setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
	UIStackView *header = [[UIStackView alloc] initWithArrangedSubviews:@[ title, done ]];
	header.alignment	= UIStackViewAlignmentCenter;
	_header				= header;

	// the paragraph styles, each in its own look, scrolling sideways when the width is short
	NSMutableArray *paragraphs = [NSMutableArray array];
	struct {
		NSString *name;
		SEL action;
		UIFont *font;
	} styles[] = {
			{T(@"Title"),	   @selector(formatTitle:),		 [UIFont systemFontOfSize:22 weight:UIFontWeightBold]			  },
			{T(@"Heading"),	   @selector(formatHeading:),	 [UIFont systemFontOfSize:18 weight:UIFontWeightBold]			  },
			{T(@"Subheading"), @selector(formatSubheading:), [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold]		  },
			{T(@"Body"),	   @selector(formatBody:),		 [UIFont systemFontOfSize:16]									  },
			{T(@"Monostyle"),  @selector(formatMonostyle:),	 [UIFont monospacedSystemFontOfSize:15 weight:UIFontWeightRegular]},
	};
	// the order of BRSParagraphKind: body, title, heading, subheading, monostyle
	static const int kinds[] = {BRSParagraphTitle, BRSParagraphHeading, BRSParagraphSubheading, BRSParagraphBody, BRSParagraphMonostyle};
	UIButton *byKind[5];
	for (int i = 0; i < 5; i++) {
		UIButton *b = [self chip:styles[i].name font:styles[i].font action:styles[i].action];
		[paragraphs addObject:b];
		byKind[kinds[i]] = b;
	}
	_paragraphs										= @[ byKind[0], byKind[1], byKind[2], byKind[3], byKind[4] ];
	UIStackView *chips								= [[UIStackView alloc] initWithArrangedSubviews:paragraphs];
	chips.spacing									= 8;
	UIScrollView *chipsRow							= [[UIScrollView alloc] init];
	chipsRow.showsHorizontalScrollIndicator			= NO;
	chipsRow.alwaysBounceHorizontal					= NO;
	chips.translatesAutoresizingMaskIntoConstraints = NO;
	[chipsRow addSubview:chips];
	[NSLayoutConstraint activateConstraints:@[
		[chips.leadingAnchor constraintEqualToAnchor:chipsRow.contentLayoutGuide.leadingAnchor],
		[chips.trailingAnchor constraintEqualToAnchor:chipsRow.contentLayoutGuide.trailingAnchor],
		[chips.topAnchor constraintEqualToAnchor:chipsRow.contentLayoutGuide.topAnchor],
		[chips.bottomAnchor constraintEqualToAnchor:chipsRow.contentLayoutGuide.bottomAnchor],
		[chips.heightAnchor constraintEqualToAnchor:chipsRow.frameLayoutGuide.heightAnchor],
		[chipsRow.heightAnchor constraintEqualToConstant:48],
	]];

	// bold, italic, strikethrough; the lists; indent; quote
	_bold				 = [self symbol:@"bold" label:T(@"Bold") action:@selector(formatBold:)];
	_italic				 = [self symbol:@"italic" label:T(@"Italic") action:@selector(formatItalic:)];
	_strike				 = [self symbol:@"strikethrough" label:T(@"Strikethrough") action:@selector(formatStrikethrough:)];
	UIButton *bulleted	 = [self symbol:@"list.bullet" label:T(@"Bulleted List") action:@selector(formatBulletList:)];
	UIButton *dashed	 = [self symbol:@"list.dash" label:T(@"Dashed List") action:@selector(formatDashedList:)];
	UIButton *numbered	 = [self symbol:@"list.number" label:T(@"Numbered List") action:@selector(formatNumberedList:)];
	_lists				 = @[ bulleted, dashed, numbered ];
	UIButton *outdent	 = [self symbol:@"decrease.indent" label:T(@"Decrease Indent") action:@selector(outdentLines:)];
	UIButton *indent	 = [self symbol:@"increase.indent" label:T(@"Increase Indent") action:@selector(indentLines:)];
	_quote				 = [self symbol:@"text.quote" label:T(@"Quote") action:@selector(formatQuote:)];
	UIStackView *textRow = [self row:@[ [self group:@[ _bold, _italic, _strike ]], [self group:@[ _quote ]] ]];
	UIStackView *listRow = [self row:@[ [self group:_lists], [self group:@[ outdent, indent ]] ]];

	_all = [[paragraphs arrayByAddingObjectsFromArray:@[ _bold, _italic, _strike, _quote, outdent, indent ]]
			arrayByAddingObjectsFromArray:_lists];

	UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[ header, chipsRow, textRow, listRow ]];
	stack.axis		   = UILayoutConstraintAxisVertical;
	stack.spacing	   = 12;
	stack.translatesAutoresizingMaskIntoConstraints = NO;
	[self addSubview:stack];
	UILayoutGuide *m			  = self.layoutMarginsGuide;
	self.directionalLayoutMargins = NSDirectionalEdgeInsetsMake(12, 16, 16, 16);
	[NSLayoutConstraint activateConstraints:@[
		[stack.leadingAnchor constraintEqualToAnchor:m.leadingAnchor],
		[stack.trailingAnchor constraintEqualToAnchor:m.trailingAnchor],
		[stack.topAnchor constraintEqualToAnchor:m.topAnchor],
		// its height is its content's (the keyboard's place sizes itself by it, as does a popover)
		[stack.bottomAnchor constraintEqualToAnchor:m.bottomAnchor],
	]];
	_showsHeader = YES;
	[self apply];
	return self;
}

- (void)setShowsHeader:(BOOL)showsHeader {
	_showsHeader   = showsHeader;
	_header.hidden = !showsHeader;
}


/* ==== controls ==== */

// a paragraph style: its name in its own look
- (UIButton *)chip:(NSString *)name font:(UIFont *)font action:(SEL)action {
	UIButtonConfiguration *c = [UIButtonConfiguration grayButtonConfiguration];
	c.cornerStyle			 = UIButtonConfigurationCornerStyleLarge;
	c.contentInsets			 = NSDirectionalEdgeInsetsMake(6, 14, 6, 14);
	c.attributedTitle		 = [[NSAttributedString alloc] initWithString:name attributes:@{NSFontAttributeName : font}];
	UIButton *b				 = [UIButton buttonWithConfiguration:c primaryAction:nil];
	// as wide as its name: the row scrolls rather than stretching them
	[b setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
	[b setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
	b.configurationUpdateHandler = ^(UIButton *button) {
	  UIButtonConfiguration *u	   = button.configuration;
	  u.baseForegroundColor		   = button.selected ? UIColor.tintColor : UIColor.labelColor;
	  u.background.backgroundColor = button.selected ? [UIColor.tintColor colorWithAlphaComponent:0.18] : UIColor.tertiarySystemFillColor;
	  button.configuration		   = u;
	};
	[self wire:b action:action];
	return b;
}

// a symbol button of a group
- (UIButton *)symbol:(NSString *)name label:(NSString *)label action:(SEL)action {
	UIButtonConfiguration *c			   = [UIButtonConfiguration plainButtonConfiguration];
	c.image								   = [UIImage systemImageNamed:name];
	c.preferredSymbolConfigurationForImage = [UIImageSymbolConfiguration configurationWithTextStyle:UIFontTextStyleBody
																							  scale:UIImageSymbolScaleLarge];
	UIButton *b							   = [UIButton buttonWithConfiguration:c primaryAction:nil];
	b.accessibilityLabel				   = label;
	b.configurationUpdateHandler		   = ^(UIButton *button) {
	  UIButtonConfiguration *u	   = button.configuration;
	  u.baseForegroundColor		   = button.selected ? UIColor.tintColor : UIColor.labelColor;
	  u.background.backgroundColor = button.selected ? [UIColor.tintColor colorWithAlphaComponent:0.18] : UIColor.clearColor;
	  button.configuration		   = u;
	};
	[b.heightAnchor constraintGreaterThanOrEqualToConstant:44].active = YES;
	[self wire:b action:action];
	return b;
}

- (void)wire:(UIButton *)b action:(SEL)action {
	b.accessibilityIdentifier	= identifierOf(action);
	b.pointerInteractionEnabled = YES;
	[b addTarget:_target action:action forControlEvents:UIControlEventTouchUpInside];
}

// buttons side by side on one rounded fill, as the groups of Notes' panel
- (UIView *)group:(NSArray<UIButton *> *)buttons {
	UIStackView *s		 = [[UIStackView alloc] initWithArrangedSubviews:buttons];
	s.distribution		 = UIStackViewDistributionFillEqually;
	s.backgroundColor	 = UIColor.tertiarySystemFillColor;
	s.layer.cornerRadius = 12;
	s.layer.cornerCurve	 = kCACornerCurveContinuous;
	s.clipsToBounds		 = YES;
	for (UIButton *b in buttons)
		[b.widthAnchor constraintGreaterThanOrEqualToConstant:52].active = YES;
	return s;
}

- (UIStackView *)row:(NSArray<UIView *> *)groups {
	UIStackView *s = [[UIStackView alloc] initWithArrangedSubviews:groups];
	s.spacing	   = 12;
	s.distribution = UIStackViewDistributionFillProportionally;
	return s;
}


/* ==== state ==== */

- (void)setState:(struct BRSFormatState)state {
	_state = state;
	[self apply];
}

- (void)apply {
	for (NSUInteger i = 0; i < _paragraphs.count; i++)
		_paragraphs[i].selected = (NSInteger)i == _state.paragraph;
	_bold.selected	 = _state.bold;
	_italic.selected = _state.italic;
	_strike.selected = _state.strike;
	_quote.selected	 = _state.quote;
	for (NSUInteger i = 0; i < _lists.count; i++)
		_lists[i].selected = (NSInteger)i + 1 == _state.list;
	for (UIButton *b in _all)
		b.enabled = _state.enabled;
}

@end
