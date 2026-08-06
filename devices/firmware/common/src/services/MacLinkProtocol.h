#pragma once

#include <cstddef>
#include <cstdint>

namespace MacLinkProtocol {

constexpr uint8_t kVersion = 1;
constexpr uint16_t kTcpPort = 48189;
constexpr size_t kLogicalHeaderSize = 8;
constexpr size_t kMaxLogicalFrameSize = 4096;
constexpr size_t kMaxWireFrameSize = 4 + kMaxLogicalFrameSize;
constexpr size_t kMaxPayloadSize = kMaxLogicalFrameSize - kLogicalHeaderSize;
constexpr size_t kBleFragmentHeaderSize = 6;
// Arduino-ESP32 3.3.11 NimBLE pins BLE_ATT_ATTR_MAX_LEN to 512 bytes.
constexpr size_t kMaxGattAttributeSize = 512;
constexpr size_t kMaxPendingAudioFrames = 2;
constexpr size_t kAudioChunkBytes = 3200;
constexpr size_t kTokenSize = 16;
constexpr size_t kHandshakeRequestSize = 5 + kTokenSize;
constexpr size_t kHandshakeResponseSize = 5;
constexpr size_t kMaxDeviceIdSize = 63;
constexpr size_t kMaxBootstrapSize =
    5 + 1 + kMaxDeviceIdSize + 4 + 2 + kTokenSize;

enum class FrameType : uint8_t {
  Start = 1,
  Audio = 2,
  Stop = 3,
  Cancel = 4,
  TextUtf8 = 5,
  Ping = 6,
  Pong = 7,
};

enum class Transport : uint8_t {
  None = 0,
  Bluetooth = 1,
  WiFi = 2,
};

enum class Subscription : uint8_t {
  Events,
  Audio,
};

enum class TerminalIntent : uint8_t {
  None,
  Stop,
  Cancel,
};

enum class IoTarget : uint8_t {
  None,
  Tcp,
  BleEvents,
  BleAudio,
};

enum class IoResult : uint8_t {
  Success,
  WouldBlock,
  Failed,
};

enum class OwnerFailure : uint8_t {
  None,
  Backpressure,
  WiFiLost,
  BleDisconnected,
  SecurityLost,
  EventUnsubscribed,
  AudioUnsubscribed,
  IoFailed,
};

enum class CaptureServiceResult : uint8_t { Idle, Pending, Failed };

enum class EventNotifyKind : uint8_t {
  None,
  Owner,
  Bootstrap,
};

enum class PollWork : uint8_t {
  UrgentOwner,
  ActiveOwner,
  Bootstrap,
  Handshake,
  Idle,
};

struct CallbackInbox {
  bool connected = false;
  bool secured = false;
  bool eventSubscribed = false;
  bool audioSubscribed = false;
  bool notifyAccepted = false;
  Transport requested = Transport::None;
  uint32_t epoch = 0;
  uint32_t connectionEpoch = 0;
  uint32_t disconnectEpoch = 0;
  uint32_t securityEpoch = 0;
  uint32_t securityLossEpoch = 0;
  uint32_t eventEpoch = 0;
  uint32_t eventSubscribeEpoch = 0;
  uint32_t eventLossEpoch = 0;
  uint32_t audioEpoch = 0;
  uint32_t audioLossEpoch = 0;
  uint32_t selectionEpoch = 0;
  uint32_t notifyEpoch = 0;
  uint32_t eventImmediateEpoch = 0;
  EventNotifyKind eventImmediateKind = EventNotifyKind::None;
  uint32_t eventImmediateAttempt = 0;
  bool eventImmediateAccepted = false;
  EventNotifyKind armedEventNotify = EventNotifyKind::None;
  EventNotifyKind outstandingEventNotify = EventNotifyKind::None;
  uint32_t armedEventNotifyAttempt = 0;
  uint32_t outstandingEventNotifyAttempt = 0;
  uint32_t bootstrapResultEpoch = 0;
  uint32_t bootstrapResultAttempt = 0;
  bool bootstrapResultAccepted = false;
};

struct AudioSlot {
  uint8_t bytes[kMaxWireFrameSize] = {};
  size_t pcmSize = 0;
  bool encoded = false;
};

struct CaptureInbox {
  AudioSlot audio[kMaxPendingAudioFrames];
  uint8_t text[kMaxWireFrameSize] = {};
  size_t textSize = 0;
  size_t audioHead = 0;
  size_t audioCount = 0;
  uint32_t startSessionId = 0;
  uint16_t cancelReason = 1;
  TerminalIntent terminal = TerminalIntent::None;
  bool startPending = false;
  bool textPending = false;
  bool captureOpen = false;
};

struct OwnerView {
  bool ready = false;
  bool connected = false;
  bool secured = false;
  bool eventSubscribed = false;
  bool audioSubscribed = false;
  bool tcpAuthenticated = false;
  bool sessionActive = false;
  Transport selected = Transport::None;
  Transport activeTransport = Transport::None;
  uint32_t sessionId = 0;
};

struct OwnerAction {
  IoTarget target = IoTarget::None;
  const uint8_t *bytes = nullptr;
  size_t size = 0;
};

class BootstrapState {
public:
  void applyCallbacks(const CallbackInbox &callbacks);
  void markDirty();
  bool pending(bool secured, bool eventSubscribed) const {
    return _dirty && secured && eventSubscribed;
  }
  uint32_t beginNotify();
  void completeImmediate(uint32_t attempt, bool accepted);

private:
  uint32_t _seenEventSubscribeEpoch = 0;
  uint32_t _seenBootstrapResultEpoch = 0;
  uint32_t _nextAttempt = 1;
  uint32_t _currentAttempt = 0;
  uint32_t _inFlightAttempt = 0;
  bool _dirty = true;
};

void publishBleConnected(CallbackInbox &inbox);
void publishBleDisconnected(CallbackInbox &inbox);
void publishBleSecurity(CallbackInbox &inbox, bool secured);
void publishSubscription(CallbackInbox &inbox, Subscription subscription,
                         bool subscribed);
void publishSelection(CallbackInbox &inbox, Transport transport);
void publishNotifyResult(CallbackInbox &inbox, bool accepted);
bool armEventNotify(CallbackInbox &inbox, EventNotifyKind kind,
                    uint32_t attempt = 0);
void cancelArmedEventNotify(CallbackInbox &inbox);
void publishEventNotifyStatus(CallbackInbox &inbox, bool accepted);
bool eventNotifyImmediateAccepted(const CallbackInbox &inbox,
                                  EventNotifyKind kind, uint32_t attempt,
                                  uint32_t previousEpoch);
PollWork pollPriority(bool urgentOwner, bool activeOwner, bool bootstrap,
                      bool handshake);

bool admitStart(CaptureInbox &inbox, const OwnerView &owner,
                uint32_t sessionId);
bool admitAudio(CaptureInbox &inbox, const uint8_t *pcm, size_t pcmSize);
bool admitStop(CaptureInbox &inbox);
void admitCancel(CaptureInbox &inbox, uint16_t reason);
bool admitText(CaptureInbox &inbox, const OwnerView &owner,
               const uint8_t *text, size_t textSize);

class OwnerState {
public:
  void applyCallbacks(const CallbackInbox &callbacks, CaptureInbox &capture);
  void setTcpAuthenticated(bool authenticated, CaptureInbox &capture);
  void tcpLost(CaptureInbox &capture);
  OwnerView view() const;
  bool hasUrgentWork(const CaptureInbox &capture) const;
  bool hasActiveWork(const CaptureInbox &capture) const;
  bool applyUrgent(CaptureInbox &capture);
  OwnerAction nextAction(CaptureInbox &capture, size_t bleValueSize);
  void completeAction(CaptureInbox &capture, IoResult result,
                      size_t bytesWritten);
  bool hasPendingAction() const;
  bool takeCloseTcp();
  bool takeRotateToken();
  OwnerFailure takeFailure();
  uint32_t version() const { return _version; }

private:
  enum class TxSource : uint8_t {
    None,
    Start,
    Audio,
    Stop,
    Cancel,
    Text,
  };

