#import <Cocoa/Cocoa.h>
#import "SPChatStickInputRouter.h"

@class SPRustBridge;

@protocol SPSetupWizardDelegate <NSObject>
@optional
/// Called after the wizard saves config, so the app can reload.
- (void)setupWizardDidSaveConfig;
- (void)setupWizardDidSelectChatStickInputSource:(SPChatStickInputSource)source;
- (void)setupWizardDidSelectChatStickDeliveryMode:(SPChatStickDeliveryMode)mode;
- (void)setupWizardDidRequestChatStickReconnect;
- (void)setupWizardDidRequestChatStickForget;
- (void)setupWizardDidRequestPasteLastResult;
@end

@interface SPSetupWizardWindowController : NSWindowController

@property (nonatomic, weak) id<SPSetupWizardDelegate> delegate;
@property (nonatomic, strong) SPRustBridge *rustBridge;

- (void)updateChatStickState:(NSString *)state
                   transport:(NSString *)transport
                  deviceName:(NSString *)deviceName
       lastResultIsAvailable:(BOOL)lastResultIsAvailable;

@end
