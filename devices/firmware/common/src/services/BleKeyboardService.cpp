#include "BleKeyboardService.h"

#include "diag/Log.h"
#include <BLEAdvertising.h>
#include <BLEDevice.h>
#include <BLEHIDDevice.h>
#include <WiFi.h>
#include <esp_system.h>
#if defined(CONFIG_NIMBLE_ENABLED)
#include <services/gatt/ble_svc_gatt.h>
#endif

namespace {
constexpr uint8_t kShift = 0x80;
#if defined(CONFIG_NIMBLE_ENABLED)
constexpr uint16_t kNimbleSubNotify = 0x0001; // NIMBLE_SUB_NOTIFY
#endif

// US keyboard HID usages for printable ASCII 32..126. The high bit means Shift.
constexpr uint8_t kAsciiToHid[] = {
    0x2c, 0x1e | kShift, 0x34 | kShift, 0x20 | kShift, 0x21 | kShift,
    0x22 | kShift, 0x24 | kShift, 0x34,          0x26 | kShift,
    0x27 | kShift, 0x25 | kShift, 0x2e | kShift, 0x36, 0x2d, 0x37, 0x38,
    0x27, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,
    0x33 | kShift, 0x33, 0x36 | kShift, 0x2e, 0x37 | kShift, 0x38 | kShift,
    0x1f | kShift, 0x04 | kShift, 0x05 | kShift, 0x06 | kShift,
    0x07 | kShift, 0x08 | kShift, 0x09 | kShift, 0x0a | kShift,
    0x0b | kShift, 0x0c | kShift, 0x0d | kShift, 0x0e | kShift,
    0x0f | kShift, 0x10 | kShift, 0x11 | kShift, 0x12 | kShift,
    0x13 | kShift, 0x14 | kShift, 0x15 | kShift, 0x16 | kShift,
    0x17 | kShift, 0x18 | kShift, 0x19 | kShift, 0x1a | kShift,
    0x1b | kShift, 0x1c | kShift, 0x1d | kShift, 0x2f, 0x31, 0x30,
    0x23 | kShift, 0x2d | kShift, 0x35, 0x04, 0x05, 0x06, 0x07, 0x08,
    0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13,
    0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d,
    0x2f | kShift, 0x31 | kShift, 0x30 | kShift, 0x35 | kShift,
};
static_assert(sizeof(kAsciiToHid) == 95, "ASCII HID map must cover 32..126");

constexpr uint8_t kKeyboardReportMap[] = {
    0x05, 0x01,       // Usage Page (Generic Desktop)
    0x09, 0x06,       // Usage (Keyboard)
    0xa1, 0x01,       // Collection (Application)
    0x85, 0x01,       // Report ID (1)
    0x05, 0x07,       // Usage Page (Keyboard)
    0x19, 0xe0,       // Usage Minimum (Left Control)
    0x29, 0xe7,       // Usage Maximum (Right GUI)
    0x15, 0x00,       // Logical Minimum (0)
    0x25, 0x01,       // Logical Maximum (1)
    0x75, 0x01,       // Report Size (1)
    0x95, 0x08,       // Report Count (8)
    0x81, 0x02,       // Input (Data, Variable, Absolute)
    0x95, 0x01,       // Report Count (1)
    0x75, 0x08,       // Report Size (8)
    0x81, 0x01,       // Input (Constant)
    0x05, 0x08,       // Usage Page (LEDs)
    0x19, 0x01,       // Usage Minimum (Num Lock)
    0x29, 0x05,       // Usage Maximum (Kana)
    0x95, 0x05,       // Report Count (5)
    0x75, 0x01,       // Report Size (1)
    0x91, 0x02,       // Output (Data, Variable, Absolute)
    0x95, 0x01,       // Report Count (1)
    0x75, 0x03,       // Report Size (3)
    0x91, 0x01,       // Output (Constant)
    0x95, 0x06,       // Report Count (6)
    0x75, 0x08,       // Report Size (8)
    0x15, 0x00,       // Logical Minimum (0)
    0x25, 0x65,       // Logical Maximum (101)
    0x05, 0x07,       // Usage Page (Keyboard)
    0x19, 0x00,       // Usage Minimum (0)
    0x29, 0x65,       // Usage Maximum (101)
    0x81, 0x00,       // Input (Data, Array)
    0xc0,             // End Collection
};

const char *notifyStatusName(BLECharacteristicCallbacks::Status status) {
  switch (status) {
  case BLECharacteristicCallbacks::SUCCESS_INDICATE:
    return "SUCCESS_INDICATE";
  case BLECharacteristicCallbacks::SUCCESS_NOTIFY:
    return "SUCCESS_NOTIFY";
  case BLECharacteristicCallbacks::ERROR_INDICATE_DISABLED:
    return "ERROR_INDICATE_DISABLED";
  case BLECharacteristicCallbacks::ERROR_NOTIFY_DISABLED:
    return "ERROR_NOTIFY_DISABLED";
  case BLECharacteristicCallbacks::ERROR_GATT:
    return "ERROR_GATT";
  case BLECharacteristicCallbacks::ERROR_NO_CLIENT:
    return "ERROR_NO_CLIENT";
  case BLECharacteristicCallbacks::ERROR_NO_SUBSCRIBER:
    return "ERROR_NO_SUBSCRIBER";
  case BLECharacteristicCallbacks::ERROR_INDICATE_TIMEOUT:
    return "ERROR_INDICATE_TIMEOUT";
  case BLECharacteristicCallbacks::ERROR_INDICATE_FAILURE:
    return "ERROR_INDICATE_FAILURE";
  }
  return "UNKNOWN";
}
} // namespace

