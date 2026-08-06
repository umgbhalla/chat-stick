#import <XCTest/XCTest.h>
#import <AppKit/AppKit.h>
#import <objc/runtime.h>
#import "SPAppDelegate.h"
#import "SPAudioCaptureManager.h"
#import "SPHotkeyMonitor.h"
#import "SPChatStickInputRouter.h"
#import "SPPermissionManager.h"

@interface SPChatStickInputRouterRecorder : NSObject <SPChatStickInputRouterDelegate>
@property (nonatomic, strong) NSMutableArray<NSString *> *events;
@property (nonatomic, strong) NSData *audio;
@property (nonatomic, copy) NSString *text;
@end

@implementation SPChatStickInputRouterRecorder

- (instancetype)init {
    if (self = [super init]) _events = [NSMutableArray array];
    return self;
}

- (BOOL)chatStickInputRouterBeginSession:(SPChatStickInputRouter *)router {
    [self.events addObject:@"begin"];
    return YES;
}

- (void)chatStickInputRouter:(SPChatStickInputRouter *)router pushAudio:(NSData *)audio {
    self.audio = audio;
    [self.events addObject:@"audio"];
}

- (void)chatStickInputRouterEndSession:(SPChatStickInputRouter *)router {
    [self.events addObject:@"end"];
}

- (void)chatStickInputRouterCancelSession:(SPChatStickInputRouter *)router {
    [self.events addObject:@"cancel"];
}

- (void)chatStickInputRouter:(SPChatStickInputRouter *)router deliverFinalText:(NSString *)text {
    self.text = text;
    [self.events addObject:@"deliver"];
}

@end

@interface SPRustBridgeRoutingSpy : SPRustBridge
@property (nonatomic, strong) NSMutableArray<NSString *> *events;
@property (nonatomic, strong) NSData *audio;
@property (nonatomic, assign) NSInteger cancelCount;
@end

@implementation SPRustBridgeRoutingSpy

- (instancetype)init {
    self = [super initWithDelegate:nil];
    if (self) _events = [NSMutableArray array];
    return self;
}

- (BOOL)beginSessionWithMode:(SPSessionModeObjC)mode {
    [self.events addObject:@"begin"];
    return YES;
}

- (void)pushAudioFrame:(const void *)buffer length:(uint32_t)length timestamp:(uint64_t)timestamp {
    self.audio = [NSData dataWithBytes:buffer length:length];
    [self.events addObject:@"audio"];
}

- (void)endSession {
    [self.events addObject:@"end"];
}

- (void)cancelSession {
    self.cancelCount += 1;
    [self.events addObject:@"cancel"];
}

- (uint64_t)currentSessionToken {
    return 7;
}

@end

@interface SPAudioCaptureRoutingSpy : SPAudioCaptureManager
@property (nonatomic, assign) NSInteger localCaptureTouchCount;
@end

@implementation SPAudioCaptureRoutingSpy

- (void)setInputDeviceID:(AudioDeviceID)deviceID {
    self.localCaptureTouchCount += 1;
}

- (BOOL)beginPreCapture {
    self.localCaptureTouchCount += 1;
    return YES;
}

- (void)cancelPreCapture {
    self.localCaptureTouchCount += 1;
}

- (BOOL)startCaptureWithAudioCallback:(SPAudioFrameCallback)callback includePreRoll:(BOOL)includePreRoll {
    self.localCaptureTouchCount += 1;
    return YES;
}

- (void)stopCapture {
    self.localCaptureTouchCount += 1;
}

@end

@interface SPPermissionRoutingSpy : SPPermissionManager
@property (nonatomic, assign) BOOL startupRequestedMicrophone;
@property (nonatomic, assign) NSInteger microphoneRequestCount;
@end


@implementation SPPermissionRoutingSpy

- (void)checkPermissionsRequestingMicrophone:(BOOL)requestMicrophone
                                  completion:(SPPermissionCheckCompletion)completion {
    self.startupRequestedMicrophone = requestMicrophone;
}

- (void)requestMicrophonePermissionWithCompletion:(void (^)(BOOL granted))completion {
    self.microphoneRequestCount += 1;
    completion(YES);
}

@end


@interface SPDeliverySeamAppDelegate : SPAppDelegate
@property (nonatomic, strong) NSMutableArray<NSString *> *deliveredTexts;
@end


