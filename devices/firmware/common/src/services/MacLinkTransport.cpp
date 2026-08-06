#include "MacLinkTransport.h"

#include "diag/Log.h"
#include <BLEAdvertising.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEService.h>
#include <cerrno>
#include <cstring>
#include <esp_system.h>
#include <sys/socket.h>

namespace {
constexpr uint16_t kNotifySubscribed = 0x0001;
constexpr uint8_t kStartPayload[] = {0x00, 0x00, 0x3e, 0x80, 0x01, 0x01};
} // namespace

bool MacLinkTransport::begin(BLEServer *server, BLEAdvertising *advertising) {
  if (_initialized) {
    return true;
  }
  if (!server || !advertising) {
    return false;
  }

  _server = server;
  _service = server->createService(kServiceUuid);
  if (!_service) {
    return false;
  }
  _control = _service->createCharacteristic(
      kControlUuid, BLECharacteristic::PROPERTY_WRITE |
                        BLECharacteristic::PROPERTY_WRITE_NR |
                        BLECharacteristic::PROPERTY_WRITE_ENC);
  _events = _service->createCharacteristic(
      kEventsUuid, BLECharacteristic::PROPERTY_READ |
                       BLECharacteristic::PROPERTY_READ_ENC |
                       BLECharacteristic::PROPERTY_NOTIFY);
  _audio = _service->createCharacteristic(
      kAudioUuid, BLECharacteristic::PROPERTY_READ |
                      BLECharacteristic::PROPERTY_READ_ENC |
                      BLECharacteristic::PROPERTY_NOTIFY);
  if (!_control || !_events || !_audio) {
    return false;
  }

  _control->setAccessPermissions(ESP_GATT_PERM_WRITE_ENCRYPTED);
  _events->setAccessPermissions(ESP_GATT_PERM_READ_ENCRYPTED);
  _audio->setAccessPermissions(ESP_GATT_PERM_READ_ENCRYPTED);
  _control->setCallbacks(this);
  _events->setCallbacks(this);
  _audio->setCallbacks(this);
  rotateToken();
  publishBootstrap();
  if (!_service->start()) {
    return false;
  }
  advertising->addServiceUUID(kServiceUuid);
  _initialized = true;
  return true;
}

void MacLinkTransport::poll(IPAddress localIp) {
  if (!_initialized) {
    return;
  }
  if (localIp != _localIp) {
    _localIp = localIp;
    _bootstrapDirty = true;
    if (_localIp == IPAddress()) {
      const MacLinkProtocol::SessionState session = sessionSnapshot();
      if (MacLinkProtocol::activeSessionMustFail(
              session.active, session.transport,
              MacLinkProtocol::LinkTeardown::WiFi)) {
        failSession("Wi-Fi address lost");
      }
      stopTcp();
      if (_selected == MacLinkProtocol::Transport::WiFi) {
        select(_audioSubscribed ? MacLinkProtocol::Transport::Bluetooth
                                : MacLinkProtocol::Transport::None);
      }
    }
  }
  if (_linkSecured && _eventSubscribed && _bootstrapDirty) {
    publishBootstrap();
  }
  startTcpIfNeeded();
  pollTcp();
  drainTcpFrames();
}

bool MacLinkTransport::ready() const {
  return _initialized && _linkSecured && _eventSubscribed &&
         transportAvailable(_selected);
}

bool MacLinkTransport::sessionActive() const {
  return sessionSnapshot().active;
}

const char *MacLinkTransport::transportName() const {
  const MacLinkProtocol::SessionState session = sessionSnapshot();
  const MacLinkProtocol::Transport transport =
      session.active ? session.transport : _selected;
  switch (transport) {
  case MacLinkProtocol::Transport::Bluetooth:
    return "Bluetooth";
  case MacLinkProtocol::Transport::WiFi:
    return "Wi-Fi";
  default:
    return "Disconnected";
  }
}