  bool _connected = false;
  bool _secured = false;
  bool _eventSubscribed = false;
  bool _audioSubscribed = false;
  bool _tcpAuthenticated = false;
  bool _sessionActive = false;
  bool _closeTcp = false;
  bool _rotateToken = false;
  Transport _selected = Transport::None;
  Transport _activeTransport = Transport::None;
  uint32_t _sessionId = 0;
  uint32_t _nextAudioSequence = 0;
  uint32_t _seenDisconnectEpoch = 0;
  uint32_t _seenSecurityLossEpoch = 0;
  uint32_t _seenEventLossEpoch = 0;
  uint32_t _seenAudioLossEpoch = 0;
  uint32_t _seenSelectionEpoch = 0;
  uint32_t _lastLossEpoch = 0;
  uint32_t _version = 0;
  uint16_t _nextFrameId = 1;
  OwnerFailure _failure = OwnerFailure::None;
  TxSource _txSource = TxSource::None;
  IoTarget _txTarget = IoTarget::None;
  const uint8_t *_txBytes = nullptr;
  size_t _txSize = 0;
  size_t _txOffset = 0;
  size_t _bleLogicalOffset = 0;
  size_t _blePayloadCapacity = 0;
  uint8_t _controlWire[4 + kLogicalHeaderSize + 6] = {};
  uint8_t _bleFragment[kMaxGattAttributeSize] = {};

