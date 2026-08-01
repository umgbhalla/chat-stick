#pragma once

#include <Arduino.h>
#include <BLESecurity.h>
#include <BLEServer.h>

class BLECharacteristic;
class BLEHIDDevice;

/**
 * @brief Opt-in BLE HID keyboard used to type completed user transcripts.
 *
 * The Bluetooth bond is owned by the ESP32 BLE stack and survives reboots, but
 * this service never advertises until enable() is selected from the device UI.
 */
class BleKeyboardService : private BLEServerCallbacks,
                           private BLESecurityCallbacks {
public:
  /// Name shown in the host Bluetooth picker.
  static constexpr const char *kDeviceName = "Chat Stick Keyboard";

  /// Start advertising as a secure, bondable BLE keyboard.
  bool enable();

  /// Stop advertising, disconnect the host, and discard queued text.
  void disable();

  /// Send at most one queued character to the connected host.
  void poll();

  /// Queue printable transcript text for the connected host.
  void queueText(const String &text);

  bool enabled() const { return _enabled; }
  bool connected() const { return _connected; }
  bool failed() const { return _failed; }
  bool pairingFailed() const { return _pairingFailed; }
  uint32_t pairingCode() const { return _pairingCode; }
  uint32_t stateVersion() const { return _stateVersion; }

private:
  static constexpr size_t kMaxQueuedChars = 1024;

  BLEServer *_server = nullptr;
  BLEHIDDevice *_hid = nullptr;
  BLECharacteristic *_inputReport = nullptr;
  String _pendingText;
  size_t _pendingOffset = 0;
  unsigned long _lastKeyAtMs = 0;
  volatile bool _enabled = false;
  volatile bool _connected = false;
  volatile bool _failed = false;
  volatile bool _pairingFailed = false;
  volatile bool _discardPending = false;
  volatile uint32_t _stateVersion = 0;
  uint32_t _pairingCode = 0;
  bool _initialized = false;

  bool init();
  void clearPendingText();
  void sendCharacter(char c);
  void markStateChanged();

  void onConnect(BLEServer *server) override;
  void onDisconnect(BLEServer *server) override;
  bool onSecurityRequest() override;
  uint32_t onPassKeyRequest() override;
  void onPassKeyNotify(uint32_t passKey) override;

#if defined(CONFIG_BLUEDROID_ENABLED)
  void onAuthenticationComplete(esp_ble_auth_cmpl_t auth) override;
#elif defined(CONFIG_NIMBLE_ENABLED)
  void onAuthenticationComplete(ble_gap_conn_desc *desc) override;
#endif
};
