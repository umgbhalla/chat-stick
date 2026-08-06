#import "SPChatStickLinkManager.h"

#import <CoreBluetooth/CoreBluetooth.h>
#import <Network/Network.h>

static NSString *const SPServiceUUID = @"7f4a1000-6b8f-4f0a-a2a1-434841545354";
static NSString *const SPControlUUID = @"7f4a1001-6b8f-4f0a-a2a1-434841545354";
static NSString *const SPEventsUUID = @"7f4a1002-6b8f-4f0a-a2a1-434841545354";
static NSString *const SPAudioUUID = @"7f4a1003-6b8f-4f0a-a2a1-434841545354";
static NSString *const SPSavedPeripheralKey = @"SPChatStickPeripheralUUID";
static const uint16_t SPMacLinkPort = 48189;

SPMacLinkTransport SPMacLinkPreferredTransport(BOOL wifiAuthenticated, BOOL bluetoothReady) {
    if (wifiAuthenticated) return SPMacLinkTransportWiFi;
    if (bluetoothReady) return SPMacLinkTransportBluetooth;
    return SPMacLinkTransportNone;
}

@interface SPMacLinkSessionCore ()
@property (nonatomic, readwrite) SPMacLinkTransport transport;
@property (nonatomic, readwrite, getter=isSessionOpen) BOOL sessionOpen;
@end

@implementation SPMacLinkSessionCore

- (void)selectPreferredTransportWithAuthenticatedWiFi:(BOOL)wifiAuthenticated
                                       bluetoothReady:(BOOL)bluetoothReady {
    if (!self.sessionOpen) {
        self.transport = SPMacLinkPreferredTransport(wifiAuthenticated, bluetoothReady);
    }
}

- (void)beginSession {
    if (self.transport != SPMacLinkTransportNone) self.sessionOpen = YES;
}

- (void)endSession {
    self.sessionOpen = NO;
}

- (BOOL)disconnect {
    BOOL shouldCancel = self.sessionOpen;
    self.sessionOpen = NO;
    self.transport = SPMacLinkTransportNone;
    return shouldCancel;
}

@end

@interface SPChatStickLinkManager () <CBCentralManagerDelegate, CBPeripheralDelegate>
@property (nonatomic) CBCentralManager *central;
@property (nonatomic) CBPeripheral *peripheral;
@property (nonatomic) CBCharacteristic *controlCharacteristic;
@property (nonatomic) CBCharacteristic *eventsCharacteristic;
@property (nonatomic) CBCharacteristic *audioCharacteristic;
@property (nonatomic) SPMacLinkFragmentAssembler *fragmentAssembler;
@property (nonatomic) SPMacLinkStreamDecoder *streamDecoder;
@property (nonatomic) SPMacLinkSessionCore *sessionCore;
@property (nonatomic) nw_connection_t tcpConnection;
@property (nonatomic) NSUInteger tcpAttempt;
@property (nonatomic) BOOL tcpAuthenticated;
@property (nonatomic) BOOL receivedBootstrap;
@property (nonatomic) BOOL running;
@property (nonatomic, readwrite) SPMacLinkState state;
@property (nonatomic, readwrite, copy, nullable) NSString *deviceName;
@end

@implementation SPChatStickLinkManager

- (instancetype)init {
    if (self = [super init]) {
        _sessionCore = [SPMacLinkSessionCore new];
        _fragmentAssembler = [SPMacLinkFragmentAssembler new];
        _streamDecoder = [SPMacLinkStreamDecoder new];
    }
    return self;
}

- (SPMacLinkTransport)transport {
    return self.sessionCore.transport;
}

- (void)start {
    if (self.running) return;
    self.running = YES;
    [self setLinkState:SPMacLinkStateDisconnected];
    if (!self.central) {
        self.central = [[CBCentralManager alloc] initWithDelegate:self queue:dispatch_get_main_queue()];
    } else if (self.central.state == CBManagerStatePoweredOn) {
        [self connectRememberedPeripheralOrScan];
    }
}

- (void)stop {
    if (!self.running && self.state == SPMacLinkStateStopped) return;
    self.running = NO;
    [self.central stopScan];
    [self cancelTCP];
    [self disconnectSession];
    if (self.peripheral) [self.central cancelPeripheralConnection:self.peripheral];
    [self clearPeripheralState];
    [self setLinkState:SPMacLinkStateStopped];
}

