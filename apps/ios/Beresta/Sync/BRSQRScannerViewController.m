#import "Sync/BRSQRScannerViewController.h"

#import <AVFoundation/AVFoundation.h>

#import "Sync/BRSPairing.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)


@interface BRSQRScannerViewController () <AVCaptureMetadataOutputObjectsDelegate>
@end

@implementation BRSQRScannerViewController {
	void (^_done)(NSString *);
	AVCaptureSession *_session;
	AVCaptureVideoPreviewLayer *_preview;
	AVCaptureDeviceRotationCoordinator *_rotation;
	dispatch_queue_t _queue; // the session starts and stops off the main thread (it blocks)
	UILabel *_hint;
	UIView *_finder;
	BOOL _finished;
}

+ (BRSCameraAccess)cameraAccess {
	if (![AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo])
		return BRSCameraAccessNone;
	switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo]) {
	case AVAuthorizationStatusDenied:
	case AVAuthorizationStatusRestricted:
		return BRSCameraAccessDenied;
	case AVAuthorizationStatusNotDetermined:
	case AVAuthorizationStatusAuthorized:
		return BRSCameraAccessAllowed;
	}
	return BRSCameraAccessDenied;
}

+ (UINavigationController *)scannerWithCompletion:(void (^)(NSString *))done {
	BRSQRScannerViewController *vc = [[BRSQRScannerViewController alloc] initWithNibName:nil bundle:nil];
	vc->_done					   = [done copy];
	UINavigationController *nav	   = [[UINavigationController alloc] initWithRootViewController:vc];
	nav.modalPresentationStyle	   = UIModalPresentationFullScreen;
	// the camera's picture is dark around the code: light bars on it
	nav.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
	return nav;
}

- (void)viewDidLoad {
	[super viewDidLoad];
	self.title							  = T(@"Scan QR Code");
	self.view.backgroundColor			  = UIColor.blackColor;
	self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemCancel
																						  target:self
																						  action:@selector(cancel:)];
	self.navigationItem.leftBarButtonItem.accessibilityIdentifier = @"cancelScan";

	_finder											  = [[UIView alloc] init];
	_finder.layer.borderColor						  = UIColor.whiteColor.CGColor;
	_finder.layer.borderWidth						  = 3;
	_finder.layer.cornerRadius						  = 24;
	_finder.layer.cornerCurve						  = kCACornerCurveContinuous;
	_finder.userInteractionEnabled					  = NO;
	_finder.translatesAutoresizingMaskIntoConstraints = NO;
	[self.view addSubview:_finder];

	UIVisualEffectView *pill =
			[[UIVisualEffectView alloc] initWithEffect:[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemMaterialDark]];
	pill.layer.cornerRadius							= 18;
	pill.layer.cornerCurve							= kCACornerCurveContinuous;
	pill.clipsToBounds								= YES;
	pill.translatesAutoresizingMaskIntoConstraints	= NO;
	_hint											= [[UILabel alloc] init];
	_hint.text										= T(@"Point the camera at the QR code that the other device shows.");
	_hint.font										= [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
	_hint.adjustsFontForContentSizeCategory			= YES;
	_hint.textColor									= UIColor.whiteColor;
	_hint.numberOfLines								= 0;
	_hint.textAlignment								= NSTextAlignmentCenter;
	_hint.translatesAutoresizingMaskIntoConstraints = NO;
	[pill.contentView addSubview:_hint];
	[self.view addSubview:pill];

	UILayoutGuide *safe		 = self.view.safeAreaLayoutGuide;
	NSLayoutConstraint *side = [_finder.widthAnchor constraintEqualToAnchor:safe.widthAnchor multiplier:0.7];
	side.priority			 = UILayoutPriorityDefaultHigh;
	[NSLayoutConstraint activateConstraints:@[
		[_finder.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
		[_finder.centerYAnchor constraintEqualToAnchor:safe.centerYAnchor],
		[_finder.heightAnchor constraintEqualToAnchor:_finder.widthAnchor],
		side,
		[_finder.widthAnchor constraintLessThanOrEqualToConstant:320],
		[_finder.heightAnchor constraintLessThanOrEqualToAnchor:safe.heightAnchor multiplier:0.6],
		[pill.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
		[pill.widthAnchor constraintLessThanOrEqualToAnchor:safe.widthAnchor constant:-40],
		[pill.widthAnchor constraintLessThanOrEqualToConstant:420],
		[pill.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-24],
		[_hint.leadingAnchor constraintEqualToAnchor:pill.contentView.leadingAnchor constant:16],
		[_hint.trailingAnchor constraintEqualToAnchor:pill.contentView.trailingAnchor constant:-16],
		[_hint.topAnchor constraintEqualToAnchor:pill.contentView.topAnchor constant:10],
		[_hint.bottomAnchor constraintEqualToAnchor:pill.contentView.bottomAnchor constant:-10],
	]];

	_queue = dispatch_queue_create("net.jlab13.beresta.scanner", DISPATCH_QUEUE_SERIAL);
	if ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo] == AVAuthorizationStatusAuthorized)
		[self startCamera];
	else
		[AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo
								 completionHandler:^(BOOL granted) {
								   dispatch_async(dispatch_get_main_queue(), ^{
									 if (granted)
										 [self startCamera];
									 else
										 [self finish:nil];
								   });
								 }];
}

