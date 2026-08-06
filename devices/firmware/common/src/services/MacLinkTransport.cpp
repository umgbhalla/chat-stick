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

  if (applyInboxes()) {
    return;
  }
  if (localIp != _localIp) {
    const bool lost = localIp == IPAddress();
    _localIp = localIp;
    _bootstrap.markDirty();
    if (lost) {
      MacLinkProtocol::OwnerFailure failure;
      portENTER_CRITICAL(&_inboxMux);
      _owner.tcpLost(_capture);
      failure = _owner.takeFailure();
      portEXIT_CRITICAL(&_inboxMux);
      setFailureError(failure);
      applyOwnerSideEffects();
      stopTcp();
      return;
    }
  }

  const MacLinkProtocol::OwnerView state = ownerView();
  bool urgentOwner = false;
  bool activeOwner = false;
  portENTER_CRITICAL(&_inboxMux);
  urgentOwner = _owner.hasUrgentWork(_capture);
  activeOwner = _owner.hasActiveWork(_capture);
  portEXIT_CRITICAL(&_inboxMux);
  const MacLinkProtocol::PollWork work = MacLinkProtocol::pollPriority(
      urgentOwner, activeOwner,
      _bootstrap.pending(state.secured, state.eventSubscribed),
      _handshakeResponseOffset != 0);
  if (work == MacLinkProtocol::PollWork::UrgentOwner) {
    MacLinkProtocol::OwnerFailure failure;
    portENTER_CRITICAL(&_inboxMux);
    _owner.applyUrgent(_capture);
    failure = _owner.takeFailure();
    portEXIT_CRITICAL(&_inboxMux);
    setFailureError(failure);
    applyOwnerSideEffects();
    return;
  }
  if (work == MacLinkProtocol::PollWork::ActiveOwner &&
      performOwnerAction()) {
    return;
  }
  if (work == MacLinkProtocol::PollWork::Bootstrap && publishBootstrap()) {
    return;
  }
  startTcpIfNeeded();
  if (pollTcp()) {
    return;
  }
  performOwnerAction();
}

bool MacLinkTransport::ready() const {
  return _initialized && ownerView().ready;
}

bool MacLinkTransport::linkConnected() const {
  const MacLinkProtocol::OwnerView state = ownerView();
  return state.connected && state.secured;
}

bool MacLinkTransport::sessionActive() const {
  return ownerView().sessionActive;
}

bool MacLinkTransport::captureIdle() const {
  bool idle = false;
  portENTER_CRITICAL(&_inboxMux);
  idle = !_capture.startPending && _capture.audioCount == 0 &&
         _capture.terminal == MacLinkProtocol::TerminalIntent::None &&
         !_owner.hasPendingAction();
  portEXIT_CRITICAL(&_inboxMux);
  return idle;
}

MacLinkProtocol::CaptureServiceResult
MacLinkTransport::serviceCapture(IPAddress localIp, uint32_t maxMillis) {
  MacLinkProtocol::Transport transport = MacLinkProtocol::Transport::None;
  size_t audioCount = 0;
  bool includeStart = false;
  portENTER_CRITICAL(&_inboxMux);
  const MacLinkProtocol::OwnerView state = _owner.view();
  transport = state.sessionActive ? state.activeTransport : state.selected;
  audioCount = _capture.audioCount;
  includeStart = _capture.startPending || _owner.hasPendingAction();
  portEXIT_CRITICAL(&_inboxMux);

  size_t polls = MacLinkProtocol::captureServiceActionBudget(
      transport, audioCount, includeStart, currentBleValueSize());
  polls = max(polls, static_cast<size_t>(16));
  const uint32_t startedAt = millis();
  for (size_t i = 0; i < polls && millis() - startedAt < maxMillis; ++i) {
    if (captureIdle()) {
      break;
    }
    poll(localIp);
    delay(1);
  }
  return MacLinkProtocol::classifyCaptureService(
      ownerView(), transport, captureIdle(), _lastError[0] != '\0');
}

const char *MacLinkTransport::transportName() const {
  const MacLinkProtocol::OwnerView state = ownerView();
  const MacLinkProtocol::Transport transport =
      state.sessionActive ? state.activeTransport : state.selected;
  switch (transport) {
  case MacLinkProtocol::Transport::Bluetooth:
    return "Bluetooth";
  case MacLinkProtocol::Transport::WiFi:
    return "Wi-Fi";
  default:
    return "Disconnected";
  }
}

