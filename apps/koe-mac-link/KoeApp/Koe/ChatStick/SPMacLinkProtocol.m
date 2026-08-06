#import "SPMacLinkProtocol.h"

static NSString *const SPMacLinkProtocolErrorDomain = @"SPMacLinkProtocolError";
static const NSUInteger SPMacLinkMinimumFrameLength = 8;
static const NSUInteger SPMacLinkMaximumFrameLength = 4096;
static const NSUInteger SPMacLinkMaximumBufferedLength = 4100;

static uint16_t SPMacLinkReadU16(const uint8_t *bytes) {
    return ((uint16_t)bytes[0] << 8) | bytes[1];
}

static uint32_t SPMacLinkReadU32(const uint8_t *bytes) {
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
           ((uint32_t)bytes[2] << 8) | bytes[3];
}

static BOOL SPMacLinkSetError(NSError **error, NSString *description) {
    if (error) {
        *error = [NSError errorWithDomain:SPMacLinkProtocolErrorDomain
                                      code:1
                                  userInfo:@{NSLocalizedDescriptionKey: description}];
    }
    return NO;
}

@interface SPMacLinkFrame ()
@property (nonatomic, readwrite) uint8_t version;
@property (nonatomic, readwrite) SPMacLinkFrameType type;
@property (nonatomic, readwrite) uint16_t flags;
@property (nonatomic, readwrite) uint32_t sessionID;
@property (nonatomic, readwrite) NSData *payload;
@end

@implementation SPMacLinkFrame
@end

static SPMacLinkFrame *SPMacLinkFrameFromLogicalData(NSData *data,
                                                      BOOL *hasExpectedAudioSequence,
                                                      uint32_t *expectedAudioSequence,
                                                      NSError **error) {
    if (data.length < SPMacLinkMinimumFrameLength || data.length > SPMacLinkMaximumFrameLength) {
        SPMacLinkSetError(error, @"Invalid logical frame length");
        return nil;
    }

    const uint8_t *bytes = data.bytes;
    if (bytes[0] != 1) {
        SPMacLinkSetError(error, @"Unsupported protocol version");
        return nil;
    }

    SPMacLinkFrameType type = (SPMacLinkFrameType)bytes[1];
    NSData *payload = [data subdataWithRange:NSMakeRange(8, data.length - 8)];
    if (type == SPMacLinkFrameTypeAudio) {
        if (payload.length < 4) {
            SPMacLinkSetError(error, @"Audio frame is missing its sequence number");
            return nil;
        }
        uint32_t sequence = SPMacLinkReadU32(payload.bytes);
        if (*hasExpectedAudioSequence && sequence != *expectedAudioSequence) {
            SPMacLinkSetError(error, @"Audio sequence gap");
            return nil;
        }
        *hasExpectedAudioSequence = YES;
        *expectedAudioSequence = sequence + 1;
    } else if (type == SPMacLinkFrameTypeStart) {
        *hasExpectedAudioSequence = NO;
    }

    SPMacLinkFrame *frame = [SPMacLinkFrame new];
    frame.version = bytes[0];
    frame.type = type;
    frame.flags = SPMacLinkReadU16(bytes + 2);
    frame.sessionID = SPMacLinkReadU32(bytes + 4);
    frame.payload = payload;
    return frame;
}

@interface SPMacLinkStreamDecoder ()
@property (nonatomic) NSMutableData *buffer;
@property (nonatomic) BOOL hasExpectedAudioSequence;
@property (nonatomic) uint32_t expectedAudioSequence;
@end

@implementation SPMacLinkStreamDecoder

- (instancetype)init {
    if (self = [super init]) {
        _buffer = [NSMutableData data];
    }
    return self;
}

