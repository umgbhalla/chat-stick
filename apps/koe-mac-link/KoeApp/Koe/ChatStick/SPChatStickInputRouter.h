#import <Foundation/Foundation.h>
#import "SPMacLinkProtocol.h"

typedef NS_ENUM(NSInteger, SPChatStickInputSource) {
    SPChatStickInputSourceMacMicrophone,
    SPChatStickInputSourceChatStick,
};

typedef NS_ENUM(NSInteger, SPChatStickDeliveryMode) {
    SPChatStickDeliveryModePasteAutomatically,
    SPChatStickDeliveryModeCopyOnly,
};

FOUNDATION_EXPORT NSString *const SPChatStickInputSourceDefaultsKey;
FOUNDATION_EXPORT NSString *const SPChatStickDeliveryModeDefaultsKey;

FOUNDATION_EXPORT SPChatStickInputSource SPChatStickSavedInputSource(void);
FOUNDATION_EXPORT void SPChatStickSaveInputSource(SPChatStickInputSource source);
FOUNDATION_EXPORT SPChatStickDeliveryMode SPChatStickSavedDeliveryMode(void);
FOUNDATION_EXPORT void SPChatStickSaveDeliveryMode(SPChatStickDeliveryMode mode);

@class SPChatStickInputRouter;

@protocol SPChatStickInputRouterDelegate <NSObject>
- (BOOL)chatStickInputRouterBeginSession:(SPChatStickInputRouter *)router;
- (void)chatStickInputRouter:(SPChatStickInputRouter *)router pushAudio:(NSData *)audio;
- (void)chatStickInputRouterEndSession:(SPChatStickInputRouter *)router;
- (void)chatStickInputRouterCancelSession:(SPChatStickInputRouter *)router;
- (void)chatStickInputRouter:(SPChatStickInputRouter *)router deliverFinalText:(NSString *)text;
@end

@interface SPChatStickInputRouter : NSObject
@property (nonatomic, weak) id<SPChatStickInputRouterDelegate> delegate;
@property (nonatomic) SPChatStickInputSource inputSource;
@property (nonatomic, readonly) BOOL acceptsLocalCapture;
@property (nonatomic, readonly, getter=isSessionActive) BOOL sessionActive;
- (void)handleFrame:(SPMacLinkFrame *)frame;
- (void)handleDisconnect;
@end
