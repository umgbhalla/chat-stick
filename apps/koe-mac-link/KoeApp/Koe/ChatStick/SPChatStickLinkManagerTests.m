#import <XCTest/XCTest.h>
#import <CoreBluetooth/CoreBluetooth.h>
#import "SPChatStickLinkManager.h"

@interface SPChatStickLinkManager (Tests)
- (void)setLinkState:(SPMacLinkState)state;
- (void)selectTransportWithWiFi:(BOOL)wifiAuthenticated;
- (void)deliverFrame:(SPMacLinkFrame *)frame;
- (void)handleActiveTransportFailure;
- (void)centralManager:(CBCentralManager *)central
 didDiscoverPeripheral:(CBPeripheral *)peripheral
     advertisementData:(NSDictionary<NSString *, id> *)advertisementData
                  RSSI:(NSNumber *)RSSI;
@end

@interface SPTestPeripheral : NSObject
@property (nonatomic, copy) NSString *name;
@property (nonatomic, weak) id delegate;
@end

@implementation SPTestPeripheral
@end

@interface SPLinkDelegateRecorder : NSObject <SPChatStickLinkManagerDelegate>
@property (nonatomic) NSUInteger stateChanges;
@property (nonatomic) NSUInteger transportChanges;
@property (nonatomic) NSUInteger cancellations;
@property (nonatomic) NSUInteger receivedFrames;
@property (nonatomic) SPMacLinkState lastState;
@property (nonatomic) SPMacLinkTransport lastTransport;
@end

@implementation SPLinkDelegateRecorder

- (void)chatStickLinkManager:(SPChatStickLinkManager *)manager didChangeState:(SPMacLinkState)state {
    self.stateChanges++;
    self.lastState = state;
}

- (void)chatStickLinkManager:(SPChatStickLinkManager *)manager didChangeTransport:(SPMacLinkTransport)transport {
    self.transportChanges++;
    self.lastTransport = transport;
}

- (void)chatStickLinkManager:(SPChatStickLinkManager *)manager didReceiveFrame:(SPMacLinkFrame *)frame {
    self.receivedFrames++;
}

- (void)chatStickLinkManagerDidCancelSession:(SPChatStickLinkManager *)manager {
    self.cancellations++;
}

@end

@interface SPChatStickLinkManagerTests : XCTestCase
@end

@implementation SPChatStickLinkManagerTests

- (void)testPreferredTransportUsesAuthenticatedWiFiThenBluetooth {
    XCTAssertEqual(SPMacLinkPreferredTransport(YES, YES), SPMacLinkTransportWiFi);
    XCTAssertEqual(SPMacLinkPreferredTransport(NO, YES), SPMacLinkTransportBluetooth);
    XCTAssertEqual(SPMacLinkPreferredTransport(NO, NO), SPMacLinkTransportNone);
}

- (void)testDisconnectClearsTransportAndCancelsOpenSessionOnce {
    SPMacLinkSessionCore *core = [SPMacLinkSessionCore new];
    [core selectPreferredTransportWithAuthenticatedWiFi:YES bluetoothReady:YES];
    [core beginSession];

    NSUInteger cancellationCount = 0;
    cancellationCount += [core disconnect];
    cancellationCount += [core disconnect];

    XCTAssertEqual(core.transport, SPMacLinkTransportNone);
    XCTAssertFalse(core.sessionOpen);
    XCTAssertEqual(cancellationCount, 1u);
}

- (void)testTransportDoesNotChangeDuringSession {
    SPMacLinkSessionCore *core = [SPMacLinkSessionCore new];
    [core selectPreferredTransportWithAuthenticatedWiFi:YES bluetoothReady:YES];
    [core beginSession];

    [core selectPreferredTransportWithAuthenticatedWiFi:NO bluetoothReady:YES];

    XCTAssertEqual(core.transport, SPMacLinkTransportWiFi);
}

- (SPMacLinkFrame *)frameWithType:(SPMacLinkFrameType)type {
    SPMacLinkFrame *frame = [SPMacLinkFrame new];
    [frame setValue:@(type) forKey:@"type"];
    [frame setValue:NSData.data forKey:@"payload"];
    return frame;
}

- (void)testManagerRejectsStaleDiscoveryAfterStop {
    SPChatStickLinkManager *manager = [SPChatStickLinkManager new];
    SPLinkDelegateRecorder *recorder = [SPLinkDelegateRecorder new];
    manager.delegate = recorder;
    [manager setLinkState:SPMacLinkStateConnecting];
    [manager stop];
    NSUInteger stateChangesAtStop = recorder.stateChanges;

    SPTestPeripheral *stale = [SPTestPeripheral new];
    stale.name = @"Stale Chat Stick";
    [manager centralManager:nil
      didDiscoverPeripheral:(CBPeripheral *)stale
          advertisementData:@{}
                       RSSI:@0];

    XCTAssertEqual(manager.state, SPMacLinkStateStopped);
    XCTAssertNil(manager.deviceName);
    XCTAssertEqual(recorder.stateChanges, stateChangesAtStop);
    XCTAssertEqual(recorder.lastState, SPMacLinkStateStopped);
}

- (void)testManagerGatesWiFiAndQuarantinesFailedSessionUntilFreshStart {
    SPChatStickLinkManager *manager = [SPChatStickLinkManager new];
    SPLinkDelegateRecorder *recorder = [SPLinkDelegateRecorder new];
    manager.delegate = recorder;

    [manager selectTransportWithWiFi:NO];
    XCTAssertEqual(manager.transport, SPMacLinkTransportNone);
    XCTAssertEqual(recorder.transportChanges, 0u);

    [manager selectTransportWithWiFi:YES];
    XCTAssertEqual(manager.transport, SPMacLinkTransportWiFi);
    XCTAssertEqual(recorder.transportChanges, 1u);
    XCTAssertEqual(recorder.lastTransport, SPMacLinkTransportWiFi);

    [manager deliverFrame:[self frameWithType:SPMacLinkFrameTypeStart]];
    [manager handleActiveTransportFailure];
    [manager handleActiveTransportFailure];
    [manager deliverFrame:[self frameWithType:SPMacLinkFrameTypeAudio]];
    [manager deliverFrame:[self frameWithType:SPMacLinkFrameTypeStop]];

    XCTAssertEqual(recorder.cancellations, 1u);
    XCTAssertEqual(recorder.receivedFrames, 1u);

    [manager deliverFrame:[self frameWithType:SPMacLinkFrameTypeStart]];
    [manager deliverFrame:[self frameWithType:SPMacLinkFrameTypeAudio]];
    XCTAssertEqual(recorder.receivedFrames, 3u);
}

@end