- (NSArray<SPMacLinkFrame *> *)appendData:(NSData *)data error:(NSError **)error {
    NSMutableArray<SPMacLinkFrame *> *frames = [NSMutableArray array];
    const uint8_t *bytes = data.bytes;
    NSUInteger offset = 0;
    while (offset < data.length) {
        NSUInteger capacity = SPMacLinkMaximumBufferedLength - self.buffer.length;
        NSUInteger chunkLength = MIN(capacity, data.length - offset);
        [self.buffer appendBytes:bytes + offset length:chunkLength];
        offset += chunkLength;

        while (self.buffer.length >= 4) {
            uint32_t length = SPMacLinkReadU32(self.buffer.bytes);
            if (length < SPMacLinkMinimumFrameLength || length > SPMacLinkMaximumFrameLength) {
                [self.buffer setLength:0];
                SPMacLinkSetError(error, @"Invalid TCP frame length");
                return nil;
            }
            if (self.buffer.length < 4 + length) {
                break;
            }

            NSData *logicalFrame = [self.buffer subdataWithRange:NSMakeRange(4, length)];
            SPMacLinkFrame *frame = SPMacLinkFrameFromLogicalData(logicalFrame,
                                                                   &_hasExpectedAudioSequence,
                                                                   &_expectedAudioSequence,
                                                                   error);
            if (!frame) {
                [self.buffer setLength:0];
                return nil;
            }
            [frames addObject:frame];
            [self.buffer replaceBytesInRange:NSMakeRange(0, 4 + length) withBytes:NULL length:0];
        }

        if (self.buffer.length == SPMacLinkMaximumBufferedLength) {
            [self.buffer setLength:0];
            SPMacLinkSetError(error, @"TCP frame buffer exceeded its limit");
            return nil;
        }
    }
    return frames;
}

@end

@interface SPMacLinkFragmentAssembler ()
@property (nonatomic) BOOL hasFragment;
@property (nonatomic) uint16_t frameID;
@property (nonatomic) uint16_t totalLength;
@property (nonatomic) NSMutableData *logicalFrame;
@property (nonatomic) BOOL hasExpectedAudioSequence;
@property (nonatomic) uint32_t expectedAudioSequence;
@end

@implementation SPMacLinkFragmentAssembler

- (SPMacLinkFrame *)appendNotification:(NSData *)notification error:(NSError **)error {
    if (notification.length < 7) {
        SPMacLinkSetError(error, @"BLE fragment is too short");
        return nil;
    }

    const uint8_t *bytes = notification.bytes;
    uint16_t frameID = SPMacLinkReadU16(bytes);
    uint16_t offset = SPMacLinkReadU16(bytes + 2);
    uint16_t totalLength = SPMacLinkReadU16(bytes + 4);
    NSUInteger payloadLength = notification.length - 6;
    if (totalLength < SPMacLinkMinimumFrameLength || totalLength > SPMacLinkMaximumFrameLength ||
        offset > totalLength || payloadLength > totalLength - offset) {
        self.hasFragment = NO;
        self.logicalFrame = nil;
        SPMacLinkSetError(error, @"Invalid BLE fragment bounds");
        return nil;
    }

    if (!self.hasFragment) {
        if (offset != 0) {
            SPMacLinkSetError(error, @"BLE fragment does not start at offset zero");
            return nil;
        }
        self.hasFragment = YES;
        self.frameID = frameID;
        self.totalLength = totalLength;
        self.logicalFrame = [NSMutableData dataWithCapacity:totalLength];
    }

    if (frameID != self.frameID || totalLength != self.totalLength || offset != self.logicalFrame.length) {
        self.hasFragment = NO;
        self.logicalFrame = nil;
        SPMacLinkSetError(error, @"BLE fragments are not contiguous");
        return nil;
    }

    [self.logicalFrame appendBytes:bytes + 6 length:payloadLength];
    if (self.logicalFrame.length < self.totalLength) {
        return nil;
    }

    NSData *completeFrame = self.logicalFrame.copy;
    self.hasFragment = NO;
    self.logicalFrame = nil;
    return SPMacLinkFrameFromLogicalData(completeFrame,
                                         &_hasExpectedAudioSequence,
                                         &_expectedAudioSequence,
                                         error);
}

@end