@implementation SPDeliverySeamAppDelegate

- (instancetype)init {
    self = [super init];
    if (self) _deliveredTexts = [NSMutableArray array];
    return self;
}

- (void)deliverFinalText:(NSString *)text {
    [self.deliveredTexts addObject:text];
}

@end


@interface SPAppDelegate (LogicTests)
- (void)checkStartupPermissions;
- (void)applyChatStickInputSource:(SPChatStickInputSource)source;
- (void)deliverFinalText:(NSString *)text;
@end

@interface SPMacLinkFrame (AppDelegateLogicTests)
@property (nonatomic, readwrite) uint8_t version;
@property (nonatomic, readwrite) SPMacLinkFrameType type;
@property (nonatomic, readwrite) uint16_t flags;
@property (nonatomic, readwrite) uint32_t sessionID;
@property (nonatomic, readwrite) NSData *payload;
@end

@interface SPAppDelegateSessionStateTestProxy : NSObject
@property (nonatomic, copy) NSString *sessionState;
@property (nonatomic, assign) BOOL hasPendingConfigReload;
@property (nonatomic, assign) NSInteger reloadCount;
- (void)reloadConfigAndApplyHotkey;
- (void)reloadConfigAndApplyHotkeyIfSafe;
- (void)applyDeferredConfigReloadIfNeeded;
@end

static BOOL sessionStateAllowsConfigReloadForTest(NSString *state) {
    if (state.length == 0) return YES;
    return [state isEqualToString:@"idle"] ||
           [state isEqualToString:@"completed"] ||
           [state isEqualToString:@"failed"] ||
           [state isEqualToString:@"error"];
}

@implementation SPAppDelegateSessionStateTestProxy

- (void)reloadConfigAndApplyHotkey {
    self.reloadCount += 1;
}

- (void)reloadConfigAndApplyHotkeyIfSafe {
    if (!sessionStateAllowsConfigReloadForTest(self.sessionState)) {
        self.hasPendingConfigReload = YES;
        return;
    }

    self.hasPendingConfigReload = NO;
    [self reloadConfigAndApplyHotkey];
}

- (void)applyDeferredConfigReloadIfNeeded {
    if (!self.hasPendingConfigReload) return;
    if (!sessionStateAllowsConfigReloadForTest(self.sessionState)) return;

    self.hasPendingConfigReload = NO;
    [self reloadConfigAndApplyHotkey];
}

@end

@interface SPHotkeyMonitorTestDelegate : NSObject <SPHotkeyMonitorDelegate>
@property (nonatomic, assign) NSInteger holdStartCount;
@property (nonatomic, assign) NSInteger holdEndCount;
@property (nonatomic, assign) NSInteger tapStartCount;
@property (nonatomic, assign) NSInteger tapEndCount;
@property (nonatomic, assign) NSInteger triggerBeginCount;
@property (nonatomic, assign) NSInteger triggerCancelCount;
@end

@implementation SPHotkeyMonitorTestDelegate

- (void)hotkeyMonitorDidBeginTrigger {
    self.triggerBeginCount += 1;
}

- (void)hotkeyMonitorDidCancelTrigger {
    self.triggerCancelCount += 1;
}

- (void)hotkeyMonitorDidDetectHoldStart {
    self.holdStartCount += 1;
}

- (void)hotkeyMonitorDidDetectHoldEnd {
    self.holdEndCount += 1;
}

- (void)hotkeyMonitorDidDetectTapStart {
    self.tapStartCount += 1;
}

- (void)hotkeyMonitorDidDetectTapEnd {
    self.tapEndCount += 1;
}

@end

@interface SPHotkeyMonitor (Tests)
- (void)handleTriggerDown;
- (void)handleTriggerUp;
- (void)holdTimerFired;
- (void)doubleTapTimerFired;
- (void)cancelDoubleTapCandidateForInterveningInput;
- (BOOL)handleNSEvent:(NSEvent *)event;
- (void)scheduleModifierRelease;
- (void)setRunning:(BOOL)running;
- (void)setTriggerDown:(BOOL)triggerDown;
- (NSUInteger)currentModifierFlags;
@end

