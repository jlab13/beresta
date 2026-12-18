#import "App/BRSSeed.h"

#import <UIKit/UIKit.h>

#import "Attachments/BRSAttachmentFile.h"

@implementation BRSSeed

+ (void)seedIfRequested:(BRSLibrary *)library {
	if (![NSUserDefaults.standardUserDefaults boolForKey:@"BRSSeed"])
		return;
	BRSNoteQuery *all = [[BRSNoteQuery alloc] init];
	if ([library noteCountForQuery:all] == 0)
		[self seed:library];
}

+ (void)seed:(BRSLibrary *)library {
	NSString *work	= [library createFolderNamed:@"Робота" error:NULL];
	NSString *home	= [library createFolderNamed:@"Дім" error:NULL];
	NSString *trips = [library createFolderNamed:@"Подорожі" error:NULL];

	[library createNoteInFolder:home text:@"# Покупки\n- [ ] молоко\n- [x] хліб\n- [ ] яблука #дім" error:NULL];
	[library createNoteInFolder:work
						   text:@"# План на тиждень\n"
								 "## Понеділок\n"
								 "1. Зустріч о **10:00**\n"
								 "2. Перевірити *звіт* і ~~старі~~ нові задачі\n"
								 "3. `make test` перед злиттям\n"
								 "\n"
								 "> Цитата: роби добре, а погано й саме вийде.\n"
								 "\n"
								 "| Задача | Хто | Стан |\n"
								 "| ------ | --- | ---- |\n"
								 "| Звіт   | Оля | ✅   |\n"
								 "| Демо   | Ігор | ⏳  |\n"
								 "\n"
								 "#робота #план"
						  error:NULL];
	[library createNoteInFolder:nil
						   text:@"# Ідеї\n"
								 "Посилання: [Beresta](https://example.org) і https://gnome.org\n"
								 "\n"
								 "```\nкод у блоці\nдругий рядок\n```\n"
								 "\n"
								 "---\n"
								 "Кінець."
						  error:NULL];
	NSString *pinned =
			[library createNoteInFolder:nil
								   text:@"Без назви, лише текст про щось дуже довге, щоб уривок у списку обрізався десь посередині рядка"
								  error:NULL];
	if (pinned)
		[library pinNote:pinned pinned:YES error:NULL];
	NSString *old = [library createNoteInFolder:work text:@"# Стара нотатка\nУ кошику" error:NULL];
	if (old)
		[library trashNote:old error:NULL];
	[self seedPicture:library folder:trips];
}

// a note with a picture (mountains under a sky, drawn here), attached as the editor attaches one
+ (void)seedPicture:(BRSLibrary *)library folder:(NSString *)folder {
	NSString *note	 = [library createNoteInFolder:folder text:@"# Карпати\nГори взимку.\n" error:NULL];
	brs_editor_t *ed = NULL;
	if (!note || brs_editor_open(library.handle, note.UTF8String, BRS_UNIT_UTF16, &ed) < 0)
		return;
	UIGraphicsImageRendererFormat *format = [UIGraphicsImageRendererFormat preferredFormat];
	format.scale						  = 1;
	format.opaque						  = YES;
	UIGraphicsImageRenderer *r			  = [[UIGraphicsImageRenderer alloc] initWithSize:CGSizeMake(800, 500) format:format];
	UIImage *picture					  = [r imageWithActions:^(UIGraphicsImageRendererContext *c) {
	  CGContextRef ctx = c.CGContext;
	  NSArray *sky	   = @[
		  (id)[UIColor colorWithRed:0.36 green:0.6 blue:0.9 alpha:1].CGColor,
		  (id)[UIColor colorWithRed:0.86 green:0.93 blue:0.99 alpha:1].CGColor
	  ];
	  CGGradientRef g = CGGradientCreateWithColors(NULL, (__bridge CFArrayRef)sky, NULL);
	  CGContextDrawLinearGradient(ctx, g, CGPointZero, CGPointMake(0, 500), 0);
	  CGGradientRelease(g);
	  // two ridges, the far one paler, snow on the peaks
	  NSArray *ridges = @[
		  @[ @0, @360, @140, @210, @260, @300, @420, @170, @560, @290, @700, @200, @800, @280 ],
		  @[ @0, @430, @180, @300, @330, @400, @500, @260, @650, @380, @800, @330 ],
	  ];
	  NSArray *colors =
			  @[ [UIColor colorWithRed:0.47 green:0.55 blue:0.68 alpha:1], [UIColor colorWithRed:0.2 green:0.33 blue:0.3 alpha:1] ];
	  for (NSUInteger k = 0; k < ridges.count; k++) {
		  NSArray *p		 = ridges[k];
		  UIBezierPath *path = [UIBezierPath bezierPath];
		  [path moveToPoint:CGPointMake(0, 500)];
		  for (NSUInteger i = 0; i + 1 < p.count; i += 2)
			  [path addLineToPoint:CGPointMake([p[i] doubleValue], [p[i + 1] doubleValue])];
		  [path addLineToPoint:CGPointMake(800, 500)];
		  [path closePath];
		  [colors[k] setFill];
		  [path fill];
	  }
	  [UIColor.whiteColor setFill];
	  for (NSArray *peak in @[ @[ @420, @170 ], @[ @140, @210 ], @[ @500, @260 ] ]) {
		  CGFloat x = [peak[0] doubleValue], y = [peak[1] doubleValue];
		  UIBezierPath *cap = [UIBezierPath bezierPath];
		  [cap moveToPoint:CGPointMake(x, y)];
		  [cap addLineToPoint:CGPointMake(x + 34, y + 32)];
		  [cap addLineToPoint:CGPointMake(x - 30, y + 32)];
		  [cap closePath];
		  [cap fill];
	  }
	}];
	NSString *path						  = [NSTemporaryDirectory() stringByAppendingPathComponent:@"Карпати.jpg"];
	BRSImageInfo *info = [UIImageJPEGRepresentation(picture, 0.85) writeToFile:path atomically:YES] ? BRSImageInfoFromImageIO(path) : nil;
	if (info)
		brs_editor_attach(ed, brs_editor_length(ed), path.fileSystemRepresentation, "Карпати.jpg", "image/jpeg", info.thumbnail.bytes,
				info.thumbnail.length, (uint32_t)info.width, (uint32_t)info.height);
	brs_editor_close(ed);
	[NSFileManager.defaultManager removeItemAtPath:path error:NULL];
}

@end
