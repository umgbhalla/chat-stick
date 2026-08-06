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
      const MacLinkProtocol::TeardownClaim teardown =
          beginTeardown(MacLinkProtocol::LinkTeardown::WiFi);
      handleTeardown(teardown, "Wi-Fi address lost");
      select(transportAvailable(MacLinkProtocol::Transport::Bluetooth)
                 ? MacLinkProtocol::Transport::Bluetooth
                 : MacLinkProtocol::Transport::None);
    }
  }
  const MacLinkProtocol::SessionState state = sessionSnapshot();
  if (state.linkSecured && state.eventSubscribed && _bootstrapDirty) {
    publishBootstrap();
  }
  startTcpIfNeeded();
  pollTcp();
  drainTcpFrames();
}

bool MacLinkTransport::ready() const {
  return _initialized && MacLinkProtocol::ready(sessionSnapshot());
}

bool MacLinkTransport::linkConnected() const {
  return _linkConnected && sessionSnapshot().linkSecured;
}

bool MacLinkTransport::sessionActive() const {
  return sessionSnapshot().active;
}

const char *MacLinkTransport::transportName() const {
  const MacLinkProtocol::SessionState session = sessionSnapshot();
  const MacLinkProtocol::Transport transport =
      (session.active || session.terminalPending) ? session.transport
                                                  : session.selected;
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
  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::SessionToken session =
      (!_pendingCount && !_stopPending && _initialized)
          ? MacLinkProtocol::beginSession(_session, sessionId)
          : MacLinkProtocol::SessionToken{};
  portEXIT_CRITICAL(&_sessionMux);
  if (!session.admitted) {
    return false;
  }
  if (!sendFrameOn(session.transport, session.sessionId, session.generation,
                   MacLinkProtocol::FrameType::Start, kStartPayload,
                   sizeof(kStartPayload))) {
    failSession(session.generation, "Could not start Mac Link");
    return false;
  }
  if (!canContinue(session.generation)) {
    return false;
  }
  markStateChanged();
  return true;
}

bool MacLinkTransport::sendAudio(const uint8_t *pcm, size_t pcmSize) {
  if (!pcm || pcmSize == 0 || pcmSize > kAudioChunkBytes) {
    return false;
  }
  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::AudioClaim audio =
      MacLinkProtocol::claimAudio(_session);
  const bool stopPending = _stopPending;
  const size_t pendingCount = _pendingCount;
  const bool tcpAuthenticated = _session.tcpAuthenticated;
  portEXIT_CRITICAL(&_sessionMux);
  if (!audio.admitted) {
    return false;
  }
  if (stopPending) {
    finishAudio(audio.generation);
    return false;
  }
  uint8_t wire[MacLinkProtocol::kMaxWireFrameSize];
  const size_t wireSize = MacLinkProtocol::encodeAudioFrame(
      audio.sessionId, audio.sequence, pcm, pcmSize, wire, sizeof(wire));
  if (!wireSize) {
    finishAudio(audio.generation);
    return false;
  }

  if (!canFinishAudio(audio.generation)) {
    finishAudio(audio.generation);
    return false;
  }
  if (audio.transport == MacLinkProtocol::Transport::Bluetooth) {
    const bool sent = sendWireOn(audio.transport, audio.generation, wire,
                                 wireSize, true);
    finishAudio(audio.generation);
    if (!sent) {
      failSession(audio.generation, "Bluetooth link too slow");
      return false;
    }
    return true;
  }
  if (audio.transport != MacLinkProtocol::Transport::WiFi ||
      !tcpAuthenticated) {
    finishAudio(audio.generation);
    failIo(audio.generation, "Wi-Fi link lost");
    return false;
  }

  const MacLinkProtocol::AudioBackpressureAction backpressure =
      MacLinkProtocol::audioBackpressureAction(pendingCount);
  if (backpressure == MacLinkProtocol::AudioBackpressureAction::Queue) {
    const bool queued = queueTcpFrame(audio.generation, wire, wireSize, 0);
    finishAudio(audio.generation);
    if (!queued) {
      failIo(audio.generation, "Wi-Fi link too slow");
      return false;
    }
    return true;
  }
  if (backpressure == MacLinkProtocol::AudioBackpressureAction::Overflow) {
    finishAudio(audio.generation);
    failIo(audio.generation, "Wi-Fi link too slow");
    return false;
  }
  const int sent = sendTcpBytes(wire, wireSize);
  if (sent == static_cast<int>(wireSize)) {
    finishAudio(audio.generation);
    return true;
  }
  if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    finishAudio(audio.generation);
    failIo(audio.generation, "Wi-Fi link lost");
    return false;
  }
  const bool queued = queueTcpFrame(
      audio.generation, wire, wireSize,
      sent > 0 ? static_cast<size_t>(sent) : 0);
  finishAudio(audio.generation);
  if (!queued) {
    failIo(audio.generation, "Wi-Fi link too slow");
    return false;
  }
  return true;
}