static NSUInteger SPStubbedCurrentModifierFlags = 0;
static BOOL SPInstalledCurrentModifierFlagsStub = NO;

static NSUInteger SPCurrentModifierFlagsStub(id self, SEL _cmd) {
    return SPStubbedCurrentModifierFlags;
}

static void SPInstallCurrentModifierFlagsStub(void) {
    if (SPInstalledCurrentModifierFlagsStub) return;
    class_replaceMethod([SPHotkeyMonitor class],
                        @selector(currentModifierFlags),
                        (IMP)SPCurrentModifierFlagsStub,
                        "Q@:");
    SPInstalledCurrentModifierFlagsStub = YES;
}

@interface SPAppDelegateLogicTests : XCTestCase
@end

@implementation SPAppDelegateLogicTests

- (SPMacLinkFrame *)chatStickFrame:(SPMacLinkFrameType)type payload:(NSData *)payload {
    SPMacLinkFrame *frame = [SPMacLinkFrame new];
    frame.version = 1;
    frame.type = type;
    frame.sessionID = 7;
    frame.payload = payload ?: NSData.data;
    return frame;
}

- (void)testChatStickSourceRoutesSessionWithoutLocalCapture {
    SPChatStickInputRouterRecorder *recorder = [SPChatStickInputRouterRecorder new];
    SPChatStickInputRouter *router = [SPChatStickInputRouter new];
    router.delegate = recorder;
    router.inputSource = SPChatStickInputSourceChatStick;
    const uint8_t audioBytes[] = {0, 0, 0, 3, 0x12, 0x34};

    [router handleFrame:[self chatStickFrame:SPMacLinkFrameTypeStart payload:nil]];
    [router handleFrame:[self chatStickFrame:SPMacLinkFrameTypeAudio
                                         payload:[NSData dataWithBytes:audioBytes length:sizeof(audioBytes)]]];
    [router handleFrame:[self chatStickFrame:SPMacLinkFrameTypeStop payload:nil]];

    XCTAssertFalse(router.acceptsLocalCapture);
    XCTAssertEqualObjects(recorder.events, (@[@"begin", @"audio", @"end"]));
    XCTAssertEqualObjects(recorder.audio, [NSData dataWithBytes:audioBytes + 4 length:2]);
    XCTAssertFalse(router.sessionActive);
}

- (void)testChatStickDisconnectCancelsActiveSession {
    SPChatStickInputRouterRecorder *recorder = [SPChatStickInputRouterRecorder new];
    SPChatStickInputRouter *router = [SPChatStickInputRouter new];
    router.delegate = recorder;
    router.inputSource = SPChatStickInputSourceChatStick;

    [router handleFrame:[self chatStickFrame:SPMacLinkFrameTypeStart payload:nil]];
    [router handleDisconnect];

    XCTAssertEqualObjects(recorder.events, (@[@"begin", @"cancel"]));
    XCTAssertFalse(router.sessionActive);
}

- (void)testChatStickTextUsesFinalTextDeliveryCallback {
    SPChatStickInputRouterRecorder *recorder = [SPChatStickInputRouterRecorder new];
    SPChatStickInputRouter *router = [SPChatStickInputRouter new];
    router.delegate = recorder;
    router.inputSource = SPChatStickInputSourceChatStick;

    [router handleFrame:[self chatStickFrame:SPMacLinkFrameTypeTextUTF8
                                         payload:[@"same delivery" dataUsingEncoding:NSUTF8StringEncoding]]];

    XCTAssertEqualObjects(recorder.events, (@[@"deliver"]));
    XCTAssertEqualObjects(recorder.text, @"same delivery");
}

- (void)testAppDelegateRoutesChatStickSessionThroughRustBridgeInOrder {
    SPAppDelegate *delegate = [SPAppDelegate new];
    SPRustBridgeRoutingSpy *bridge = [SPRustBridgeRoutingSpy new];
    SPChatStickInputRouter *router = [SPChatStickInputRouter new];
    router.inputSource = SPChatStickInputSourceChatStick;
    router.delegate = delegate;
    delegate.rustBridge = bridge;
    delegate.chatStickInputRouter = router;
    const uint8_t payload[] = {0, 0, 0, 1, 0x34, 0x12};

    [router handleFrame:[self chatStickFrame:SPMacLinkFrameTypeStart payload:nil]];
    [router handleFrame:[self chatStickFrame:SPMacLinkFrameTypeAudio
                                         payload:[NSData dataWithBytes:payload length:sizeof(payload)]]];
    [router handleFrame:[self chatStickFrame:SPMacLinkFrameTypeStop payload:nil]];

    XCTAssertEqualObjects(bridge.events, (@[@"begin", @"audio", @"end"]));
    XCTAssertEqualObjects(bridge.audio, [NSData dataWithBytes:payload + 4 length:2]);
}