uint32_t MacLinkTransport::stateVersion() const { return ownerVersion(); }

bool MacLinkTransport::sendStart(uint32_t sessionId) {
  portENTER_CRITICAL(&_inboxMux);
  const bool admitted = MacLinkProtocol::admitStart(
      _capture, _owner.view(), sessionId);
  portEXIT_CRITICAL(&_inboxMux);
  if (admitted) {
    _lastError = "";
  }
  return admitted;
}

bool MacLinkTransport::sendAudio(const uint8_t *pcm, size_t pcmSize) {
  portENTER_CRITICAL(&_inboxMux);
  const bool admitted =
      MacLinkProtocol::admitAudio(_capture, pcm, pcmSize);
  portEXIT_CRITICAL(&_inboxMux);
  return admitted;
}

bool MacLinkTransport::sendStop() {
  portENTER_CRITICAL(&_inboxMux);
  const bool admitted = MacLinkProtocol::admitStop(_capture);
  portEXIT_CRITICAL(&_inboxMux);
  return admitted;
}

void MacLinkTransport::sendCancel(uint16_t reason) {
  portENTER_CRITICAL(&_inboxMux);
  MacLinkProtocol::admitCancel(_capture, reason);
  portEXIT_CRITICAL(&_inboxMux);
}

bool MacLinkTransport::sendText(const String &text) {
  portENTER_CRITICAL(&_inboxMux);
  const bool admitted = MacLinkProtocol::admitText(
      _capture, _owner.view(),
      reinterpret_cast<const uint8_t *>(text.c_str()), text.length());
  portEXIT_CRITICAL(&_inboxMux);
  return admitted;
}

void MacLinkTransport::onBleConnected() {
  portENTER_CRITICAL(&_inboxMux);
  MacLinkProtocol::publishBleConnected(_callbacks);
  portEXIT_CRITICAL(&_inboxMux);
}

void MacLinkTransport::onBleSecurity(bool secured) {
  portENTER_CRITICAL(&_inboxMux);
  MacLinkProtocol::publishBleSecurity(_callbacks, secured);
  portEXIT_CRITICAL(&_inboxMux);
}

void MacLinkTransport::onBleDisconnected() {
  portENTER_CRITICAL(&_inboxMux);
  MacLinkProtocol::publishBleDisconnected(_callbacks);
  portEXIT_CRITICAL(&_inboxMux);
}

void MacLinkTransport::rotateToken() {
  esp_fill_random(_token, sizeof(_token));
  _bootstrap.markDirty();
}

bool MacLinkTransport::publishBootstrap() {
  if (!_events) {
    return false;
  }
  const uint8_t ip[] = {_localIp[0], _localIp[1], _localIp[2], _localIp[3]};
  uint8_t bootstrap[MacLinkProtocol::kMaxBootstrapSize];
  const size_t size = MacLinkProtocol::encodeBootstrap(
      "Chat Stick", ip, MacLinkProtocol::kTcpPort, _token, bootstrap,
      sizeof(bootstrap));
  if (!size) {
    return false;
  }
  _events->setValue(bootstrap, size);
  if (_events->getLength() != size ||
      std::memcmp(_events->getData(), bootstrap, size) != 0) {
    _lastError = "Mac Link bootstrap value failed";
    _bootstrap.markDirty();
    return false;
  }
  const MacLinkProtocol::OwnerView state = ownerView();
  if (!state.secured || !state.eventSubscribed) {
    return false;
  }

  uint32_t before = 0;
  uint32_t attempt = 0;
  bool armed = false;
  portENTER_CRITICAL(&_inboxMux);
  attempt = _bootstrap.beginNotify();
  armed = MacLinkProtocol::armEventNotify(
      _callbacks, MacLinkProtocol::EventNotifyKind::Bootstrap, attempt);
  if (!armed) {
    _bootstrap.markDirty();
  }
  before = _callbacks.eventImmediateEpoch;
  portEXIT_CRITICAL(&_inboxMux);
  if (!armed) {
    return false;
  }
  _events->notify();
  bool accepted = false;
  portENTER_CRITICAL(&_inboxMux);
  accepted = MacLinkProtocol::eventNotifyImmediateAccepted(
      _callbacks, MacLinkProtocol::EventNotifyKind::Bootstrap, attempt,
      before);
  if (!accepted) {
    MacLinkProtocol::cancelArmedEventNotify(_callbacks);
  }
  _bootstrap.completeImmediate(attempt, accepted);
  portEXIT_CRITICAL(&_inboxMux);
  if (!accepted) {
    _lastError = "Mac Link bootstrap notify failed";
  }
  return true;
}