bool MacLinkTransport::sendStart(uint32_t sessionId) {
  if (!ready()) {
    return false;
  }
  _audioSequence.reset();
  portENTER_CRITICAL(&_sessionMux);
  const bool started = !_pendingCount && !_stopPending &&
                       MacLinkProtocol::beginSession(_session, _selected,
                                                     sessionId);
  portEXIT_CRITICAL(&_sessionMux);
  if (!started) {
    return false;
  }
  if (!sendFrameOn(_selected, sessionId, MacLinkProtocol::FrameType::Start,
                   kStartPayload, sizeof(kStartPayload))) {
    failSession("Could not start Mac Link");
    return false;
  }
  const MacLinkProtocol::SessionState session = sessionSnapshot();
  if (!session.active || session.sessionId != sessionId) {
    return false;
  }
  markStateChanged();
  return true;
}

bool MacLinkTransport::sendAudio(const uint8_t *pcm, size_t pcmSize) {
  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::SessionState session = _session;
  const bool stopPending = _stopPending;
  const size_t pendingCount = _pendingCount;
  portEXIT_CRITICAL(&_sessionMux);
  if (!session.active || stopPending || !pcm || pcmSize == 0 ||
      pcmSize > kAudioChunkBytes) {
    return false;
  }
  uint8_t wire[MacLinkProtocol::kMaxWireFrameSize];
  const size_t wireSize =
      _audioSequence.encode(session.sessionId, pcm, pcmSize, wire, sizeof(wire));
  if (!wireSize) {
    return false;
  }

  if (session.transport == MacLinkProtocol::Transport::Bluetooth) {
    if (!sendWireOn(session.transport, wire, wireSize, true)) {
      failSession("Bluetooth link too slow");
      return false;
    }
    return true;
  }
  if (session.transport != MacLinkProtocol::Transport::WiFi ||
      !_tcpAuthenticated) {
    failSession("Wi-Fi link lost");
    return false;
  }

  const MacLinkProtocol::AudioBackpressureAction backpressure =
      MacLinkProtocol::audioBackpressureAction(pendingCount);
  if (backpressure == MacLinkProtocol::AudioBackpressureAction::Queue) {
    if (!queueTcpFrame(session.sessionId, wire, wireSize, 0)) {
      failSession("Wi-Fi link too slow");
      return false;
    }
    return true;
  }
  if (backpressure == MacLinkProtocol::AudioBackpressureAction::Overflow) {
    failSession("Wi-Fi link too slow");
    return false;
  }
  const int sent = sendTcpBytes(wire, wireSize);
  if (sent == static_cast<int>(wireSize)) {
    return true;
  }
  if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    failSession("Wi-Fi link lost");
    return false;
  }
  if (!queueTcpFrame(session.sessionId, wire, wireSize,
                     sent > 0 ? static_cast<size_t>(sent) : 0)) {
    failSession("Wi-Fi link too slow");
    return false;
  }
  return true;
}

bool MacLinkTransport::sendStop() {
  const MacLinkProtocol::SessionState session = sessionSnapshot();
  if (!session.active) {
    return false;
  }
  uint8_t payload[4];
  MacLinkProtocol::writeU32(payload, _audioSequence.next());
  uint8_t stopWire[kStopWireSize];
  const size_t stopSize = MacLinkProtocol::encodeFrame(
      MacLinkProtocol::FrameType::Stop, 0, session.sessionId, payload,
      sizeof(payload), stopWire, sizeof(stopWire));
  if (!stopSize) {
    return false;
  }

  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::TerminalClaim claim =
      MacLinkProtocol::claimTerminal(_session);
  const size_t pendingAudio = _pendingCount;
  if (claim.claimed && claim.transport == MacLinkProtocol::Transport::WiFi) {
    std::memcpy(_pendingStop, stopWire, stopSize);
    _pendingStopSize = stopSize;
    _pendingStopOffset = 0;
    _stopPending = true;
  } else if (claim.claimed) {
    clearPendingLocked();
  }
  portEXIT_CRITICAL(&_sessionMux);
  if (!claim.claimed) {
    return false;
  }

  if (claim.transport == MacLinkProtocol::Transport::Bluetooth) {
    const bool sent = sendFrameOn(
        claim.transport, claim.sessionId, MacLinkProtocol::FrameType::Stop,
        payload, sizeof(payload));
    if (!sent) {
      _lastError = "Mac Link did not finish";
    }
    markStateChanged();
    return sent;
  }
  if (claim.transport != MacLinkProtocol::Transport::WiFi ||
      !_tcpAuthenticated) {
    _lastError = "Mac Link did not finish";
    closeTcpClient();
    markStateChanged();
    return false;
  }
  markStateChanged();
  return MacLinkProtocol::stopQueueAction(pendingAudio) ==
                 MacLinkProtocol::StopQueueAction::WaitForAudio
             ? true
             : drainPendingStop();
}

