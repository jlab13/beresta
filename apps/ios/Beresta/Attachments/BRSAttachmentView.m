#import "Attachments/BRSAttachmentView.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

static const CGFloat kImageRadius = 6;
static const CGFloat kChipRadius  = 8;
static const CGFloat kIconSize	  = 32;

@implementation BRSAttachmentView {
	UIImageView *_pictureView; // the image, the page
	UIImageView *_iconView;	   // the chip's symbol, the placeholder's
	UILabel *_nameLabel, *_detailLabel;
	UIVisualEffectView *_caption; // a page's name and detail over its bottom
	UILabel *_captionName, *_captionDetail;
	UIView *_badge; // a cloud on a picture whose file is not here yet
	UIView *_selection;
	UIActivityIndicatorView *_spinner;
}

static UILabel *label(UIFont *font, UIColor *color) {
	UILabel *l							= [[UILabel alloc] init];
	l.font								= font;
	l.textColor							= color;
	l.adjustsFontForContentSizeCategory = YES;
	l.lineBreakMode						= NSLineBreakByTruncatingMiddle;
	return l;
}

static UIFont *nameFont(void) {
	UIFont *f = [UIFont systemFontOfSize:15 weight:UIFontWeightMedium];
	return [[UIFontMetrics metricsForTextStyle:UIFontTextStyleSubheadline] scaledFontForFont:f];
}

- (instancetype)initWithFrame:(CGRect)frame {
	if (!(self = [super initWithFrame:frame]))
		return nil;
	_name						 = @"";
	_detail						 = @"";
	self.clipsToBounds			 = YES;
	self.layer.cornerCurve		 = kCACornerCurveContinuous;
	self.isAccessibilityElement	 = YES;
	self.accessibilityIdentifier = @"attachment";

	_pictureView			   = [[UIImageView alloc] init];
	_pictureView.contentMode   = UIViewContentModeScaleAspectFill;
	_pictureView.clipsToBounds = YES;
	_iconView				   = [[UIImageView alloc] init];
	_iconView.contentMode	   = UIViewContentModeCenter;
	_nameLabel				   = label(nameFont(), UIColor.labelColor);
	_detailLabel			   = label([UIFont preferredFontForTextStyle:UIFontTextStyleFootnote], UIColor.secondaryLabelColor);
	_caption	   = [[UIVisualEffectView alloc] initWithEffect:[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemThinMaterial]];
	_captionName   = label(nameFont(), UIColor.labelColor);
	_captionDetail = label([UIFont preferredFontForTextStyle:UIFontTextStyleCaption1], UIColor.secondaryLabelColor);
	[_caption.contentView addSubview:_captionName];
	[_caption.contentView addSubview:_captionDetail];
	_badge				   = [[UIView alloc] init];
	_badge.backgroundColor = [UIColor.systemBackgroundColor colorWithAlphaComponent:0.8];
	UIImageView *cloud	   = [[UIImageView alloc] initWithImage:[self symbol:@"icloud.and.arrow.down"
																		 size:12
																		color:UIColor.secondaryLabelColor]];
	cloud.contentMode	   = UIViewContentModeCenter;
	cloud.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
	[_badge addSubview:cloud];
	_selection						  = [[UIView alloc] init];
	_selection.userInteractionEnabled = NO;
	_selection.layer.borderWidth	  = 3;
	_selection.layer.cornerCurve	  = kCACornerCurveContinuous;
	// one element for VoiceOver: its parts say nothing of their own
	for (UIView *v in @[ _pictureView, _iconView, _nameLabel, _detailLabel, _caption, _badge, _selection ]) {
		v.accessibilityElementsHidden = YES;
		[self addSubview:v];
	}

	__weak BRSAttachmentView *weak = self;
	[self registerForTraitChanges:@[ UITraitUserInterfaceStyle.class, UITraitAccessibilityContrast.class ]
					  withHandler:^(id<UITraitEnvironment> env, UITraitCollection *previous) {
						[weak updateColors];
					  }];
	[self update];
	return self;
}


/* ==== state ==== */

- (void)setKind:(BRSAttachmentViewKind)kind {
	_kind = kind;
	[self update];
}

- (void)setState:(BRSAttachmentViewState)state {
	_state = state;
	[self update];
}

- (void)setName:(NSString *)name {
	_name = [name copy];
	[self update];
}

- (void)setDetail:(NSString *)detail {
	_detail = [detail copy];
	[self update];
}

- (void)setPicture:(UIImage *)picture {
	_picture = picture;
	[self update];
}

- (void)setSymbol:(NSString *)symbol {
	_symbol = [symbol copy];
	[self update];
}

