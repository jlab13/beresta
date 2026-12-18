#import "Attachments/BRSAttachmentImport.h"

#import "Editor/BRSPasteMarkdown.h"

#define T(s) NSLocalizedStringFromTable(s, @"Attachments", nil)

NSString *const BRSAttachmentLinkPasteboardType = @"net.jlab13.beresta.attachment-link";


/* ==== the pasteboard ==== */

// a type of data a file is made of (not text, not a web address)
static BOOL isFileData(UTType *t) {
	if (!t || [t conformsToType:UTTypeText] || [t conformsToType:UTTypeURL])
		return NO;
	return [t conformsToType:UTTypeData] || [t conformsToType:UTTypePackage];
}

BOOL BRSPasteboardHasAttachments(UIPasteboard *pb) {
	if ([pb containsPasteboardTypes:@[ BRSAttachmentLinkPasteboardType ]])
		return YES;
	NSArray<NSString *> *types = pb.pasteboardTypes;
	if ([types containsObject:UTTypeFileURL.identifier])
		return YES;
	// text with a picture of itself (Word, Pages) is text
	if (BRSPasteboardHasText(pb))
		return NO;
	for (NSString *t in types)
		if (isFileData([UTType typeWithIdentifier:t]))
			return YES;
	return NO;
}

NSString *BRSAttachmentLinkFromPasteboard(UIPasteboard *pb) {
	if (![pb containsPasteboardTypes:@[ BRSAttachmentLinkPasteboardType ]])
		return nil;
	NSData *data = [pb dataForPasteboardType:BRSAttachmentLinkPasteboardType];
	NSString *s	 = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : nil;
	return s.length ? s : nil;
}


/* ==== items ==== */

BOOL BRSItemProviderIsAttachmentLink(NSItemProvider *p) {
	return [p.registeredTypeIdentifiers containsObject:BRSAttachmentLinkPasteboardType];
}

BOOL BRSItemProviderIsAttachment(NSItemProvider *p) {
	if (BRSItemProviderIsAttachmentLink(p))
		return NO;
	// a folder is one too: it is refused with a reason
	if ([p hasItemConformingToTypeIdentifier:UTTypeFolder.identifier])
		return YES;
	// a file of a file provider (Files), even a text file
	if (p.registeredContentTypesForOpenInPlace.count || [p hasItemConformingToTypeIdentifier:UTTypeFileURL.identifier])
		return YES;
	if ([p hasItemConformingToTypeIdentifier:UTTypeText.identifier])
		return NO;
	for (NSString *t in p.registeredTypeIdentifiers)
		if (isFileData([UTType typeWithIdentifier:t]))
			return YES;
	return NO;
}

// the type an item's file is loaded as: an image's own encoding (not a live photo's bundle), a
// movie's, else the first file kind registered (they come richest first)
static UTType *loadType(NSItemProvider *p) {
	NSMutableArray<UTType *> *types = [NSMutableArray array];
	for (NSString *t in p.registeredTypeIdentifiers) {
		UTType *u = [UTType typeWithIdentifier:t];
		if (u && ![t isEqualToString:BRSAttachmentLinkPasteboardType] && ![u conformsToType:UTTypeFileURL] && ![u conformsToType:UTTypeURL])
			[types addObject:u];
	}
	for (UTType *want in @[ UTTypeImage, UTTypeAudiovisualContent ])
		for (UTType *u in types)
			if ([u conformsToType:want] && ![u conformsToType:UTTypeLivePhoto])
				return u;
	for (UTType *u in types)
		if ([u conformsToType:UTTypeData] || [u conformsToType:UTTypePackage])
			return u;
	return nil;
}