void MacLinkTransport::sendCancel(uint16_t reason) {
  bool hadPending = false;
  const MacLinkProtocol::TerminalClaim claim =
      claimTerminal(true, &hadPending);
  if (!claim.claimed) {
    return;
  }
  uint8_t payload[2];
  MacLinkProtocol::writeU16(payload, reason);
  if (claim.transport == MacLinkProtocol::Transport::WiFi && hadPending) {
    closeTcpClient();
  } else {
    const bool sent = sendFrameOn(
        claim.transport, claim.sessionId, MacLinkProtocol::FrameType::Cancel,
        payload, sizeof(payload));
    if (!sent && claim.transport == MacLinkProtocol::Transport::WiFi) {
      closeTcpClient();
    }
  }
  markStateChanged();
}

bool MacLinkTransport::sendText(const String &text) {
  if (!ready() || sessionActive() ||
      text.length() > MacLinkProtocol::kMaxPayloadSize) {
    return false;
  }
  const MacLinkProtocol::Transport transport = _selected;
  const bool sent = sendFrameOn(
      transport, 0, MacLinkProtocol::FrameType::TextUtf8,
      reinterpret_cast<const uint8_t *>(text.c_str()), text.length());
  if (!sent && transport == MacLinkProtocol::Transport::WiFi) {
    closeTcpClient();
  }
  return sent;
}

void MacLinkTransport::onBleConnected() {
  _linkConnected = true;
  _linkSecured = false;
  _eventSubscribed = false;
  _audioSubscribed = false;
  _selected = MacLinkProtocol::Transport::None;
  _bootstrapDirty = true;
  markStateChanged();
}

void MacLinkTransport::onBleSecurity(bool secured) {
  const MacLinkProtocol::SessionState session = sessionSnapshot();
  if (!secured && MacLinkProtocol::activeSessionMustFail(
                      session.active, session.transport,
                      MacLinkProtocol::LinkTeardown::BleLink)) {
    failSession("Bluetooth security lost");
  }
  _linkSecured = secured;
  _bootstrapDirty = secured;
  if (!secured) {
    stopTcp();
    _selected = MacLinkProtocol::Transport::None;
  }
  markStateChanged();
}

void MacLinkTransport::onBleDisconnected() {
  const MacLinkProtocol::SessionState session = sessionSnapshot();
  if (MacLinkProtocol::activeSessionMustFail(
          session.active, session.transport,
          MacLinkProtocol::LinkTeardown::BleLink)) {
    failSession("Mac disconnected");
  }
  _linkConnected = false;
  _linkSecured = false;
  _eventSubscribed = false;
  _audioSubscribed = false;
  _selected = MacLinkProtocol::Transport::None;
  clearPending();
  stopTcp();
  rotateToken();
  markStateChanged();
}

void MacLinkTransport::rotateToken() {
  esp_fill_random(_token, sizeof(_token));
  _bootstrapDirty = true;
}