  bool transportAvailable(Transport transport) const;
  void teardown(CaptureInbox &capture, OwnerFailure failure,
                bool preferBle);
  void clearCapture(CaptureInbox &capture);
  void prepareFrame(CaptureInbox &capture, TxSource source,
                    const uint8_t *wire, size_t wireSize, bool audio);
  void finishFrame(CaptureInbox &capture);
  void changed();
};

void writeU16(uint8_t *output, uint16_t value);
void writeU32(uint8_t *output, uint32_t value);
uint16_t readU16(const uint8_t *input);
uint32_t readU32(const uint8_t *input);
size_t bleNotificationValueSize(size_t attMtu);
size_t captureServiceActionBudget(Transport transport, size_t audioFrameCount,
                                  bool includeStart,
                                  size_t bleValueSize);
CaptureServiceResult classifyCaptureService(const OwnerView &owner,
                                            Transport expectedTransport,
                                            bool captureIdle,
                                            bool transportError);

size_t encodeFrame(FrameType type, uint16_t flags, uint32_t sessionId,
                   const uint8_t *payload, size_t payloadSize, uint8_t *output,
                   size_t outputCapacity);

size_t encodeAudioFrame(uint32_t sessionId, uint32_t sequence,
                        const uint8_t *pcm, size_t pcmSize, uint8_t *output,
                        size_t outputCapacity);

size_t encodeBleFragment(uint16_t frameId, uint16_t offset,
                         uint16_t totalLength, const uint8_t *payload,
                         size_t payloadSize, uint8_t *output,
                         size_t outputCapacity);

void encodeHandshakeRequest(const uint8_t token[kTokenSize],
                            uint8_t output[kHandshakeRequestSize]);
void encodeHandshakeResponse(uint8_t output[kHandshakeResponseSize]);
bool validHandshakeRequest(const uint8_t *request, size_t requestSize,
                           const uint8_t token[kTokenSize]);

size_t encodeBootstrap(const char *deviceId, const uint8_t ip[4], uint16_t port,
                       const uint8_t token[kTokenSize], uint8_t *output,
                       size_t outputCapacity);

class AudioSequence {
public:
  size_t encode(uint32_t sessionId, const uint8_t *pcm, size_t pcmSize,
                uint8_t *output, size_t outputCapacity);
  void reset() { _next = 0; }
  uint32_t next() const { return _next; }

private:
  uint32_t _next = 0;
};

} // namespace MacLinkProtocol
