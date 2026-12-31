#import "Core/BRSLibrary.h"

#import "Core/BRSKeychain.h"

NSNotificationName const BRSLibraryDidChangeNotification			 = @"BRSLibraryDidChange";
NSString *const BRSChangedNotesKey									 = @"notes";
NSString *const BRSGoneNotesKey										 = @"gone";
NSString *const BRSChangedFoldersKey								 = @"folders";
NSString *const BRSTagsChangedKey									 = @"tags";
NSString *const BRSChangedAttachmentsKey							 = @"attachments";
NSNotificationName const BRSLibraryDidApplyRemoteChangesNotification = @"BRSLibraryDidApplyRemoteChanges";
NSNotificationName const BRSLibraryDidEditNotification				 = @"BRSLibraryDidEdit";
NSNotificationName const BRSLibraryCompositionDidEndNotification	 = @"BRSLibraryCompositionDidEnd";

NSErrorDomain const BRSErrorDomain = @"net.jlab13.beresta";


/* ==== errors ==== */

static NSString *messageFor(int rc) {
	switch (rc) {
	case BRS_ERR_NOMEM:
		return NSLocalizedStringFromTable(@"Out of memory.", @"Core", nil);
	case BRS_ERR_CORRUPT:
		return NSLocalizedStringFromTable(@"The data is damaged.", @"Core", nil);
	case BRS_ERR_CRYPTO:
		return NSLocalizedStringFromTable(@"The database or the storage belongs to another library.", @"Core", nil);
	case BRS_ERR_NOTFOUND:
		return NSLocalizedStringFromTable(@"It no longer exists.", @"Core", nil);
	case BRS_ERR_IO:
		return NSLocalizedStringFromTable(@"The file could not be read or written. The disk may be full.", @"Core", nil);
	case BRS_ERR_DB:
		return NSLocalizedStringFromTable(@"The database failed.", @"Core", nil);
	case BRS_ERR_MISSING:
		return NSLocalizedStringFromTable(@"It has not been downloaded yet.", @"Core", nil);
	case BRS_ERR_VERSION:
		return NSLocalizedStringFromTable(@"A newer version of Beresta is needed.", @"Core", nil);
	case BRS_ERR_BUSY:
		return NSLocalizedStringFromTable(@"Another copy of Beresta holds the database. Try again.", @"Core", nil);
	case BRS_ERR_NET:
		return NSLocalizedStringFromTable(@"The storage cannot be reached.", @"Core", nil);
	case BRS_ERR_AUTH:
		return NSLocalizedStringFromTable(@"The storage refused the credentials.", @"Core", nil);
	case BRS_ERR_CONFLICT:
		return NSLocalizedStringFromTable(@"A folder with this name already exists.", @"Core", nil);
	default:
		return [NSString stringWithFormat:NSLocalizedStringFromTable(@"Something went wrong (%s).", @"Core", nil), brs_strerror(rc)];
	}
}

NSError *BRSErrorMake(int rc) {
	return [NSError errorWithDomain:BRSErrorDomain
							   code:rc
						   userInfo:@{
							   NSLocalizedDescriptionKey : messageFor(rc),
							   NSDebugDescriptionErrorKey : [NSString stringWithUTF8String:brs_strerror(rc)],
						   }];
}

BOOL BRSCheck(int rc, NSError **error) {
	if (rc >= 0)
		return YES;
	if (error)
		*error = BRSErrorMake(rc);
	return NO;
}


/* ==== the library ==== */

@interface BRSLibrary () {
	brs_lib_t *_lib;
	NSUInteger _composing;
	// changes collected until the next turn of the run loop
	NSMutableSet<NSString *> *_notes, *_gone, *_folders, *_attachments;
	BOOL _tags;
	BOOL _posting;
}
- (void)collect:(enum brs_change_t)change id:(const char *)cid;
@end

static void on_change(void *arg, enum brs_change_t change, const char *cid) { [(__bridge BRSLibrary *)arg collect:change id:cid]; }

static int folder_cb(void *arg, const struct brs_folder_t *f) {
	[(__bridge NSMutableArray *)arg addObject:[[BRSFolder alloc] initWithFolder:f]];
	return 0;
}

