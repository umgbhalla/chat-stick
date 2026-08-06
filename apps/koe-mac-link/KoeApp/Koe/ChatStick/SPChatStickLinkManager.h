#import <Foundation/Foundation.h>
#import "SPMacLinkProtocol.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, SPMacLinkState) {
    SPMacLinkStateStopped,
    SPMacLinkStateDisconnected,
    SPMacLinkStateConnecting,
    SPMacLinkStateConnected,
};

typedef NS_ENUM(NSInteger, SPMacLinkTransport) {
    SPMacLinkTransportNone,
    SPMacLinkTransportBluetooth,
    SPMacLinkTransportWiFi,
};

FOUNDATION_EXPORT SPMacLinkTransport SPMacLinkPreferredTransport(BOOL wifiAuthenticated,
                                                                 BOOL bluetoothReady);

@interface SPMacLinkSessionCore : NSObject
@property (nonatomic, readonly) SPMacLinkTransport transport;
@property (nonatomic, readonly, getter=isSessionOpen) BOOL sessionOpen;
- (void)selectPreferredTransportWithAuthenticatedWiFi:(BOOL)wifiAuthenticated
                                       bluetoothReady:(BOOL)bluetoothReady;
- (void)beginSession;
- (void)endSession;
- (BOOL)disconnect;
@end

@class SPChatStickLinkManager;

@protocol SPChatStickLinkManagerDelegate <NSObject>
- (void)chatStickLinkManager:(SPChatStickLinkManager *)manager didChangeState:(SPMacLinkState)state;
- (void)chatStickLinkManager:(SPChatStickLinkManager *)manager didChangeTransport:(SPMacLinkTransport)transport;
- (void)chatStickLinkManager:(SPChatStickLinkManager *)manager didReceiveFrame:(SPMacLinkFrame *)frame;
- (void)chatStickLinkManagerDidCancelSession:(SPChatStickLinkManager *)manager;
@end

@interface SPChatStickLinkManager : NSObject
@property (nonatomic, weak, nullable) id<SPChatStickLinkManagerDelegate> delegate;
@property (nonatomic, readonly) SPMacLinkState state;
@property (nonatomic, readonly) SPMacLinkTransport transport;
@property (nonatomic, readonly, nullable) NSString *deviceName;
- (void)start;
- (void)stop;
- (void)reconnect;
- (void)forgetDevice;
@end

NS_ASSUME_NONNULL_END