bool MacLinkTransport::sendStop() {
  const MacLinkProtocol::SessionToken session =
      MacLinkProtocol::sessionToken(sessionSnapshot());
  if (!session.admitted) {
    return false;
  }
  uint8_t payload[4];
  uint8_t stopWire[kStopWireSize];
  size_t stopSize = 0;
  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::TerminalClaim claim =
      MacLinkProtocol::claimTerminal(_session, session.generation);
  if (claim.claimed) {
    MacLinkProtocol::writeU32(payload, claim.nextAudioSequence);
    stopSize = MacLinkProtocol::encodeFrame(
        MacLinkProtocol::FrameType::Stop, 0, claim.sessionId, payload,
        sizeof(payload), stopWire, sizeof(stopWire));
  }
  const size_t pendingAudio =
      _pendingCount + (_session.audioInFlight ? 1 : 0);
  if (claim.claimed && stopSize &&
      claim.transport == MacLinkProtocol::Transport::WiFi) {
    std::memcpy(_pendingStop, stopWire, stopSize);
    _pendingStopSize = stopSize;
    _pendingStopOffset = 0;
    _pendingStopSessionGeneration = claim.generation;
    _stopPending = true;
  } else if (claim.claimed) {
    clearPendingLocked();
  }
  portEXIT_CRITICAL(&_sessionMux);
  if (!claim.claimed) {
    return false;
  }
  if (!stopSize) {
    finishTerminal(claim.generation);
    return false;
  }

  if (claim.transport == MacLinkProtocol::Transport::Bluetooth) {
    if (!beginTerminalIo(claim.generation)) {
      finishTerminal(claim.generation);
      return false;
    }
    const bool sent = sendFrameOn(
        claim.transport, claim.sessionId, claim.generation,
        MacLinkProtocol::FrameType::Stop, payload, sizeof(payload));
    if (!sent) {
      _lastError = "Mac Link did not finish";
    }
    finishTerminal(claim.generation);
    markStateChanged();
    return sent;
  }
  if (claim.transport != MacLinkProtocol::Transport::WiFi ||
      !sessionSnapshot().tcpAuthenticated) {
    _lastError = "Mac Link did not finish";
    if (beginTerminalIo(claim.generation)) {
      closeTcpClient();
    }
    finishTerminal(claim.generation);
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
  const MacLinkProtocol::SessionToken session =
      MacLinkProtocol::sessionToken(sessionSnapshot());
  if (!session.admitted) {
    return;
  }
  bool hadPending = false;
  const MacLinkProtocol::TerminalClaim claim =
      claimTerminal(session.generation, true, &hadPending);
  if (!claim.claimed) {
    return;
  }
  uint8_t payload[2];
  MacLinkProtocol::writeU16(payload, reason);
  if (!beginTerminalIo(claim.generation)) {
    finishTerminal(claim.generation);
    return;
  }
  if (claim.transport == MacLinkProtocol::Transport::WiFi && hadPending) {
    closeTcpClient();
  } else {
    const bool sent = sendFrameOn(
        claim.transport, claim.sessionId, claim.generation,
        MacLinkProtocol::FrameType::Cancel, payload, sizeof(payload));
    if (!sent && claim.transport == MacLinkProtocol::Transport::WiFi) {
      closeTcpClient();
    }
  }
  finishTerminal(claim.generation);
  markStateChanged();
}

bool MacLinkTransport::sendText(const String &text) {
  const MacLinkProtocol::SessionState state = sessionSnapshot();
  if (!_initialized || !MacLinkProtocol::ready(state) || state.active ||
      text.length() > MacLinkProtocol::kMaxPayloadSize) {
    return false;
  }
  const MacLinkProtocol::Transport transport = state.selected;
  const bool sent = sendFrameOn(
      transport, 0, 0, MacLinkProtocol::FrameType::TextUtf8,
      reinterpret_cast<const uint8_t *>(text.c_str()), text.length());
  if (!sent && transport == MacLinkProtocol::Transport::WiFi) {
    if (!sessionSnapshot().tearingDown) {
      closeTcpClient();
    }
  }
  return sent;
}

void MacLinkTransport::onBleConnected() {
  const MacLinkProtocol::TeardownClaim teardown =
      beginTeardown(MacLinkProtocol::LinkTeardown::BleLink);
  _linkConnected = true;
  handleTeardown(teardown, "Mac link reset");
  _bootstrapDirty = true;
  markStateChanged();
}

void MacLinkTransport::onBleSecurity(bool secured) {
  if (secured) {
    portENTER_CRITICAL(&_sessionMux);
    MacLinkProtocol::setBleSecurity(_session, true);
    portEXIT_CRITICAL(&_sessionMux);
  } else {
    const MacLinkProtocol::TeardownClaim teardown =
        beginTeardown(MacLinkProtocol::LinkTeardown::BleLink);
    handleTeardown(teardown, "Bluetooth security lost");
  }
  _bootstrapDirty = secured;
  markStateChanged();
}

void MacLinkTransport::onBleDisconnected() {
  const MacLinkProtocol::TeardownClaim teardown =
      beginTeardown(MacLinkProtocol::LinkTeardown::BleLink);
  _linkConnected = false;
  handleTeardown(teardown, "Mac disconnected");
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
  const MacLinkProtocol::SessionState state = sessionSnapshot();
  if (state.linkSecured && state.eventSubscribed) {
    _events->notify();
  }
}

void MacLinkTransport::startTcpIfNeeded() {
  const MacLinkProtocol::SessionState state = sessionSnapshot();
  if (_tcpListening || state.tearingDown || !state.linkSecured ||
      !state.eventSubscribed ||
      _localIp == IPAddress()) {
    return;
  }
  _tcpServer.begin(MacLinkProtocol::kTcpPort);
  _tcpServer.setNoDelay(true);
  _tcpListening = true;
}

void MacLinkTransport::pollTcp() {
  const MacLinkProtocol::SessionState initialState = sessionSnapshot();
  if (!_tcpListening || !initialState.linkSecured ||
      initialState.tearingDown) {
    return;
  }
  if (!_tcpClient.connected()) {
    if (initialState.tcpAuthenticated) {
      const MacLinkProtocol::TeardownClaim teardown =
          beginTeardown(MacLinkProtocol::LinkTeardown::WiFi);
      handleTeardown(teardown, "Wi-Fi link lost");
      select(transportAvailable(MacLinkProtocol::Transport::Bluetooth)
                 ? MacLinkProtocol::Transport::Bluetooth
                 : MacLinkProtocol::Transport::None);
    }
    if (!sessionSnapshot().tearingDown) {
      closeTcpClient();
    }
  }

  if (sessionSnapshot().tearingDown) {
    return;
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
  if (!_tcpClient.connected() || sessionSnapshot().tcpAuthenticated) {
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
    portENTER_CRITICAL(&_sessionMux);
    MacLinkProtocol::setTcpAuthenticated(_session, true);
    portEXIT_CRITICAL(&_sessionMux);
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
  _handshakeSize = 0;
  portENTER_CRITICAL(&_sessionMux);
  MacLinkProtocol::setTcpAuthenticated(_session, false);
  portEXIT_CRITICAL(&_sessionMux);
  clearPending();
}

void MacLinkTransport::select(MacLinkProtocol::Transport transport) {
  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::Transport previous = _session.selected;
  const bool selected = MacLinkProtocol::selectTransport(_session, transport);
  const MacLinkProtocol::Transport current = _session.selected;
  portEXIT_CRITICAL(&_sessionMux);
  if (selected && previous != current) {
    markStateChanged();
  }
}

bool MacLinkTransport::transportAvailable(
    MacLinkProtocol::Transport transport) const {
  return MacLinkProtocol::transportAvailable(sessionSnapshot(), transport);
}

bool MacLinkTransport::sendFrameOn(MacLinkProtocol::Transport transport,
                                   uint32_t sessionId,
                                   MacLinkProtocol::SessionGeneration generation,
                                   MacLinkProtocol::FrameType type,
                                   const uint8_t *payload, size_t payloadSize,
                                   bool audioCharacteristic) {
  uint8_t wire[MacLinkProtocol::kMaxWireFrameSize];
  const size_t wireSize = MacLinkProtocol::encodeFrame(
      type, 0, sessionId, payload, payloadSize, wire, sizeof(wire));
  return wireSize && sendWireOn(transport, generation, wire, wireSize,
                                audioCharacteristic);
}

bool MacLinkTransport::sendWireOn(MacLinkProtocol::Transport transport,
                                  MacLinkProtocol::SessionGeneration generation,
                                  const uint8_t *wire, size_t wireSize,
                                  bool audioCharacteristic) {
  const MacLinkProtocol::SessionState state = sessionSnapshot();
  if (generation != 0 &&
      (state.generation != generation ||
       (!state.active && !state.terminalPending))) {
    return false;
  }
  if (transport == MacLinkProtocol::Transport::WiFi) {
    return state.tcpAuthenticated &&
           sendTcpBytes(wire, wireSize) == static_cast<int>(wireSize);
  }
  if (transport == MacLinkProtocol::Transport::Bluetooth) {
    return sendBleLogical(wire + 4, wireSize - 4,
                          audioCharacteristic ? _audio : _events, generation);
  }
  return false;
}

bool MacLinkTransport::sendBleLogical(const uint8_t *logical,
                                      size_t logicalSize,
                                      BLECharacteristic *characteristic,
                                      MacLinkProtocol::SessionGeneration generation) {
  const MacLinkProtocol::SessionState initialState = sessionSnapshot();
  const bool subscribed = characteristic == _audio
                              ? initialState.audioSubscribed
                              : initialState.eventSubscribed;
  if (!characteristic || !subscribed || logicalSize > UINT16_MAX) {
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
    const MacLinkProtocol::SessionState state = sessionSnapshot();
    if (generation != 0 && state.generation != generation) {
      return false;
    }
    if (!state.linkSecured || state.tearingDown ||
        (characteristic == _audio ? !state.audioSubscribed
                                  : !state.eventSubscribed)) {
      return false;
    }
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

bool MacLinkTransport::queueTcpFrame(
    MacLinkProtocol::SessionGeneration generation, const uint8_t *wire,
    size_t wireSize, size_t offset) {
  if (wireSize > sizeof(_pending[0].bytes) || offset > wireSize) {
    return false;
  }
  portENTER_CRITICAL(&_sessionMux);
  if (!MacLinkProtocol::canFinishAudio(_session, generation) ||
      _pendingCount == kPendingFrameCount) {
    portEXIT_CRITICAL(&_sessionMux);
    return false;
  }
  PendingFrame &pending =
      _pending[(_pendingHead + _pendingCount) % kPendingFrameCount];
  std::memcpy(pending.bytes, wire, wireSize);
  pending.size = wireSize;
  pending.offset = offset;
  pending.generation = generation;
  _pendingCount++;
  portEXIT_CRITICAL(&_sessionMux);
  return true;
}

void MacLinkTransport::drainTcpFrames() {
  while (sessionSnapshot().tcpAuthenticated) {
    uint8_t bytes[MacLinkProtocol::kMaxWireFrameSize];
    size_t remaining = 0;
    size_t offset = 0;
    size_t head = 0;
    uint32_t generation = 0;
    MacLinkProtocol::SessionGeneration sessionGeneration = 0;
    bool audioClaimed = false;
    portENTER_CRITICAL(&_sessionMux);
    if (_pendingCount) {
      const PendingFrame &pending = _pending[_pendingHead];
      sessionGeneration = pending.generation;
      audioClaimed =
          MacLinkProtocol::claimAudioContinuation(_session, sessionGeneration);
      if (audioClaimed) {
        head = _pendingHead;
        offset = pending.offset;
        remaining = pending.size - pending.offset;
        generation = _pendingGeneration;
        std::memcpy(bytes, pending.bytes + pending.offset, remaining);
      } else {
        clearPendingLocked();
      }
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
      finishAudio(sessionGeneration);
      continue;
    } else if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
      finishAudio(sessionGeneration);
      failIo(sessionGeneration, "Wi-Fi link lost");
      break;
    }
    if (audioClaimed) {
      finishAudio(sessionGeneration);
    }
    break;
  }
  portENTER_CRITICAL(&_sessionMux);
  const bool stopReady = _pendingCount == 0 && _stopPending &&
                         _session.audioInFlight == 0;
  portEXIT_CRITICAL(&_sessionMux);
  if (stopReady && sessionSnapshot().tcpAuthenticated) {
    drainPendingStop();
  }
}

bool MacLinkTransport::drainPendingStop() {
  uint8_t bytes[kStopWireSize];
  size_t remaining = 0;
  size_t offset = 0;
  uint32_t generation = 0;
  MacLinkProtocol::SessionGeneration sessionGeneration = 0;
  portENTER_CRITICAL(&_sessionMux);
  if (_stopPending && !_pendingCount && _session.audioInFlight == 0) {
    offset = _pendingStopOffset;
    remaining = _pendingStopSize - _pendingStopOffset;
    generation = _pendingGeneration;
    sessionGeneration = _pendingStopSessionGeneration;
    std::memcpy(bytes, _pendingStop + _pendingStopOffset, remaining);
  }
  portEXIT_CRITICAL(&_sessionMux);
  if (!remaining) {
    return true;
  }
  const MacLinkProtocol::SessionState state = sessionSnapshot();
  if (state.generation != sessionGeneration || !state.terminalPending) {
    return false;
  }
  if (!state.tcpAuthenticated) {
    failIo(sessionGeneration, "Wi-Fi link lost");
    return false;
  }
  if (!beginTerminalIo(sessionGeneration)) {
    finishTerminal(sessionGeneration);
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
      finishTerminal(sessionGeneration);
      markStateChanged();
    } else {
      endTerminalIo(sessionGeneration);
    }
    return true;
  }
  if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    _lastError = "Wi-Fi link lost";
    closeTcpClient();
    finishTerminal(sessionGeneration);
    markStateChanged();
    Log::client("MAC_LINK", "%s", "Wi-Fi link lost");
    return false;
  }
  endTerminalIo(sessionGeneration);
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
  _pendingStopSessionGeneration = 0;
  _stopPending = false;
  _pendingGeneration++;
}

MacLinkProtocol::SessionState MacLinkTransport::sessionSnapshot() const {
  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::SessionState session = _session;
  portEXIT_CRITICAL(&_sessionMux);
  return session;
}

bool MacLinkTransport::canContinue(
    MacLinkProtocol::SessionGeneration generation) const {
  portENTER_CRITICAL(&_sessionMux);
  const bool current =
      MacLinkProtocol::canContinueSession(_session, generation);
  portEXIT_CRITICAL(&_sessionMux);
  return current;
}

bool MacLinkTransport::canFinishAudio(
    MacLinkProtocol::SessionGeneration generation) const {
  portENTER_CRITICAL(&_sessionMux);
  const bool current = MacLinkProtocol::canFinishAudio(_session, generation);
  portEXIT_CRITICAL(&_sessionMux);
  return current;
}

void MacLinkTransport::finishAudio(
    MacLinkProtocol::SessionGeneration generation) {
  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::TeardownCompletion completion =
      MacLinkProtocol::finishAudio(_session, generation);
  portEXIT_CRITICAL(&_sessionMux);
  finishDeferredTeardown(completion);
}

bool MacLinkTransport::beginTerminalIo(
    MacLinkProtocol::SessionGeneration generation) {
  portENTER_CRITICAL(&_sessionMux);
  const bool started = MacLinkProtocol::beginTerminalIo(_session, generation);
  portEXIT_CRITICAL(&_sessionMux);
  return started;
}

void MacLinkTransport::endTerminalIo(
    MacLinkProtocol::SessionGeneration generation) {
  portENTER_CRITICAL(&_sessionMux);
  MacLinkProtocol::endTerminalIo(_session, generation);
  portEXIT_CRITICAL(&_sessionMux);
}

MacLinkProtocol::TerminalClaim
MacLinkTransport::claimTerminal(
    MacLinkProtocol::SessionGeneration expectedGeneration,
    bool clearPendingFrames, bool *hadPending) {
  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::TerminalClaim claim =
      MacLinkProtocol::claimTerminal(_session, expectedGeneration);
  if (hadPending) {
    *hadPending = claim.claimed && (_pendingCount || _stopPending);
  }
  if (claim.claimed && clearPendingFrames) {
    clearPendingLocked();
  }
  portEXIT_CRITICAL(&_sessionMux);
  return claim;
}

void MacLinkTransport::finishTerminal(
    MacLinkProtocol::SessionGeneration generation) {
  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::TeardownCompletion completion =
      MacLinkProtocol::finishTerminal(_session, generation);
  portEXIT_CRITICAL(&_sessionMux);
  finishDeferredTeardown(completion);
}

MacLinkProtocol::TeardownClaim
MacLinkTransport::beginTeardown(MacLinkProtocol::LinkTeardown teardown) {
  portENTER_CRITICAL(&_sessionMux);
  const MacLinkProtocol::TeardownClaim claim =
      MacLinkProtocol::beginTeardown(_session, teardown);
  if (claim.terminal.claimed) {
    clearPendingLocked();
  }
  portEXIT_CRITICAL(&_sessionMux);
  return claim;
}

void MacLinkTransport::finishTeardown() {
  portENTER_CRITICAL(&_sessionMux);
  MacLinkProtocol::finishTeardown(_session);
  portEXIT_CRITICAL(&_sessionMux);
}

void MacLinkTransport::handleTeardown(
    const MacLinkProtocol::TeardownClaim &teardown, const char *error) {
  if (!teardown.started) {
    return;
  }
  if (teardown.waitingForTerminal) {
    _lastError = error;
    MacLinkProtocol::TeardownCompletion completion;
    portENTER_CRITICAL(&_sessionMux);
    if (!_session.terminalIoInFlight) {
      clearPendingLocked();
      completion =
          MacLinkProtocol::finishTerminal(_session, _session.generation);
    }
    portEXIT_CRITICAL(&_sessionMux);
    markStateChanged();
    Log::client("MAC_LINK", "%s", error);
    finishDeferredTeardown(completion);
    return;
  }
  finishTeardownTerminal(teardown.terminal, error);
  stopTcp();
  finishTeardown();
}

void MacLinkTransport::finishDeferredTeardown(
    const MacLinkProtocol::TeardownCompletion &completion) {
  if (!completion.ready) {
    return;
  }
  stopTcp();
  finishTeardown();
  markStateChanged();
}

void MacLinkTransport::failSession(
    MacLinkProtocol::SessionGeneration generation, const char *error) {
  const MacLinkProtocol::TerminalClaim claim =
      claimTerminal(generation, true);
  if (!claim.claimed) {
    return;
  }
  _lastError = error;
  if (!beginTerminalIo(claim.generation)) {
    finishTerminal(claim.generation);
    return;
  }
  if (claim.transport == MacLinkProtocol::Transport::Bluetooth) {
    uint8_t payload[2];
    MacLinkProtocol::writeU16(payload, 2);
    sendFrameOn(claim.transport, claim.sessionId, claim.generation,
                MacLinkProtocol::FrameType::Cancel, payload, sizeof(payload));
  } else if (claim.transport == MacLinkProtocol::Transport::WiFi) {
    // A closed authenticated stream is the cancellation signal when its
    // bounded send queue is already full or the socket has failed.
    closeTcpClient();
  }
  finishTerminal(claim.generation);
  markStateChanged();
  Log::client("MAC_LINK", "%s", error);
}

void MacLinkTransport::failIo(
    MacLinkProtocol::SessionGeneration generation, const char *error) {
  const MacLinkProtocol::SessionState state = sessionSnapshot();
  if (state.generation != generation) {
    return;
  }
  if (state.active) {
    failSession(generation, error);
    return;
  }
  if (!state.terminalPending) {
    return;
  }
  if (state.terminalIoInFlight) {
    _lastError = error;
    markStateChanged();
    Log::client("MAC_LINK", "%s", error);
    return;
  }
  _lastError = error;
  closeTcpClient();
  finishTerminal(generation);
  markStateChanged();
  Log::client("MAC_LINK", "%s", error);
}

void MacLinkTransport::finishTeardownTerminal(
    const MacLinkProtocol::TerminalClaim &claim, const char *error) {
  if (!claim.claimed) {
    return;
  }
  _lastError = error;
  if (claim.transport == MacLinkProtocol::Transport::WiFi) {
    closeTcpClient();
  } else {
    clearPending();
  }
  finishTerminal(claim.generation);
  markStateChanged();
  Log::client("MAC_LINK", "%s", error);
}

void MacLinkTransport::markStateChanged() { _stateVersion++; }

void MacLinkTransport::onWrite(BLECharacteristic *characteristic) {
  if (characteristic != _control || !sessionSnapshot().linkSecured ||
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
  if (subscribed) {
    portENTER_CRITICAL(&_sessionMux);
    if (characteristic == _events) {
      MacLinkProtocol::setSubscription(
          _session, MacLinkProtocol::Subscription::Events, true);
    } else if (characteristic == _audio) {
      MacLinkProtocol::setSubscription(
          _session, MacLinkProtocol::Subscription::Audio, true);
    }
    portEXIT_CRITICAL(&_sessionMux);
    if (characteristic == _events) {
      _bootstrapDirty = true;
    }
  } else {
    const MacLinkProtocol::TeardownClaim teardown =
        beginTeardown(MacLinkProtocol::LinkTeardown::BleLink);
    handleTeardown(teardown, "Mac Link subscription lost");
  }
  markStateChanged();
}
#endif