void MacLinkTransport::startTcpIfNeeded() {
  const MacLinkProtocol::OwnerView state = ownerView();
  if (_tcpListening || !state.secured || !state.eventSubscribed ||
      _localIp == IPAddress()) {
    return;
  }
  _tcpServer.begin(MacLinkProtocol::kTcpPort);
  _tcpServer.setNoDelay(true);
  _tcpListening = true;
}

bool MacLinkTransport::pollTcp() {
  MacLinkProtocol::OwnerView state = ownerView();
  if (!_tcpListening || !state.secured || !state.eventSubscribed) {
    return false;
  }
  if (!_tcpClient.connected() && state.tcpAuthenticated) {
    MacLinkProtocol::OwnerFailure failure;
    portENTER_CRITICAL(&_inboxMux);
    _owner.tcpLost(_capture);
    failure = _owner.takeFailure();
    portEXIT_CRITICAL(&_inboxMux);
    setFailureError(failure);
    applyOwnerSideEffects();
    state = ownerView();
  }
  if (!_tcpClient.connected()) {
    closeTcpClient();
  }

  if (!_tcpClient.connected() && _tcpServer.hasClient()) {
    _tcpClient = _tcpServer.accept();
    _tcpClient.setNoDelay(true);
    _tcpClient.setTimeout(50);
    resetHandshake();
    _handshakeStartedAt = millis();
  } else if (_tcpClient.connected() && _tcpServer.hasClient()) {
    WiFiClient extra = _tcpServer.accept();
    extra.stop();
  }
  if (!_tcpClient.connected() || ownerView().tcpAuthenticated) {
    return false;
  }

  while (!_handshakeResponseOffset && _tcpClient.available() &&
         _handshakeSize < MacLinkProtocol::kHandshakeRequestSize) {
    const int read = _tcpClient.read(
        _handshake + _handshakeSize,
        MacLinkProtocol::kHandshakeRequestSize - _handshakeSize);
    if (read <= 0) {
      break;
    }
    _handshakeSize += static_cast<size_t>(read);
  }
  if (_handshakeSize == MacLinkProtocol::kHandshakeRequestSize &&
      _handshakeResponseOffset == 0) {
    if (!MacLinkProtocol::validHandshakeRequest(
            _handshake, _handshakeSize, _token)) {
      closeTcpClient();
      return false;
    }
    MacLinkProtocol::encodeHandshakeResponse(_handshakeResponse);
    // Offset one means "ready to write byte zero"; zero still means no
    // validated request, so the state remains unambiguous without a flag.
    _handshakeResponseOffset = 1;
  } else if (!_handshakeResponseOffset &&
             millis() - _handshakeStartedAt > kHandshakeTimeoutMs) {
    closeTcpClient();
    return false;
  }

  if (!_handshakeResponseOffset) {
    return false;
  }
  const size_t offset = _handshakeResponseOffset - 1;
  const int sent = sendTcpBytes(
      _handshakeResponse + offset,
      MacLinkProtocol::kHandshakeResponseSize - offset);
  if (sent > 0) {
    _handshakeResponseOffset += static_cast<size_t>(sent);
    if (_handshakeResponseOffset ==
        MacLinkProtocol::kHandshakeResponseSize + 1) {
      portENTER_CRITICAL(&_inboxMux);
      _owner.setTcpAuthenticated(true, _capture);
      portEXIT_CRITICAL(&_inboxMux);
      resetHandshake();
    }
  } else if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    closeTcpClient();
  }
  return true;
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
  resetHandshake();
}

void MacLinkTransport::resetHandshake() {
  _handshakeSize = 0;
  _handshakeResponseOffset = 0;
  _handshakeStartedAt = 0;
}

int MacLinkTransport::sendTcpBytes(const uint8_t *bytes, size_t size) {
  if (!_tcpClient.connected()) {
    return -1;
  }
  return static_cast<int>(
      ::send(_tcpClient.fd(), bytes, size, MSG_DONTWAIT));
}