- (void)reconnect {
    if (!self.running) {
        [self start];
        return;
    }
    [self.central stopScan];
    [self cancelTCP];
    [self disconnectSession];
    if (self.peripheral) {
        [self.central cancelPeripheralConnection:self.peripheral];
    } else if (self.central.state == CBManagerStatePoweredOn) {
        [self connectRememberedPeripheralOrScan];
    }
}

- (void)forgetDevice {
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:SPSavedPeripheralKey];
    self.deviceName = nil;
    [self reconnect];
}

- (void)centralManagerDidUpdateState:(CBCentralManager *)central {
    if (!self.running) return;
    if (central.state == CBManagerStatePoweredOn) {
        [self connectRememberedPeripheralOrScan];
    } else {
        [central stopScan];
        [self cancelTCP];
        [self disconnectSession];
        [self clearPeripheralState];
        [self setLinkState:SPMacLinkStateDisconnected];
    }
}

- (void)connectRememberedPeripheralOrScan {
    if (!self.running || self.peripheral) return;
    NSString *savedIdentifier = [[NSUserDefaults standardUserDefaults] stringForKey:SPSavedPeripheralKey];
    NSUUID *uuid = savedIdentifier.length ? [[NSUUID alloc] initWithUUIDString:savedIdentifier] : nil;
    CBPeripheral *saved = uuid ? [self.central retrievePeripheralsWithIdentifiers:@[uuid]].firstObject : nil;
    if (saved) {
        [self connectPeripheral:saved];
    } else {
        [self setLinkState:SPMacLinkStateConnecting];
        [self.central scanForPeripheralsWithServices:@[[CBUUID UUIDWithString:SPServiceUUID]]
                                            options:@{CBCentralManagerScanOptionAllowDuplicatesKey: @NO}];
    }
}

- (void)connectPeripheral:(CBPeripheral *)peripheral {
    if (!self.running || self.peripheral) return;
    [self.central stopScan];
    self.peripheral = peripheral;
    self.peripheral.delegate = self;
    self.deviceName = peripheral.name;
    [self setLinkState:SPMacLinkStateConnecting];
    [self.central connectPeripheral:peripheral options:nil];
}

- (void)centralManager:(CBCentralManager *)central
 didDiscoverPeripheral:(CBPeripheral *)peripheral
     advertisementData:(NSDictionary<NSString *, id> *)advertisementData
                  RSSI:(NSNumber *)RSSI {
    if (!self.running || central != self.central || self.peripheral) return;
    [self connectPeripheral:peripheral];
}

- (void)centralManager:(CBCentralManager *)central didConnectPeripheral:(CBPeripheral *)peripheral {
    if (!self.running || peripheral != self.peripheral) return;
    self.deviceName = peripheral.name ?: self.deviceName;
    [peripheral discoverServices:@[[CBUUID UUIDWithString:SPServiceUUID]]];
}

- (void)centralManager:(CBCentralManager *)central
didFailToConnectPeripheral:(CBPeripheral *)peripheral
                  error:(NSError *)error {
    if (!self.running || peripheral != self.peripheral) return;
    [self clearPeripheralState];
    [self setLinkState:SPMacLinkStateDisconnected];
    [self connectRememberedPeripheralOrScan];
}

- (void)centralManager:(CBCentralManager *)central
didDisconnectPeripheral:(CBPeripheral *)peripheral
      timestamp:(CFAbsoluteTime)timestamp
         isReconnecting:(BOOL)isReconnecting
                  error:(NSError *)error API_AVAILABLE(macos(14.0)) {
    if (!self.running || peripheral != self.peripheral) return;
    [self handlePeripheralDisconnect:peripheral];
}

- (void)handlePeripheralDisconnect:(CBPeripheral *)peripheral {
    if (peripheral != self.peripheral) return;
    [self cancelTCP];
    [self disconnectSession];
    [self clearPeripheralState];
    [self setLinkState:self.running ? SPMacLinkStateDisconnected : SPMacLinkStateStopped];
    if (self.running && self.central.state == CBManagerStatePoweredOn) {
        [self connectRememberedPeripheralOrScan];
    }
}

- (void)peripheral:(CBPeripheral *)peripheral didDiscoverServices:(NSError *)error {
    if (!self.running || peripheral != self.peripheral) return;
    CBService *service = nil;
    for (CBService *candidate in peripheral.services) {
        if ([candidate.UUID isEqual:[CBUUID UUIDWithString:SPServiceUUID]]) service = candidate;
    }
    if (error || !service) {
        [self.central cancelPeripheralConnection:peripheral];
        return;
    }
    [peripheral discoverCharacteristics:@[[CBUUID UUIDWithString:SPControlUUID],
                                           [CBUUID UUIDWithString:SPEventsUUID],
                                           [CBUUID UUIDWithString:SPAudioUUID]]
                               forService:service];
}