static int note_cb(void *arg, const struct brs_note_t *n) {
	[(__bridge NSMutableArray *)arg addObject:[[BRSNote alloc] initWithNote:n]];
	return 0;
}

static int tag_cb(void *arg, const struct brs_tag_t *t) {
	[(__bridge NSMutableArray *)arg addObject:[[BRSTag alloc] initWithTag:t]];
	return 0;
}

static void text_cb(void *arg, const char *text, size_t len) { [(__bridge NSMutableData *)arg appendBytes:text length:len]; }

static void attachment_cb(void *arg, const struct brs_attachment_t *a) {
	[(__bridge NSMutableArray *)arg addObject:[[BRSAttachment alloc] initWithAttachment:a]];
}

static void path_cb(void *arg, const char *path) { [(__bridge NSMutableArray *)arg addObject:[NSString stringWithUTF8String:path]]; }


// a query as the core takes it; the strings live as long as q
static struct brs_note_query_t cquery(BRSNoteQuery *q) {
	struct brs_note_query_t c = {0};
	if (q) {
		c.folder = q.folderID.UTF8String;
		c.tag	 = q.tag.UTF8String;
		c.trash	 = q.trash;
		c.order	 = (enum brs_note_order_t)q.order;
	}
	return c;
}


@implementation BRSLibrary

+ (NSString *)defaultPath {
	// development and tests: `-BRSLibraryPath <file>` (with -BRSKeyFile) opens a library of its own
	NSString *path = [NSUserDefaults.standardUserDefaults stringForKey:@"BRSLibraryPath"];
	if (path.length)
		return path.stringByStandardizingPath;
	NSURL *support = [NSFileManager.defaultManager URLsForDirectory:NSApplicationSupportDirectory inDomains:NSUserDomainMask].firstObject;
	return [[support.path stringByAppendingPathComponent:@"Beresta"] stringByAppendingPathComponent:@"library.db"];
}

+ (instancetype)openAtPath:(NSString *)path key:(NSData *)key deviceName:(NSString *)deviceName error:(NSError **)error {
	if (key.length != BRS_KEY_LEN) {
		if (error)
			*error = BRSErrorMake(BRS_ERR_INVALID);
		return nil;
	}
	NSError *mkdir = nil;
	if (![NSFileManager.defaultManager createDirectoryAtPath:path.stringByDeletingLastPathComponent
								 withIntermediateDirectories:YES
												  attributes:nil
													   error:&mkdir]) {
		if (error)
			*error = mkdir;
		return nil;
	}
	struct brs_lib_cfg_t cfg = {
			.path		 = path.fileSystemRepresentation,
			.key		 = key.bytes,
			.device_name = deviceName.UTF8String,
	};
	brs_lib_t *lib = NULL;
	if (!BRSCheck(brs_lib_open(&cfg, &lib), error))
		return nil;
	return [[self alloc] initWithHandle:lib path:path key:key];
}

+ (instancetype)openAtPath:(NSString *)path keepingKey:(NSData *)key deviceName:(NSString *)deviceName error:(NSError **)error {
	BRSLibrary *library = [self openAtPath:path key:key deviceName:deviceName error:error];
	if (library && ![BRSKeychain saveKey:key error:error]) {
		[library close];
		return nil;
	}
	return library;
}

- (instancetype)initWithHandle:(brs_lib_t *)lib path:(NSString *)path key:(NSData *)key {
	if ((self = [super init])) {
		_lib		 = lib;
		_path		 = [path copy];
		_key		 = [key copy];
		_notes		 = [NSMutableSet set];
		_gone		 = [NSMutableSet set];
		_folders	 = [NSMutableSet set];
		_attachments = [NSMutableSet set];
		brs_lib_on_change(_lib, on_change, (__bridge void *)self);
	}
	return self;
}

- (void)dealloc {
	[self close];
}

- (brs_lib_t *)handle {
	return _lib;
}

- (void)close {
	if (!_lib)
		return;
	brs_lib_on_change(_lib, NULL, NULL);
	brs_lib_close(_lib);
	_lib = NULL;
}


/* ==== change events ==== */