- (void)setSelected:(BOOL)selected {
	if (_selected == selected)
		return;
	_selected				 = selected;
	_selection.hidden		 = !selected;
	self.accessibilityTraits = [self traits];
}

- (void)setBusy:(BOOL)busy {
	_busy = busy;
	if (busy && !_spinner) {
		_spinner				  = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleMedium];
		_spinner.hidesWhenStopped = YES;
		[self addSubview:_spinner];
	}
	if (busy)
		[_spinner startAnimating];
	else
		[_spinner stopAnimating];
	[self update];
	// the spinner is on screen before the main thread blocks in the decryption
	[self layoutIfNeeded];
}

- (CGFloat)radius {
	return _kind == BRSAttachmentViewChip ? kChipRadius : kImageRadius;
}

- (UIBezierPath *)shape {
	return [UIBezierPath bezierPathWithRoundedRect:self.bounds cornerRadius:self.radius];
}

- (UIImage *)symbol:(NSString *)name size:(CGFloat)size color:(UIColor *)color {
	UIImageSymbolConfiguration *c = [[UIImageSymbolConfiguration configurationWithPointSize:size weight:UIImageSymbolWeightRegular]
			configurationByApplyingConfiguration:[UIImageSymbolConfiguration configurationWithHierarchicalColor:color]];
	return [UIImage systemImageNamed:name withConfiguration:c];
}

- (BOOL)placeholder {
	return _kind == BRSAttachmentViewImage && !_picture;
}

// what shows, by kind and state; the places are -layoutSubviews'
- (void)update {
	const BOOL ready			  = _state == BRSAttachmentViewReady;
	const BOOL chip				  = _kind == BRSAttachmentViewChip;
	const BOOL page				  = _kind == BRSAttachmentViewPage;
	self.layer.cornerRadius		  = self.radius;
	_selection.layer.cornerRadius = self.radius;
	_selection.hidden			  = !_selected;

	_pictureView.hidden		 = chip || !_picture;
	_pictureView.image		 = chip ? nil : _picture;
	_pictureView.contentMode = page ? UIViewContentModeScaleAspectFit : UIViewContentModeScaleAspectFill;
	// a page is white whatever the appearance, as on paper
	self.backgroundColor = page ? UIColor.whiteColor : (chip || self.placeholder ? UIColor.quaternarySystemFillColor : UIColor.clearColor);

	_caption.hidden		= !page;
	_captionName.text	= _name;
	_captionDetail.text = _detail;
	_badge.hidden		= !(_kind == BRSAttachmentViewImage && _picture && !ready);

	if (chip) {
		_iconView.image			   = ready ? [self symbol:_symbol ?: @"doc" size:24 color:self.tintColor]
										   : [self symbol:@"icloud.and.arrow.down" size:20 color:UIColor.tertiaryLabelColor];
		_iconView.hidden		   = NO;
		_nameLabel.font			   = nameFont();
		_nameLabel.textColor	   = UIColor.labelColor;
		_nameLabel.textAlignment   = NSTextAlignmentNatural;
		_detailLabel.font		   = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
		_detailLabel.textColor	   = UIColor.secondaryLabelColor;
		_detailLabel.textAlignment = NSTextAlignmentNatural;
		_nameLabel.hidden = _detailLabel.hidden = NO;
	} else if (self.placeholder) {
		_iconView.image			   = [self symbol:ready ? @"photo" : @"icloud.and.arrow.down" size:28 color:UIColor.tertiaryLabelColor];
		_iconView.hidden		   = _busy;
		_nameLabel.font			   = [UIFont preferredFontForTextStyle:UIFontTextStyleCaption1];
		_nameLabel.textColor	   = UIColor.secondaryLabelColor;
		_nameLabel.textAlignment   = NSTextAlignmentCenter;
		_detailLabel.font		   = [UIFont preferredFontForTextStyle:UIFontTextStyleCaption1];
		_detailLabel.textColor	   = UIColor.tertiaryLabelColor;
		_detailLabel.textAlignment = NSTextAlignmentCenter;
	} else {
		_iconView.hidden  = YES;
		_nameLabel.hidden = _detailLabel.hidden = YES;
	}
	_nameLabel.text	  = _name;
	_detailLabel.text = _detail;

	// VoiceOver says the name without its extension and the kind of file in words ("звіт",
	// "документ PDF, 14 КБ")
	NSString *ext					  = _name.pathExtension;
	NSString *kind					  = ext.length ? [UTType typeWithFilenameExtension:ext].localizedDescription : nil;
	NSString *bare					  = kind.length ? _name.stringByDeletingPathExtension : _name;
	self.accessibilityLabel			  = bare.length ? bare : _name.length ? _name : nil;
	NSMutableArray<NSString *> *value = [NSMutableArray array];
	if (kind.length && bare.length)
		[value addObject:kind];
	if (_detail.length)
		[value addObject:_detail];
	self.accessibilityValue	 = value.count ? [value componentsJoinedByString:@", "] : nil;
	self.accessibilityTraits = [self traits];
	[self updateColors];
	[self setNeedsLayout];
}

