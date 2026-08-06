#import <XCTest/XCTest.h>
#import "SPMacLinkProtocol.h"

@interface SPMacLinkProtocolTests : XCTestCase
@end

@implementation SPMacLinkProtocolTests

- (NSData *)wireFrameWithVersion:(uint8_t)version
                            type:(uint8_t)type
                           flags:(uint16_t)flags
                       sessionID:(uint32_t)sessionID
                         payload:(NSData *)payload {
    uint32_t length = (uint32_t)(8 + payload.length);
    uint8_t header[] = {
        (uint8_t)(length >> 24), (uint8_t)(length >> 16), (uint8_t)(length >> 8), (uint8_t)length,
        version, type, (uint8_t)(flags >> 8), (uint8_t)flags,
        (uint8_t)(sessionID >> 24), (uint8_t)(sessionID >> 16),
        (uint8_t)(sessionID >> 8), (uint8_t)sessionID,
    };
    NSMutableData *wire = [NSMutableData dataWithBytes:header length:sizeof(header)];
    [wire appendData:payload];
    return wire;
}

- (NSData *)audioPayloadForSequence:(uint32_t)sequence {
    uint8_t bytes[] = {
        (uint8_t)(sequence >> 24), (uint8_t)(sequence >> 16),
        (uint8_t)(sequence >> 8), (uint8_t)sequence, 0x00, 0x01,
    };
    return [NSData dataWithBytes:bytes length:sizeof(bytes)];
}

- (void)testDecodesFrameSplitAcrossAppends {
    NSData *wire = [self wireFrameWithVersion:1 type:SPMacLinkFrameTypeStart flags:0 sessionID:42 payload:NSData.data];
    SPMacLinkStreamDecoder *decoder = [SPMacLinkStreamDecoder new];
    NSError *error = nil;

    NSArray<SPMacLinkFrame *> *first = [decoder appendData:[wire subdataWithRange:NSMakeRange(0, 5)] error:&error];
    XCTAssertNil(error);
    XCTAssertEqual(first.count, 0u);

    NSArray<SPMacLinkFrame *> *second = [decoder appendData:[wire subdataWithRange:NSMakeRange(5, wire.length - 5)] error:&error];
    XCTAssertNil(error);
    XCTAssertEqual(second.count, 1u);
    XCTAssertEqual(second.firstObject.type, SPMacLinkFrameTypeStart);
    XCTAssertEqual(second.firstObject.sessionID, 42u);
}

- (void)testDecodesCoalescedFrames {
    NSData *start = [self wireFrameWithVersion:1 type:SPMacLinkFrameTypeStart flags:7 sessionID:1 payload:NSData.data];
    NSData *stop = [self wireFrameWithVersion:1 type:SPMacLinkFrameTypeStop flags:0 sessionID:1 payload:NSData.data];
    NSMutableData *wire = start.mutableCopy;
    [wire appendData:stop];

    NSError *error = nil;
    NSArray<SPMacLinkFrame *> *frames = [[SPMacLinkStreamDecoder new] appendData:wire error:&error];
    XCTAssertNil(error);
    XCTAssertEqual(frames.count, 2u);
    XCTAssertEqual(frames[0].type, SPMacLinkFrameTypeStart);
    XCTAssertEqual(frames[1].type, SPMacLinkFrameTypeStop);
}

- (void)testRejectsZeroAndOversizedLengths {
    uint8_t zero[] = {0, 0, 0, 0};
    uint8_t oversized[] = {0, 0, 0x10, 1};
    NSError *error = nil;
    XCTAssertNil([[SPMacLinkStreamDecoder new] appendData:[NSData dataWithBytes:zero length:sizeof(zero)] error:&error]);
    XCTAssertNotNil(error);

    error = nil;
    XCTAssertNil([[SPMacLinkStreamDecoder new] appendData:[NSData dataWithBytes:oversized length:sizeof(oversized)] error:&error]);
    XCTAssertNotNil(error);
}

- (void)testRejectsUnknownVersion {
    NSError *error = nil;
    NSData *wire = [self wireFrameWithVersion:2 type:SPMacLinkFrameTypeStart flags:0 sessionID:1 payload:NSData.data];
    XCTAssertNil([[SPMacLinkStreamDecoder new] appendData:wire error:&error]);
    XCTAssertNotNil(error);
}

- (void)testRejectsAudioSequenceGap {
    NSData *first = [self wireFrameWithVersion:1 type:SPMacLinkFrameTypeAudio flags:0 sessionID:9 payload:[self audioPayloadForSequence:0]];
    NSData *gap = [self wireFrameWithVersion:1 type:SPMacLinkFrameTypeAudio flags:0 sessionID:9 payload:[self audioPayloadForSequence:2]];
    SPMacLinkStreamDecoder *decoder = [SPMacLinkStreamDecoder new];
    NSError *error = nil;

    XCTAssertEqual([decoder appendData:first error:&error].count, 1u);
    XCTAssertNil(error);
    XCTAssertNil([decoder appendData:gap error:&error]);
    XCTAssertNotNil(error);
}

@end
