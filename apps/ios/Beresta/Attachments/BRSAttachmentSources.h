#ifndef BRS_ATTACHMENTS_BRSATTACHMENTSOURCES_H
#define BRS_ATTACHMENTS_BRSATTACHMENTSOURCES_H

/* =========================================================
 * where Attach File takes files from: the photo library (PHPickerViewController, which needs no
 * permission), the camera, the document scanner (the scans become one PDF) and Files
 * (UIDocumentPickerViewController). Each shows the system's own screen and gives the files
 * chosen as temporary copies (BRSAttachmentFile.temporary).
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Attachments/BRSAttachmentImport.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, BRSAttachmentSource) {
	BRSAttachmentSourcePhotos,
	BRSAttachmentSourceCamera,
	BRSAttachmentSourceScanner,
	BRSAttachmentSourceFiles,
};

@interface BRSAttachmentSources : NSObject
// the camera and the scanner are there (not on the simulator)
+ (BOOL)isAvailable:(BRSAttachmentSource)source;
// shows the source over a view controller; done gets what was chosen (nothing when cancelled),
// on the main queue. One at a time: the object keeps itself until done
- (void)show:(BRSAttachmentSource)source from:(UIViewController *)controller done:(BRSAttachmentFilesLoaded)done;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_ATTACHMENTS_BRSATTACHMENTSOURCES_H