bool BleKeyboardService::enable() {
  if (_enabled) {
    return true;
  }
  if (!_initialized && !init()) {
    _failed = true;
    markStateChanged();
    return false;
  }

  _failed = false;
  _pairingFailed = false;
  _enabled = true;
  BLEDevice::startAdvertising();
  markStateChanged();
  Log::client("BLE", "keyboard advertising name=%s pairing=just-works",
              kDeviceName);
  return true;
}

void BleKeyboardService::disable() {
  if (!_enabled) {
    return;
  }

  _enabled = false;
  BLEDevice::stopAdvertising();
  if (_linkConnected && _server) {
    _server->disconnect(_server->getConnId());
  } else {
    _macLink.onBleDisconnected();
  }
  _linkConnected = false;
  _encrypted = false;
  _authenticated = false;
  _bonded = false;
  _notifySubscribed = false;
  _pairingFailed = false;
  _discardPending = false;
  clearPendingText();
  markStateChanged();
  Log::client("BLE", "keyboard stopped");
}

bool BleKeyboardService::init() {
  if (!BLEDevice::init(kDeviceName)) {
    Log::client("BLE", "stack init failed");
    return false;
  }

  BLESecurity security;
  security.setCapability(ESP_IO_CAP_NONE);
  security.setAuthenticationMode(true, false, true);
  BLEDevice::setSecurityCallbacks(this);
  BLEDevice::setMTU(517);

  _server = BLEDevice::createServer();
  _server->setCallbacks(this);
  _hid = new BLEHIDDevice(_server);
  _hid->manufacturer()->setValue("Chat Stick");
  _hid->pnp(0x02, 0x3a30, 0x0110, 0x0001);
  _hid->hidInfo(0x00, 0x01);
  _hid->reportMap(const_cast<uint8_t *>(kKeyboardReportMap),
                  sizeof(kKeyboardReportMap));
  _inputReport = _hid->inputReport(1);
  _inputReport->setCallbacks(this);
  _hid->outputReport(1);
  _hid->setBatteryLevel(100);
  _hid->bootInput()->setReadProperty(true);
  _hid->bootOutput();
  _hid->startServices();

  BLEAdvertising *advertising = BLEDevice::getAdvertising();
  if (!_macLink.begin(_server, advertising)) {
    Log::client("BLE", "Mac Link service init failed");
    return false;
  }
  advertising->setAppearance(HID_KEYBOARD);
  advertising->addServiceUUID(_hid->hidService()->getUUID());
  advertising->setScanResponse(true);
  advertising->setMinPreferred(0x06);
  advertising->setMaxPreferred(0x0c);

  _pendingText.reserve(kMaxQueuedChars);
  _initialized = true;
  return true;
}

