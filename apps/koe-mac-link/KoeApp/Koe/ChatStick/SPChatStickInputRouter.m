#import "SPChatStickInputRouter.h"

NSString *const SPChatStickInputSourceDefaultsKey = @"SPChatStickInputSource";
NSString *const SPChatStickDeliveryModeDefaultsKey = @"SPChatStickDeliveryMode";

static NSString *const SPChatStickSourceValue = @"chat-stick";
static NSString *const SPChatStickPasteValue = @"paste";
static NSString *const SPChatStickCopyValue = @"copy";

SPChatStickInputSource SPChatStickSavedInputSource(void) {
    NSString *value = [[NSUserDefaults standardUserDefaults] stringForKey:SPChatStickInputSourceDefaultsKey];
    return !value.length || [value isEqualToString:SPChatStickSourceValue]
        ? SPChatStickInputSourceChatStick
        : SPChatStickInputSourceMacMicrophone;
}

void SPChatStickSaveInputSource(SPChatStickInputSource source) {
    [[NSUserDefaults standardUserDefaults]
        setObject:source == SPChatStickInputSourceChatStick ? SPChatStickSourceValue : @"mac-microphone"
           forKey:SPChatStickInputSourceDefaultsKey];
}

SPChatStickDeliveryMode SPChatStickSavedDeliveryMode(void) {
    NSString *value = [[NSUserDefaults standardUserDefaults] stringForKey:SPChatStickDeliveryModeDefaultsKey];
    return [value isEqualToString:SPChatStickCopyValue]
        ? SPChatStickDeliveryModeCopyOnly
        : SPChatStickDeliveryModePasteAutomatically;
}

void SPChatStickSaveDeliveryMode(SPChatStickDeliveryMode mode) {
    [[NSUserDefaults standardUserDefaults]
        setObject:mode == SPChatStickDeliveryModeCopyOnly ? SPChatStickCopyValue : SPChatStickPasteValue
           forKey:SPChatStickDeliveryModeDefaultsKey];
}

@interface SPChatStickInputRouter ()
@property (nonatomic, readwrite, getter=isSessionActive) BOOL sessionActive;
@end

@implementation SPChatStickInputRouter

- (BOOL)acceptsLocalCapture {
    return self.inputSource == SPChatStickInputSourceMacMicrophone;
}

- (void)handleFrame:(SPMacLinkFrame *)frame {
    if (self.inputSource != SPChatStickInputSourceChatStick) return;

    switch (frame.type) {
        case SPMacLinkFrameTypeStart:
            if (self.sessionActive) [self handleDisconnect];
            self.sessionActive = [self.delegate chatStickInputRouterBeginSession:self];
            break;
        case SPMacLinkFrameTypeAudio:
            if (self.sessionActive && frame.payload.length > sizeof(uint32_t)) {
                [self.delegate chatStickInputRouter:self
                                         pushAudio:[frame.payload subdataWithRange:
                                             NSMakeRange(sizeof(uint32_t), frame.payload.length - sizeof(uint32_t))]];
            }
            break;
        case SPMacLinkFrameTypeStop:
            if (self.sessionActive) {
                self.sessionActive = NO;
                [self.delegate chatStickInputRouterEndSession:self];
            }
            break;
        case SPMacLinkFrameTypeCancel:
            [self handleDisconnect];
            break;
        case SPMacLinkFrameTypeTextUTF8: {
            NSString *text = [[NSString alloc] initWithData:frame.payload encoding:NSUTF8StringEncoding];
            if (text.length) [self.delegate chatStickInputRouter:self deliverFinalText:text];
            break;
        }
        case SPMacLinkFrameTypePing:
        case SPMacLinkFrameTypePong:
            break;
    }
}

- (void)handleDisconnect {
    if (!self.sessionActive) return;
    self.sessionActive = NO;
    [self.delegate chatStickInputRouterCancelSession:self];
}

@end
