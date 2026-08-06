#pragma once

#include <Arduino.h>
#include <BLECharacteristic.h>
#include <BLESecurity.h>
#include <BLEServer.h>

#include "MacLinkTransport.h"

class BLEHIDDevice;

/**
 * @brief Opt-in BLE HID keyboard used to type completed user transcripts.
 *
 * The Bluetooth bond is owned by the ESP32 BLE stack and survives reboots, but
 * this service never advertises until enable() is selected from the device UI.
 */
class BleKeyboardService : private BLEServerCallbacks,
                           private BLESecurityCallbacks,
                           private BLECharacteristicCallbacks {
public:
  /// Name shown in the host Bluetooth picker.
  static constexpr const char *kDeviceName = "Chat Stick Keyboard";

  /// Start advertising as a secure, bondable BLE keyboard.
  bool enable();

  /// Stop advertising, disconnect the host, and discard queued text.
  void disable();

  /// Drain queued HID reports until the BLE stack applies backpressure.
  void poll();

  /// Queue printable transcript text for the connected host.
  void queueText(const String &text);

  bool enabled() const { return _enabled; }
  bool connected() const {
    return _linkConnected && _encrypted && _bonded && _notifySubscribed;
  }
  bool failed() const { return _failed; }
  bool pairingFailed() const { return _pairingFailed; }
  uint32_t stateVersion() const { return _stateVersion; }
  MacLinkTransport &macLink() { return _macLink; }
  const MacLinkTransport &macLink() const { return _macLink; }

private:
  struct KeyboardReport {
    uint8_t modifiers;
    uint8_t reserved;
    uint8_t keys[6];
  } __attribute__((packed));

  static constexpr size_t kMaxQueuedChars = 1024;
  static constexpr size_t kReportQueueSize = 20;
  static_assert(sizeof(KeyboardReport) == 8,
                "BLE keyboard reports must remain eight bytes");

  BLEServer *_server = nullptr;
  BLEHIDDevice *_hid = nullptr;
  BLECharacteristic *_inputReport = nullptr;
  MacLinkTransport _macLink;
  String _pendingText;
  size_t _pendingOffset = 0;
  KeyboardReport _reportQueue[kReportQueueSize] = {};
  size_t _reportHead = 0;
  size_t _reportCount = 0;
  volatile bool _enabled = false;
  volatile bool _linkConnected = false;
  volatile bool _encrypted = false;
  volatile bool _authenticated = false;
  volatile bool _bonded = false;
  volatile bool _notifySubscribed = false;
  volatile bool _failed = false;
  volatile bool _pairingFailed = false;
  volatile bool _discardPending = false;
  volatile bool _notifyAttemptInProgress = false;
  volatile bool _notifyAccepted = false;
  volatile uint32_t _stateVersion = 0;
  bool _initialized = false;

  bool init();
  void clearPendingText();
  void enqueueReport(char c = 0);
  bool sendReport(const KeyboardReport &report);
  void markStateChanged();

  void onConnect(BLEServer *server) override;
  void onDisconnect(BLEServer *server) override;
  bool onSecurityRequest() override;
  uint32_t onPassKeyRequest() override;
  void onPassKeyNotify(uint32_t passKey) override;
  void onStatus(BLECharacteristic *characteristic, Status status,
                uint32_t code) override;

#if defined(CONFIG_BLUEDROID_ENABLED)
  void onAuthenticationComplete(esp_ble_auth_cmpl_t auth) override;
#elif defined(CONFIG_NIMBLE_ENABLED)
  void onConnect(BLEServer *server, ble_gap_conn_desc *desc) override;
  void onAuthenticationComplete(ble_gap_conn_desc *desc) override;
  void onConnParamsUpdate(uint16_t connHandle, uint16_t interval,
                          uint16_t latency, uint16_t timeout,
                          uint8_t status) override;
  void onSubscribe(BLECharacteristic *characteristic, ble_gap_conn_desc *desc,
                   uint16_t subValue) override;
#endif
};
