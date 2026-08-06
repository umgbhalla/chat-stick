#include "MacLinkProtocol.h"

#include <cstring>

namespace MacLinkProtocol {
namespace {
constexpr uint8_t kMagicAndVersion[] = {'M', 'L', 'N', 'K', kVersion};

void encodeLogicalHeader(FrameType type, uint16_t flags, uint32_t sessionId,
                         uint8_t *output) {
  output[0] = kVersion;
  output[1] = static_cast<uint8_t>(type);
  writeU16(output + 2, flags);
  writeU32(output + 4, sessionId);
}
} // namespace

void writeU16(uint8_t *output, uint16_t value) {
  output[0] = static_cast<uint8_t>(value >> 8);
  output[1] = static_cast<uint8_t>(value);
}

void writeU32(uint8_t *output, uint32_t value) {
  output[0] = static_cast<uint8_t>(value >> 24);
  output[1] = static_cast<uint8_t>(value >> 16);
  output[2] = static_cast<uint8_t>(value >> 8);
  output[3] = static_cast<uint8_t>(value);
}

uint16_t readU16(const uint8_t *input) {
  return (static_cast<uint16_t>(input[0]) << 8) | input[1];
}

uint32_t readU32(const uint8_t *input) {
  return (static_cast<uint32_t>(input[0]) << 24) |
         (static_cast<uint32_t>(input[1]) << 16) |
         (static_cast<uint32_t>(input[2]) << 8) | input[3];
}

size_t bleNotificationValueSize(size_t attMtu) {
  if (attMtu <= 3) {
    return 0;
  }
  const size_t attPayload = attMtu - 3;
  return attPayload < kMaxGattAttributeSize ? attPayload
                                             : kMaxGattAttributeSize;
}

size_t captureServiceActionBudget(Transport transport, size_t audioFrameCount,
                                  bool includeStart,
                                  size_t bleValueSize) {
  if (transport == Transport::WiFi) {
    return audioFrameCount + (includeStart ? 1 : 0);
  }
  if (transport != Transport::Bluetooth ||
      bleValueSize <= kBleFragmentHeaderSize) {
    return 0;
  }
  const size_t payload = bleValueSize - kBleFragmentHeaderSize;
  const auto fragments = [payload](size_t logicalSize) {
    return (logicalSize + payload - 1) / payload;
  };
  const size_t startActions =
      includeStart ? fragments(kLogicalHeaderSize + 6) : 0;
  const size_t audioActions =
      fragments(kLogicalHeaderSize + 4 + kAudioChunkBytes);
  return startActions + audioFrameCount * audioActions;
}

CaptureServiceResult classifyCaptureService(const OwnerView &owner,
                                            Transport expectedTransport,
                                            bool captureIdle,
                                            bool transportError) {
  if (transportError || expectedTransport == Transport::None) {
    return CaptureServiceResult::Failed;
  }
  if (owner.sessionActive) {
    if (owner.activeTransport != expectedTransport) {
      return CaptureServiceResult::Failed;
    }
    return captureIdle ? CaptureServiceResult::Idle
                       : CaptureServiceResult::Pending;
  }
  if (captureIdle || !owner.ready || owner.selected != expectedTransport) {
    return CaptureServiceResult::Failed;
  }
  return CaptureServiceResult::Pending;
}

namespace {
uint32_t nextEpoch(CallbackInbox &inbox) {
  if (++inbox.epoch == 0) {
    inbox.epoch = 1;
  }
  return inbox.epoch;
}

void clearEventNotify(CallbackInbox &inbox) {
  if (inbox.outstandingEventNotify == EventNotifyKind::Bootstrap) {
    inbox.bootstrapResultAttempt = inbox.outstandingEventNotifyAttempt;
    inbox.bootstrapResultAccepted = false;
    inbox.bootstrapResultEpoch = nextEpoch(inbox);
  }
  inbox.armedEventNotify = EventNotifyKind::None;
  inbox.outstandingEventNotify = EventNotifyKind::None;
  inbox.armedEventNotifyAttempt = 0;
  inbox.outstandingEventNotifyAttempt = 0;
}
} // namespace

void publishBleConnected(CallbackInbox &inbox) {
  const uint32_t epoch = nextEpoch(inbox);
  inbox.connected = true;
  inbox.secured = false;
  inbox.eventSubscribed = false;
  inbox.audioSubscribed = false;
  inbox.connectionEpoch = epoch;
  inbox.securityEpoch = epoch;
  inbox.eventEpoch = epoch;
  inbox.audioEpoch = epoch;
}

void publishBleDisconnected(CallbackInbox &inbox) {
  const uint32_t epoch = nextEpoch(inbox);
  inbox.connected = false;
  inbox.secured = false;
  inbox.eventSubscribed = false;
  inbox.audioSubscribed = false;
  inbox.connectionEpoch = epoch;
  inbox.disconnectEpoch = epoch;
  inbox.securityEpoch = epoch;
  inbox.securityLossEpoch = epoch;
  inbox.eventEpoch = epoch;
  inbox.eventLossEpoch = epoch;
  inbox.audioEpoch = epoch;
  inbox.audioLossEpoch = epoch;
  clearEventNotify(inbox);
}

void publishBleSecurity(CallbackInbox &inbox, bool secured) {
  const uint32_t epoch = nextEpoch(inbox);
  inbox.secured = secured;
  inbox.securityEpoch = epoch;
  if (!secured) {
    inbox.securityLossEpoch = epoch;
    clearEventNotify(inbox);
  }
}

void publishSubscription(CallbackInbox &inbox, Subscription subscription,
                         bool subscribed) {
  const uint32_t epoch = nextEpoch(inbox);
  if (subscription == Subscription::Events) {
    inbox.eventSubscribed = subscribed;
    inbox.eventEpoch = epoch;
    if (subscribed) {
      inbox.eventSubscribeEpoch = epoch;
    } else {
      inbox.eventLossEpoch = epoch;
      clearEventNotify(inbox);
    }
  } else {
    inbox.audioSubscribed = subscribed;
    inbox.audioEpoch = epoch;
    if (!subscribed) {
      inbox.audioLossEpoch = epoch;
    }
  }
}

void publishSelection(CallbackInbox &inbox, Transport transport) {
  inbox.requested = transport;
  inbox.selectionEpoch = nextEpoch(inbox);
}

void publishNotifyResult(CallbackInbox &inbox, bool accepted) {
  inbox.notifyAccepted = accepted;
  inbox.notifyEpoch = nextEpoch(inbox);
}

bool armEventNotify(CallbackInbox &inbox, EventNotifyKind kind,
                    uint32_t attempt) {
  if (kind == EventNotifyKind::None ||
      inbox.armedEventNotify != EventNotifyKind::None ||
      inbox.outstandingEventNotify != EventNotifyKind::None) {
    return false;
  }
  inbox.armedEventNotify = kind;
  inbox.armedEventNotifyAttempt = attempt;
  return true;
}

void cancelArmedEventNotify(CallbackInbox &inbox) {
  inbox.armedEventNotify = EventNotifyKind::None;
  inbox.armedEventNotifyAttempt = 0;
}

void publishEventNotifyStatus(CallbackInbox &inbox, bool accepted) {
  if (inbox.armedEventNotify != EventNotifyKind::None) {
    inbox.eventImmediateKind = inbox.armedEventNotify;
    inbox.eventImmediateAttempt = inbox.armedEventNotifyAttempt;
    inbox.eventImmediateAccepted = accepted;
    inbox.eventImmediateEpoch = nextEpoch(inbox);
    if (accepted) {
      inbox.outstandingEventNotify = inbox.armedEventNotify;
      inbox.outstandingEventNotifyAttempt = inbox.armedEventNotifyAttempt;
    }
    inbox.armedEventNotify = EventNotifyKind::None;
    inbox.armedEventNotifyAttempt = 0;
    return;
  }
  if (inbox.outstandingEventNotify == EventNotifyKind::None) {
    return;
  }
  if (inbox.outstandingEventNotify == EventNotifyKind::Bootstrap) {
    inbox.bootstrapResultAttempt = inbox.outstandingEventNotifyAttempt;
    inbox.bootstrapResultAccepted = accepted;
    inbox.bootstrapResultEpoch = nextEpoch(inbox);
  }
  inbox.outstandingEventNotify = EventNotifyKind::None;
  inbox.outstandingEventNotifyAttempt = 0;
}

bool eventNotifyImmediateAccepted(const CallbackInbox &inbox,
                                  EventNotifyKind kind, uint32_t attempt,
                                  uint32_t previousEpoch) {
  return inbox.eventImmediateEpoch != previousEpoch &&
         inbox.eventImmediateKind == kind &&
         inbox.eventImmediateAttempt == attempt &&
         inbox.eventImmediateAccepted;
}

PollWork pollPriority(bool urgentOwner, bool activeOwner, bool bootstrap,
                      bool handshake) {
  if (urgentOwner) {
    return PollWork::UrgentOwner;
  }
  if (activeOwner) {
    return PollWork::ActiveOwner;
  }
  if (bootstrap) {
    return PollWork::Bootstrap;
  }
  return handshake ? PollWork::Handshake : PollWork::Idle;
}

void BootstrapState::applyCallbacks(const CallbackInbox &callbacks) {
  if (callbacks.eventSubscribeEpoch != _seenEventSubscribeEpoch) {
    _seenEventSubscribeEpoch = callbacks.eventSubscribeEpoch;
    markDirty();
  }
  if (callbacks.bootstrapResultEpoch == _seenBootstrapResultEpoch) {
    return;
  }
  _seenBootstrapResultEpoch = callbacks.bootstrapResultEpoch;
  if (callbacks.bootstrapResultAttempt != _inFlightAttempt) {
    return;
  }
  _dirty = !callbacks.bootstrapResultAccepted;
  _inFlightAttempt = 0;
}

void BootstrapState::markDirty() {
  _dirty = true;
  _currentAttempt = 0;
  _inFlightAttempt = 0;
}

uint32_t BootstrapState::beginNotify() {
  uint32_t attempt = _nextAttempt++;
  if (attempt == 0) {
    attempt = _nextAttempt++;
  }
  _currentAttempt = attempt;
  return attempt;
}

void BootstrapState::completeImmediate(uint32_t attempt, bool accepted) {
  if (attempt != _currentAttempt) {
    return;
  }
  _currentAttempt = 0;
  _dirty = !accepted;
  _inFlightAttempt = accepted ? attempt : 0;
}

bool admitStart(CaptureInbox &inbox, const OwnerView &owner,
                uint32_t sessionId) {
  if (!owner.ready || owner.sessionActive || inbox.captureOpen ||
      inbox.startPending || inbox.terminal != TerminalIntent::None) {
    return false;
  }
  inbox.startSessionId = sessionId;
  inbox.startPending = true;
  inbox.captureOpen = true;
  return true;
}

bool admitAudio(CaptureInbox &inbox, const uint8_t *pcm, size_t pcmSize) {
  if (!pcm || !pcmSize || pcmSize > kAudioChunkBytes || !inbox.captureOpen ||
      inbox.terminal != TerminalIntent::None) {
    return false;
  }
  if (inbox.audioCount == kMaxPendingAudioFrames) {
    inbox.terminal = TerminalIntent::Cancel;
    inbox.cancelReason = 2;
    inbox.captureOpen = false;
    return false;
  }
  AudioSlot &slot =
      inbox.audio[(inbox.audioHead + inbox.audioCount) % kMaxPendingAudioFrames];
  std::memcpy(slot.bytes + 4 + kLogicalHeaderSize + 4, pcm, pcmSize);
  slot.pcmSize = pcmSize;
  slot.encoded = false;
  inbox.audioCount++;
  return true;
}

bool admitStop(CaptureInbox &inbox) {
  if (!inbox.captureOpen || inbox.terminal != TerminalIntent::None) {
    return false;
  }
  inbox.terminal = TerminalIntent::Stop;
  inbox.captureOpen = false;
  return true;
}

void admitCancel(CaptureInbox &inbox, uint16_t reason) {
  if (!inbox.captureOpen || inbox.terminal != TerminalIntent::None) {
    return;
  }
  for (size_t i = 0; i < kMaxPendingAudioFrames; ++i) {
    inbox.audio[i].pcmSize = 0;
    inbox.audio[i].encoded = false;
  }
  inbox.audioHead = 0;
  inbox.audioCount = 0;
  inbox.terminal = TerminalIntent::Cancel;
  inbox.cancelReason = reason;
  inbox.captureOpen = false;
}

bool admitText(CaptureInbox &inbox, const OwnerView &owner,
               const uint8_t *text, size_t textSize) {
  if (!owner.ready || owner.sessionActive || inbox.captureOpen ||
      inbox.startPending || inbox.textPending || !text ||
      textSize > kMaxPayloadSize) {
    return false;
  }
  inbox.textSize = encodeFrame(FrameType::TextUtf8, 0, 0, text, textSize,
                               inbox.text, sizeof(inbox.text));
  inbox.textPending = inbox.textSize != 0;
  return inbox.textPending;
}

bool OwnerState::transportAvailable(Transport transport) const {
  if (!_connected || !_secured || !_eventSubscribed) {
    return false;
  }
  if (transport == Transport::Bluetooth) {
    return _audioSubscribed;
  }
  return transport == Transport::WiFi && _tcpAuthenticated;
}

OwnerView OwnerState::view() const {
  return {transportAvailable(_selected),
          _connected,
          _secured,
          _eventSubscribed,
          _audioSubscribed,
          _tcpAuthenticated,
          _sessionActive,
          _selected,
          _activeTransport,
          _sessionId};
}

bool OwnerState::hasUrgentWork(const CaptureInbox &capture) const {
  return _sessionActive && _activeTransport == Transport::WiFi &&
         capture.terminal == TerminalIntent::Cancel &&
         capture.cancelReason == 2;
}

bool OwnerState::hasActiveWork(const CaptureInbox &capture) const {
  return _sessionActive &&
         (_txSource != TxSource::None || capture.audioCount ||
          capture.terminal != TerminalIntent::None);
}

bool OwnerState::applyUrgent(CaptureInbox &capture) {
  if (!hasUrgentWork(capture)) {
    return false;
  }
  teardown(capture, OwnerFailure::Backpressure, true);
  return true;
}

void OwnerState::clearCapture(CaptureInbox &capture) {
  for (size_t i = 0; i < kMaxPendingAudioFrames; ++i) {
    capture.audio[i].pcmSize = 0;
    capture.audio[i].encoded = false;
  }
  capture.textSize = 0;
  capture.audioHead = 0;
  capture.audioCount = 0;
  capture.startSessionId = 0;
  capture.cancelReason = 1;
  capture.terminal = TerminalIntent::None;
  capture.startPending = false;
  capture.textPending = false;
  capture.captureOpen = false;
}

void OwnerState::teardown(CaptureInbox &capture, OwnerFailure failure,
                          bool preferBle) {
  if (_txSource != TxSource::None) {
    _nextFrameId++;
  }
  _txSource = TxSource::None;
  _txTarget = IoTarget::None;
  _txBytes = nullptr;
  _txSize = 0;
  _txOffset = 0;
  _bleLogicalOffset = 0;
  _sessionActive = false;
  _activeTransport = Transport::None;
  _tcpAuthenticated = false;
  _sessionId = 0;
  _nextAudioSequence = 0;
  _failure = failure;
  _closeTcp = true;
  clearCapture(capture);
  _selected = preferBle && transportAvailable(Transport::Bluetooth)
                  ? Transport::Bluetooth
                  : Transport::None;
  changed();
}

void OwnerState::applyCallbacks(const CallbackInbox &callbacks,
                                CaptureInbox &capture) {
  const bool disconnected =
      callbacks.disconnectEpoch != _seenDisconnectEpoch;
  const bool securityLost =
      callbacks.securityLossEpoch != _seenSecurityLossEpoch;
  const bool eventsLost = callbacks.eventLossEpoch != _seenEventLossEpoch;
  const bool audioLost = callbacks.audioLossEpoch != _seenAudioLossEpoch;
  uint32_t lossEpoch = disconnected ? callbacks.disconnectEpoch : 0;
  if (securityLost && callbacks.securityLossEpoch > lossEpoch) {
    lossEpoch = callbacks.securityLossEpoch;
  }
  if (eventsLost && callbacks.eventLossEpoch > lossEpoch) {
    lossEpoch = callbacks.eventLossEpoch;
  }

  _seenDisconnectEpoch = callbacks.disconnectEpoch;
  _seenSecurityLossEpoch = callbacks.securityLossEpoch;
  _seenEventLossEpoch = callbacks.eventLossEpoch;
  _seenAudioLossEpoch = callbacks.audioLossEpoch;
  _connected = callbacks.connected;
  _secured = callbacks.secured;
  _eventSubscribed = callbacks.eventSubscribed;
  _audioSubscribed = callbacks.audioSubscribed;

  if (disconnected) {
    _rotateToken = true;
  }
  if (disconnected || securityLost || eventsLost) {
    _lastLossEpoch = lossEpoch;
    teardown(capture,
             disconnected ? OwnerFailure::BleDisconnected
                          : (securityLost ? OwnerFailure::SecurityLost
                                          : OwnerFailure::EventUnsubscribed),
             false);
    _tcpAuthenticated = false;
  } else if (audioLost && _sessionActive &&
             _activeTransport == Transport::Bluetooth) {
    _lastLossEpoch = callbacks.audioLossEpoch;
    teardown(capture, OwnerFailure::AudioUnsubscribed, false);
  }

  if (callbacks.selectionEpoch != _seenSelectionEpoch) {
    _seenSelectionEpoch = callbacks.selectionEpoch;
    if (!_sessionActive && callbacks.selectionEpoch > _lastLossEpoch) {
      _selected = transportAvailable(callbacks.requested)
                      ? callbacks.requested
                      : Transport::None;
      changed();
    }
  }
  if (!_sessionActive && !transportAvailable(_selected)) {
    _selected = Transport::None;
  }
}

void OwnerState::setTcpAuthenticated(bool authenticated,
                                     CaptureInbox &capture) {
  if (_tcpAuthenticated == authenticated) {
    return;
  }
  if (!authenticated) {
    tcpLost(capture);
    return;
  }
  _tcpAuthenticated = true;
  changed();
}

void OwnerState::tcpLost(CaptureInbox &capture) {
  const bool activeWiFi =
      _sessionActive && _activeTransport == Transport::WiFi;
  _tcpAuthenticated = false;
  if (activeWiFi) {
    teardown(capture, OwnerFailure::WiFiLost, true);
  } else {
    _closeTcp = true;
    if (!_sessionActive && _selected == Transport::WiFi) {
      _selected = transportAvailable(Transport::Bluetooth)
                      ? Transport::Bluetooth
                      : Transport::None;
    }
    changed();
  }
}

void OwnerState::prepareFrame(CaptureInbox &, TxSource source,
                              const uint8_t *wire, size_t wireSize,
                              bool audio) {
  _txSource = source;
  _txTarget = _activeTransport == Transport::WiFi
                  ? IoTarget::Tcp
                  : (audio ? IoTarget::BleAudio : IoTarget::BleEvents);
  _txBytes = wire;
  _txSize = wireSize;
  _txOffset = 0;
  _bleLogicalOffset = 0;
}

OwnerAction OwnerState::nextAction(CaptureInbox &capture,
                                   size_t bleValueSize) {
  if (applyUrgent(capture)) {
    return {};
  }
  if (_txSource == TxSource::None) {
    if (!_sessionActive && capture.startPending &&
        transportAvailable(_selected)) {
      _sessionActive = true;
      _activeTransport = _selected;
      _sessionId = capture.startSessionId;
      _nextAudioSequence = 0;
      capture.startPending = false;
      const uint8_t start[] = {0x00, 0x00, 0x3e, 0x80, 0x01, 0x01};
      const size_t size = encodeFrame(FrameType::Start, 0, _sessionId, start,
                                      sizeof(start), _controlWire,
                                      sizeof(_controlWire));
      prepareFrame(capture, TxSource::Start, _controlWire, size, false);
      changed();
    } else if (_sessionActive && capture.audioCount) {
      AudioSlot &slot = capture.audio[capture.audioHead];
      if (!slot.encoded) {
        const uint8_t *pcm = slot.bytes + 4 + kLogicalHeaderSize + 4;
        const size_t size = encodeAudioFrame(
            _sessionId, _nextAudioSequence++, pcm, slot.pcmSize, slot.bytes,
            sizeof(slot.bytes));
        if (!size) {
          teardown(capture, OwnerFailure::IoFailed, true);
          return {};
        }
        slot.encoded = true;
      }
      prepareFrame(capture, TxSource::Audio, slot.bytes,
                   4 + kLogicalHeaderSize + 4 + slot.pcmSize, true);
    } else if (_sessionActive && capture.terminal != TerminalIntent::None) {
      const TerminalIntent terminal = capture.terminal;
      size_t size = 0;
      if (terminal == TerminalIntent::Stop) {
        uint8_t payload[4];
        writeU32(payload, _nextAudioSequence);
        size = encodeFrame(FrameType::Stop, 0, _sessionId, payload,
                           sizeof(payload), _controlWire,
                           sizeof(_controlWire));
      } else {
        uint8_t payload[2];
        writeU16(payload, capture.cancelReason);
        if (capture.cancelReason == 2) {
          _failure = OwnerFailure::Backpressure;
        }
        size = encodeFrame(FrameType::Cancel, 0, _sessionId, payload,
                           sizeof(payload), _controlWire,
                           sizeof(_controlWire));
      }
      prepareFrame(capture,
                   terminal == TerminalIntent::Stop ? TxSource::Stop
                                                    : TxSource::Cancel,
                   _controlWire, size, false);
    } else if (!_sessionActive && capture.textPending &&
               transportAvailable(_selected)) {
      _activeTransport = _selected;
      prepareFrame(capture, TxSource::Text, capture.text, capture.textSize,
                   false);
    }
  }

  if (_txSource == TxSource::None) {
    return {};
  }
  if (_txTarget == IoTarget::Tcp) {
    return {_txTarget, _txBytes + _txOffset, _txSize - _txOffset};
  }
  if (bleValueSize <= kBleFragmentHeaderSize ||
      bleValueSize > sizeof(_bleFragment)) {
    return {};
  }
  _blePayloadCapacity = bleValueSize - kBleFragmentHeaderSize;
  const size_t logicalSize = _txSize - 4;
  const size_t payloadSize =
      logicalSize - _bleLogicalOffset < _blePayloadCapacity
          ? logicalSize - _bleLogicalOffset
          : _blePayloadCapacity;
  const size_t fragmentSize = encodeBleFragment(
      _nextFrameId, static_cast<uint16_t>(_bleLogicalOffset),
      static_cast<uint16_t>(logicalSize), _txBytes + 4 + _bleLogicalOffset,
      payloadSize, _bleFragment, sizeof(_bleFragment));
  return fragmentSize ? OwnerAction{_txTarget, _bleFragment, fragmentSize}
                      : OwnerAction{};
}

void OwnerState::finishFrame(CaptureInbox &capture) {
  const TxSource finished = _txSource;
  if (finished == TxSource::Audio) {
    capture.audio[capture.audioHead].pcmSize = 0;
    capture.audio[capture.audioHead].encoded = false;
    capture.audioHead = (capture.audioHead + 1) % kMaxPendingAudioFrames;
    capture.audioCount--;
  } else if (finished == TxSource::Stop || finished == TxSource::Cancel) {
    capture.terminal = TerminalIntent::None;
    _sessionActive = false;
    _activeTransport = Transport::None;
    _sessionId = 0;
    _nextAudioSequence = 0;
  } else if (finished == TxSource::Text) {
    capture.textPending = false;
    capture.textSize = 0;
    _activeTransport = Transport::None;
  }
  _txSource = TxSource::None;
  _txTarget = IoTarget::None;
  _txBytes = nullptr;
  _txSize = 0;
  _txOffset = 0;
  _bleLogicalOffset = 0;
  _nextFrameId++;
  changed();
}

void OwnerState::completeAction(CaptureInbox &capture, IoResult result,
                                size_t bytesWritten) {
  if (_txSource == TxSource::None || result == IoResult::WouldBlock) {
    return;
  }
  if (result == IoResult::Failed) {
    teardown(capture, OwnerFailure::IoFailed, true);
    return;
  }
  if (_txTarget == IoTarget::Tcp) {
    const size_t remaining = _txSize - _txOffset;
    if (!bytesWritten || bytesWritten > remaining) {
      teardown(capture, OwnerFailure::IoFailed, true);
      return;
    }
    _txOffset += bytesWritten;
    if (_txOffset == _txSize) {
      finishFrame(capture);
    }
    return;
  }
  const size_t logicalSize = _txSize - 4;
  const size_t remaining = logicalSize - _bleLogicalOffset;
  _bleLogicalOffset += remaining < _blePayloadCapacity
                           ? remaining
                           : _blePayloadCapacity;
  if (_bleLogicalOffset == logicalSize) {
    finishFrame(capture);
  }
}

bool OwnerState::hasPendingAction() const {
  return _txSource != TxSource::None;
}

bool OwnerState::takeCloseTcp() {
  const bool close = _closeTcp;
  _closeTcp = false;
  return close;
}

bool OwnerState::takeRotateToken() {
  const bool rotate = _rotateToken;
  _rotateToken = false;
  return rotate;
}

OwnerFailure OwnerState::takeFailure() {
  const OwnerFailure failure = _failure;
  _failure = OwnerFailure::None;
  return failure;
}

void OwnerState::changed() {
  if (++_version == 0) {
    _version = 1;
  }
}

size_t encodeFrame(FrameType type, uint16_t flags, uint32_t sessionId,
                   const uint8_t *payload, size_t payloadSize, uint8_t *output,
                   size_t outputCapacity) {
  const size_t logicalSize = kLogicalHeaderSize + payloadSize;
  const size_t wireSize = 4 + logicalSize;
  if (!output || payloadSize > kMaxPayloadSize || outputCapacity < wireSize ||
      (payloadSize && !payload)) {
    return 0;
  }
  writeU32(output, static_cast<uint32_t>(logicalSize));
  encodeLogicalHeader(type, flags, sessionId, output + 4);
  if (payloadSize) {
    std::memcpy(output + 4 + kLogicalHeaderSize, payload, payloadSize);
  }
  return wireSize;
}

size_t encodeAudioFrame(uint32_t sessionId, uint32_t sequence,
                        const uint8_t *pcm, size_t pcmSize, uint8_t *output,
                        size_t outputCapacity) {
  const size_t payloadSize = 4 + pcmSize;
  const size_t logicalSize = kLogicalHeaderSize + payloadSize;
  const size_t wireSize = 4 + logicalSize;
  if (!pcm || !output || payloadSize > kMaxPayloadSize ||
      outputCapacity < wireSize) {
    return 0;
  }
  writeU32(output, static_cast<uint32_t>(logicalSize));
  encodeLogicalHeader(FrameType::Audio, 0, sessionId, output + 4);
  writeU32(output + 4 + kLogicalHeaderSize, sequence);
  std::memcpy(output + 4 + kLogicalHeaderSize + 4, pcm, pcmSize);
  return wireSize;
}

size_t encodeBleFragment(uint16_t frameId, uint16_t offset,
                         uint16_t totalLength, const uint8_t *payload,
                         size_t payloadSize, uint8_t *output,
                         size_t outputCapacity) {
  if (!output || !payload || totalLength < kLogicalHeaderSize ||
      totalLength > kMaxLogicalFrameSize || offset > totalLength ||
      payloadSize > totalLength - offset ||
      outputCapacity < kBleFragmentHeaderSize + payloadSize) {
    return 0;
  }
  writeU16(output, frameId);
  writeU16(output + 2, offset);
  writeU16(output + 4, totalLength);
  std::memcpy(output + kBleFragmentHeaderSize, payload, payloadSize);
  return kBleFragmentHeaderSize + payloadSize;
}

void encodeHandshakeRequest(const uint8_t token[kTokenSize],
                            uint8_t output[kHandshakeRequestSize]) {
  std::memcpy(output, kMagicAndVersion, sizeof(kMagicAndVersion));
  std::memcpy(output + sizeof(kMagicAndVersion), token, kTokenSize);
}

void encodeHandshakeResponse(uint8_t output[kHandshakeResponseSize]) {
  std::memcpy(output, kMagicAndVersion, sizeof(kMagicAndVersion));
}

bool validHandshakeRequest(const uint8_t *request, size_t requestSize,
                           const uint8_t token[kTokenSize]) {
  if (!request || !token || requestSize != kHandshakeRequestSize ||
      std::memcmp(request, kMagicAndVersion, sizeof(kMagicAndVersion)) != 0) {
    return false;
  }
  uint8_t difference = 0;
  for (size_t i = 0; i < kTokenSize; ++i) {
    difference |= request[sizeof(kMagicAndVersion) + i] ^ token[i];
  }
  return difference == 0;
}

size_t encodeBootstrap(const char *deviceId, const uint8_t ip[4], uint16_t port,
                       const uint8_t token[kTokenSize], uint8_t *output,
                       size_t outputCapacity) {
  if (!deviceId || !ip || !token || !output) {
    return 0;
  }
  const size_t deviceIdSize = std::strlen(deviceId);
  const size_t size = 5 + 1 + deviceIdSize + 4 + 2 + kTokenSize;
  if (deviceIdSize > kMaxDeviceIdSize || outputCapacity < size) {
    return 0;
  }
  std::memcpy(output, kMagicAndVersion, sizeof(kMagicAndVersion));
  output[5] = static_cast<uint8_t>(deviceIdSize);
  std::memcpy(output + 6, deviceId, deviceIdSize);
  std::memcpy(output + 6 + deviceIdSize, ip, 4);
  writeU16(output + 10 + deviceIdSize, port);
  std::memcpy(output + 12 + deviceIdSize, token, kTokenSize);
  return size;
}

size_t AudioSequence::encode(uint32_t sessionId, const uint8_t *pcm,
                             size_t pcmSize, uint8_t *output,
                             size_t outputCapacity) {
  const size_t wireSize = encodeAudioFrame(sessionId, _next, pcm, pcmSize,
                                           output, outputCapacity);
  if (wireSize) {
    _next++;
  }
  return wireSize;
}

} // namespace MacLinkProtocol