- (void)peripheral:(CBPeripheral *)peripheral
didDiscoverCharacteristicsForService:(CBService *)service
             error:(NSError *)error {
    if (!self.running || peripheral != self.peripheral) return;
    if (error) {
        [self.central cancelPeripheralConnection:peripheral];
        return;
    }
    for (CBCharacteristic *characteristic in service.characteristics) {
        if ([characteristic.UUID isEqual:[CBUUID UUIDWithString:SPControlUUID]]) self.controlCharacteristic = characteristic;
        if ([characteristic.UUID isEqual:[CBUUID UUIDWithString:SPEventsUUID]]) self.eventsCharacteristic = characteristic;
        if ([characteristic.UUID isEqual:[CBUUID UUIDWithString:SPAudioUUID]]) self.audioCharacteristic = characteristic;
    }
    if (!self.controlCharacteristic || !self.eventsCharacteristic || !self.audioCharacteristic) {
        [self.central cancelPeripheralConnection:peripheral];
        return;
    }
    [peripheral setNotifyValue:YES forCharacteristic:self.eventsCharacteristic];
    [peripheral setNotifyValue:YES forCharacteristic:self.audioCharacteristic];
}

- (void)peripheral:(CBPeripheral *)peripheral
didUpdateNotificationStateForCharacteristic:(CBCharacteristic *)characteristic
             error:(NSError *)error {
    if (!self.running || peripheral != self.peripheral ||
        (characteristic != self.eventsCharacteristic && characteristic != self.audioCharacteristic)) return;
    if (error) {
        [self.central cancelPeripheralConnection:peripheral];
        return;
    }
    if (self.eventsCharacteristic.isNotifying && self.audioCharacteristic.isNotifying) {
        [[NSUserDefaults standardUserDefaults] setObject:peripheral.identifier.UUIDString
                                                  forKey:SPSavedPeripheralKey];
        [self setLinkState:SPMacLinkStateConnected];
        if (self.receivedBootstrap && !self.tcpConnection && !self.tcpAuthenticated) {
            [self selectTransportWithWiFi:NO];
        }
    }
}

- (void)peripheral:(CBPeripheral *)peripheral
didUpdateValueForCharacteristic:(CBCharacteristic *)characteristic
             error:(NSError *)error {
    if (!self.running || peripheral != self.peripheral ||
        (characteristic != self.eventsCharacteristic && characteristic != self.audioCharacteristic)) return;
    if (error || !characteristic.value.length) return;
    if (characteristic == self.eventsCharacteristic && [self consumeBootstrap:characteristic.value]) return;
    if (self.transport != SPMacLinkTransportBluetooth) return;

    NSError *decodeError = nil;
    SPMacLinkFrame *frame = [self.fragmentAssembler appendNotification:characteristic.value error:&decodeError];
    if (decodeError) {
        [self handleActiveTransportFailure];
    } else if (frame) {
        [self deliverFrame:frame];
    }
}

- (BOOL)consumeBootstrap:(NSData *)data {
    const uint8_t *bytes = data.bytes;
    if (data.length < 4 || memcmp(bytes, "MLNK", 4) != 0) return NO;
    self.receivedBootstrap = YES;
    if (data.length < 28 || bytes[4] != 1) {
        [self selectTransportWithWiFi:NO];
        return YES;
    }
    NSUInteger nameLength = bytes[5];
    NSUInteger fixedLength = 4 + 1 + 1 + nameLength + 4 + 2 + 16;
    if (data.length != fixedLength) {
        [self selectTransportWithWiFi:NO];
        return YES;
    }

    NSUInteger offset = 6;
    NSString *name = [[NSString alloc] initWithBytes:bytes + offset
                                              length:nameLength
                                            encoding:NSUTF8StringEncoding];
    offset += nameLength;
    NSString *host = [NSString stringWithFormat:@"%u.%u.%u.%u",
                      bytes[offset], bytes[offset + 1], bytes[offset + 2], bytes[offset + 3]];
    offset += 4;
    uint16_t port = ((uint16_t)bytes[offset] << 8) | bytes[offset + 1];
    offset += 2;
    if (port != SPMacLinkPort) {
        [self selectTransportWithWiFi:NO];
        return YES;
    }
    if (name.length) self.deviceName = name;
    [self startTCPAttemptToHost:host token:[data subdataWithRange:NSMakeRange(offset, 16)]];
    return YES;
}