- (void)testAppDelegateSuppressesEveryLocalCaptureHotkeyPathForChatStickSource {
    SPAppDelegate *delegate = [SPAppDelegate new];
    SPAudioCaptureRoutingSpy *audio = [SPAudioCaptureRoutingSpy new];
    SPChatStickInputRouter *router = [SPChatStickInputRouter new];
    router.inputSource = SPChatStickInputSourceChatStick;
    delegate.audioCaptureManager = audio;
    delegate.chatStickInputRouter = router;

    [delegate hotkeyMonitorDidBeginTrigger];
    [delegate hotkeyMonitorDidCancelTrigger];
    [delegate hotkeyMonitorDidDetectHoldStart];
    [delegate hotkeyMonitorDidDetectHoldEnd];
    [delegate hotkeyMonitorDidDetectTapStart];
    [delegate hotkeyMonitorDidDetectTapEnd];

    XCTAssertEqual(audio.localCaptureTouchCount, 0);
}

- (void)testAppDelegateRoutesDeviceTextAndAsrTextThroughSameDeliverySeam {
    SPDeliverySeamAppDelegate *delegate = [SPDeliverySeamAppDelegate new];

    [delegate chatStickInputRouter:nil deliverFinalText:@"device text"];
    [delegate rustBridgeDidReceiveFinalText:@"asr text"];

    XCTAssertEqualObjects(delegate.deliveredTexts, (@[@"device text", @"asr text"]));
}

- (void)testAppDelegateStartupDoesNotRequestMicrophoneForChatStickSource {
    SPAppDelegate *delegate = [SPAppDelegate new];
    SPPermissionRoutingSpy *permissions = [SPPermissionRoutingSpy new];
    SPChatStickInputRouter *router = [SPChatStickInputRouter new];
    router.inputSource = SPChatStickInputSourceChatStick;
    delegate.permissionManager = permissions;
    delegate.chatStickInputRouter = router;

    [delegate checkStartupPermissions];

    XCTAssertFalse(permissions.startupRequestedMicrophone);
}

- (void)testAppDelegateRequestsMicrophoneWhenSwitchingToLocalSource {
    SPAppDelegate *delegate = [SPAppDelegate new];
    SPPermissionRoutingSpy *permissions = [SPPermissionRoutingSpy new];
    SPChatStickInputRouter *router = [SPChatStickInputRouter new];
    router.inputSource = SPChatStickInputSourceChatStick;
    delegate.permissionManager = permissions;
    delegate.chatStickInputRouter = router;

    [delegate applyChatStickInputSource:SPChatStickInputSourceMacMicrophone];

    XCTAssertEqual(permissions.microphoneRequestCount, 1);
}

- (void)testAppDelegateSourceSwitchCancelsActiveChatStickSessionOnce {
    SPAppDelegate *delegate = [SPAppDelegate new];
    SPRustBridgeRoutingSpy *bridge = [SPRustBridgeRoutingSpy new];
    SPChatStickInputRouter *router = [SPChatStickInputRouter new];
    router.inputSource = SPChatStickInputSourceChatStick;
    router.delegate = delegate;
    delegate.rustBridge = bridge;
    delegate.chatStickInputRouter = router;

    [router handleFrame:[self chatStickFrame:SPMacLinkFrameTypeStart payload:nil]];
    [delegate applyChatStickInputSource:SPChatStickInputSourceMacMicrophone];

    XCTAssertEqual(bridge.cancelCount, 1);
}