void MacLinkTransport::publishBootstrap() {
  if (!_events) {
    return;
  }
  const uint8_t ip[] = {_localIp[0], _localIp[1], _localIp[2], _localIp[3]};
  uint8_t bootstrap[MacLinkProtocol::kMaxBootstrapSize];
  const size_t size = MacLinkProtocol::encodeBootstrap(
      "Chat Stick", ip, MacLinkProtocol::kTcpPort, _token, bootstrap,
      sizeof(bootstrap));
  if (!size) {
    return;
  }
  _events->setValue(bootstrap, size);
  _bootstrapDirty = false;
  if (_linkSecured && _eventSubscribed) {
    _events->notify();
  }
}

void MacLinkTransport::startTcpIfNeeded() {
  if (_tcpListening || !_linkSecured || !_eventSubscribed ||
      _localIp == IPAddress()) {
    return;
  }
  _tcpServer.begin(MacLinkProtocol::kTcpPort);
  _tcpServer.setNoDelay(true);
  _tcpListening = true;
}

void MacLinkTransport::pollTcp() {
  if (!_tcpListening || !_linkSecured) {
    return;
  }
  if (!_tcpClient.connected()) {
    if (_tcpAuthenticated) {
      _tcpAuthenticated = false;
      const MacLinkProtocol::SessionState session = sessionSnapshot();
      if (MacLinkProtocol::activeSessionMustFail(
              session.active, session.transport,
              MacLinkProtocol::LinkTeardown::WiFi)) {
        failSession("Wi-Fi link lost");
      }
      if (_selected == MacLinkProtocol::Transport::WiFi) {
        select(_audioSubscribed ? MacLinkProtocol::Transport::Bluetooth
                                : MacLinkProtocol::Transport::None);
      }
    }
    closeTcpClient();
  }

  if (!_tcpClient.connected() && _tcpServer.hasClient()) {
    _tcpClient = _tcpServer.accept();
    _tcpClient.setNoDelay(true);
    _tcpClient.setTimeout(50);
    _handshakeSize = 0;
    _handshakeStartedAt = millis();
  } else if (_tcpClient.connected() && _tcpServer.hasClient()) {
    WiFiClient extra = _tcpServer.accept();
    extra.stop();
  }
  if (!_tcpClient.connected() || _tcpAuthenticated) {
    return;
  }

  while (_tcpClient.available() &&
         _handshakeSize < MacLinkProtocol::kHandshakeRequestSize) {
    const int read = _tcpClient.read(
        _handshake + _handshakeSize,
        MacLinkProtocol::kHandshakeRequestSize - _handshakeSize);
    if (read <= 0) {
      break;
    }
    _handshakeSize += static_cast<size_t>(read);
  }
  if (_handshakeSize == MacLinkProtocol::kHandshakeRequestSize) {
    if (!MacLinkProtocol::validHandshakeRequest(
            _handshake, _handshakeSize, _token)) {
      closeTcpClient();
      return;
    }
    uint8_t response[MacLinkProtocol::kHandshakeResponseSize];
    MacLinkProtocol::encodeHandshakeResponse(response);
    if (sendTcpBytes(response, sizeof(response)) !=
        static_cast<int>(sizeof(response))) {
      closeTcpClient();
      return;
    }
    _tcpAuthenticated = true;
    markStateChanged();
  } else if (millis() - _handshakeStartedAt > kHandshakeTimeoutMs) {
    closeTcpClient();
  }
}

void MacLinkTransport::stopTcp() {
  closeTcpClient();
  if (_tcpListening) {
    _tcpServer.end();
    _tcpListening = false;
  }
}

void MacLinkTransport::closeTcpClient() {
  if (_tcpClient) {
    _tcpClient.stop();
  }
  _tcpAuthenticated = false;
  _handshakeSize = 0;
  clearPending();
}

void MacLinkTransport::select(MacLinkProtocol::Transport transport) {
  if (sessionActive()) {
    return;
  }
  if (!transportAvailable(transport)) {
    transport = MacLinkProtocol::Transport::None;
  }
  if (_selected != transport) {
    _selected = transport;
    markStateChanged();
  }
}