void BleKeyboardService::queueText(const String &text) {
  if (_discardPending) {
    _discardPending = false;
    clearPendingText();
  }
  if (!_enabled || !connected() || text.isEmpty()) {
    return;
  }

  if (_pendingOffset > 0) {
    _pendingText.remove(0, _pendingOffset);
    _pendingOffset = 0;
  }

  for (size_t i = 0; i < text.length() &&
                     _pendingText.length() - _pendingOffset < kMaxQueuedChars;
       i++) {
    const uint8_t c = static_cast<uint8_t>(text[i]);
    if (c == '\r') {
      continue;
    }
    if (c == '\n' || c == '\t' || (c >= 32 && c <= 126)) {
      _pendingText += static_cast<char>(c);
      continue;
    }
    if (c < 0x80) {
      continue;
    }

    // ponytail: BLE HID is US-ASCII; add host-specific Unicode input when
    // multilingual dictation is required.
    _pendingText += '?';
    while (i + 1 < text.length() &&
           (static_cast<uint8_t>(text[i + 1]) & 0xc0) == 0x80) {
      i++;
    }
  }
}

void BleKeyboardService::poll() {
  _macLink.poll(WiFi.localIP());
  if (_discardPending) {
    _discardPending = false;
    clearPendingText();
  }
  if (!_enabled || !connected() || !_inputReport ||
      (_reportCount == 0 && _pendingOffset >= _pendingText.length())) {
    return;
  }

  while (_pendingOffset < _pendingText.length() &&
         kReportQueueSize - _reportCount >= 2) {
    enqueueReport(_pendingText[_pendingOffset++]);
    enqueueReport();
  }

  while (_reportCount > 0 && sendReport(_reportQueue[_reportHead])) {
    _reportHead = (_reportHead + 1) % kReportQueueSize;
    _reportCount--;
  }

  if (_reportCount == 0 && _pendingOffset >= _pendingText.length()) {
    clearPendingText();
  }
}

void BleKeyboardService::enqueueReport(char c) {
  uint8_t encoded = 0;
  if (c == 0) {
    // An empty report releases every key.
  } else if (c == '\n') {
    encoded = 0x28;
  } else if (c == '\t') {
    encoded = 0x2b;
  } else if (c >= 32 && c <= 126) {
    encoded = kAsciiToHid[static_cast<uint8_t>(c) - 32];
  }

  KeyboardReport report = {};
  if (encoded & kShift) {
    report.modifiers = 0x02;
    encoded &= ~kShift;
  }
  report.keys[0] = encoded;
  _reportQueue[(_reportHead + _reportCount) % kReportQueueSize] = report;
  _reportCount++;
}

bool BleKeyboardService::sendReport(const KeyboardReport &report) {
  _inputReport->setValue(reinterpret_cast<const uint8_t *>(&report),
                         sizeof(report));
  _notifyAccepted = false;
  _notifyAttemptInProgress = true;
  _inputReport->notify();
  _notifyAttemptInProgress = false;
  return _notifyAccepted;
}

void BleKeyboardService::clearPendingText() {
  _pendingText = "";
  _pendingOffset = 0;
  _reportHead = 0;
  _reportCount = 0;
}

void BleKeyboardService::markStateChanged() { _stateVersion++; }

void BleKeyboardService::onConnect(BLEServer *) {
  _linkConnected = true;
  _encrypted = false;
  _authenticated = false;
  _bonded = false;
  _notifySubscribed = false;
  _pairingFailed = false;
  _macLink.onBleConnected();
  markStateChanged();
  Log::client("BLE", "keyboard link connected");
}