- (void)testTriggerDownBeginsAudioBeforeHoldClassification {
    SPHotkeyMonitorTestDelegate *delegate = [SPHotkeyMonitorTestDelegate new];
    SPHotkeyMonitor *monitor = [[SPHotkeyMonitor alloc] initWithDelegate:delegate];
    [monitor setRunning:YES];
    monitor.triggerMode = SPHotkeyTriggerModeHold;

    [monitor handleTriggerDown];

    XCTAssertEqual(delegate.triggerBeginCount, 1);
    XCTAssertEqual(delegate.holdStartCount, 0);
}

- (void)testIgnoredShortHoldGestureCancelsEarlyAudio {
    SPHotkeyMonitorTestDelegate *delegate = [SPHotkeyMonitorTestDelegate new];
    SPHotkeyMonitor *monitor = [[SPHotkeyMonitor alloc] initWithDelegate:delegate];
    [monitor setRunning:YES];
    monitor.triggerMode = SPHotkeyTriggerModeHold;

    [monitor handleTriggerDown];
    [monitor handleTriggerUp];

    XCTAssertEqual(delegate.triggerBeginCount, 1);
    XCTAssertEqual(delegate.triggerCancelCount, 1);
    XCTAssertEqual(delegate.holdStartCount, 0);
}

- (void)testModifierShortReleaseCancelsBeforeHoldTimerFires {
    SPHotkeyMonitorTestDelegate *delegate = [SPHotkeyMonitorTestDelegate new];
    SPHotkeyMonitor *monitor = [[SPHotkeyMonitor alloc] initWithDelegate:delegate];
    [monitor setRunning:YES];
    monitor.triggerMode = SPHotkeyTriggerModeHold;

    [monitor setTriggerDown:YES];
    [monitor handleTriggerDown];
    [monitor setTriggerDown:NO];
    [monitor scheduleModifierRelease];
    [monitor holdTimerFired];

    XCTAssertEqual(delegate.triggerCancelCount, 1);
    XCTAssertEqual(delegate.holdStartCount, 0);
}

- (void)testDefersReloadDuringActiveSession {
    SPAppDelegateSessionStateTestProxy *proxy = [SPAppDelegateSessionStateTestProxy new];
    proxy.sessionState = @"recording_hold";

    [proxy reloadConfigAndApplyHotkeyIfSafe];

    XCTAssertTrue(proxy.hasPendingConfigReload);
    XCTAssertEqual(proxy.reloadCount, 0);
}

- (void)testAppliesDeferredReloadOnceIdle {
    SPAppDelegateSessionStateTestProxy *proxy = [SPAppDelegateSessionStateTestProxy new];
    proxy.sessionState = @"recording_toggle";

    [proxy reloadConfigAndApplyHotkeyIfSafe];
    XCTAssertTrue(proxy.hasPendingConfigReload);
    XCTAssertEqual(proxy.reloadCount, 0);

    proxy.sessionState = @"idle";
    [proxy applyDeferredConfigReloadIfNeeded];

    XCTAssertFalse(proxy.hasPendingConfigReload);
    XCTAssertEqual(proxy.reloadCount, 1);
}

- (void)testIdleReloadDoesNotDefer {
    SPAppDelegateSessionStateTestProxy *proxy = [SPAppDelegateSessionStateTestProxy new];
    proxy.sessionState = @"idle";

    [proxy reloadConfigAndApplyHotkeyIfSafe];

    XCTAssertFalse(proxy.hasPendingConfigReload);
    XCTAssertEqual(proxy.reloadCount, 1);
}

- (void)testModifierReleaseDebounceDoesNotEndHoldWhileModifierStillDown {
    SPInstallCurrentModifierFlagsStub();

    SPHotkeyMonitorTestDelegate *delegate = [SPHotkeyMonitorTestDelegate new];
    SPHotkeyMonitor *monitor = [[SPHotkeyMonitor alloc] initWithDelegate:delegate];
    [monitor setRunning:YES];
    monitor.triggerMode = SPHotkeyTriggerModeHold;
    SPStubbedCurrentModifierFlags = monitor.targetModifierFlag;

    [monitor setTriggerDown:YES];
    [monitor handleTriggerDown];
    [monitor holdTimerFired];

    [monitor setTriggerDown:NO];
    [monitor scheduleModifierRelease];

    XCTestExpectation *expectation = [self expectationWithDescription:@"release verification window"];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        XCTAssertEqual(delegate.holdStartCount, 1);
        XCTAssertEqual(delegate.holdEndCount, 0);
        [expectation fulfill];
    });

    [self waitForExpectations:@[expectation] timeout:1.0];
}