bool MacLinkTransport::transportAvailable(
    MacLinkProtocol::Transport transport) const {
  switch (transport) {
  case MacLinkProtocol::Transport::Bluetooth:
    return _linkSecured && _eventSubscribed && _audioSubscribed;
  case MacLinkProtocol::Transport::WiFi:
    return _linkSecured && _eventSubscribed && _tcpAuthenticated;
  default:
    return false;
  }
}

bool MacLinkTransport::sendFrameOn(MacLinkProtocol::Transport transport,
                                   uint32_t sessionId,
                                   MacLinkProtocol::FrameType type,
                                   const uint8_t *payload, size_t payloadSize,
                                   bool audioCharacteristic) {
  uint8_t wire[MacLinkProtocol::kMaxWireFrameSize];
  const size_t wireSize = MacLinkProtocol::encodeFrame(
      type, 0, sessionId, payload, payloadSize, wire, sizeof(wire));
  return wireSize &&
         sendWireOn(transport, wire, wireSize, audioCharacteristic);
}

bool MacLinkTransport::sendWireOn(MacLinkProtocol::Transport transport,
                                  const uint8_t *wire, size_t wireSize,
                                  bool audioCharacteristic) {
  if (transport == MacLinkProtocol::Transport::WiFi) {
    return _tcpAuthenticated &&
           sendTcpBytes(wire, wireSize) == static_cast<int>(wireSize);
  }
  if (transport == MacLinkProtocol::Transport::Bluetooth) {
    return sendBleLogical(wire + 4, wireSize - 4,
                          audioCharacteristic ? _audio : _events);
  }
  return false;
}

bool MacLinkTransport::sendBleLogical(const uint8_t *logical,
                                      size_t logicalSize,
                                      BLECharacteristic *characteristic) {
  if (!characteristic || !_audioSubscribed || logicalSize > UINT16_MAX) {
    return false;
  }
  size_t mtu = BLEDevice::getMTU();
  if (_server && _server->getConnectedCount()) {
    const uint16_t peerMtu = _server->getPeerMTU(_server->getConnId());
    if (peerMtu) {
      mtu = min(mtu, static_cast<size_t>(peerMtu));
    }
  }
  const size_t notificationSize =
      MacLinkProtocol::bleNotificationValueSize(mtu);
  if (notificationSize <= MacLinkProtocol::kBleFragmentHeaderSize) {
    return false;
  }
  const size_t payloadCapacity =
      notificationSize - MacLinkProtocol::kBleFragmentHeaderSize;
  const uint16_t frameId = _nextFrameId++;
  uint8_t fragment[MacLinkProtocol::kMaxGattAttributeSize];
  for (size_t offset = 0; offset < logicalSize;) {
    const size_t payloadSize = min(payloadCapacity, logicalSize - offset);
    const size_t fragmentSize = MacLinkProtocol::encodeBleFragment(
        frameId, static_cast<uint16_t>(offset),
        static_cast<uint16_t>(logicalSize), logical + offset, payloadSize,
        fragment, sizeof(fragment));
    if (!fragmentSize) {
      return false;
    }
    characteristic->setValue(fragment, fragmentSize);
    if (characteristic->getLength() != fragmentSize ||
        std::memcmp(characteristic->getData(), fragment, fragmentSize) != 0) {
      return false;
    }
    _notifyAccepted = false;
    _notifyAttempt = true;
    characteristic->notify();
    _notifyAttempt = false;
    if (!_notifyAccepted) {
      return false;
    }
    offset += payloadSize;
  }
  return true;
}

int MacLinkTransport::sendTcpBytes(const uint8_t *bytes, size_t size) {
  if (!_tcpClient.connected()) {
    return -1;
  }
  return static_cast<int>(
      ::send(_tcpClient.fd(), bytes, size, MSG_DONTWAIT));
}