bool MacLinkTransport::performOwnerAction() {
  const size_t bleValueSize = currentBleValueSize();

  MacLinkProtocol::OwnerAction action;
  MacLinkProtocol::OwnerFailure failure =
      MacLinkProtocol::OwnerFailure::None;
  portENTER_CRITICAL(&_inboxMux);
  action = _owner.nextAction(_capture, bleValueSize);
  if (action.target == MacLinkProtocol::IoTarget::None) {
    failure = _owner.takeFailure();
  }
  portEXIT_CRITICAL(&_inboxMux);
  if (action.target == MacLinkProtocol::IoTarget::None) {
    setFailureError(failure);
    applyOwnerSideEffects();
    return false;
  }

  MacLinkProtocol::IoResult result = MacLinkProtocol::IoResult::Failed;
  size_t completed = 0;
  if (action.target == MacLinkProtocol::IoTarget::Tcp) {
    const int sent = sendTcpBytes(action.bytes, action.size);
    if (sent > 0) {
      result = MacLinkProtocol::IoResult::Success;
      completed = static_cast<size_t>(sent);
    } else if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      result = MacLinkProtocol::IoResult::WouldBlock;
    }
  } else {
    BLECharacteristic *characteristic =
        action.target == MacLinkProtocol::IoTarget::BleAudio ? _audio : _events;
    bool callbackReady = false;
    uint32_t before = 0;
    bool armed = true;
    portENTER_CRITICAL(&_inboxMux);
    callbackReady = _callbacks.connected && _callbacks.secured &&
                    (action.target == MacLinkProtocol::IoTarget::BleAudio
                         ? _callbacks.audioSubscribed
                         : _callbacks.eventSubscribed);
    if (action.target == MacLinkProtocol::IoTarget::BleEvents) {
      armed = callbackReady && MacLinkProtocol::armEventNotify(
                                   _callbacks,
                                   MacLinkProtocol::EventNotifyKind::Owner);
    }
    before = action.target == MacLinkProtocol::IoTarget::BleEvents
                 ? _callbacks.eventImmediateEpoch
                 : _callbacks.notifyEpoch;
    portEXIT_CRITICAL(&_inboxMux);
    if (characteristic && callbackReady && !armed) {
      result = MacLinkProtocol::IoResult::WouldBlock;
    }
    if (characteristic && callbackReady && armed) {
      characteristic->setValue(action.bytes, action.size);
      if (characteristic->getLength() == action.size &&
          std::memcmp(characteristic->getData(), action.bytes, action.size) ==
              0) {
        characteristic->notify();
        portENTER_CRITICAL(&_inboxMux);
        const bool accepted =
            action.target == MacLinkProtocol::IoTarget::BleEvents
                ? MacLinkProtocol::eventNotifyImmediateAccepted(
                      _callbacks, MacLinkProtocol::EventNotifyKind::Owner, 0,
                      before)
                : _callbacks.notifyEpoch != before &&
                      _callbacks.notifyAccepted;
        portEXIT_CRITICAL(&_inboxMux);
        if (accepted) {
          result = MacLinkProtocol::IoResult::Success;
          completed = action.size;
        }
      }
    }
  }

  portENTER_CRITICAL(&_inboxMux);
  if (action.target == MacLinkProtocol::IoTarget::BleEvents &&
      result != MacLinkProtocol::IoResult::Success) {
    MacLinkProtocol::cancelArmedEventNotify(_callbacks);
  }
  _owner.completeAction(_capture, result, completed);
  failure = _owner.takeFailure();
  portEXIT_CRITICAL(&_inboxMux);
  if (result == MacLinkProtocol::IoResult::Failed) {
    setFailureError(failure);
  }
  applyOwnerSideEffects();
  return true;
}

size_t MacLinkTransport::currentBleValueSize() const {
  size_t mtu = BLEDevice::getMTU();
  if (_server && _server->getConnectedCount()) {
    const uint16_t peerMtu = _server->getPeerMTU(_server->getConnId());
    if (peerMtu) {
      mtu = min(mtu, static_cast<size_t>(peerMtu));
    }
  }
  return MacLinkProtocol::bleNotificationValueSize(mtu);
}

MacLinkProtocol::OwnerView MacLinkTransport::ownerView() const {
  portENTER_CRITICAL(&_inboxMux);
  const MacLinkProtocol::OwnerView view = _owner.view();
  portEXIT_CRITICAL(&_inboxMux);
  return view;
}

uint32_t MacLinkTransport::ownerVersion() const {
  portENTER_CRITICAL(&_inboxMux);
  const uint32_t version = _owner.version();
  portEXIT_CRITICAL(&_inboxMux);
  return version;
}

