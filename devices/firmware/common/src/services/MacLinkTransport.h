#pragma once

#include "MacLinkProtocol.h"

#include <Arduino.h>
#include <BLECharacteristic.h>
#include <WiFiClient.h>
#include <WiFiServer.h>

class BLEAdvertising;
class BLEServer;
class BLEService;

class MacLinkTransport : private BLECharacteristicCallbacks {
public:
  static constexpr const char *kServiceUuid =
      "7f4a1000-6b8f-4f0a-a2a1-434841545354";
  static constexpr const char *kControlUuid =
      "7f4a1001-6b8f-4f0a-a2a1-434841545354";
  static constexpr const char *kEventsUuid =
      "7f4a1002-6b8f-4f0a-a2a1-434841545354";
  static constexpr const char *kAudioUuid =
      "7f4a1003-6b8f-4f0a-a2a1-434841545354";

  bool begin(BLEServer *server, BLEAdvertising *advertising);
  void poll(IPAddress localIp);

  bool ready() const;
  bool linkConnected() const;
  bool sessionActive() const;
  bool captureIdle() const;
  MacLinkProtocol::CaptureServiceResult serviceCapture(IPAddress localIp,
                                                       uint32_t maxMillis);
  const char *transportName() const;
  const char *lastError() const { return _lastError; }
  uint32_t stateVersion() const;

  bool sendStart(uint32_t sessionId);
  bool sendAudio(const uint8_t *pcm, size_t pcmSize);
  bool sendStop();
  void sendCancel(uint16_t reason = 1);
  bool sendText(const String &text);

  void onBleConnected();
  void onBleSecurity(bool secured);
  void onBleDisconnected();

private:
  static constexpr uint32_t kHandshakeTimeoutMs = 1000;

  BLEService *_service = nullptr;
  BLEServer *_server = nullptr;
  BLECharacteristic *_control = nullptr;
  BLECharacteristic *_events = nullptr;
  BLECharacteristic *_audio = nullptr;
  WiFiServer _tcpServer{MacLinkProtocol::kTcpPort, 1};
  WiFiClient _tcpClient;
  MacLinkProtocol::CallbackInbox _callbacks;
  MacLinkProtocol::CaptureInbox _capture;
  MacLinkProtocol::OwnerState _owner;
  MacLinkProtocol::BootstrapState _bootstrap;
  uint8_t _token[MacLinkProtocol::kTokenSize] = {};
  uint8_t _handshake[MacLinkProtocol::kHandshakeRequestSize] = {};
  uint8_t _handshakeResponse[MacLinkProtocol::kHandshakeResponseSize] = {};
  size_t _handshakeSize = 0;
  size_t _handshakeResponseOffset = 0;
  uint32_t _handshakeStartedAt = 0;
  IPAddress _localIp;
  mutable portMUX_TYPE _inboxMux = portMUX_INITIALIZER_UNLOCKED;
  bool _initialized = false;
  bool _tcpListening = false;
  const char *_lastError = "";

  void rotateToken();
  bool publishBootstrap();
  bool pollTcp();
  void startTcpIfNeeded();
  void stopTcp();
  void closeTcpClient();
  int sendTcpBytes(const uint8_t *bytes, size_t size);
  bool performOwnerAction();
  size_t currentBleValueSize() const;
  MacLinkProtocol::OwnerView ownerView() const;
  uint32_t ownerVersion() const;
  bool applyInboxes();
  bool applyOwnerSideEffects();
  void resetHandshake();
  void setFailureError(MacLinkProtocol::OwnerFailure failure);

  void onWrite(BLECharacteristic *characteristic) override;
  void onStatus(BLECharacteristic *characteristic, Status status,
                uint32_t code) override;
#if defined(CONFIG_NIMBLE_ENABLED)
  void onWrite(BLECharacteristic *characteristic,
               ble_gap_conn_desc *desc) override;
  void onSubscribe(BLECharacteristic *characteristic,
                   ble_gap_conn_desc *desc, uint16_t subValue) override;
#endif
};
