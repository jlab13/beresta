#import "NoteList/BRSNoteCell.h"

// the thumbnail at the default text size; it grows with Dynamic Type up to thumbMax
static const CGFloat thumbSide = 48, thumbMax = 72, thumbRadius = 6;


/* ==== the configuration ==== */

@implementation BRSNoteContentConfiguration

- (id)copyWithZone:(NSZone *)zone {
	BRSNoteContentConfiguration *c = [[BRSNoteContentConfiguration alloc] init];
	c.title						   = _title;
	c.tasks						   = _tasks;
	c.date						   = _date;
	c.snippet					   = _snippet;
	c.search					   = _search;
	c.info						   = _info;
	c.infoSymbol				   = _infoSymbol;
	c.thumbnail					   = _thumbnail;
	c.inverted					   = _inverted;
	return c;
}

- (instancetype)init {
	if ((self = [super init])) {
		_title	 = @"";
		_date	 = @"";
		_snippet = @"";
	}
	return self;
}

- (__kindof UIView<UIContentView> *)makeContentView {
	return [[BRSNoteContentView alloc] initWithConfiguration:self];
}

// the cell decides (it knows its background): see inverted
- (instancetype)updatedConfigurationForState:(id<UIConfigurationState>)state {
	return self;
}

@end


NSAttributedString *BRSSnippetString(NSString *snippet, UIFont *font, UIColor *color) {
	UIFontDescriptor *d			   = [font.fontDescriptor fontDescriptorWithSymbolicTraits:UIFontDescriptorTraitBold];
	UIFont *bold				   = d ? [UIFont fontWithDescriptor:d size:0] : font;
	NSDictionary *plain			   = @{NSFontAttributeName : font, NSForegroundColorAttributeName : color};
	NSDictionary *strong		   = @{NSFontAttributeName : bold, NSForegroundColorAttributeName : color};
	NSMutableAttributedString *out = [[NSMutableAttributedString alloc] init];
	BOOL match					   = NO;
	NSUInteger start = 0, length = snippet.length;
	for (NSUInteger i = 0; i <= length; i++) {
		unichar c = i < length ? [snippet characterAtIndex:i] : 0;
		if (i < length && c != 0x02 && c != 0x03)
			continue;
		if (i > start)
			[out appendAttributedString:[[NSAttributedString alloc]
												initWithString:[snippet substringWithRange:NSMakeRange(start, i - start)]
													attributes:match ? strong : plain]];
		match = c == 0x02 ? YES : c == 0x03 ? NO : match;
		start = i + 1;
	}
	return out;
}


/* ==== the view ==== */

@implementation BRSNoteContentView {
	BRSNoteContentConfiguration *_config;
	UILabel *_title, *_tasks, *_detail, *_info;
	UIImageView *_infoIcon, *_thumb;
	UIStackView *_infoRow;
	NSLayoutConstraint *_thumbWidth, *_thumbHeight;
}

static UILabel *label(UIFontTextStyle style) {
	UILabel *l							= [[UILabel alloc] init];
	l.font								= [UIFont preferredFontForTextStyle:style];
	l.adjustsFontForContentSizeCategory = YES;
	l.lineBreakMode						= NSLineBreakByTruncatingTail;
	[l setContentCompressionResistancePriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];
	[l setContentHuggingPriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];
	return l;
}