- (void)collect:(enum brs_change_t)change id:(const char *)cid {
	NSString *s = cid ? [NSString stringWithUTF8String:cid] : nil;
	switch (change) {
	case BRS_CHANGE_NOTE:
		if (s)
			[_notes addObject:s];
		break;
	case BRS_CHANGE_NOTE_GONE:
		if (s)
			[_gone addObject:s];
		break;
	case BRS_CHANGE_FOLDER:
		if (s)
			[_folders addObject:s];
		break;
	case BRS_CHANGE_TAGS:
		_tags = YES;
		break;
	case BRS_CHANGE_ATTACHMENT:
		if (s)
			[_attachments addObject:s];
		break;
	}
	if (_posting)
		return;
	// once per turn of the run loop, and never inside the core's callback (docs/api.md §2)
	_posting				= YES;
	__weak BRSLibrary *weak = self;
	dispatch_async(dispatch_get_main_queue(), ^{
	  [weak postChanges];
	});
}

- (void)postChanges {
	_posting		   = NO;
	NSDictionary *info = @{
		BRSChangedNotesKey : [_notes copy],
		BRSGoneNotesKey : [_gone copy],
		BRSChangedFoldersKey : [_folders copy],
		BRSTagsChangedKey : @(_tags),
		BRSChangedAttachmentsKey : [_attachments copy],
	};
	[_notes removeAllObjects];
	[_gone removeAllObjects];
	[_folders removeAllObjects];
	[_attachments removeAllObjects];
	_tags = NO;
	if (_lib)
		[NSNotificationCenter.defaultCenter postNotificationName:BRSLibraryDidChangeNotification object:self userInfo:info];
}


/* ==== folders ==== */

- (NSArray<BRSFolder *> *)folders {
	NSMutableArray *out = [NSMutableArray array];
	if (_lib)
		brs_folders(_lib, folder_cb, (__bridge void *)out);
	return out;
}

- (NSString *)createFolderNamed:(NSString *)name error:(NSError **)error {
	char id[BRS_ID_LEN + 1];
	if (!BRSCheck(_lib ? brs_folder_create(_lib, name.UTF8String, id) : BRS_ERR_STATE, error))
		return nil;
	return [NSString stringWithUTF8String:id];
}

- (BOOL)renameFolder:(NSString *)folderID to:(NSString *)name error:(NSError **)error {
	return BRSCheck(_lib ? brs_folder_rename(_lib, folderID.UTF8String, name.UTF8String) : BRS_ERR_STATE, error);
}

- (BOOL)moveFolder:(NSString *)folderID before:(NSString *)before error:(NSError **)error {
	return BRSCheck(_lib ? brs_folder_move(_lib, folderID.UTF8String, before.UTF8String) : BRS_ERR_STATE, error);
}

- (BOOL)deleteFolder:(NSString *)folderID error:(NSError **)error {
	return BRSCheck(_lib ? brs_folder_delete(_lib, folderID.UTF8String) : BRS_ERR_STATE, error);
}


/* ==== notes ==== */

- (NSArray<BRSNote *> *)notesForQuery:(BRSNoteQuery *)query limit:(NSUInteger)limit offset:(NSUInteger)offset {
	NSMutableArray *out = [NSMutableArray array];
	if (!_lib)
		return out;
	struct brs_note_query_t q = cquery(query);
	q.limit					  = (uint32_t)MIN(limit, UINT32_MAX);
	q.offset				  = (uint32_t)MIN(offset, UINT32_MAX);
	brs_notes(_lib, &q, note_cb, (__bridge void *)out);
	return out;
}

- (NSUInteger)noteCountForQuery:(BRSNoteQuery *)query {
	struct brs_note_query_t q = cquery(query);
	uint32_t n				  = 0;
	if (_lib)
		brs_note_count(_lib, &q, &n);
	return n;
}

- (BRSNote *)noteWithID:(NSString *)noteID {
	NSMutableArray *out = [NSMutableArray arrayWithCapacity:1];
	if (_lib)
		brs_note_get(_lib, noteID.UTF8String, note_cb, (__bridge void *)out);
	return out.firstObject;
}

- (NSString *)createNoteInFolder:(NSString *)folderID text:(NSString *)text error:(NSError **)error {
	char id[BRS_ID_LEN + 1];
	if (!BRSCheck(_lib ? brs_note_create(_lib, folderID.UTF8String, text.UTF8String, id) : BRS_ERR_STATE, error))
		return nil;
	return [NSString stringWithUTF8String:id];
}

