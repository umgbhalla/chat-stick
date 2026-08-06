#import <XCTest/XCTest.h>
#import "SPChatStickLinkManager.h"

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

@end
