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

- (NSData *)bleFragmentWithFrameID:(uint16_t)frameID
                             offset:(uint16_t)offset
                              total:(uint16_t)total
                            payload:(NSData *)payload {
    uint8_t header[] = {
        (uint8_t)(frameID >> 8), (uint8_t)frameID,
        (uint8_t)(offset >> 8), (uint8_t)offset,
        (uint8_t)(total >> 8), (uint8_t)total,
    };
    NSMutableData *fragment = [NSMutableData dataWithBytes:header length:sizeof(header)];
    [fragment appendData:payload];
    return fragment;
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

- (void)testDecodesLargeCoalescedFramesInOneAppend {
    NSData *payload = [NSMutableData dataWithLength:2500];
    NSData *first = [self wireFrameWithVersion:1 type:SPMacLinkFrameTypeTextUTF8 flags:0 sessionID:1 payload:payload];
    NSData *second = [self wireFrameWithVersion:1 type:SPMacLinkFrameTypeTextUTF8 flags:0 sessionID:2 payload:payload];
    NSMutableData *wire = first.mutableCopy;
    [wire appendData:second];
    XCTAssertGreaterThan(wire.length, 4100u);

    NSError *error = nil;
    NSArray<SPMacLinkFrame *> *frames = [[SPMacLinkStreamDecoder new] appendData:wire error:&error];
    XCTAssertNil(error);
    XCTAssertEqual(frames.count, 2u);
    XCTAssertEqual(frames[0].sessionID, 1u);
    XCTAssertEqual(frames[1].sessionID, 2u);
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

- (void)testAssemblesContiguousBLEFragments {
    NSData *wire = [self wireFrameWithVersion:1 type:SPMacLinkFrameTypeStart flags:0 sessionID:42 payload:NSData.data];
    NSData *logical = [wire subdataWithRange:NSMakeRange(4, wire.length - 4)];
    SPMacLinkFragmentAssembler *assembler = [SPMacLinkFragmentAssembler new];
    NSError *error = nil;

    XCTAssertNil([assembler appendNotification:[self bleFragmentWithFrameID:7
                                                                       offset:0
                                                                        total:(uint16_t)logical.length
                                                                      payload:[logical subdataWithRange:NSMakeRange(0, 4)]]
                                      error:&error]);
    XCTAssertNil(error);
    SPMacLinkFrame *frame = [assembler appendNotification:[self bleFragmentWithFrameID:7
                                                                                   offset:4
                                                                                    total:(uint16_t)logical.length
                                                                                  payload:[logical subdataWithRange:NSMakeRange(4, 4)]]
                                                  error:&error];
    XCTAssertNil(error);
    XCTAssertEqual(frame.type, SPMacLinkFrameTypeStart);
    XCTAssertEqual(frame.sessionID, 42u);
}

- (void)testRejectsOutOfOrderBLEFragmentAndResets {
    NSData *wire = [self wireFrameWithVersion:1 type:SPMacLinkFrameTypeStart flags:0 sessionID:42 payload:NSData.data];
    NSData *logical = [wire subdataWithRange:NSMakeRange(4, wire.length - 4)];
    SPMacLinkFragmentAssembler *assembler = [SPMacLinkFragmentAssembler new];
    NSError *error = nil;

    XCTAssertNil([assembler appendNotification:[self bleFragmentWithFrameID:7
                                                                       offset:0
                                                                        total:(uint16_t)logical.length
                                                                      payload:[logical subdataWithRange:NSMakeRange(0, 4)]]
                                      error:&error]);
    XCTAssertNil([assembler appendNotification:[self bleFragmentWithFrameID:7
                                                                       offset:6
                                                                        total:(uint16_t)logical.length
                                                                      payload:[logical subdataWithRange:NSMakeRange(6, 2)]]
                                      error:&error]);
    XCTAssertNotNil(error);

    error = nil;
    SPMacLinkFrame *frame = [assembler appendNotification:[self bleFragmentWithFrameID:8
                                                                                   offset:0
                                                                                    total:(uint16_t)logical.length
                                                                                  payload:logical]
                                                  error:&error];
    XCTAssertNil(error);
    XCTAssertEqual(frame.type, SPMacLinkFrameTypeStart);
}

- (void)testRejectsOversizedBLETotal {
    uint8_t payload = 0;
    NSError *error = nil;
    NSData *fragment = [self bleFragmentWithFrameID:1
                                              offset:0
                                               total:4097
                                             payload:[NSData dataWithBytes:&payload length:1]];
    XCTAssertNil([[SPMacLinkFragmentAssembler new] appendNotification:fragment error:&error]);
    XCTAssertNotNil(error);
}

@end