- (UIAccessibilityTraits)traits {
	// a picture to look at that opens when activated; a file opens
	UIAccessibilityTraits t = UIAccessibilityTraitButton;
	if (_kind == BRSAttachmentViewImage)
		t |= UIAccessibilityTraitImage;
	if (_selected)
		t |= UIAccessibilityTraitSelected;
	return t;
}

// the layer's colours are not dynamic: made again for the appearance
- (void)updateColors {
	UITraitCollection *tc = self.traitCollection;
	const BOOL edge		  = _kind != BRSAttachmentViewImage || _picture;
	// a hairline, so a white picture on a white page still has an edge
	self.layer.borderWidth		 = edge ? 0.5 : 0;
	self.layer.borderColor		 = [UIColor.separatorColor resolvedColorWithTraitCollection:tc].CGColor;
	UIColor *tint				 = self.tintColor;
	_selection.backgroundColor	 = [tint colorWithAlphaComponent:0.25];
	_selection.layer.borderColor = [tint resolvedColorWithTraitCollection:tc].CGColor;
}

- (void)tintColorDidChange {
	[super tintColorDidChange];
	[self update];
}


/* ==== layout ==== */

- (void)layoutSubviews {
	[super layoutSubviews];
	const CGRect b	= self.bounds;
	const CGFloat w = b.size.width, h = b.size.height;
	_selection.frame   = b;
	_pictureView.frame = b;
	_spinner.center	   = _kind == BRSAttachmentViewChip ? CGPointMake(w - 22, h / 2) : CGPointMake(w / 2, h / 2);
	if (_kind == BRSAttachmentViewChip) {
		CGFloat x = 8;
		if (w >= kIconSize + 16) {
			_iconView.frame = CGRectMake(x, round((h - kIconSize) / 2), kIconSize, kIconSize);
			x += kIconSize + 8;
		} else
			_iconView.frame = CGRectZero;
		const CGFloat right = _busy ? 40 : 10;
		const CGFloat lw	= MAX(0, w - x - right);
		const CGFloat nh = ceil(_nameLabel.font.lineHeight), dh = ceil(_detailLabel.font.lineHeight);
		const CGFloat top  = round((h - nh - dh) / 2);
		_nameLabel.frame   = CGRectMake(x, top, lw, nh);
		_detailLabel.frame = CGRectMake(x, top + nh, lw, dh);
	} else if (self.placeholder) {
		const BOOL caption = h >= 80 && w >= 80;
		const CGFloat nh = ceil(_nameLabel.font.lineHeight), dh = ceil(_detailLabel.font.lineHeight);
		const CGFloat icon = MIN(36, h / 3);
		const CGFloat y	   = round((h - icon - (caption ? nh + dh + 6 : 0)) / 2);
		_iconView.frame	   = CGRectMake(0, y, w, icon);
		_nameLabel.hidden = _detailLabel.hidden = !caption;
		_nameLabel.frame						= CGRectMake(12, y + icon + 6, MAX(0, w - 24), nh);
		_detailLabel.frame						= CGRectMake(12, y + icon + 6 + nh, MAX(0, w - 24), dh);
	}
	if (_kind == BRSAttachmentViewPage) {
		const CGFloat nh = ceil(_captionName.font.lineHeight), dh = ceil(_captionDetail.font.lineHeight);
		const CGFloat ch	 = MIN(h, nh + dh + 14);
		_caption.frame		 = CGRectMake(0, h - ch, w, ch);
		_captionName.frame	 = CGRectMake(10, 7, MAX(0, w - 20), nh);
		_captionDetail.frame = CGRectMake(10, 7 + nh, MAX(0, w - 20), dh);
	}
	const BOOL badge		  = !_badge.hidden && w >= 40 && h >= 40;
	_badge.frame			  = badge ? CGRectMake(w - 30, h - 30, 24, 24) : CGRectZero;
	_badge.layer.cornerRadius = 12;
}


/* ==== accessibility ==== */

- (BOOL)accessibilityActivate {
	[self.owner activateAttachmentView:self];
	return YES;
}

@end
