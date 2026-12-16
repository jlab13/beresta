#import "Core/BRSModel.h"


static NSString *str(const char *s) { return s ? [NSString stringWithUTF8String:s] ?: @"" : @""; }

static NSString *_Nullable optstr(const char *s) { return s ? [NSString stringWithUTF8String:s] : nil; }

static NSDate *date(int64_t ms) { return [NSDate dateWithTimeIntervalSince1970:(NSTimeInterval)ms / 1000.0]; }


/* ==== folder, note, tag, attachment ==== */

@implementation BRSFolder

- (instancetype)initWithFolder:(const struct brs_folder_t *)folder {
	if ((self = [super init])) {
		_folderID  = str(folder->id);
		_name	   = str(folder->name);
		_noteCount = folder->notes;
	}
	return self;
}

- (BOOL)isDefault {
	return _folderID.length == 0;
}

- (NSString *)description {
	return [NSString stringWithFormat:@"<BRSFolder %@ \"%@\" %lu>", _folderID, _name, (unsigned long)_noteCount];
}

@end


@implementation BRSNote

- (instancetype)initWithNote:(const struct brs_note_t *)n {
	if ((self = [super init])) {
		_noteID				 = str(n->id);
		_folderID			 = str(n->folder);
		_title				 = str(n->title);
		_snippet			 = str(n->snippet);
		_created			 = date(n->created);
		_updated			 = date(n->updated);
		_changed			 = date(n->changed);
		_pinned				 = n->pinned;
		_trashed			 = n->trashed;
		_trashedAt			 = n->trashed_at ? date(n->trashed_at) : nil;
		_tasksTotal			 = n->tasks_total;
		_tasksDone			 = n->tasks_done;
		_attachmentCount	 = n->attachments;
		NSMutableArray *tags = [NSMutableArray arrayWithCapacity:n->n_tags];
		for (uint32_t i = 0; i < n->n_tags; i++)
			[tags addObject:str(n->tags[i])];
		_tags		  = tags;
		_firstImageID = optstr(n->first_image);
	}
	return self;
}

- (NSString *)description {
	return [NSString stringWithFormat:@"<BRSNote %@ \"%@\">", _noteID, _title];
}

@end


@implementation BRSTag

- (instancetype)initWithTag:(const struct brs_tag_t *)tag {
	if ((self = [super init])) {
		_name	   = str(tag->name);
		_noteCount = tag->notes;
	}
	return self;
}

@end


@implementation BRSNoteQuery

- (id)copyWithZone:(NSZone *)zone {
	BRSNoteQuery *q = [[BRSNoteQuery alloc] init];
	q.folderID		= self.folderID;
	q.tag			= self.tag;
	q.trash			= self.trash;
	q.order			= self.order;
	return q;
}

@end


@implementation BRSAttachment

- (instancetype)initWithAttachment:(const struct brs_attachment_t *)a {
	if ((self = [super init])) {
		_attachmentID = str(a->id);
		_name		  = str(a->name);
		_mime		  = str(a->mime);
		_size		  = a->size;
		_width		  = a->width;
		_height		  = a->height;
		_thumbPath	  = optstr(a->thumb);
		_path		  = optstr(a->path);
		_local		  = a->local;
		_cached		  = a->cached;
	}
	return self;
}

@end


/* ==== source ==== */

@implementation BRSSource

- (instancetype)initWithKind:(BRSSourceKind)kind value:(nullable NSString *)value {
	if ((self = [super init])) {
		_kind  = kind;
		_value = [value copy];
	}
	return self;
}

+ (instancetype)all {
	return [[self alloc] initWithKind:BRSSourceAll value:nil];
}
+ (instancetype)folder:(NSString *)folderID {
	return [[self alloc] initWithKind:BRSSourceFolder value:folderID];
}
+ (instancetype)tag:(NSString *)tag {
	return [[self alloc] initWithKind:BRSSourceTag value:tag];
}
+ (instancetype)trash {
	return [[self alloc] initWithKind:BRSSourceTrash value:nil];
}

- (id)copyWithZone:(NSZone *)zone {
	return self;
}

- (BOOL)isEqual:(id)other {
	if (![other isKindOfClass:[BRSSource class]])
		return NO;
	BRSSource *o = other;
	return o.kind == _kind && (o.value == _value || [o.value isEqualToString:_value]);
}

- (NSUInteger)hash {
	return (NSUInteger)_kind ^ _value.hash;
}

- (BRSNoteQuery *)queryWithOrder:(BRSNoteOrder)order {
	BRSNoteQuery *q = [[BRSNoteQuery alloc] init];
	q.order			= order;
	switch (_kind) {
	case BRSSourceAll:
		break;
	case BRSSourceFolder:
		q.folderID = _value ?: @"";
		break;
	case BRSSourceTag:
		q.tag = _value;
		break;
	case BRSSourceTrash:
		q.trash = YES;
		break;
	}
	return q;
}

- (NSString *)folderForNewNote {
	return _kind == BRSSourceFolder ? (_value ?: @"") : @"";
}

- (NSString *)description {
	return [NSString stringWithFormat:@"<BRSSource %ld %@>", (long)_kind, _value];
}

@end
