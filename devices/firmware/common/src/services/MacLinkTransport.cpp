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
      if (MacLinkProtocol::activeSessionMustFail(
              _sessionActive, _active,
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

const char *MacLinkTransport::transportName() const {
  const MacLinkProtocol::Transport transport = _sessionActive ? _active : _selected;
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
  if (_sessionActive || !ready()) {
    return false;
  }
  _sessionId = sessionId;
  _active = _selected;
  _audioSequence.reset();
  clearPending();
  _sessionActive = true;
  if (!sendFrame(MacLinkProtocol::FrameType::Start, kStartPayload,
                 sizeof(kStartPayload))) {
    failSession("Could not start Mac Link");
    return false;
  }
  markStateChanged();
  return true;
}

bool MacLinkTransport::sendAudio(const uint8_t *pcm, size_t pcmSize) {
  if (!_sessionActive || _stopPending || !pcm || pcmSize == 0 ||
      pcmSize > kAudioChunkBytes) {
    return false;
  }
  uint8_t wire[MacLinkProtocol::kMaxWireFrameSize];
  const size_t wireSize =
      _audioSequence.encode(_sessionId, pcm, pcmSize, wire, sizeof(wire));
  if (!wireSize) {
    return false;
  }

  if (_active == MacLinkProtocol::Transport::Bluetooth) {
    if (!sendWire(wire, wireSize, true)) {
      failSession("Bluetooth link too slow");
      return false;
    }
    return true;
  }
  if (_active != MacLinkProtocol::Transport::WiFi || !_tcpAuthenticated) {
    failSession("Wi-Fi link lost");
    return false;
  }

  const MacLinkProtocol::AudioBackpressureAction backpressure =
      MacLinkProtocol::audioBackpressureAction(_pendingCount);
  if (backpressure == MacLinkProtocol::AudioBackpressureAction::Queue) {
    if (!queueTcpFrame(wire, wireSize, 0)) {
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
  if (!queueTcpFrame(wire, wireSize, sent > 0 ? static_cast<size_t>(sent) : 0)) {
    failSession("Wi-Fi link too slow");
    return false;
  }
  return true;
}

bool MacLinkTransport::sendStop() {
  if (!_sessionActive) {
    return false;
  }
  if (_stopPending) {
    return true;
  }
  uint8_t payload[4];
  MacLinkProtocol::writeU32(payload, _audioSequence.next());
  if (_active == MacLinkProtocol::Transport::Bluetooth) {
    if (!sendFrame(MacLinkProtocol::FrameType::Stop, payload,
                   sizeof(payload))) {
      failSession("Mac Link did not finish");
      return false;
    }
    completeSession();
    return true;
  }
  if (_active != MacLinkProtocol::Transport::WiFi || !_tcpAuthenticated) {
    failSession("Mac Link did not finish");
    return false;
  }

  _pendingStopSize = MacLinkProtocol::encodeFrame(
      MacLinkProtocol::FrameType::Stop, 0, _sessionId, payload,
      sizeof(payload), _pendingStop, sizeof(_pendingStop));
  _pendingStopOffset = 0;
  _stopPending = _pendingStopSize != 0;
  if (!_stopPending) {
    failSession("Mac Link did not finish");
    return false;
  }
  if (MacLinkProtocol::stopQueueAction(_pendingCount) ==
      MacLinkProtocol::StopQueueAction::WaitForAudio) {
    return true;
  }
  return drainPendingStop();
}

void MacLinkTransport::sendCancel(uint16_t reason) {
  if (!_sessionActive) {
    return;
  }
  uint8_t payload[2];
  MacLinkProtocol::writeU16(payload, reason);
  if (_active == MacLinkProtocol::Transport::WiFi &&
      (_pendingCount || _stopPending)) {
    closeTcpClient();
  } else {
    const bool sent =
        sendFrame(MacLinkProtocol::FrameType::Cancel, payload, sizeof(payload));
    if (!sent && _active == MacLinkProtocol::Transport::WiFi) {
      closeTcpClient();
    }
  }
  completeSession();
}

bool MacLinkTransport::sendText(const String &text) {
  if (!ready() || _sessionActive || text.length() > MacLinkProtocol::kMaxPayloadSize) {
    return false;
  }
  _active = _selected;
  const bool sent = sendFrame(MacLinkProtocol::FrameType::TextUtf8,
                              reinterpret_cast<const uint8_t *>(text.c_str()),
                              text.length());
  if (!sent && _active == MacLinkProtocol::Transport::WiFi) {
    closeTcpClient();
  }
  _active = MacLinkProtocol::Transport::None;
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
  if (!secured && MacLinkProtocol::activeSessionMustFail(
                      _sessionActive, _active,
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
  if (MacLinkProtocol::activeSessionMustFail(
          _sessionActive, _active, MacLinkProtocol::LinkTeardown::BleLink)) {
    failSession("Mac disconnected");
  }
  _linkConnected = false;
  _linkSecured = false;
  _eventSubscribed = false;
  _audioSubscribed = false;
  _selected = MacLinkProtocol::Transport::None;
  _active = MacLinkProtocol::Transport::None;
  _sessionActive = false;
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
      if (MacLinkProtocol::activeSessionMustFail(
              _sessionActive, _active,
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
  if (_sessionActive) {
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

bool MacLinkTransport::sendFrame(MacLinkProtocol::FrameType type,
                                 const uint8_t *payload, size_t payloadSize,
                                 bool audioCharacteristic) {
  uint8_t wire[MacLinkProtocol::kMaxWireFrameSize];
  const size_t wireSize = MacLinkProtocol::encodeFrame(
      type, 0, _sessionId, payload, payloadSize, wire, sizeof(wire));
  return wireSize && sendWire(wire, wireSize, audioCharacteristic);
}

bool MacLinkTransport::sendWire(const uint8_t *wire, size_t wireSize,
                                bool audioCharacteristic) {
  if (_active == MacLinkProtocol::Transport::WiFi) {
    return _tcpAuthenticated &&
           sendTcpBytes(wire, wireSize) == static_cast<int>(wireSize);
  }
  if (_active == MacLinkProtocol::Transport::Bluetooth) {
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

bool MacLinkTransport::queueTcpFrame(const uint8_t *wire, size_t wireSize,
                                     size_t offset) {
  if (_pendingCount == kPendingFrameCount || wireSize > sizeof(_pending[0].bytes) ||
      offset > wireSize) {
    return false;
  }
  PendingFrame &pending =
      _pending[(_pendingHead + _pendingCount) % kPendingFrameCount];
  std::memcpy(pending.bytes, wire, wireSize);
  pending.size = wireSize;
  pending.offset = offset;
  _pendingCount++;
  return true;
}

void MacLinkTransport::drainTcpFrames() {
  while (_pendingCount && _tcpAuthenticated) {
    PendingFrame &pending = _pending[_pendingHead];
    const int sent =
        sendTcpBytes(pending.bytes + pending.offset, pending.size - pending.offset);
    if (sent > 0) {
      pending.offset += static_cast<size_t>(sent);
      if (pending.offset == pending.size) {
        pending = {};
        _pendingHead = (_pendingHead + 1) % kPendingFrameCount;
        _pendingCount--;
        continue;
      }
    } else if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
      failSession("Wi-Fi link lost");
    }
    break;
  }
  if (_pendingCount == 0 && _stopPending && _tcpAuthenticated) {
    drainPendingStop();
  }
}

bool MacLinkTransport::drainPendingStop() {
  if (!_stopPending || _pendingCount) {
    return true;
  }
  if (!_tcpAuthenticated) {
    failSession("Wi-Fi link lost");
    return false;
  }
  const int sent = sendTcpBytes(_pendingStop + _pendingStopOffset,
                                _pendingStopSize - _pendingStopOffset);
  if (sent > 0) {
    _pendingStopOffset += static_cast<size_t>(sent);
    if (_pendingStopOffset == _pendingStopSize) {
      completeSession();
    }
    return true;
  }
  if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    failSession("Wi-Fi link lost");
    return false;
  }
  return true;
}

void MacLinkTransport::clearPending() {
  for (PendingFrame &pending : _pending) {
    pending = {};
  }
  _pendingHead = 0;
  _pendingCount = 0;
  std::memset(_pendingStop, 0, sizeof(_pendingStop));
  _pendingStopSize = 0;
  _pendingStopOffset = 0;
  _stopPending = false;
}

void MacLinkTransport::completeSession() {
  _sessionActive = false;
  _active = MacLinkProtocol::Transport::None;
  clearPending();
  markStateChanged();
}

void MacLinkTransport::failSession(const char *error) {
  if (!_sessionActive) {
    return;
  }
  _lastError = error;
  if (_active == MacLinkProtocol::Transport::Bluetooth) {
    uint8_t payload[2];
    MacLinkProtocol::writeU16(payload, 2);
    sendFrame(MacLinkProtocol::FrameType::Cancel, payload, sizeof(payload));
  } else if (_active == MacLinkProtocol::Transport::WiFi) {
    // A closed authenticated stream is the cancellation signal when its
    // bounded send queue is already full or the socket has failed.
    closeTcpClient();
  }
  _sessionActive = false;
  _active = MacLinkProtocol::Transport::None;
  clearPending();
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
  if (!subscribed && MacLinkProtocol::activeSessionMustFail(
                         _sessionActive, _active,
                         MacLinkProtocol::LinkTeardown::BleLink)) {
    failSession("Mac Link subscription lost");
  }
  if (!transportAvailable(_selected) && !_sessionActive) {
    _selected = MacLinkProtocol::Transport::None;
  }
  markStateChanged();
}
#endif