bool MacLinkTransport::applyInboxes() {
  MacLinkProtocol::OwnerFailure failure;
  portENTER_CRITICAL(&_inboxMux);
  _bootstrap.applyCallbacks(_callbacks);
  _owner.applyCallbacks(_callbacks, _capture);
  failure = _owner.takeFailure();
  portEXIT_CRITICAL(&_inboxMux);
  setFailureError(failure);
  return applyOwnerSideEffects();
}

bool MacLinkTransport::applyOwnerSideEffects() {
  bool close = false;
  bool rotate = false;
  portENTER_CRITICAL(&_inboxMux);
  close = _owner.takeCloseTcp();
  rotate = _owner.takeRotateToken();
  portEXIT_CRITICAL(&_inboxMux);
  if (close) {
    closeTcpClient();
  }
  if (rotate) {
    rotateToken();
  }
  return close;
}

void MacLinkTransport::setFailureError(MacLinkProtocol::OwnerFailure failure) {
  switch (failure) {
  case MacLinkProtocol::OwnerFailure::None:
    return;
  case MacLinkProtocol::OwnerFailure::Backpressure:
    _lastError = "Mac Link too slow";
    break;
  case MacLinkProtocol::OwnerFailure::WiFiLost:
    _lastError = "Wi-Fi link lost";
    break;
  case MacLinkProtocol::OwnerFailure::BleDisconnected:
    _lastError = "Mac disconnected";
    break;
  case MacLinkProtocol::OwnerFailure::SecurityLost:
    _lastError = "Bluetooth security lost";
    break;
  case MacLinkProtocol::OwnerFailure::EventUnsubscribed:
    _lastError = "Mac Link event subscription lost";
    break;
  case MacLinkProtocol::OwnerFailure::AudioUnsubscribed:
    _lastError = "Mac Link audio subscription lost";
    break;
  case MacLinkProtocol::OwnerFailure::IoFailed:
    _lastError = "Mac Link I/O failed";
    break;
  }
  Log::client("MAC_LINK", "%s", _lastError);
}

void MacLinkTransport::onWrite(BLECharacteristic *characteristic) {
  if (characteristic != _control || characteristic->getLength() != 1) {
    return;
  }
  const uint8_t value = characteristic->getData()[0];
  MacLinkProtocol::Transport transport = MacLinkProtocol::Transport::None;
  if (value == static_cast<uint8_t>(MacLinkProtocol::Transport::Bluetooth)) {
    transport = MacLinkProtocol::Transport::Bluetooth;
  } else if (value ==
             static_cast<uint8_t>(MacLinkProtocol::Transport::WiFi)) {
    transport = MacLinkProtocol::Transport::WiFi;
  } else {
    return;
  }
  portENTER_CRITICAL(&_inboxMux);
  if (_callbacks.secured) {
    MacLinkProtocol::publishSelection(_callbacks, transport);
  }
  portEXIT_CRITICAL(&_inboxMux);
}

void MacLinkTransport::onStatus(BLECharacteristic *characteristic, Status status,
                                uint32_t) {
  portENTER_CRITICAL(&_inboxMux);
  if (characteristic == _events) {
    MacLinkProtocol::publishEventNotifyStatus(
        _callbacks, status == SUCCESS_NOTIFY);
  } else {
    MacLinkProtocol::publishNotifyResult(_callbacks,
                                         status == SUCCESS_NOTIFY);
  }
  portEXIT_CRITICAL(&_inboxMux);
}

#if defined(CONFIG_NIMBLE_ENABLED)
void MacLinkTransport::onWrite(BLECharacteristic *characteristic,
                               ble_gap_conn_desc *) {
  onWrite(characteristic);
}

void MacLinkTransport::onSubscribe(BLECharacteristic *characteristic,
                                   ble_gap_conn_desc *, uint16_t subValue) {
  const bool subscribed = (subValue & kNotifySubscribed) != 0;
  portENTER_CRITICAL(&_inboxMux);
  if (characteristic == _events) {
    MacLinkProtocol::publishSubscription(
        _callbacks, MacLinkProtocol::Subscription::Events, subscribed);
  } else if (characteristic == _audio) {
    MacLinkProtocol::publishSubscription(
        _callbacks, MacLinkProtocol::Subscription::Audio, subscribed);
  }
  portEXIT_CRITICAL(&_inboxMux);
}
#endif