- (void)startTCPAttemptToHost:(NSString *)host token:(NSData *)token {
    if (self.sessionCore.sessionOpen || token.length != 16) return;
    [self cancelTCP];
    self.streamDecoder = [SPMacLinkStreamDecoder new];
    NSUInteger attempt = ++self.tcpAttempt;
    nw_endpoint_t endpoint = nw_endpoint_create_host(host.UTF8String, "48189");
    nw_parameters_t parameters = nw_parameters_create_secure_tcp(NW_PARAMETERS_DISABLE_PROTOCOL,
                                                                   NW_PARAMETERS_DEFAULT_CONFIGURATION);
    nw_connection_t connection = nw_connection_create(endpoint, parameters);
    self.tcpConnection = connection;
    nw_connection_set_queue(connection, dispatch_get_main_queue());

    __weak typeof(self) weakSelf = self;
    nw_connection_set_state_changed_handler(connection, ^(nw_connection_state_t state, nw_error_t error) {
        __strong typeof(weakSelf) self = weakSelf;
        if (!self || self.tcpConnection != connection || self.tcpAttempt != attempt) return;
        if (state == nw_connection_state_ready) {
            [self sendHandshakeToken:token onConnection:connection attempt:attempt];
        } else if (state == nw_connection_state_failed) {
            [self handleTCPFailureForConnection:connection attempt:attempt];
        }
    });
    nw_connection_start(connection);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        __strong typeof(weakSelf) self = weakSelf;
        if (self && !self.tcpAuthenticated && self.tcpConnection == connection && self.tcpAttempt == attempt) {
            [self handleTCPFailureForConnection:connection attempt:attempt];
        }
    });
}

- (void)sendHandshakeToken:(NSData *)token
              onConnection:(nw_connection_t)connection
                   attempt:(NSUInteger)attempt {
    NSMutableData *handshake = [NSMutableData dataWithBytes:"MLNK\x01" length:5];
    [handshake appendData:token];
    dispatch_data_t content = dispatch_data_create(handshake.bytes, handshake.length,
                                                    dispatch_get_main_queue(), ^{ (void)handshake; });
    __weak typeof(self) weakSelf = self;
    nw_connection_send(connection, content, NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT, true, ^(nw_error_t error) {
        __strong typeof(weakSelf) self = weakSelf;
        if (!self || error || self.tcpConnection != connection || self.tcpAttempt != attempt) {
            if (self && error) [self handleTCPFailureForConnection:connection attempt:attempt];
            return;
        }
        [self receiveAuthenticationOnConnection:connection attempt:attempt];
    });
}

- (void)receiveAuthenticationOnConnection:(nw_connection_t)connection attempt:(NSUInteger)attempt {
    __weak typeof(self) weakSelf = self;
    nw_connection_receive(connection, 5, 5,
                          ^(dispatch_data_t content, nw_content_context_t context, bool complete, nw_error_t error) {
        __strong typeof(weakSelf) self = weakSelf;
        if (!self || self.tcpConnection != connection || self.tcpAttempt != attempt) return;
        NSData *response = [self dataFromDispatchData:content];
        const uint8_t expected[] = {'M', 'L', 'N', 'K', 1};
        if (error || response.length != sizeof(expected) || memcmp(response.bytes, expected, sizeof(expected)) != 0) {
            [self handleTCPFailureForConnection:connection attempt:attempt];
            return;
        }
        self.tcpAuthenticated = YES;
        [self selectTransportWithWiFi:YES];
        if (self.transport != SPMacLinkTransportWiFi) {
            [self cancelTCP];
            return;
        }
        [self receiveTCPFramesOnConnection:connection attempt:attempt];
    });
}

- (void)receiveTCPFramesOnConnection:(nw_connection_t)connection attempt:(NSUInteger)attempt {
    __weak typeof(self) weakSelf = self;
    nw_connection_receive(connection, 1, 65536,
                          ^(dispatch_data_t content, nw_content_context_t context, bool complete, nw_error_t error) {
        __strong typeof(weakSelf) self = weakSelf;
        if (!self || self.tcpConnection != connection || self.tcpAttempt != attempt) return;
        if (self.transport != SPMacLinkTransportWiFi) {
            [self cancelTCP];
            return;
        }
        NSData *data = [self dataFromDispatchData:content];
        if (error || !data.length) {
            [self handleTCPFailureForConnection:connection attempt:attempt];
            return;
        }
        NSError *decodeError = nil;
        NSArray<SPMacLinkFrame *> *frames = [self.streamDecoder appendData:data error:&decodeError];
        if (decodeError) {
            [self handleTCPFailureForConnection:connection attempt:attempt];
            return;
        }
        for (SPMacLinkFrame *frame in frames) [self deliverFrame:frame];
        [self receiveTCPFramesOnConnection:connection attempt:attempt];
    });
}