- (void)testModifierReleaseDebounceIgnoresBriefFalseRelease {
    SPInstallCurrentModifierFlagsStub();

    SPHotkeyMonitorTestDelegate *delegate = [SPHotkeyMonitorTestDelegate new];
    SPHotkeyMonitor *monitor = [[SPHotkeyMonitor alloc] initWithDelegate:delegate];
    [monitor setRunning:YES];
    monitor.triggerMode = SPHotkeyTriggerModeHold;
    SPStubbedCurrentModifierFlags = 0;

    [monitor setTriggerDown:YES];
    [monitor handleTriggerDown];
    [monitor holdTimerFired];

    [monitor setTriggerDown:NO];
    [monitor scheduleModifierRelease];

    XCTestExpectation *expectation = [self expectationWithDescription:@"release debounce window"];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.25 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        SPStubbedCurrentModifierFlags = monitor.targetModifierFlag;
        [monitor setTriggerDown:YES];
        [monitor handleTriggerDown];
    });
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.55 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        XCTAssertEqual(delegate.holdStartCount, 1);
        XCTAssertEqual(delegate.holdEndCount, 0);
        [expectation fulfill];
    });

    [self waitForExpectations:@[expectation] timeout:1.0];
}

- (void)testModifierReleaseDebounceEndsHoldWhenReleasePersists {
    SPInstallCurrentModifierFlagsStub();

    SPHotkeyMonitorTestDelegate *delegate = [SPHotkeyMonitorTestDelegate new];
    SPHotkeyMonitor *monitor = [[SPHotkeyMonitor alloc] initWithDelegate:delegate];
    [monitor setRunning:YES];
    monitor.triggerMode = SPHotkeyTriggerModeHold;
    SPStubbedCurrentModifierFlags = 0;

    [monitor setTriggerDown:YES];
    [monitor handleTriggerDown];
    [monitor holdTimerFired];

    [monitor setTriggerDown:NO];
    [monitor scheduleModifierRelease];

    XCTestExpectation *expectation = [self expectationWithDescription:@"release debounce fires"];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        XCTAssertEqual(delegate.holdStartCount, 1);
        XCTAssertEqual(delegate.holdEndCount, 1);
        [expectation fulfill];
    });

    [self waitForExpectations:@[expectation] timeout:1.0];
}

- (void)testToggleModeDoesNotEnterHoldFlowAfterLongPress {
    SPHotkeyMonitorTestDelegate *delegate = [SPHotkeyMonitorTestDelegate new];
    SPHotkeyMonitor *monitor = [[SPHotkeyMonitor alloc] initWithDelegate:delegate];
    [monitor setRunning:YES];
    monitor.triggerMode = SPHotkeyTriggerModeToggle;

    [monitor setTriggerDown:YES];
    [monitor handleTriggerDown];
    [monitor holdTimerFired];

    XCTAssertEqual(delegate.holdStartCount, 0);
    XCTAssertEqual(delegate.tapStartCount, 0);

    [monitor setTriggerDown:NO];
    [monitor handleTriggerUp];

    XCTAssertEqual(delegate.holdStartCount, 0);
    XCTAssertEqual(delegate.holdEndCount, 0);
    XCTAssertEqual(delegate.tapStartCount, 1);
    XCTAssertEqual(delegate.tapEndCount, 0);
}

- (void)testDoubleTapModeWaitsForSecondTapBeforeStarting {
    SPHotkeyMonitorTestDelegate *delegate = [SPHotkeyMonitorTestDelegate new];
    SPHotkeyMonitor *monitor = [[SPHotkeyMonitor alloc] initWithDelegate:delegate];
    [monitor setRunning:YES];
    monitor.triggerMode = SPHotkeyTriggerModeDoubleTap;

    [monitor handleTriggerDown];
    [monitor handleTriggerUp];

    XCTAssertEqual(delegate.triggerBeginCount, 0);
    XCTAssertEqual(delegate.tapStartCount, 0);

    [monitor doubleTapTimerFired];
    [monitor handleTriggerDown];
    [monitor handleTriggerUp];

    XCTAssertEqual(delegate.triggerBeginCount, 0);
    XCTAssertEqual(delegate.tapStartCount, 0);
}

