#import "Sync/BRSForm.h"


/* ==== rows and sections ==== */

@implementation BRSFormRow

+ (instancetype)rowWithID:(NSString *)identifier style:(BRSFormRowStyle)style title:(NSString *)title {
	BRSFormRow *r	= [[self alloc] init];
	r->_identifier	= [identifier copy];
	r->_style		= style;
	r.title			= title;
	r.enabled		= YES;
	r.returnKeyType = UIReturnKeyNext;
	return r;
}

@end

@implementation BRSFormSection

+ (instancetype)sectionWithID:(NSString *)identifier rows:(NSArray<BRSFormRow *> *)rows {
	BRSFormSection *s = [[self alloc] init];
	s->_identifier	  = [identifier copy];
	s.rows			  = rows;
	return s;
}

@end


/* ==== a text field or a text view in a row ==== */

// a text view that takes an image pasted (a screenshot) as well as text
@interface BRSFormTextView : UITextView
@property(weak) BRSFormRow *row;
@end

@implementation BRSFormTextView

static BOOL onlyImage(void) {
	UIPasteboard *pb = UIPasteboard.generalPasteboard;
	return pb.hasImages && !pb.hasStrings;
}

- (BOOL)canPerformAction:(SEL)action withSender:(id)sender {
	if (action == @selector(paste:) && _row.pastedImage && onlyImage())
		return YES;
	return [super canPerformAction:action withSender:sender];
}

- (void)paste:(id)sender {
	if (_row.pastedImage && onlyImage()) {
		UIImage *image = UIPasteboard.generalPasteboard.image;
		if (image)
			_row.pastedImage(image);
		return;
	}
	[super paste:sender];
}

@end

@class BRSFormViewController;

@interface BRSFieldConfiguration : NSObject <UIContentConfiguration>
@property(weak) BRSFormRow *row;
@end

@interface BRSFieldContentView : UIView <UIContentView, UITextFieldDelegate, UITextViewDelegate>
@property(readonly) UIView *input; // the text field or the text view
@end

@implementation BRSFieldConfiguration

- (id)copyWithZone:(NSZone *)zone {
	BRSFieldConfiguration *c = [[BRSFieldConfiguration alloc] init];
	c.row					 = _row;
	return c;
}

- (__kindof UIView<UIContentView> *)makeContentView {
	BRSFieldContentView *v = [[BRSFieldContentView alloc] initWithFrame:CGRectZero];
	// the list's own insets, as its cells' text has
	v.preservesSuperviewLayoutMargins = YES;
	v.configuration					  = self;
	return v;
}

- (instancetype)updatedConfigurationForState:(id<UIConfigurationState>)state {
	return self;
}

@end

@implementation BRSFieldContentView {
	BRSFieldConfiguration *_config;
	UILabel *_title;
	UITextField *_field;
	BRSFormTextView *_area;
	UILabel *_placeholder; // the text view's
	UIStackView *_stack;
	BRSFormRowStyle _style;
	NSLayoutConstraint *_titleWidth;
}

@synthesize configuration = _config;