// the name a loaded item is kept under: the one it suggests (with the extension of its type), an
// image's "Image.png", else that of the file it came as
static NSString *nameFor(NSItemProvider *p, UTType *type, NSString *_Nullable fileName) {
	NSString *name = p.suggestedName;
	if (!name.length && [type conformsToType:UTTypeImage])
		name = T(@"Image");
	if (!name.length)
		name = fileName.length ? fileName : T(@"Attachment");
	// no "/" in a file name; a leading "." would hide it
	name = [name stringByReplacingOccurrencesOfString:@"/" withString:@"-"];
	if ([name hasPrefix:@"."])
		name = [@"_" stringByAppendingString:name];
	NSString *ext = name.pathExtension;
	UTType *named = ext.length ? [UTType typeWithFilenameExtension:ext] : nil;
	NSString *own = type.preferredFilenameExtension;
	if (own.length && (!named || named.isDynamic || ![named conformsToType:type]))
		name = [name stringByAppendingPathExtension:own];
	return name;
}

static NSError *folderError(void) {
	return [NSError errorWithDomain:NSCocoaErrorDomain
							   code:NSFileReadUnsupportedSchemeError
						   userInfo:@{NSLocalizedDescriptionKey : T(@"Folders cannot be attached.")}];
}

// a copy of the file at url, named name, in a new temporary folder
static BRSAttachmentFile *copyIn(NSURL *url, NSString *name, NSError **error) {
	NSString *dir = BRSNewPastedFilesFolder(error);
	if (!dir)
		return nil;
	BRSAttachmentFile *f = [BRSAttachmentFile new];
	f.name				 = name;
	f.path				 = [dir stringByAppendingPathComponent:name];
	f.mime				 = BRSMimeTypeForFileName(name);
	f.temporary			 = YES;
	if (![NSFileManager.defaultManager copyItemAtURL:url toURL:[NSURL fileURLWithPath:f.path] error:error]) {
		[NSFileManager.defaultManager removeItemAtPath:dir error:NULL];
		return nil;
	}
	return f;
}

BRSAttachmentFile *BRSAttachmentFileWithData(NSData *data, NSString *name, NSError **error) {
	NSString *dir = BRSNewPastedFilesFolder(error);
	if (!dir)
		return nil;
	BRSAttachmentFile *f = [BRSAttachmentFile new];
	f.name				 = name;
	f.path				 = [dir stringByAppendingPathComponent:name];
	f.mime				 = BRSMimeTypeForFileName(name);
	f.temporary			 = YES;
	if (![data writeToFile:f.path options:NSDataWritingAtomic error:error]) {
		[NSFileManager.defaultManager removeItemAtPath:dir error:NULL];
		return nil;
	}
	return f;
}

BRSAttachmentFile *BRSAttachmentFileTakingURL(NSURL *url, BOOL *folder, NSError **error) {
	NSNumber *dir = nil;
	[url getResourceValue:&dir forKey:NSURLIsDirectoryKey error:NULL];
	*folder = dir.boolValue;
	if (*folder)
		return nil;
	NSString *into = BRSNewPastedFilesFolder(error);
	if (!into)
		return nil;
	BRSAttachmentFile *f = [BRSAttachmentFile new];
	f.name				 = url.lastPathComponent;
	f.path				 = [into stringByAppendingPathComponent:f.name];
	f.mime				 = BRSMimeTypeForFileName(f.name);
	f.temporary			 = YES;
	NSFileManager *fm	 = NSFileManager.defaultManager;
	NSURL *to			 = [NSURL fileURLWithPath:f.path];
	// the picker's copy is ours to move; a file it only lent is copied
	if (![fm moveItemAtURL:url toURL:to error:NULL] && ![fm copyItemAtURL:url toURL:to error:error]) {
		[fm removeItemAtPath:into error:NULL];
		return nil;
	}
	return f;
}