- (void)testDoubleTapModeStartsOnSecondTapAndStopsOnNextSingleTap {
    SPHotkeyMonitorTestDelegate *delegate = [SPHotkeyMonitorTestDelegate new];
    SPHotkeyMonitor *monitor = [[SPHotkeyMonitor alloc] initWithDelegate:delegate];
    [monitor setRunning:YES];
    monitor.triggerMode = SPHotkeyTriggerModeDoubleTap;

    [monitor handleTriggerDown];
    [monitor handleTriggerUp];
    [monitor handleTriggerDown];

    XCTAssertEqual(delegate.triggerBeginCount, 1);
    XCTAssertEqual(delegate.tapStartCount, 0);

    [monitor handleTriggerUp];

    XCTAssertEqual(delegate.tapStartCount, 1);
    XCTAssertEqual(delegate.tapEndCount, 0);

    [monitor handleTriggerDown];

    XCTAssertEqual(delegate.tapEndCount, 0);

    [monitor handleTriggerUp];

    XCTAssertEqual(delegate.tapStartCount, 1);
    XCTAssertEqual(delegate.tapEndCount, 1);
}

- (void)testDoubleTapModeDoesNotStopRecordingForCommandShortcut {
    SPHotkeyMonitorTestDelegate *delegate = [SPHotkeyMonitorTestDelegate new];
    SPHotkeyMonitor *monitor = [[SPHotkeyMonitor alloc] initWithDelegate:delegate];
    [monitor setRunning:YES];
    monitor.triggerMode = SPHotkeyTriggerModeDoubleTap;

    [monitor handleTriggerDown];
    [monitor handleTriggerUp];
    [monitor handleTriggerDown];
    [monitor handleTriggerUp];
    XCTAssertEqual(delegate.tapStartCount, 1);

    [monitor handleTriggerDown];
    NSEvent *commandC = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                         location:NSZeroPoint
                                    modifierFlags:NSEventModifierFlagCommand
                                        timestamp:0
                                     windowNumber:0
                                          context:nil
                                       characters:@"c"
                      charactersIgnoringModifiers:@"c"
                                         isARepeat:NO
                                           keyCode:8];
    [monitor handleNSEvent:commandC];
    [monitor handleTriggerUp];

    XCTAssertEqual(delegate.tapEndCount, 0);

    [monitor handleTriggerDown];
    [monitor handleTriggerUp];

    XCTAssertEqual(delegate.tapEndCount, 1);
}

- (void)testDoubleTapModeCancelsCandidateWhenAnotherKeyIsPressed {
    SPHotkeyMonitorTestDelegate *delegate = [SPHotkeyMonitorTestDelegate new];
    SPHotkeyMonitor *monitor = [[SPHotkeyMonitor alloc] initWithDelegate:delegate];
    [monitor setRunning:YES];
    monitor.triggerMode = SPHotkeyTriggerModeDoubleTap;

    [monitor handleTriggerDown];
    [monitor cancelDoubleTapCandidateForInterveningInput];
    [monitor handleTriggerUp];
    [monitor handleTriggerDown];
    [monitor handleTriggerUp];

    XCTAssertEqual(delegate.triggerBeginCount, 0);
    XCTAssertEqual(delegate.triggerCancelCount, 0);
    XCTAssertEqual(delegate.tapStartCount, 0);
}

- (void)testDoubleTapModeCancelsPreCaptureIfSecondTapBecomesShortcut {
    SPHotkeyMonitorTestDelegate *delegate = [SPHotkeyMonitorTestDelegate new];
    SPHotkeyMonitor *monitor = [[SPHotkeyMonitor alloc] initWithDelegate:delegate];
    [monitor setRunning:YES];
    monitor.triggerMode = SPHotkeyTriggerModeDoubleTap;

    [monitor handleTriggerDown];
    [monitor handleTriggerUp];
    [monitor handleTriggerDown];
    [monitor cancelDoubleTapCandidateForInterveningInput];

    XCTAssertEqual(delegate.triggerBeginCount, 1);
    XCTAssertEqual(delegate.triggerCancelCount, 1);
    XCTAssertEqual(delegate.tapStartCount, 0);
}

@end