- (void)build:(BRSFormRowStyle)style {
	_style = style;
	if (style == BRSFormRowArea) {
		_area												   = [[BRSFormTextView alloc] init];
		_area.scrollEnabled									   = NO;
		_area.backgroundColor								   = UIColor.clearColor;
		_area.textContainerInset							   = UIEdgeInsetsZero;
		_area.textContainer.lineFragmentPadding				   = 0;
		_area.font											   = [[UIFontMetrics metricsForTextStyle:UIFontTextStyleBody]
				scaledFontForFont:[UIFont monospacedSystemFontOfSize:15 weight:UIFontWeightRegular]];
		_area.adjustsFontForContentSizeCategory				   = YES;
		_area.autocorrectionType							   = UITextAutocorrectionTypeNo;
		_area.autocapitalizationType						   = UITextAutocapitalizationTypeNone;
		_area.spellCheckingType								   = UITextSpellCheckingTypeNo;
		_area.smartDashesType								   = UITextSmartDashesTypeNo;
		_area.smartQuotesType								   = UITextSmartQuotesTypeNo;
		_area.delegate										   = self;
		_area.translatesAutoresizingMaskIntoConstraints		   = NO;
		_placeholder										   = [[UILabel alloc] init];
		_placeholder.font									   = _area.font;
		_placeholder.adjustsFontForContentSizeCategory		   = YES;
		_placeholder.textColor								   = UIColor.placeholderTextColor;
		_placeholder.numberOfLines							   = 0;
		_placeholder.translatesAutoresizingMaskIntoConstraints = NO;
		_placeholder.isAccessibilityElement					   = NO;
		[self addSubview:_area];
		[self addSubview:_placeholder];
		UILayoutGuide *m = self.layoutMarginsGuide;
		[NSLayoutConstraint activateConstraints:@[
			[_area.leadingAnchor constraintEqualToAnchor:m.leadingAnchor],
			[_area.trailingAnchor constraintEqualToAnchor:m.trailingAnchor],
			[_area.topAnchor constraintEqualToAnchor:m.topAnchor],
			[_area.bottomAnchor constraintEqualToAnchor:m.bottomAnchor],
			// three lines at least: a pairing text takes as many
			[_area.heightAnchor constraintGreaterThanOrEqualToConstant:ceil(_area.font.lineHeight * 3)],
			[_placeholder.leadingAnchor constraintEqualToAnchor:m.leadingAnchor],
			[_placeholder.trailingAnchor constraintEqualToAnchor:m.trailingAnchor],
			[_placeholder.topAnchor constraintEqualToAnchor:m.topAnchor],
		]];
		return;
	}
	_title									 = [[UILabel alloc] init];
	_title.font								 = [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
	_title.adjustsFontForContentSizeCategory = YES;
	_title.numberOfLines					 = 0;
	_field									 = [[UITextField alloc] init];
	_field.font								 = [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
	_field.adjustsFontForContentSizeCategory = YES;
	_field.clearButtonMode					 = UITextFieldViewModeWhileEditing;
	_field.autocorrectionType				 = UITextAutocorrectionTypeNo;
	_field.spellCheckingType				 = UITextSpellCheckingTypeNo;
	_field.smartDashesType					 = UITextSmartDashesTypeNo;
	_field.smartQuotesType					 = UITextSmartQuotesTypeNo;
	_field.delegate							 = self;
	[_field addTarget:self action:@selector(fieldChanged:) forControlEvents:UIControlEventEditingChanged];
	[_field setContentHuggingPriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];
	[_title setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisVertical];
	_stack											 = [[UIStackView alloc] initWithArrangedSubviews:@[ _title, _field ]];
	_stack.spacing									 = 12;
	_stack.translatesAutoresizingMaskIntoConstraints = NO;
	[self addSubview:_stack];
	UILayoutGuide *m = self.layoutMarginsGuide;
	// the fields of a section line up: the titles take the same share of the width
	_titleWidth = [_title.widthAnchor constraintEqualToAnchor:m.widthAnchor multiplier:0.36];
	[NSLayoutConstraint activateConstraints:@[
		[_stack.leadingAnchor constraintEqualToAnchor:m.leadingAnchor],
		[_stack.trailingAnchor constraintEqualToAnchor:m.trailingAnchor],
		[_stack.topAnchor constraintEqualToAnchor:m.topAnchor],
		[_stack.bottomAnchor constraintEqualToAnchor:m.bottomAnchor],
		[_field.heightAnchor constraintGreaterThanOrEqualToConstant:24],
	]];
	[self registerForTraitChanges:@[ UITraitPreferredContentSizeCategory.class ] withAction:@selector(updateAxis)];
	[self updateAxis];
}

// the largest text sizes put the title above its field
- (void)updateAxis {
	if (!_stack)
		return;
	const BOOL tall	   = UIContentSizeCategoryIsAccessibilityCategory(self.traitCollection.preferredContentSizeCategory);
	_stack.axis		   = tall ? UILayoutConstraintAxisVertical : UILayoutConstraintAxisHorizontal;
	_stack.alignment   = tall ? UIStackViewAlignmentFill : UIStackViewAlignmentCenter;
	_stack.spacing	   = tall ? 4 : 12;
	_titleWidth.active = !tall;
}


- (UIView *)input {
	return _area ?: _field;
}

- (void)setConfiguration:(id<UIContentConfiguration>)configuration {
	_config			= (BRSFieldConfiguration *)configuration;
	BRSFormRow *row = _config.row;
	if (!_stack && !_area)
		[self build:row.style];
	if (!row)
		return;
	if (_area) {
		// typing must not be undone by the cell's own configuration
		_area.row = row;
		if (![_area.text isEqualToString:row.text ?: @""])
			_area.text = row.text ?: @"";
		_area.editable				  = row.enabled;
		_area.accessibilityIdentifier = row.identifier;
		_area.accessibilityLabel	  = row.title ?: row.placeholder;
		_placeholder.text			  = row.placeholder;
		_placeholder.hidden			  = _area.text.length > 0;
		return;
	}
	_title.text		 = row.title;
	_title.textColor = row.enabled ? UIColor.labelColor : UIColor.secondaryLabelColor;
	if (![_field.text isEqualToString:row.text ?: @""])
		_field.text = row.text ?: @"";
	_field.placeholder			   = row.placeholder;
	_field.secureTextEntry		   = row.secure;
	_field.keyboardType			   = row.keyboardType;
	_field.autocapitalizationType  = row.autocapitalization;
	_field.textContentType		   = row.contentType;
	_field.returnKeyType		   = row.returnKeyType;
	_field.enabled				   = row.enabled;
	_field.textColor			   = row.enabled ? UIColor.labelColor : UIColor.secondaryLabelColor;
	_field.accessibilityIdentifier = row.identifier;
	_field.accessibilityLabel	   = row.title;
	_title.isAccessibilityElement  = NO; // the field says its title
}

- (BOOL)supportsConfiguration:(id<UIContentConfiguration>)configuration {
	return [configuration isKindOfClass:BRSFieldConfiguration.class] && ((BRSFieldConfiguration *)configuration).row.style == _style;
}

- (void)fieldChanged:(UITextField *)field {
	BRSFormRow *row = _config.row;
	row.text		= field.text;
	if (row.changed)
		row.changed(row);
}

- (BOOL)textFieldShouldReturn:(UITextField *)field {
	BRSFormRow *row = _config.row;
	if (row.action)
		row.action(row);
	else
		[field resignFirstResponder];
	return NO;
}

- (void)textViewDidChange:(UITextView *)view {
	BRSFormRow *row		= _config.row;
	row.text			= view.text;
	_placeholder.hidden = view.text.length > 0;
	if (row.changed)
		row.changed(row);
}

@end


/* ==== a view of its own in a row ==== */

@interface BRSViewConfiguration : NSObject <UIContentConfiguration>
@property(weak) BRSFormRow *row;
@end

@interface BRSViewContentView : UIView <UIContentView>
@end

@implementation BRSViewConfiguration

- (id)copyWithZone:(NSZone *)zone {
	BRSViewConfiguration *c = [[BRSViewConfiguration alloc] init];
	c.row					= _row;
	return c;
}

- (__kindof UIView<UIContentView> *)makeContentView {
	BRSViewContentView *v			  = [[BRSViewContentView alloc] initWithFrame:CGRectZero];
	v.preservesSuperviewLayoutMargins = YES;
	v.configuration					  = self;
	return v;
}

- (instancetype)updatedConfigurationForState:(id<UIConfigurationState>)state {
	return self;
}

@end

@implementation BRSViewContentView {
	BRSViewConfiguration *_config;
	UIView *_shown;
}

@synthesize configuration = _config;

- (void)setConfiguration:(id<UIContentConfiguration>)configuration {
	_config		 = (BRSViewConfiguration *)configuration;
	UIView *view = _config.row.view;
	if (view == _shown && view.superview == self)
		return;
	// a view lives in one cell: a reload may have moved it to another one already
	if (_shown.superview == self)
		[_shown removeFromSuperview];
	_shown = view;
	if (!view)
		return;
	[view removeFromSuperview];
	view.translatesAutoresizingMaskIntoConstraints = NO;
	[self addSubview:view];
	UILayoutGuide *m = self.layoutMarginsGuide;
	[NSLayoutConstraint activateConstraints:@[
		[view.leadingAnchor constraintEqualToAnchor:m.leadingAnchor],
		[view.trailingAnchor constraintEqualToAnchor:m.trailingAnchor],
		[view.topAnchor constraintEqualToAnchor:m.topAnchor],
		[view.bottomAnchor constraintEqualToAnchor:m.bottomAnchor],
	]];
}

// left empty (its view went to the cell of a reload, as the accessibility audit does): a size all
// the same, never the unbounded one an empty view gives
- (CGSize)systemLayoutSizeFittingSize:(CGSize)target
		withHorizontalFittingPriority:(UILayoutPriority)horizontal
			  verticalFittingPriority:(UILayoutPriority)vertical {
	if (_shown.superview != self)
		return CGSizeMake(target.width, 44);
	return [super systemLayoutSizeFittingSize:target withHorizontalFittingPriority:horizontal verticalFittingPriority:vertical];
}

@end


/* ==== the list ==== */

@interface BRSFormViewController () <UICollectionViewDelegate>
@end

@implementation BRSFormViewController {
	UICollectionViewDiffableDataSource<NSString *, NSString *> *_dataSource;
	NSDictionary<NSString *, BRSFormRow *> *_rows;
	UIView *_bar;
	UIStackView *_barStack;
	UISwitch *_barSwitch; // of bottomToggle
}

- (void)loadView {
	UIView *root		 = [[UIView alloc] init];
	root.backgroundColor = UIColor.systemGroupedBackgroundColor;
	self.view			 = root;

	__weak typeof(self) weak					= self;
	UICollectionViewCompositionalLayout *layout = [[UICollectionViewCompositionalLayout alloc]
			initWithSectionProvider:^NSCollectionLayoutSection *(NSInteger section, id<NSCollectionLayoutEnvironment> env) {
			  return [weak layoutSection:section environment:env];
			}];
	_collectionView								= [[UICollectionView alloc] initWithFrame:CGRectZero collectionViewLayout:layout];
	_collectionView.delegate					= self;
	_collectionView.backgroundColor				= UIColor.systemGroupedBackgroundColor;
	_collectionView.keyboardDismissMode			= UIScrollViewKeyboardDismissModeInteractive;
	_collectionView.selfSizingInvalidation		= UICollectionViewSelfSizingInvalidationEnabledIncludingConstraints;
	_collectionView.translatesAutoresizingMaskIntoConstraints = NO;
	[root addSubview:_collectionView];
	root.keyboardLayoutGuide.usesBottomSafeArea = NO;
	[NSLayoutConstraint activateConstraints:@[
		[_collectionView.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
		[_collectionView.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
		[_collectionView.topAnchor constraintEqualToAnchor:root.topAnchor],
		// the keyboard does not hide the field being typed in
		[_collectionView.bottomAnchor constraintEqualToAnchor:root.keyboardLayoutGuide.topAnchor],
	]];

	UICollectionViewCellRegistration *fields =
			[UICollectionViewCellRegistration registrationWithCellClass:UICollectionViewListCell.class
												   configurationHandler:^(UICollectionViewListCell *cell, NSIndexPath *ip, NSString *item) {
													 BRSFieldConfiguration *c  = [[BRSFieldConfiguration alloc] init];
													 c.row					   = [weak rowWithID:item];
													 cell.contentConfiguration = c;
													 cell.accessories		   = @[];
												   }];
	UICollectionViewCellRegistration *views = [UICollectionViewCellRegistration
			registrationWithCellClass:UICollectionViewListCell.class
				 configurationHandler:^(UICollectionViewListCell *cell, NSIndexPath *ip, NSString *item) {
				   BRSFormRow *row			 = [weak rowWithID:item];
				   BRSViewConfiguration *c	 = [[BRSViewConfiguration alloc] init];
				   c.row					 = row;
				   cell.contentConfiguration = c;
				   cell.backgroundConfiguration =
						   row.plain ? [UIBackgroundConfiguration clearConfiguration] : [UIBackgroundConfiguration listCellConfiguration];
				 }];
	UICollectionViewCellRegistration *cells =
			[UICollectionViewCellRegistration registrationWithCellClass:UICollectionViewListCell.class
												   configurationHandler:^(UICollectionViewListCell *cell, NSIndexPath *ip, NSString *item) {
													 [weak configureCell:cell row:[weak rowWithID:item]];
												   }];
	_dataSource										   = [[UICollectionViewDiffableDataSource alloc]
			initWithCollectionView:_collectionView
					  cellProvider:^UICollectionViewCell *(UICollectionView *cv, NSIndexPath *ip, NSString *item) {
						BRSFormRow *row = [weak rowWithID:item];
						if (row.style == BRSFormRowField || row.style == BRSFormRowArea)
							return [cv dequeueConfiguredReusableCellWithRegistration:fields forIndexPath:ip item:item];
						if (row.style == BRSFormRowView)
							return [cv dequeueConfiguredReusableCellWithRegistration:views forIndexPath:ip item:item];
						return [cv dequeueConfiguredReusableCellWithRegistration:cells forIndexPath:ip item:item];
					  }];
	UICollectionViewSupplementaryRegistration *headers = [UICollectionViewSupplementaryRegistration
			registrationWithSupplementaryClass:UICollectionViewListCell.class
								   elementKind:UICollectionElementKindSectionHeader
						  configurationHandler:^(UICollectionViewListCell *view, NSString *kind, NSIndexPath *ip) {
							[weak configureSupplementary:view kind:kind section:ip.section];
						  }];
	UICollectionViewSupplementaryRegistration *footers = [UICollectionViewSupplementaryRegistration
			registrationWithSupplementaryClass:UICollectionViewListCell.class
								   elementKind:UICollectionElementKindSectionFooter
						  configurationHandler:^(UICollectionViewListCell *view, NSString *kind, NSIndexPath *ip) {
							[weak configureSupplementary:view kind:kind section:ip.section];
						  }];
	_dataSource.supplementaryViewProvider = ^UICollectionReusableView *(UICollectionView *cv, NSString *kind, NSIndexPath *ip) {
	  return [cv dequeueConfiguredReusableSupplementaryViewWithRegistration:[kind isEqualToString:UICollectionElementKindSectionHeader]
																					? headers
																					: footers
															   forIndexPath:ip];
	};
	[self applySections:NO];
	[self buildBar];
}

- (NSCollectionLayoutSection *)layoutSection:(NSInteger)index environment:(id<NSCollectionLayoutEnvironment>)env {
	UICollectionLayoutListConfiguration *list =
			[[UICollectionLayoutListConfiguration alloc] initWithAppearance:UICollectionLayoutListAppearanceInsetGrouped];
	BRSFormSection *section		 = (NSUInteger)index < _sections.count ? _sections[(NSUInteger)index] : nil;
	list.headerMode				 = section.header ? UICollectionLayoutListHeaderModeSupplementary : UICollectionLayoutListHeaderModeNone;
	list.footerMode				 = section.footer ? UICollectionLayoutListFooterModeSupplementary : UICollectionLayoutListFooterModeNone;
	list.backgroundColor		 = UIColor.clearColor;
	NSCollectionLayoutSection *s = [NSCollectionLayoutSection sectionWithListConfiguration:list layoutEnvironment:env];
	// a wide window (iPad) keeps the form to a readable width
	if (env.traitCollection.horizontalSizeClass == UIUserInterfaceSizeClassRegular)
		s.contentInsetsReference = UIContentInsetsReferenceReadableContent;
	return s;
}

- (void)configureSupplementary:(UICollectionViewListCell *)view kind:(NSString *)kind section:(NSInteger)index {
	BRSFormSection *section = (NSUInteger)index < _sections.count ? _sections[(NSUInteger)index] : nil;
	const BOOL header		= [kind isEqualToString:UICollectionElementKindSectionHeader];
	// the list's own look of a header or footer (inset grouped)
	UIListContentConfiguration *c =
			header ? [UIListContentConfiguration headerConfiguration] : [UIListContentConfiguration footerConfiguration];
	c.text					  = header ? section.header : section.footer;
	view.contentConfiguration = c;
}

- (void)configureCell:(UICollectionViewListCell *)cell row:(BRSFormRow *)row {
	if (!row)
		return;
	UIListContentConfiguration *c				   = row.style == BRSFormRowValue ? [UIListContentConfiguration valueCellConfiguration]
																				  : [UIListContentConfiguration cellConfiguration];
	NSMutableArray<UICellAccessory *> *accessories = [NSMutableArray array];
	cell.accessibilityIdentifier				   = nil;
	cell.accessibilityTraits					   = UIAccessibilityTraitNone;
	cell.accessibilityLabel						   = nil;
	cell.accessibilityValue						   = nil;
	cell.backgroundConfiguration =
			row.plain ? [UIBackgroundConfiguration clearConfiguration] : [UIBackgroundConfiguration listCellConfiguration];
	switch (row.style) {
	case BRSFormRowToggle: {
		c.text					   = row.title;
		c.textProperties.color	   = row.enabled ? UIColor.labelColor : UIColor.secondaryLabelColor;
		UISwitch *sw			   = [[UISwitch alloc] init];
		sw.on					   = row.on;
		sw.enabled				   = row.enabled;
		sw.accessibilityIdentifier = row.identifier;
		sw.accessibilityLabel	   = row.title;
		__weak BRSFormRow *weakRow = row;
		[sw addAction:[UIAction actionWithHandler:^(UIAction *a) {
		  BRSFormRow *r = weakRow;
		  r.on			= ((UISwitch *)a.sender).on;
		  if (r.changed)
			  r.changed(r);
		}]
				forControlEvents:UIControlEventValueChanged];
		UICellAccessoryCustomView *acc = [[UICellAccessoryCustomView alloc] initWithCustomView:sw
																					 placement:UICellAccessoryPlacementTrailing];
		[accessories addObject:acc];
		// the switch is the element: the label is read with it
		c.textProperties.adjustsFontForContentSizeCategory = YES;
		cell.isAccessibilityElement						   = NO;
		break;
	}
	case BRSFormRowPopUp: {
		// the title, and the choice beside it (below it when they do not fit)
		c				= [UIListContentConfiguration valueCellConfiguration];
		c.text			= row.title;
		c.secondaryText = (NSUInteger)row.selection < row.choices.count ? row.choices[(NSUInteger)row.selection] : nil;
		c.prefersSideBySideTextAndSecondaryText = YES;
		c.secondaryTextProperties.color			= row.enabled ? UIColor.secondaryLabelColor : UIColor.tertiaryLabelColor;
		NSMutableArray *actions					= [NSMutableArray array];
		__weak BRSFormRow *weakRow				= row;
		[row.choices enumerateObjectsUsingBlock:^(NSString *title, NSUInteger i, BOOL *stop) {
		  UIAction *a = [UIAction actionWithTitle:title
											image:nil
									   identifier:nil
										  handler:^(UIAction *action) {
											BRSFormRow *r = weakRow;
											if (!r || r.selection == (NSInteger)i)
												return;
											r.selection = (NSInteger)i;
											if (r.changed)
												r.changed(r);
										  }];
		  a.state	  = (NSInteger)i == row.selection ? UIMenuElementStateOn : UIMenuElementStateOff;
		  [actions addObject:a];
		}];
		UIMenu *menu = [UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsSingleSelection children:actions];
		// locked (the code says it): the choice as a plain value
		if (row.enabled)
			[accessories addObject:[[UICellAccessoryPopUpMenu alloc] initWithMenu:menu]];
		cell.accessibilityIdentifier = row.identifier;
		cell.accessibilityLabel		 = row.title;
		cell.accessibilityValue		 = c.secondaryText;
		break;
	}
	case BRSFormRowButton:
		c.text						= row.title;
		c.image						= row.image;
		c.imageProperties.tintColor = row.enabled ? nil : UIColor.tertiaryLabelColor;
		c.textProperties.color = !row.enabled ? UIColor.tertiaryLabelColor : row.destructive ? UIColor.systemRedColor : self.view.tintColor;
		cell.accessibilityIdentifier = row.identifier;
		cell.accessibilityTraits	 = UIAccessibilityTraitButton | (row.enabled ? 0 : UIAccessibilityTraitNotEnabled);
		break;
	case BRSFormRowLink:
		c.text				   = row.title;
		c.image				   = row.image;
		c.textProperties.color = row.enabled ? UIColor.labelColor : UIColor.secondaryLabelColor;
		[accessories addObject:[[UICellAccessoryDisclosureIndicator alloc] init]];
		cell.accessibilityIdentifier = row.identifier;
		cell.accessibilityTraits	 = UIAccessibilityTraitButton | (row.enabled ? 0 : UIAccessibilityTraitNotEnabled);
		break;
	case BRSFormRowLabel: {
		c.text						= row.text;
		c.secondaryText				= row.title;
		c.textProperties.color		= row.textTinted && row.tint ? row.tint : UIColor.labelColor;
		c.image						= row.busy ? nil : row.image;
		c.imageProperties.tintColor = row.tint;
		if (row.busy) {
			UIActivityIndicatorView *spin =
					[[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleMedium];
			[spin startAnimating];
			[accessories addObject:[[UICellAccessoryCustomView alloc] initWithCustomView:spin placement:UICellAccessoryPlacementLeading]];
		}
		cell.accessibilityIdentifier = row.identifier;
		cell.accessibilityLabel		 = row.accessibilityText;
		break;
	}
	case BRSFormRowValue:
		c.text									= row.title;
		c.secondaryText							= row.text;
		c.prefersSideBySideTextAndSecondaryText = YES;
		cell.accessibilityIdentifier			= row.identifier;
		break;
	case BRSFormRowField:
	case BRSFormRowArea:
	case BRSFormRowView:
		break;
	}
	cell.contentConfiguration = c;
	cell.accessories		  = accessories;
	if (row.style != BRSFormRowToggle)
		cell.isAccessibilityElement = YES;
}


/* ==== sections ==== */

- (void)setSections:(NSArray<BRSFormSection *> *)sections {
	_sections				  = [sections copy];
	NSMutableDictionary *rows = [NSMutableDictionary dictionary];
	for (BRSFormSection *s in _sections)
		for (BRSFormRow *r in s.rows)
			rows[r.identifier] = r;
	_rows = rows;
	[self applySections:self.viewIfLoaded.window != nil];
}

- (void)applySections:(BOOL)animated {
	if (!_dataSource)
		return;
	NSDiffableDataSourceSnapshot<NSString *, NSString *> *old  = _dataSource.snapshot;
	NSDiffableDataSourceSnapshot<NSString *, NSString *> *snap = [[NSDiffableDataSourceSnapshot alloc] init];
	NSMutableArray *kept									   = [NSMutableArray array];
	for (BRSFormSection *s in _sections) {
		[snap appendSectionsWithIdentifiers:@[ s.identifier ]];
		for (BRSFormRow *r in s.rows) {
			[snap appendItemsWithIdentifiers:@[ r.identifier ]];
			if ([old indexOfItemIdentifier:r.identifier] != NSNotFound)
				[kept addObject:r.identifier];
		}
	}
	// the rows that stay show what they hold now (a field keeps its focus)
	[snap reconfigureItemsWithIdentifiers:kept];
	[_dataSource applySnapshot:snap animatingDifferences:animated];
	// the headers and footers that stay: their texts
	for (NSString *kind in @[ UICollectionElementKindSectionHeader, UICollectionElementKindSectionFooter ])
		for (NSIndexPath *ip in [_collectionView indexPathsForVisibleSupplementaryElementsOfKind:kind]) {
			UICollectionViewListCell *v = (UICollectionViewListCell *)[_collectionView supplementaryViewForElementKind:kind atIndexPath:ip];
			if ([v isKindOfClass:UICollectionViewListCell.class])
				[self configureSupplementary:v kind:kind section:ip.section];
		}
}

- (BRSFormRow *)rowWithID:(NSString *)identifier {
	if (_bottomToggle && [_bottomToggle.identifier isEqualToString:identifier])
		return _bottomToggle;
	return _rows[identifier];
}

- (BRSFormSection *)sectionWithID:(NSString *)identifier {
	for (BRSFormSection *s in _sections)
		if ([s.identifier isEqualToString:identifier])
			return s;
	return nil;
}

- (void)reconfigureRows:(NSArray<NSString *> *)identifiers {
	if (!_dataSource)
		return;
	NSDiffableDataSourceSnapshot *snap = _dataSource.snapshot;
	NSMutableArray *present			   = [NSMutableArray array];
	for (NSString *i in identifiers)
		if ([snap indexOfItemIdentifier:i] != NSNotFound)
			[present addObject:i];
	if (!present.count)
		return;
	[snap reconfigureItemsWithIdentifiers:present];
	[_dataSource applySnapshot:snap animatingDifferences:NO];
}

- (void)reconfigureFooterOfSection:(NSString *)identifier {
	NSInteger index = [_dataSource.snapshot indexOfSectionIdentifier:identifier];
	if (index == NSNotFound)
		return;
	NSIndexPath *ip = [NSIndexPath indexPathForItem:0 inSection:index];
	UICollectionViewListCell *v =
			(UICollectionViewListCell *)[_collectionView supplementaryViewForElementKind:UICollectionElementKindSectionFooter
																			 atIndexPath:ip];
	if ([v isKindOfClass:UICollectionViewListCell.class])
		[self configureSupplementary:v kind:UICollectionElementKindSectionFooter section:index];
}

- (UIView *)inputOfRow:(NSString *)identifier {
	NSIndexPath *ip			   = [_dataSource indexPathForItemIdentifier:identifier];
	UICollectionViewCell *cell = ip ? [_collectionView cellForItemAtIndexPath:ip] : nil;
	return [cell.contentView isKindOfClass:BRSFieldContentView.class] ? ((BRSFieldContentView *)cell.contentView).input : nil;
}

- (void)focusRow:(NSString *)identifier {
	NSIndexPath *ip = [_dataSource indexPathForItemIdentifier:identifier];
	if (!ip)
		return;
	UIView *input = [self inputOfRow:identifier];
	if (input) {
		[input becomeFirstResponder];
		return;
	}
	// off screen: there first, then the keyboard
	[_collectionView scrollToItemAtIndexPath:ip atScrollPosition:UICollectionViewScrollPositionCenteredVertically animated:NO];
	[_collectionView layoutIfNeeded];
	[[self inputOfRow:identifier] becomeFirstResponder];
}


/* ==== taps ==== */

- (BOOL)collectionView:(UICollectionView *)cv shouldHighlightItemAtIndexPath:(NSIndexPath *)ip {
	BRSFormRow *row = [self rowWithID:[_dataSource itemIdentifierForIndexPath:ip]];
	return row.enabled && (row.style == BRSFormRowButton || row.style == BRSFormRowLink);
}

- (BOOL)collectionView:(UICollectionView *)cv shouldSelectItemAtIndexPath:(NSIndexPath *)ip {
	return [self collectionView:cv shouldHighlightItemAtIndexPath:ip];
}

- (void)collectionView:(UICollectionView *)cv didSelectItemAtIndexPath:(NSIndexPath *)ip {
	[cv deselectItemAtIndexPath:ip animated:YES];
	BRSFormRow *row = [self rowWithID:[_dataSource itemIdentifierForIndexPath:ip]];
	if (row.action)
		row.action(row);
}


/* ==== the bar of buttons at the bottom ==== */

+ (UIButton *)bottomButtonWithTitle:(NSString *)title prominent:(BOOL)prominent target:(id)target action:(SEL)action {
	UIButtonConfiguration *c =
			prominent ? [UIButtonConfiguration prominentGlassButtonConfiguration] : [UIButtonConfiguration glassButtonConfiguration];
	c.title				 = title;
	c.buttonSize		 = UIButtonConfigurationSizeLarge;
	c.titleLineBreakMode = NSLineBreakByWordWrapping;
	UIButton *b			 = [UIButton buttonWithConfiguration:c primaryAction:nil];
	[b addTarget:target action:action forControlEvents:UIControlEventPrimaryActionTriggered];
	[b.heightAnchor constraintGreaterThanOrEqualToConstant:50].active = YES;
	return b;
}

- (void)buildBar {
	_bar												= [[UIView alloc] init];
	_bar.translatesAutoresizingMaskIntoConstraints		= NO;
	_barStack											= [[UIStackView alloc] init];
	_barStack.axis										= UILayoutConstraintAxisVertical;
	_barStack.spacing									= 10;
	_barStack.translatesAutoresizingMaskIntoConstraints = NO;
	[_bar addSubview:_barStack];
	[self.view addSubview:_bar];
	// the list fades under the bar as under a toolbar
	UIScrollEdgeElementContainerInteraction *edge = [[UIScrollEdgeElementContainerInteraction alloc] init];
	edge.scrollView								  = _collectionView;
	edge.edge									  = UIRectEdgeBottom;
	[_bar addInteraction:edge];
	UIView *root			   = self.view;
	NSLayoutConstraint *atSafe = [_bar.bottomAnchor constraintEqualToAnchor:root.safeAreaLayoutGuide.bottomAnchor];
	atSafe.priority			   = UILayoutPriorityDefaultHigh;
	NSLayoutConstraint *wide   = [_barStack.widthAnchor constraintEqualToConstant:460];
	wide.priority			   = UILayoutPriorityDefaultHigh;
	[NSLayoutConstraint activateConstraints:@[
		[_bar.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
		[_bar.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
		atSafe,
		[_bar.bottomAnchor constraintLessThanOrEqualToAnchor:root.safeAreaLayoutGuide.bottomAnchor],
		[_bar.bottomAnchor constraintLessThanOrEqualToAnchor:root.keyboardLayoutGuide.topAnchor],
		[_barStack.topAnchor constraintEqualToAnchor:_bar.topAnchor constant:12],
		[_barStack.bottomAnchor constraintEqualToAnchor:_bar.bottomAnchor constant:-12],
		[_barStack.centerXAnchor constraintEqualToAnchor:_bar.centerXAnchor],
		[_barStack.leadingAnchor constraintGreaterThanOrEqualToAnchor:root.layoutMarginsGuide.leadingAnchor],
		[_barStack.trailingAnchor constraintLessThanOrEqualToAnchor:root.layoutMarginsGuide.trailingAnchor],
		wide,
	]];
	[self updateBar];
}

- (void)setBottomButtons:(NSArray<UIButton *> *)buttons {
	_bottomButtons = [buttons copy];
	[self updateBar];
}

- (void)setBottomToggle:(BRSFormRow *)row {
	_bottomToggle = row;
	[self updateBar];
}

// the bar's toggle: its title (a tap on it flips the switch too) and the switch, which is the
// element VoiceOver and the UI tests see
- (UIView *)toggleViewFor:(BRSFormRow *)row {
	UILabel *label							= [[UILabel alloc] init];
	label.text								= row.title;
	label.font								= [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
	label.adjustsFontForContentSizeCategory = YES;
	label.numberOfLines						= 0;
	label.isAccessibilityElement			= NO;
	label.userInteractionEnabled			= YES;
	[label setContentHuggingPriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];
	UISwitch *sw			   = [[UISwitch alloc] init];
	sw.on					   = row.on;
	sw.enabled				   = row.enabled;
	sw.accessibilityIdentifier = row.identifier;
	sw.accessibilityLabel	   = row.title;
	[sw setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
	__weak BRSFormRow *weakRow = row;
	[sw addAction:[UIAction actionWithHandler:^(UIAction *a) {
	  BRSFormRow *r = weakRow;
	  r.on			= ((UISwitch *)a.sender).on;
	  if (r.changed)
		  r.changed(r);
	}]
			forControlEvents:UIControlEventValueChanged];
	[label addGestureRecognizer:[[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(toggleLabelTapped:)]];
	_barSwitch							  = sw;
	UIStackView *line					  = [[UIStackView alloc] initWithArrangedSubviews:@[ label, sw ]];
	line.axis							  = UILayoutConstraintAxisHorizontal;
	line.alignment						  = UIStackViewAlignmentCenter;
	line.spacing						  = 12;
	line.layoutMargins					  = UIEdgeInsetsMake(0, 4, 4, 4);
	line.layoutMarginsRelativeArrangement = YES;
	return line;
}

- (void)toggleLabelTapped:(UITapGestureRecognizer *)tap {
	UISwitch *sw = _barSwitch;
	if (!sw.enabled)
		return;
	[sw setOn:!sw.on animated:YES];
	[sw sendActionsForControlEvents:UIControlEventValueChanged];
}

- (void)updateBar {
	if (!_barStack)
		return;
	for (UIView *v in _barStack.arrangedSubviews)
		[v removeFromSuperview];
	_barSwitch = nil;
	if (_bottomToggle)
		[_barStack addArrangedSubview:[self toggleViewFor:_bottomToggle]];
	for (UIButton *b in _bottomButtons)
		[_barStack addArrangedSubview:b];
	_bar.hidden = _bottomButtons.count == 0 && !_bottomToggle;
	[self.view setNeedsLayout];
}

- (void)viewDidLayoutSubviews {
	[super viewDidLayoutSubviews];
	// the list ends above the bar: its last rows can be scrolled out from under it
	CGFloat inset = 0;
	if (!_bar.hidden)
		inset = MAX(0, CGRectGetMaxY(_collectionView.frame) - CGRectGetMinY(_bar.frame) - _collectionView.safeAreaInsets.bottom);
	if (_collectionView.contentInset.bottom != inset) {
		UIEdgeInsets i								  = _collectionView.contentInset;
		i.bottom									  = inset;
		_collectionView.contentInset				  = i;
		UIEdgeInsets s								  = _collectionView.verticalScrollIndicatorInsets;
		s.bottom									  = inset;
		_collectionView.verticalScrollIndicatorInsets = s;
	}
}

@end


/* ==== an introduction ==== */

UIView *BRSFormIntroView(NSString *symbol, NSString *title, NSString *text) {
	NSMutableArray *views = [NSMutableArray array];
	if (symbol) {
		UIImageView *icon				  = [[UIImageView alloc] initWithImage:[UIImage systemImageNamed:symbol]];
		icon.preferredSymbolConfiguration = [UIImageSymbolConfiguration configurationWithTextStyle:UIFontTextStyleLargeTitle
																							 scale:UIImageSymbolScaleLarge];
		icon.tintColor					  = UIColor.tintColor;
		icon.contentMode				  = UIViewContentModeCenter;
		[views addObject:icon];
	}
	UILabel *t = [[UILabel alloc] init];
	t.text	   = title;
	t.font	   = [[UIFontMetrics metricsForTextStyle:UIFontTextStyleTitle1] scaledFontForFont:[UIFont systemFontOfSize:28
																												weight:UIFontWeightBold]];
	t.adjustsFontForContentSizeCategory = YES;
	t.numberOfLines						= 0;
	t.textAlignment						= NSTextAlignmentCenter;
	t.accessibilityTraits				= UIAccessibilityTraitHeader;
	[views addObject:t];
	if (text) {
		UILabel *l							= [[UILabel alloc] init];
		l.text								= text;
		l.font								= [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
		l.adjustsFontForContentSizeCategory = YES;
		l.numberOfLines						= 0;
		l.textAlignment						= NSTextAlignmentCenter;
		[views addObject:l];
	}
	UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:views];
	stack.axis		   = UILayoutConstraintAxisVertical;
	stack.spacing	   = 10;
	stack.alignment	   = UIStackViewAlignmentFill;
	return stack;
}
