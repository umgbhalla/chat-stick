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
  const char *transportName() const;
  const char *lastError() const { return _lastError; }
  uint32_t stateVersion() const { return _stateVersion; }

  bool sendStart(uint32_t sessionId);
  bool sendAudio(const uint8_t *pcm, size_t pcmSize);
  bool sendStop();
  void sendCancel(uint16_t reason = 1);
  bool sendText(const String &text);

  void onBleConnected();
  void onBleSecurity(bool secured);
  void onBleDisconnected();

private:
  struct PendingFrame {
    uint8_t bytes[MacLinkProtocol::kMaxWireFrameSize];
    size_t size = 0;
    size_t offset = 0;
    MacLinkProtocol::SessionGeneration generation = 0;
  };

  static constexpr size_t kAudioChunkBytes = 3200;
  static constexpr size_t kPendingFrameCount =
      MacLinkProtocol::kMaxPendingAudioFrames;
  static constexpr size_t kStopWireSize =
      4 + MacLinkProtocol::kLogicalHeaderSize + 4;
  static constexpr uint32_t kHandshakeTimeoutMs = 1000;

  BLEService *_service = nullptr;
  BLEServer *_server = nullptr;
  BLECharacteristic *_control = nullptr;
  BLECharacteristic *_events = nullptr;
  BLECharacteristic *_audio = nullptr;
  WiFiServer _tcpServer{MacLinkProtocol::kTcpPort, 1};
  WiFiClient _tcpClient;
  PendingFrame _pending[kPendingFrameCount];
  uint8_t _pendingStop[kStopWireSize] = {};
  uint8_t _token[MacLinkProtocol::kTokenSize] = {};
  uint8_t _handshake[MacLinkProtocol::kHandshakeRequestSize] = {};
  size_t _handshakeSize = 0;
  uint32_t _handshakeStartedAt = 0;
  uint32_t _stateVersion = 0;
  uint32_t _pendingGeneration = 0;
  uint16_t _nextFrameId = 1;
  size_t _pendingHead = 0;
  size_t _pendingCount = 0;
  size_t _pendingStopSize = 0;
  size_t _pendingStopOffset = 0;
  MacLinkProtocol::SessionGeneration _pendingStopSessionGeneration = 0;
  IPAddress _localIp;
  MacLinkProtocol::SessionState _session;
  mutable portMUX_TYPE _sessionMux = portMUX_INITIALIZER_UNLOCKED;
  bool _initialized = false;
  bool _linkConnected = false;
  bool _tcpListening = false;
  bool _stopPending = false;
  bool _bootstrapDirty = true;
  bool _notifyAttempt = false;
  bool _notifyAccepted = false;
  const char *_lastError = "";

  void rotateToken();
  void publishBootstrap();
  void pollTcp();
  void startTcpIfNeeded();
  void stopTcp();
  void closeTcpClient();
  void select(MacLinkProtocol::Transport transport);
  bool transportAvailable(MacLinkProtocol::Transport transport) const;
  bool sendFrameOn(MacLinkProtocol::Transport transport, uint32_t sessionId,
                   MacLinkProtocol::SessionGeneration generation,
                   MacLinkProtocol::FrameType type, const uint8_t *payload,
                   size_t payloadSize, bool audioCharacteristic = false);
  bool sendWireOn(MacLinkProtocol::Transport transport,
                  MacLinkProtocol::SessionGeneration generation,
                  const uint8_t *wire, size_t wireSize,
                  bool audioCharacteristic);
  bool sendBleLogical(const uint8_t *logical, size_t logicalSize,
                      BLECharacteristic *characteristic,
                      MacLinkProtocol::SessionGeneration generation);
  int sendTcpBytes(const uint8_t *bytes, size_t size);
  bool queueTcpFrame(MacLinkProtocol::SessionGeneration generation,
                     const uint8_t *wire, size_t wireSize, size_t offset);
  void drainTcpFrames();
  bool drainPendingStop();
  void clearPending();
  void clearPendingLocked();
  MacLinkProtocol::SessionState sessionSnapshot() const;
  bool canContinue(MacLinkProtocol::SessionGeneration generation) const;
  bool canFinishAudio(MacLinkProtocol::SessionGeneration generation) const;
  void finishAudio(MacLinkProtocol::SessionGeneration generation);
  bool beginTerminalIo(MacLinkProtocol::SessionGeneration generation);
  void endTerminalIo(MacLinkProtocol::SessionGeneration generation);
  MacLinkProtocol::TerminalClaim
  claimTerminal(MacLinkProtocol::SessionGeneration expectedGeneration,
                bool clearPending, bool *hadPending = nullptr);
  void finishTerminal(MacLinkProtocol::SessionGeneration generation);
  MacLinkProtocol::TeardownClaim
  beginTeardown(MacLinkProtocol::LinkTeardown teardown);
  void finishTeardown();
  void handleTeardown(const MacLinkProtocol::TeardownClaim &teardown,
                      const char *error);
  void finishDeferredTeardown(
      const MacLinkProtocol::TeardownCompletion &completion);
  void failSession(MacLinkProtocol::SessionGeneration generation,
                   const char *error);
  void failIo(MacLinkProtocol::SessionGeneration generation,
              const char *error);
  void finishTeardownTerminal(const MacLinkProtocol::TerminalClaim &claim,
                              const char *error);
  void markStateChanged();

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