void BleKeyboardService::onDisconnect(BLEServer *) {
  _linkConnected = false;
  _encrypted = false;
  _authenticated = false;
  _bonded = false;
  _notifySubscribed = false;
  _pairingFailed = false;
  _discardPending = true;
  _macLink.onBleDisconnected();
  markStateChanged();
  Log::client("BLE", "keyboard link disconnected");
  if (_enabled) {
    BLEDevice::startAdvertising();
  }
}

bool BleKeyboardService::onSecurityRequest() { return _enabled; }

uint32_t BleKeyboardService::onPassKeyRequest() { return 0; }

void BleKeyboardService::onPassKeyNotify(uint32_t) {}

void BleKeyboardService::onStatus(BLECharacteristic *, Status status,
                                  uint32_t code) {
  if (_notifyAttemptInProgress && status == SUCCESS_NOTIFY) {
    _notifyAccepted = true;
  }
  if (status != SUCCESS_NOTIFY) {
    Log::client("BLE", "keyboard notify error=%s code=%lu",
                notifyStatusName(status), static_cast<unsigned long>(code));
  }
}

#if defined(CONFIG_BLUEDROID_ENABLED)
void BleKeyboardService::onAuthenticationComplete(esp_ble_auth_cmpl_t auth) {
  _encrypted = auth.success;
  _authenticated = auth.success;
  _bonded = auth.success;
  _pairingFailed = !auth.success;
  _macLink.onBleSecurity(auth.success);
  markStateChanged();
  Log::client("BLE", "keyboard pairing %s",
              auth.success ? "complete" : "failed");
}
#elif defined(CONFIG_NIMBLE_ENABLED)
void BleKeyboardService::onConnect(BLEServer *server,
                                   ble_gap_conn_desc *desc) {
  const bool requested =
      server && desc &&
      server->requestConnParams(desc->conn_handle, 0x06, 0x0c, 0, 400);
  Log::client("BLE", "keyboard fast params requested=%u interval=%u",
              requested, desc ? desc->conn_itvl : 0);
}

void BleKeyboardService::onAuthenticationComplete(ble_gap_conn_desc *desc) {
  _encrypted = desc && desc->sec_state.encrypted;
  _authenticated = desc && desc->sec_state.authenticated;
  _bonded = desc && desc->sec_state.bonded;
  _pairingFailed = !_encrypted || !_bonded;
  _macLink.onBleSecurity(_encrypted && _bonded);
  markStateChanged();
  Log::client(
      "BLE",
      "keyboard security encrypted=%u authenticated=%u bonded=%u key_size=%u "
      "authorize=%u conn_interval_units=%u report_queue=%u",
      _encrypted, _authenticated, _bonded,
      desc ? desc->sec_state.key_size : 0, desc ? desc->sec_state.authorize : 0,
      desc ? desc->conn_itvl : 0, static_cast<unsigned>(kReportQueueSize));

  static bool serviceChangedRequested = false;
  if (!_pairingFailed && !serviceChangedRequested) {
    serviceChangedRequested = true;
    ble_svc_gatt_changed(0x0001, 0xffff);
    Log::client("BLE", "keyboard Service Changed requested");
  }
}

void BleKeyboardService::onConnParamsUpdate(uint16_t, uint16_t interval,
                                            uint16_t latency, uint16_t timeout,
                                            uint8_t status) {
  Log::client("BLE",
              "keyboard params status=%u interval=%u latency=%u timeout=%u",
              status, interval, latency, timeout);
}

void BleKeyboardService::onSubscribe(BLECharacteristic *,
                                     ble_gap_conn_desc *, uint16_t subValue) {
  _notifySubscribed = (subValue & kNimbleSubNotify) != 0;
  markStateChanged();
  Log::client("BLE", "keyboard input subscription notify=%u value=0x%04x",
              _notifySubscribed, subValue);
}
#endif
