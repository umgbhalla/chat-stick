#include "BleKeyboardService.h"

#include "diag/Log.h"
#include <BLEAdvertising.h>
#include <BLECharacteristic.h>
#include <BLEDevice.h>
#include <BLEHIDDevice.h>
#include <esp_system.h>

namespace {
constexpr uint8_t kShift = 0x80;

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

struct KeyboardReport {
  uint8_t modifiers;
  uint8_t reserved;
  uint8_t keys[6];
} __attribute__((packed));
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
  Log::client("BLE", "keyboard advertising name=%s pin=%06lu", kDeviceName,
              static_cast<unsigned long>(_pairingCode));
  return true;
}

void BleKeyboardService::disable() {
  if (!_enabled) {
    return;
  }

  _enabled = false;
  BLEDevice::stopAdvertising();
  if (_connected && _server) {
    _server->disconnect(_server->getConnId());
  }
  _connected = false;
  _pairingFailed = false;
  clearPendingText();
  markStateChanged();
  Log::client("BLE", "keyboard stopped");
}

bool BleKeyboardService::init() {
  if (!BLEDevice::init(kDeviceName)) {
    Log::client("BLE", "stack init failed");
    return false;
  }

  _pairingCode = 100000 + (esp_random() % 900000);
  BLESecurity security;
  security.setCapability(ESP_IO_CAP_OUT);
  security.setAuthenticationMode(ESP_LE_AUTH_REQ_SC_MITM_BOND);
  security.setPassKey(true, _pairingCode);
  BLEDevice::setSecurityCallbacks(this);

  _server = BLEDevice::createServer();
  _server->setCallbacks(this);
  _hid = new BLEHIDDevice(_server);
  _hid->manufacturer()->setValue("Chat Stick");
  _hid->pnp(0x02, 0x303a, 0x1001, 0x0100);
  _hid->hidInfo(0x00, 0x01);
  _hid->reportMap(const_cast<uint8_t *>(kKeyboardReportMap),
                  sizeof(kKeyboardReportMap));
  _inputReport = _hid->inputReport(1);
  _hid->outputReport(1);
  _hid->setBatteryLevel(100);
  _hid->startServices();

  BLEAdvertising *advertising = BLEDevice::getAdvertising();
  advertising->setAppearance(HID_KEYBOARD);
  advertising->addServiceUUID(_hid->hidService()->getUUID());
  advertising->setScanResponse(true);
  advertising->setMinPreferred(0x06);
  advertising->setMaxPreferred(0x12);

  _pendingText.reserve(kMaxQueuedChars);
  _initialized = true;
  return true;
}

void BleKeyboardService::queueText(const String &text) {
  if (!_enabled || !_connected || text.isEmpty()) {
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
  if (_discardPending) {
    _discardPending = false;
    clearPendingText();
  }
  if (!_enabled || !_connected || !_inputReport ||
      _pendingOffset >= _pendingText.length() ||
      millis() - _lastKeyAtMs < 8) {
    return;
  }

  sendCharacter(_pendingText[_pendingOffset++]);
  _lastKeyAtMs = millis();
  if (_pendingOffset >= _pendingText.length()) {
    clearPendingText();
  }
}

void BleKeyboardService::sendCharacter(char c) {
  uint8_t encoded = 0;
  if (c == '\n') {
    encoded = 0x28;
  } else if (c == '\t') {
    encoded = 0x2b;
  } else if (c >= 32 && c <= 126) {
    encoded = kAsciiToHid[static_cast<uint8_t>(c) - 32];
  }
  if (encoded == 0) {
    return;
  }

  KeyboardReport report = {};
  if (encoded & kShift) {
    report.modifiers = 0x02;
    encoded &= ~kShift;
  }
  report.keys[0] = encoded;
  _inputReport->setValue(reinterpret_cast<uint8_t *>(&report), sizeof(report));
  _inputReport->notify();
  delay(3);

  report = {};
  _inputReport->setValue(reinterpret_cast<uint8_t *>(&report), sizeof(report));
  _inputReport->notify();
}

void BleKeyboardService::clearPendingText() {
  _pendingText = "";
  _pendingOffset = 0;
}

void BleKeyboardService::markStateChanged() { _stateVersion++; }

void BleKeyboardService::onConnect(BLEServer *) {
  _connected = true;
  _pairingFailed = false;
  markStateChanged();
  Log::client("BLE", "keyboard host connected");
}

void BleKeyboardService::onDisconnect(BLEServer *) {
  _connected = false;
  _pairingFailed = false;
  _discardPending = true;
  markStateChanged();
  Log::client("BLE", "keyboard host disconnected");
  if (_enabled) {
    BLEDevice::startAdvertising();
  }
}

bool BleKeyboardService::onSecurityRequest() { return _enabled; }

uint32_t BleKeyboardService::onPassKeyRequest() { return _pairingCode; }

void BleKeyboardService::onPassKeyNotify(uint32_t passKey) {
  _pairingCode = passKey;
  markStateChanged();
}

#if defined(CONFIG_BLUEDROID_ENABLED)
void BleKeyboardService::onAuthenticationComplete(esp_ble_auth_cmpl_t auth) {
  _pairingFailed = !auth.success;
  markStateChanged();
  Log::client("BLE", "keyboard pairing %s",
              auth.success ? "complete" : "failed");
}
#elif defined(CONFIG_NIMBLE_ENABLED)
void BleKeyboardService::onAuthenticationComplete(ble_gap_conn_desc *desc) {
  _pairingFailed = !desc || !desc->sec_state.encrypted;
  markStateChanged();
  Log::client("BLE", "keyboard pairing %s",
              _pairingFailed ? "failed" : "complete");
}
#endif