- (NSData *)dataFromDispatchData:(dispatch_data_t)content {
    if (!content) return NSData.data;
    const void *bytes = NULL;
    size_t length = 0;
    dispatch_data_t mapped = dispatch_data_create_map(content, &bytes, &length);
    NSData *data = [NSData dataWithBytes:bytes length:length];
    (void)mapped;
    return data;
}

- (void)handleTCPFailureForConnection:(nw_connection_t)connection attempt:(NSUInteger)attempt {
    if (self.tcpConnection != connection || self.tcpAttempt != attempt) return;
    BOOL interruptedSession = self.tcpAuthenticated && self.sessionCore.sessionOpen;
    [self cancelTCP];
    if (interruptedSession) [self handleActiveTransportFailure];
    [self selectTransportWithWiFi:NO];
}

- (void)selectTransportWithWiFi:(BOOL)wifiAuthenticated {
    SPMacLinkTransport oldTransport = self.transport;
    [self.sessionCore selectPreferredTransportWithAuthenticatedWiFi:wifiAuthenticated
                                                     bluetoothReady:self.eventsCharacteristic.isNotifying &&
                                                                    self.audioCharacteristic.isNotifying];
    if (self.transport != oldTransport) {
        [self.delegate chatStickLinkManager:self didChangeTransport:self.transport];
    }
    if (self.transport != SPMacLinkTransportNone && self.controlCharacteristic) {
        uint8_t selected = (uint8_t)self.transport;
        NSData *value = [NSData dataWithBytes:&selected length:1];
        [self.peripheral writeValue:value
                  forCharacteristic:self.controlCharacteristic
                               type:CBCharacteristicWriteWithResponse];
    }
}

- (void)deliverFrame:(SPMacLinkFrame *)frame {
    BOOL sessionBound = frame.type == SPMacLinkFrameTypeAudio ||
                        frame.type == SPMacLinkFrameTypeStop ||
                        frame.type == SPMacLinkFrameTypeCancel;
    if (frame.type == SPMacLinkFrameTypeStart) {
        [self.sessionCore beginSession];
    } else if (sessionBound && !self.sessionCore.sessionOpen) {
        return;
    } else if (frame.type == SPMacLinkFrameTypeStop || frame.type == SPMacLinkFrameTypeCancel) {
        [self.sessionCore endSession];
    }
    [self.delegate chatStickLinkManager:self didReceiveFrame:frame];
}

- (void)handleActiveTransportFailure {
    self.fragmentAssembler = [SPMacLinkFragmentAssembler new];
    if (!self.sessionCore.sessionOpen) return;
    [self cancelOpenSession];
}

- (void)cancelOpenSession {
    if (!self.sessionCore.sessionOpen) return;
    [self.sessionCore endSession];
    [self.delegate chatStickLinkManagerDidCancelSession:self];
}

- (void)disconnectSession {
    SPMacLinkTransport oldTransport = self.transport;
    BOOL shouldCancel = [self.sessionCore disconnect];
    if (oldTransport != SPMacLinkTransportNone) {
        [self.delegate chatStickLinkManager:self didChangeTransport:SPMacLinkTransportNone];
    }
    if (shouldCancel) [self.delegate chatStickLinkManagerDidCancelSession:self];
}

- (void)cancelTCP {
    nw_connection_t connection = self.tcpConnection;
    self.tcpConnection = nil;
    self.tcpAuthenticated = NO;
    self.tcpAttempt++;
    if (connection) nw_connection_cancel(connection);
}

- (void)clearPeripheralState {
    self.peripheral.delegate = nil;
    self.peripheral = nil;
    self.controlCharacteristic = nil;
    self.eventsCharacteristic = nil;
    self.audioCharacteristic = nil;
    self.receivedBootstrap = NO;
    self.fragmentAssembler = [SPMacLinkFragmentAssembler new];
}

- (void)setLinkState:(SPMacLinkState)state {
    if (_state == state) return;
    _state = state;
    [self.delegate chatStickLinkManager:self didChangeState:state];
}

@end