- (void)startCamera {
	AVCaptureDevice *device		= [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
	AVCaptureDeviceInput *input = device ? [AVCaptureDeviceInput deviceInputWithDevice:device error:NULL] : nil;
	_session					= [[AVCaptureSession alloc] init];
	if (!input || ![_session canAddInput:input]) {
		[self finish:nil];
		return;
	}
	[_session addInput:input];
	AVCaptureMetadataOutput *output = [[AVCaptureMetadataOutput alloc] init];
	if (![_session canAddOutput:output]) {
		[self finish:nil];
		return;
	}
	[_session addOutput:output];
	[output setMetadataObjectsDelegate:self queue:dispatch_get_main_queue()];
	if ([output.availableMetadataObjectTypes containsObject:AVMetadataObjectTypeQRCode])
		output.metadataObjectTypes = @[ AVMetadataObjectTypeQRCode ];

	_preview			  = [AVCaptureVideoPreviewLayer layerWithSession:_session];
	_preview.videoGravity = AVLayerVideoGravityResizeAspectFill;
	_preview.frame		  = self.view.layer.bounds;
	[self.view.layer insertSublayer:_preview atIndex:0];
	// the picture upright whichever way the device is held
	_rotation = [[AVCaptureDeviceRotationCoordinator alloc] initWithDevice:device previewLayer:_preview];
	[_rotation addObserver:self
				forKeyPath:@"videoRotationAngleForHorizonLevelPreview"
				   options:NSKeyValueObservingOptionInitial
				   context:NULL];

	AVCaptureSession *session = _session;
	dispatch_async(_queue, ^{
	  [session startRunning];
	});
}

- (void)observeValueForKeyPath:(NSString *)keyPath ofObject:(id)object change:(NSDictionary *)change context:(void *)context {
	const CGFloat angle = _rotation.videoRotationAngleForHorizonLevelPreview;
	if ([_preview.connection isVideoRotationAngleSupported:angle])
		_preview.connection.videoRotationAngle = angle;
}

- (void)dealloc {
	[_rotation removeObserver:self forKeyPath:@"videoRotationAngleForHorizonLevelPreview"];
}

- (void)viewDidLayoutSubviews {
	[super viewDidLayoutSubviews];
	_preview.frame = self.view.layer.bounds;
}

- (void)captureOutput:(AVCaptureOutput *)output
		didOutputMetadataObjects:(NSArray<__kindof AVMetadataObject *> *)objects
				  fromConnection:(AVCaptureConnection *)connection {
	if (_finished)
		return;
	for (AVMetadataObject *o in objects) {
		if (![o isKindOfClass:AVMetadataMachineReadableCodeObject.class])
			continue;
		NSString *text = ((AVMetadataMachineReadableCodeObject *)o).stringValue;
		if (!text.length)
			continue;
		NSError *error = nil;
		if ([BRSPairing keyFromText:text storageURI:NULL error:&error] && [text.lowercaseString hasPrefix:@"beresta:"]) {
			[[[UINotificationFeedbackGenerator alloc] init] notificationOccurred:UINotificationFeedbackTypeSuccess];
			[self finish:text];
			return;
		}
		// another QR code (or a damaged one): say so and go on looking
		_hint.text = [text.lowercaseString hasPrefix:@"beresta:"] ? error.localizedDescription
																  : T(@"This is not a Beresta code, or it is damaged or cut short.");
	}
}

- (void)cancel:(id)sender {
	[self finish:nil];
}

- (void)finish:(NSString *)text {
	if (_finished)
		return;
	_finished				  = YES;
	AVCaptureSession *session = _session;
	if (session)
		dispatch_async(_queue, ^{
		  [session stopRunning];
		});
	void (^done)(NSString *) = _done;
	_done					 = nil;
	[self.navigationController.presentingViewController dismissViewControllerAnimated:YES
																		   completion:^{
																			 if (done)
																				 done(text);
																		   }];
}

@end