// loads one item: done(file, folder, error) on any queue
static void loadOne(NSItemProvider *p, void (^done)(BRSAttachmentFile *_Nullable, BOOL, NSError *_Nullable)) {
	if ([p hasItemConformingToTypeIdentifier:UTTypeFolder.identifier]) {
		done(nil, YES, folderError());
		return;
	}
	UTType *type = loadType(p);
	if (!type) {
		if (![p canLoadObjectOfClass:NSURL.class]) {
			done(nil, NO, nil);
			return;
		}
		// only an address of a file on this device
		[p loadObjectOfClass:NSURL.class
				completionHandler:^(id<NSItemProviderReading> object, NSError *error) {
				  NSURL *url = (NSURL *)object;
				  if (!url.isFileURL) {
					  done(nil, NO, error);
					  return;
				  }
				  BOOL folder	= NO;
				  NSNumber *dir = nil;
				  [url getResourceValue:&dir forKey:NSURLIsDirectoryKey error:NULL];
				  folder			   = dir.boolValue;
				  NSError *e		   = folder ? folderError() : nil;
				  BRSAttachmentFile *f = folder ? nil : copyIn(url, url.lastPathComponent, &e);
				  done(f, folder, e);
				}];
		return;
	}
	if ([type conformsToType:UTTypeTIFF]) {
		// TIFF is large and not shown everywhere: PNG keeps it lossless
		[p loadDataRepresentationForTypeIdentifier:type.identifier
								 completionHandler:^(NSData *data, NSError *error) {
								   NSData *png			= data ? UIImagePNGRepresentation([UIImage imageWithData:data]) : nil;
								   NSError *e			= error;
								   BRSAttachmentFile *f = png ? BRSAttachmentFileWithData(png, nameFor(p, UTTypePNG, nil), &e) : nil;
								   done(f, NO, e);
								 }];
		return;
	}
	[p loadFileRepresentationForTypeIdentifier:type.identifier
							 completionHandler:^(NSURL *url, NSError *error) {
							   // the file lives only as long as this block: copied here
							   NSError *e			= error;
							   BRSAttachmentFile *f = url ? copyIn(url, nameFor(p, type, url.lastPathComponent), &e) : nil;
							   done(f, NO, e);
							 }];
}

void BRSLoadAttachmentFiles(NSArray<NSItemProvider *> *providers, BRSAttachmentFilesLoaded done) {
	NSUInteger n = providers.count;
	if (!n) {
		done(@[], 0, nil);
		return;
	}
	// each in its slot: they come back in any order
	NSMutableArray *slots = [NSMutableArray arrayWithCapacity:n];
	for (NSUInteger i = 0; i < n; i++)
		[slots addObject:NSNull.null];
	__block NSUInteger left = n, folders = 0;
	__block NSError *first = nil;
	for (NSUInteger i = 0; i < n; i++)
		loadOne(providers[i], ^(BRSAttachmentFile *f, BOOL folder, NSError *error) {
		  dispatch_async(dispatch_get_main_queue(), ^{
			if (f)
				slots[i] = f;
			if (folder)
				folders++;
			else if (!f && error && !first)
				first = error;
			if (--left)
				return;
			NSMutableArray<BRSAttachmentFile *> *files = [NSMutableArray array];
			for (id s in slots)
				if (s != NSNull.null)
					[files addObject:s];
			done(files, folders, first);
		  });
		});
}


/* ==== kinds ==== */

UTType *BRSTypeForAttachment(NSString *name, NSString *mime) {
	UTType *type = mime.length ? [UTType typeWithMIMEType:mime] : nil;
	if (!type || type.isDynamic || [type isEqual:UTTypeData]) {
		NSString *ext  = name.pathExtension;
		UTType *byName = ext.length ? [UTType typeWithFilenameExtension:ext] : nil;
		if (byName && !byName.isDynamic)
			type = byName;
	}
	return type ?: UTTypeData;
}

NSString *BRSSymbolForFile(NSString *name, NSString *mime) {
	UTType *t	   = BRSTypeForAttachment(name, mime);
	NSArray *kinds = @[
		@[ UTTypePDF, @"doc.richtext" ],
		@[ UTTypeAudiovisualContent, @"film" ],
		@[ UTTypeAudio, @"waveform" ],
		@[ UTTypeImage, @"photo" ],
		@[ UTTypeArchive, @"doc.zipper" ],
		@[ UTTypeSpreadsheet, @"tablecells" ],
		@[ UTTypePresentation, @"play.rectangle" ],
		@[ UTTypeCalendarEvent, @"calendar" ],
		@[ UTTypeContact, @"person.crop.rectangle" ],
		@[ UTTypeSourceCode, @"chevron.left.forwardslash.chevron.right" ],
		@[ UTTypeText, @"doc.text" ],
	];
	for (NSArray *k in kinds)
		if ([t conformsToType:k[0]])
			return k[1];
	return @"doc";
}