- (instancetype)initWithConfiguration:(BRSNoteContentConfiguration *)configuration {
	if (!(self = [super initWithFrame:CGRectZero]))
		return nil;
	_title									 = label(UIFontTextStyleHeadline);
	_detail									 = label(UIFontTextStyleSubheadline);
	_info									 = label(UIFontTextStyleFootnote);
	_info.textColor							 = UIColor.secondaryLabelColor;
	_tasks									 = [[UILabel alloc] init];
	_tasks.font								 = [[UIFontMetrics metricsForTextStyle:UIFontTextStyleFootnote]
			scaledFontForFont:[UIFont monospacedDigitSystemFontOfSize:13 weight:UIFontWeightRegular]];
	_tasks.adjustsFontForContentSizeCategory = YES;
	_tasks.textColor						 = UIColor.secondaryLabelColor;
	[_tasks setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
	[_tasks setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];

	_infoIcon							   = [[UIImageView alloc] init];
	_infoIcon.tintColor					   = UIColor.secondaryLabelColor;
	_infoIcon.contentMode				   = UIViewContentModeScaleAspectFit;
	_infoIcon.isAccessibilityElement	   = NO; // the row speaks for itself (its label and value)
	_infoIcon.preferredSymbolConfiguration = [UIImageSymbolConfiguration configurationWithTextStyle:UIFontTextStyleFootnote
																							  scale:UIImageSymbolScaleSmall];
	[_infoIcon setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
	[_infoIcon setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];

	_thumb									= [[UIImageView alloc] init];
	_thumb.contentMode						= UIViewContentModeScaleAspectFill;
	_thumb.clipsToBounds					= YES;
	_thumb.layer.cornerRadius				= thumbRadius;
	_thumb.layer.cornerCurve				= kCACornerCurveContinuous;
	_thumb.accessibilityIgnoresInvertColors = YES;
	_thumbWidth								= [_thumb.widthAnchor constraintEqualToConstant:thumbSide];
	_thumbHeight							= [_thumb.heightAnchor constraintEqualToConstant:thumbSide];
	_thumbWidth.active = _thumbHeight.active = YES;

	UIStackView *titleRow = [[UIStackView alloc] initWithArrangedSubviews:@[ _title, _tasks ]];
	titleRow.spacing	  = 6;
	titleRow.alignment	  = UIStackViewAlignmentFirstBaseline;
	_infoRow			  = [[UIStackView alloc] initWithArrangedSubviews:@[ _infoIcon, _info ]];
	_infoRow.spacing	  = 4;
	_infoRow.alignment	  = UIStackViewAlignmentCenter;
	UIStackView *lines	  = [[UIStackView alloc] initWithArrangedSubviews:@[ titleRow, _detail, _infoRow ]];
	lines.axis			  = UILayoutConstraintAxisVertical;
	lines.alignment		  = UIStackViewAlignmentLeading;
	lines.spacing		  = 2;
	for (UIView *v in @[ titleRow, _detail, _infoRow ])
		[v.trailingAnchor constraintLessThanOrEqualToAnchor:lines.trailingAnchor].active = YES;
	UIStackView *row							  = [[UIStackView alloc] initWithArrangedSubviews:@[ lines, _thumb ]];
	row.spacing									  = 10;
	row.alignment								  = UIStackViewAlignmentCenter;
	row.translatesAutoresizingMaskIntoConstraints = NO;
	[self addSubview:row];
	UILayoutGuide *m = self.layoutMarginsGuide;
	[NSLayoutConstraint activateConstraints:@[
		[row.leadingAnchor constraintEqualToAnchor:m.leadingAnchor],
		[row.trailingAnchor constraintEqualToAnchor:m.trailingAnchor],
		[row.topAnchor constraintEqualToAnchor:self.topAnchor constant:10],
		[row.bottomAnchor constraintEqualToAnchor:self.bottomAnchor constant:-10],
	]];
	// the list's margins: the text lines up with the headers and the separators
	self.preservesSuperviewLayoutMargins = YES;
	[self registerForTraitChanges:@[ UITraitPreferredContentSizeCategory.class ] withAction:@selector(apply)];
	self.configuration = configuration;
	return self;
}

- (id<UIContentConfiguration>)configuration {
	return _config;
}

- (void)setConfiguration:(id<UIContentConfiguration>)configuration {
	if (![(NSObject *)configuration isKindOfClass:BRSNoteContentConfiguration.class])
		return;
	_config = [(BRSNoteContentConfiguration *)configuration copy];
	[self apply];
}

- (BOOL)supportsConfiguration:(id<UIContentConfiguration>)configuration {
	return [(NSObject *)configuration isKindOfClass:BRSNoteContentConfiguration.class];
}

- (void)apply {
	BRSNoteContentConfiguration *c = _config;
	// the largest sizes wrap the title instead of cutting it to a word or two (HIG: Dynamic Type)
	BOOL large			  = UIContentSizeCategoryIsAccessibilityCategory(self.traitCollection.preferredContentSizeCategory);
	_title.numberOfLines  = large ? 3 : 1;
	_detail.numberOfLines = large ? 3 : 1;
	_title.text			  = c.title;
	_tasks.text			  = c.tasks;
	UIColor *primary	  = c.inverted ? UIColor.whiteColor : UIColor.labelColor;
	UIColor *secondary	  = c.inverted ? [UIColor colorWithWhite:1 alpha:0.8] : UIColor.secondaryLabelColor;
	_title.textColor	  = primary;
	_tasks.textColor = _info.textColor = _infoIcon.tintColor = secondary;
	_tasks.hidden											 = !c.tasks;

	UIFont *font	  = [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline compatibleWithTraitCollection:self.traitCollection];
	NSString *snippet = [c.snippet stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
	snippet			  = [snippet stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
	NSMutableAttributedString *detail =
			[[NSMutableAttributedString alloc] initWithString:c.date.length ? [c.date stringByAppendingString:@"  "] : @""
												   attributes:@{NSFontAttributeName : font, NSForegroundColorAttributeName : primary}];
	[detail appendAttributedString:c.search ? BRSSnippetString(snippet, font, secondary)
											: [[NSAttributedString alloc] initWithString:snippet
																			  attributes:@{
																				  NSFontAttributeName : font,
																				  NSForegroundColorAttributeName : secondary
																			  }]];
	_detail.attributedText = detail;

	_infoRow.hidden = !c.info;
	_info.text		= c.info;
	_infoIcon.image = c.infoSymbol ? [UIImage systemImageNamed:c.infoSymbol] : nil;

	_thumb.image  = c.thumbnail;
	_thumb.hidden = !c.thumbnail;
	CGFloat side  = MIN(thumbMax, [[UIFontMetrics metricsForTextStyle:UIFontTextStyleBody] scaledValueForValue:thumbSide
																				 compatibleWithTraitCollection:self.traitCollection]);
	_thumbWidth.constant = _thumbHeight.constant = side;
}

@end