bool MacLinkTransport::queueTcpFrame(uint32_t sessionId, const uint8_t *wire,
                                     size_t wireSize, size_t offset) {
  if (wireSize > sizeof(_pending[0].bytes) || offset > wireSize) {
    return false;
  }
  portENTER_CRITICAL(&_sessionMux);
  if (!_session.active || _session.sessionId != sessionId || _stopPending ||
      _pendingCount == kPendingFrameCount) {
    portEXIT_CRITICAL(&_sessionMux);
    return false;
  }
  PendingFrame &pending =
      _pending[(_pendingHead + _pendingCount) % kPendingFrameCount];
  std::memcpy(pending.bytes, wire, wireSize);
  pending.size = wireSize;
  pending.offset = offset;
  _pendingCount++;
  portEXIT_CRITICAL(&_sessionMux);
  return true;
}

void MacLinkTransport::drainTcpFrames() {
  while (_tcpAuthenticated) {
    uint8_t bytes[MacLinkProtocol::kMaxWireFrameSize];
    size_t remaining = 0;
    size_t offset = 0;
    size_t head = 0;
    uint32_t generation = 0;
    portENTER_CRITICAL(&_sessionMux);
    if (_pendingCount) {
      const PendingFrame &pending = _pending[_pendingHead];
      head = _pendingHead;
      offset = pending.offset;
      remaining = pending.size - pending.offset;
      generation = _pendingGeneration;
      std::memcpy(bytes, pending.bytes + pending.offset, remaining);
    }
    portEXIT_CRITICAL(&_sessionMux);
    if (!remaining) {
      break;
    }

    const int sent = sendTcpBytes(bytes, remaining);
    if (sent > 0) {
      portENTER_CRITICAL(&_sessionMux);
      if (generation == _pendingGeneration && _pendingCount &&
          head == _pendingHead && _pending[head].offset == offset) {
        PendingFrame &pending = _pending[head];
        pending.offset += static_cast<size_t>(sent);
        if (pending.offset == pending.size) {
          pending = {};
          _pendingHead = (_pendingHead + 1) % kPendingFrameCount;
          _pendingCount--;
        }
      }
      portEXIT_CRITICAL(&_sessionMux);
      continue;
    } else if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
      failIo("Wi-Fi link lost");
    }
    break;
  }
  portENTER_CRITICAL(&_sessionMux);
  const bool stopReady = _pendingCount == 0 && _stopPending;
  portEXIT_CRITICAL(&_sessionMux);
  if (stopReady && _tcpAuthenticated) {
    drainPendingStop();
  }
}

bool MacLinkTransport::drainPendingStop() {
  uint8_t bytes[kStopWireSize];
  size_t remaining = 0;
  size_t offset = 0;
  uint32_t generation = 0;
  portENTER_CRITICAL(&_sessionMux);
  if (_stopPending && !_pendingCount) {
    offset = _pendingStopOffset;
    remaining = _pendingStopSize - _pendingStopOffset;
    generation = _pendingGeneration;
    std::memcpy(bytes, _pendingStop + _pendingStopOffset, remaining);
  }
  portEXIT_CRITICAL(&_sessionMux);
  if (!remaining) {
    return true;
  }
  if (!_tcpAuthenticated) {
    failIo("Wi-Fi link lost");
    return false;
  }
  const int sent = sendTcpBytes(bytes, remaining);
  if (sent > 0) {
    bool complete = false;
    portENTER_CRITICAL(&_sessionMux);
    if (generation == _pendingGeneration && _stopPending &&
        _pendingStopOffset == offset) {
      _pendingStopOffset += static_cast<size_t>(sent);
      complete = _pendingStopOffset == _pendingStopSize;
      if (complete) {
        clearPendingLocked();
      }
    }
    portEXIT_CRITICAL(&_sessionMux);
    if (complete) {
      markStateChanged();
    }
    return true;
  }
  if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    failIo("Wi-Fi link lost");
    return false;
  }
  return true;
}

void MacLinkTransport::clearPending() {
  portENTER_CRITICAL(&_sessionMux);
  clearPendingLocked();
  portEXIT_CRITICAL(&_sessionMux);
}