- (BOOL)moveNote:(NSString *)noteID toFolder:(NSString *)folderID error:(NSError **)error {
	return BRSCheck(_lib ? brs_note_move(_lib, noteID.UTF8String, folderID.UTF8String) : BRS_ERR_STATE, error);
}

- (BOOL)pinNote:(NSString *)noteID pinned:(BOOL)pinned error:(NSError **)error {
	return BRSCheck(_lib ? brs_note_pin(_lib, noteID.UTF8String, pinned) : BRS_ERR_STATE, error);
}

- (BOOL)trashNote:(NSString *)noteID error:(NSError **)error {
	return BRSCheck(_lib ? brs_note_trash(_lib, noteID.UTF8String) : BRS_ERR_STATE, error);
}

- (BOOL)restoreNote:(NSString *)noteID error:(NSError **)error {
	return BRSCheck(_lib ? brs_note_restore(_lib, noteID.UTF8String) : BRS_ERR_STATE, error);
}

- (BOOL)purgeNote:(NSString *)noteID error:(NSError **)error {
	return BRSCheck(_lib ? brs_note_purge(_lib, noteID.UTF8String) : BRS_ERR_STATE, error);
}

- (NSString *)textOfNote:(NSString *)noteID error:(NSError **)error {
	NSMutableData *data = [NSMutableData data];
	if (!BRSCheck(_lib ? brs_note_text(_lib, noteID.UTF8String, text_cb, (__bridge void *)data) : BRS_ERR_STATE, error))
		return nil;
	return [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] ?: @"";
}


/* ==== tags and search ==== */

- (NSArray<BRSTag *> *)tags {
	NSMutableArray *out = [NSMutableArray array];
	if (_lib)
		brs_tags(_lib, tag_cb, (__bridge void *)out);
	return out;
}

- (NSArray<BRSNote *> *)searchNotes:(NSString *)query limit:(NSUInteger)limit {
	NSMutableArray *out = [NSMutableArray array];
	if (_lib)
		brs_search(_lib, query.UTF8String, (uint32_t)MIN(limit, UINT32_MAX), note_cb, (__bridge void *)out);
	return out;
}


/* ==== attachments ==== */

- (BRSAttachment *)attachmentWithID:(NSString *)attachmentID error:(NSError **)error {
	NSMutableArray *out = [NSMutableArray arrayWithCapacity:1];
	if (!BRSCheck(_lib ? brs_attachment_get(_lib, attachmentID.UTF8String, attachment_cb, (__bridge void *)out) : BRS_ERR_STATE, error))
		return nil;
	return out.firstObject;
}

- (NSString *)openAttachment:(NSString *)attachmentID error:(NSError **)error {
	NSMutableArray *out = [NSMutableArray arrayWithCapacity:1];
	if (!BRSCheck(_lib ? brs_attachment_open(_lib, attachmentID.UTF8String, path_cb, (__bridge void *)out) : BRS_ERR_STATE, error))
		return nil;
	return out.firstObject;
}


/* ==== housekeeping ==== */

- (void)flush {
	if (_lib)
		brs_lib_flush(_lib);
}

- (void)maintain {
	if (_lib)
		brs_lib_maintain(_lib);
}

- (void)trimCacheToBytes:(uint64_t)maxBytes {
	if (_lib)
		brs_lib_cache_trim(_lib, maxBytes);
}


/* ==== hooks between the editor and sync ==== */

- (void)beginComposition {
	_composing++;
}

- (void)endComposition {
	if (_composing == 0)
		return;
	if (--_composing == 0)
		[NSNotificationCenter.defaultCenter postNotificationName:BRSLibraryCompositionDidEndNotification object:self];
}

- (BOOL)isComposing {
	return _composing > 0;
}

- (void)noteDidEdit {
	[NSNotificationCenter.defaultCenter postNotificationName:BRSLibraryDidEditNotification object:self];
}

- (void)didApplyRemoteChanges {
	[NSNotificationCenter.defaultCenter postNotificationName:BRSLibraryDidApplyRemoteChangesNotification object:self];
}

@end
