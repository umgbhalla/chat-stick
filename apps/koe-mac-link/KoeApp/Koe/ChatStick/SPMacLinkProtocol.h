#import <Foundation/Foundation.h>

typedef NS_ENUM(uint8_t, SPMacLinkFrameType) {
    SPMacLinkFrameTypeStart = 1,
    SPMacLinkFrameTypeAudio = 2,
    SPMacLinkFrameTypeStop = 3,
    SPMacLinkFrameTypeCancel = 4,
    SPMacLinkFrameTypeTextUTF8 = 5,
    SPMacLinkFrameTypePing = 6,
    SPMacLinkFrameTypePong = 7,
};

@interface SPMacLinkFrame : NSObject
@property (nonatomic, readonly) uint8_t version;
@property (nonatomic, readonly) SPMacLinkFrameType type;
@property (nonatomic, readonly) uint16_t flags;
@property (nonatomic, readonly) uint32_t sessionID;
@property (nonatomic, readonly) NSData * _Nonnull payload;
@end

@interface SPMacLinkStreamDecoder : NSObject
- (nullable NSArray<SPMacLinkFrame *> *)appendData:(NSData * _Nonnull)data error:(NSError * _Nullable * _Nullable)error;
@end

@interface SPMacLinkFragmentAssembler : NSObject
- (nullable SPMacLinkFrame *)appendNotification:(NSData * _Nonnull)notification error:(NSError * _Nullable * _Nullable)error;
@end