void MacLinkTransport::clearPendingLocked() {
  _pendingHead = 0;
  _pendingCount = 0;
  _pendingStopSize = 0;
  _pendingStopOffset = 0;
  _stopPending = false;
  _pendingGeneration++;
}

MacLinkProtocol::SessionState MacLinkTransport::sessionSnapshot() const {
  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::SessionState session = _session;
  portEXIT_CRITICAL(&_sessionMux);
  return session;
}

MacLinkProtocol::TerminalClaim
MacLinkTransport::claimTerminal(bool clearPendingFrames, bool *hadPending) {
  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::TerminalClaim claim =
      MacLinkProtocol::claimTerminal(_session);
  if (hadPending) {
    *hadPending = claim.claimed && (_pendingCount || _stopPending);
  }
  if (claim.claimed && clearPendingFrames) {
    clearPendingLocked();
  }
  portEXIT_CRITICAL(&_sessionMux);
  return claim;
}

void MacLinkTransport::failSession(const char *error) {
  const MacLinkProtocol::TerminalClaim claim = claimTerminal(true);
  if (!claim.claimed) {
    return;
  }
  _lastError = error;
  if (claim.transport == MacLinkProtocol::Transport::Bluetooth) {
    uint8_t payload[2];
    MacLinkProtocol::writeU16(payload, 2);
    sendFrameOn(claim.transport, claim.sessionId,
                MacLinkProtocol::FrameType::Cancel, payload, sizeof(payload));
  } else if (claim.transport == MacLinkProtocol::Transport::WiFi) {
    // A closed authenticated stream is the cancellation signal when its
    // bounded send queue is already full or the socket has failed.
    closeTcpClient();
  }
  markStateChanged();
  Log::client("MAC_LINK", "%s", error);
}

void MacLinkTransport::failIo(const char *error) {
  if (sessionActive()) {
    failSession(error);
    return;
  }
  _lastError = error;
  closeTcpClient();
  markStateChanged();
  Log::client("MAC_LINK", "%s", error);
}

void MacLinkTransport::markStateChanged() { _stateVersion++; }

void MacLinkTransport::onWrite(BLECharacteristic *characteristic) {
  if (characteristic != _control || !_linkSecured ||
      characteristic->getLength() != 1) {
    return;
  }
  const uint8_t value = characteristic->getData()[0];
  if (value == static_cast<uint8_t>(MacLinkProtocol::Transport::Bluetooth)) {
    select(MacLinkProtocol::Transport::Bluetooth);
  } else if (value == static_cast<uint8_t>(MacLinkProtocol::Transport::WiFi)) {
    select(MacLinkProtocol::Transport::WiFi);
  }
}

void MacLinkTransport::onStatus(BLECharacteristic *, Status status,
                                uint32_t) {
  if (_notifyAttempt && status == SUCCESS_NOTIFY) {
    _notifyAccepted = true;
  }
}

#if defined(CONFIG_NIMBLE_ENABLED)
void MacLinkTransport::onWrite(BLECharacteristic *characteristic,
                               ble_gap_conn_desc *) {
  onWrite(characteristic);
}

void MacLinkTransport::onSubscribe(BLECharacteristic *characteristic,
                                   ble_gap_conn_desc *, uint16_t subValue) {
  const bool subscribed = (subValue & kNotifySubscribed) != 0;
  if (characteristic == _events) {
    _eventSubscribed = subscribed;
    _bootstrapDirty = subscribed;
  } else if (characteristic == _audio) {
    _audioSubscribed = subscribed;
  }
  const MacLinkProtocol::SessionState session = sessionSnapshot();
  if (!subscribed && MacLinkProtocol::activeSessionMustFail(
                         session.active, session.transport,
                         MacLinkProtocol::LinkTeardown::BleLink)) {
    failSession("Mac Link subscription lost");
  }
  if (!transportAvailable(_selected) && !sessionActive()) {
    _selected = MacLinkProtocol::Transport::None;
  }
  markStateChanged();
}
#endif
