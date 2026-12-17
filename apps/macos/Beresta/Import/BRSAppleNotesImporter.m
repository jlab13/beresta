#import "Import/BRSAppleNotesImporter.h"

#import "Attachments/BRSAttachmentImport.h"
#import "Editor/BRSPasteMarkdown.h"


/* ==== a note ==== */

static NSString *stringOf(id v) { return [v isKindOfClass:NSString.class] ? v : @""; }

static int64_t msOf(id v) { return [v isKindOfClass:NSNumber.class] ? (int64_t)[v doubleValue] : 0; }

@implementation BRSAppleNote

+ (instancetype)noteWithJSON:(NSDictionary *)json {
	NSDictionary *n = json[@"note"];
	if (![n isKindOfClass:NSDictionary.class] || !stringOf(n[@"id"]).length)
		return nil;
	BRSAppleNote *note	   = [[BRSAppleNote alloc] init];
	note.appleID		   = n[@"id"];
	note.account		   = stringOf(n[@"account"]);
	note.name			   = stringOf(n[@"name"]);
	note.html			   = stringOf(n[@"html"]);
	note.created		   = msOf(n[@"created"]);
	note.modified		   = msOf(n[@"modified"]);
	note.locked			   = [n[@"locked"] isKindOfClass:NSNumber.class] && [n[@"locked"] boolValue];
	NSMutableArray *folder = [NSMutableArray array];
	if ([n[@"folder"] isKindOfClass:NSArray.class])
		for (id name in n[@"folder"])
			if (stringOf(name).length)
				[folder addObject:name];
	note.folder					= folder;
	NSMutableArray *attachments = [NSMutableArray array];
	if ([n[@"attachments"] isKindOfClass:NSArray.class])
		for (id a in n[@"attachments"])
			if ([a isKindOfClass:NSDictionary.class])
				[attachments addObject:@{@"name" : stringOf(a[@"name"]), @"url" : stringOf(a[@"url"]).length ? a[@"url"] : NSNull.null}];
	note.attachments = attachments;
	return note;
}

@end

@implementation BRSNotesImage
@end


/* ==== the body ==== */

NSString *BRSNotesImagePlaceholder(NSUInteger i) { return [NSString stringWithFormat:@"BRSNOTESIMAGE%luEND", (unsigned long)i]; }

NSString *BRSMarkdownFromNotesHTML(NSString *html, NSMutableArray<BRSNotesImage *> *images) {
	// the pictures Notes puts in the body as data: URLs become placeholders (the HTML importer
	// would drop them), each a paragraph of its own
	static NSRegularExpression *img;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  img = [NSRegularExpression
			  regularExpressionWithPattern:@"<img\\b[^>]*?\\bsrc\\s*=\\s*[\"']data:([a-z0-9.+/-]+);base64,([^\"']*)[\"'][^>]*>"
								   options:NSRegularExpressionCaseInsensitive
									 error:NULL];
	});
	NSMutableString *body = [NSMutableString string];
	__block NSUInteger at = 0, n = 0;
	[img enumerateMatchesInString:html
						  options:0
							range:NSMakeRange(0, html.length)
					   usingBlock:^(NSTextCheckingResult *m, NSMatchingFlags flags, BOOL *stop) {
						 [body appendString:[html substringWithRange:NSMakeRange(at, m.range.location - at)]];
						 at			  = NSMaxRange(m.range);
						 NSData *data = [[NSData alloc] initWithBase64EncodedString:[html substringWithRange:[m rangeAtIndex:2]]
																			options:NSDataBase64DecodingIgnoreUnknownCharacters];
						 if (!data.length)
							 return;
						 BRSNotesImage *image = [[BRSNotesImage alloc] init];
						 image.data			  = data;
						 image.mime			  = [html substringWithRange:[m rangeAtIndex:1]].lowercaseString;
						 [images addObject:image];
						 [body appendFormat:@"<div>%@</div>", BRSNotesImagePlaceholder(n++)];
					   }];
	[body appendString:[html substringFromIndex:at]];

	NSAttributedString *text = BRSAttributedStringFromHTML([body dataUsingEncoding:NSUTF8StringEncoding]);
	if (!text)
		return @"";
	NSString *md = BRSMarkdownFromAttributedString(text);
	if (!md)
		md = [text.string stringByReplacingOccurrencesOfString:@"\u2028" withString:@"\n"];
	md = [md stringByReplacingOccurrencesOfString:@"\u00A0" withString:@" "];
	return [md stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
}


/* ==== the importer ==== */

static NSString *extensionFor(NSString *mime) {
	NSDictionary *known = @{
		@"image/png" : @"png",
		@"image/jpeg" : @"jpg",
		@"image/jpg" : @"jpg",
		@"image/gif" : @"gif",
		@"image/heic" : @"heic",
		@"image/tiff" : @"tiff",
		@"image/webp" : @"webp",
		@"image/bmp" : @"bmp",
	};
	return known[mime] ?: @"bin";
}

@implementation BRSAppleNotesImporter {
	BRSLibrary *_library;
	NSMutableDictionary<NSString *, NSString *> *_folders; // a name, lower case -> the folder's id
	NSMutableDictionary<NSString *, NSString *> *_done;	   // Apple's id -> ours, kept in the defaults
	NSString *_doneKey;
	NSUserDefaults *_defaults;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	return [self initWithLibrary:library defaults:NSUserDefaults.standardUserDefaults];
}

- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults {
	if ((self = [super init])) {
		_defaults = defaults;
		_library  = library;
		_folders  = [NSMutableDictionary dictionary];
		for (BRSFolder *f in library.folders)
			if (!f.isDefault)
				_folders[f.name.lowercaseString] = f.folderID;
		_doneKey = [@"BRSAppleNotesImported:" stringByAppendingString:library.path];
		_done	 = [[defaults dictionaryForKey:_doneKey] mutableCopy] ?: [NSMutableDictionary dictionary];
	}
	return self;
}

- (nullable NSString *)folderFor:(BRSAppleNote *)note error:(NSError **)error {
	if (!note.folder.count)
		return @"";
	NSString *name = [note.folder componentsJoinedByString:@" / "];
	NSString *id   = _folders[name.lowercaseString];
	if (id)
		return id;
	id = [_library createFolderNamed:name error:error];
	if (id)
		_folders[name.lowercaseString] = id;
	return id;
}

// the pictures in place of their placeholders, through an editor of the note as a drop does
- (BOOL)attachImages:(NSArray<BRSNotesImage *> *)images toNote:(NSString *)noteID error:(NSError **)error {
	brs_editor_t *ed = NULL;
	if (!BRSCheck(brs_editor_open(_library.handle, noteID.UTF8String, BRS_UNIT_UTF16, &ed), error))
		return NO;
	NSString *dir =
			[NSTemporaryDirectory() stringByAppendingPathComponent:[@"BerestaImport-" stringByAppendingString:NSUUID.UUID.UUIDString]];
	[NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL];
	BOOL ok = YES;
	for (NSUInteger i = images.count; ok && i-- > 0;) {
		size_t len		 = 0;
		const char *utf8 = NULL;
		if (!BRSCheck(brs_editor_text(ed, &utf8, &len), error)) {
			ok = NO;
			break;
		}
		NSString *text		= [[NSString alloc] initWithBytes:utf8 length:len encoding:NSUTF8StringEncoding];
		const NSRange place = [text rangeOfString:BRSNotesImagePlaceholder(i)];
		if (place.location == NSNotFound)
			continue;
		BRSNotesImage *image = images[i];
		NSString *name		 = [NSString stringWithFormat:@"%@ %lu.%@", NSLocalizedStringFromTable(@"Image", @"Import", nil),
				(unsigned long)i + 1, extensionFor(image.mime)];
		NSString *path		 = [dir stringByAppendingPathComponent:name];
		ok = [image.data writeToFile:path atomically:NO] && BRSCheck(brs_editor_replace(ed, place.location, place.length, NULL, 0), error);
		if (!ok)
			break;
		BRSImageInfo *info = BRSImageInfoForFile(path);
		ok = BRSCheck(brs_editor_attach(ed, place.location, path.fileSystemRepresentation, name.UTF8String,
							  (info ? image.mime : BRSMimeTypeForFileName(name)).UTF8String, info.thumbnail.bytes, info.thumbnail.length,
							  (uint32_t)info.width, (uint32_t)info.height),
				error);
	}
	brs_editor_close(ed);
	[NSFileManager.defaultManager removeItemAtPath:dir error:NULL];
	return ok;
}

- (nullable NSString *)importNote:(BRSAppleNote *)note error:(NSError **)error {
	if (note.locked) {
		_locked++;
		return nil;
	}
	NSString *before = _done[note.appleID];
	if (before && [_library noteWithID:before]) {
		_again++;
		return nil;
	}
	NSError *e			= nil;
	NSString *folder	= [self folderFor:note error:&e];
	NSMutableArray *ims = [NSMutableArray array];
	NSMutableString *md = [BRSMarkdownFromNotesHTML(note.html, ims) mutableCopy];
	if (!md.length)
		[md setString:note.name];
	// links Notes keeps as attachments (web pages, maps) go at the end; files it does not give
	NSUInteger files = 0;
	for (NSDictionary *a in note.attachments) {
		NSString *url = [a[@"url"] isKindOfClass:NSString.class] ? a[@"url"] : nil;
		if (!url)
			files++;
		else if (![md containsString:url])
			[md appendFormat:@"\n\n%@", [a[@"name"] length] && ![a[@"name"] isEqualToString:url]
												? [NSString stringWithFormat:@"[%@](%@)", a[@"name"], url]
												: url];
	}
	_lostAttachments += files > ims.count ? files - ims.count : 0;

	NSString *noteID = folder ? [_library createNoteInFolder:folder text:md error:&e] : nil;
	if (noteID && ims.count && ![self attachImages:ims toNote:noteID error:&e])
		noteID = nil;
	if (noteID && note.created > 0) {
		const int64_t created = note.created, updated = MAX(note.modified, note.created);
		if (!BRSCheck(brs_note_set_dates(_library.handle, noteID.UTF8String, created, updated), &e))
			noteID = nil;
	}
	if (!noteID) {
		_failed++;
		if (error)
			*error = e;
		return nil;
	}
	_imported++;
	_done[note.appleID] = noteID;
	[_defaults setObject:_done forKey:_doneKey];
	return noteID;
}

@end
