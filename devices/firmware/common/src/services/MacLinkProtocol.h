#pragma once

#include <cstddef>
#include <cstdint>

namespace MacLinkProtocol {

constexpr uint8_t kVersion = 1;
constexpr uint16_t kTcpPort = 48189;
constexpr size_t kLogicalHeaderSize = 8;
constexpr size_t kMaxLogicalFrameSize = 4096;
constexpr size_t kMaxWireFrameSize = 4 + kMaxLogicalFrameSize;
constexpr size_t kMaxPayloadSize = kMaxLogicalFrameSize - kLogicalHeaderSize;
constexpr size_t kBleFragmentHeaderSize = 6;
// Arduino-ESP32 3.3.11 NimBLE pins BLE_ATT_ATTR_MAX_LEN to 512 bytes.
constexpr size_t kMaxGattAttributeSize = 512;
constexpr size_t kMaxPendingAudioFrames = 2;
constexpr size_t kTokenSize = 16;
constexpr size_t kHandshakeRequestSize = 5 + kTokenSize;
constexpr size_t kHandshakeResponseSize = 5;
constexpr size_t kMaxDeviceIdSize = 63;
constexpr size_t kMaxBootstrapSize =
    5 + 1 + kMaxDeviceIdSize + 4 + 2 + kTokenSize;

enum class FrameType : uint8_t {
  Start = 1,
  Audio = 2,
  Stop = 3,
  Cancel = 4,
  TextUtf8 = 5,
  Ping = 6,
  Pong = 7,
};

enum class Transport : uint8_t {
  None = 0,
  Bluetooth = 1,
  WiFi = 2,
};

enum class AudioBackpressureAction : uint8_t {
  SendNow,
  Queue,
  Overflow,
};

enum class StopQueueAction : uint8_t {
  SendNow,
  WaitForAudio,
};

enum class LinkTeardown : uint8_t {
  WiFi,
  BleLink,
};

struct SessionState {
  bool active = false;
  Transport transport = Transport::None;
  uint32_t sessionId = 0;
};

struct TerminalClaim {
  bool claimed = false;
  Transport transport = Transport::None;
  uint32_t sessionId = 0;
};

void writeU16(uint8_t *output, uint16_t value);
void writeU32(uint8_t *output, uint32_t value);
uint16_t readU16(const uint8_t *input);
uint32_t readU32(const uint8_t *input);
AudioBackpressureAction audioBackpressureAction(size_t pendingAudioFrames);
StopQueueAction stopQueueAction(size_t pendingAudioFrames);
size_t bleNotificationValueSize(size_t attMtu);
bool activeSessionMustFail(bool sessionActive, Transport activeTransport,
                           LinkTeardown teardown);
bool beginSession(SessionState &state, Transport transport, uint32_t sessionId);
TerminalClaim claimTerminal(SessionState &state);

size_t encodeFrame(FrameType type, uint16_t flags, uint32_t sessionId,
                   const uint8_t *payload, size_t payloadSize, uint8_t *output,
                   size_t outputCapacity);

size_t encodeBleFragment(uint16_t frameId, uint16_t offset,
                         uint16_t totalLength, const uint8_t *payload,
                         size_t payloadSize, uint8_t *output,
                         size_t outputCapacity);

void encodeHandshakeRequest(const uint8_t token[kTokenSize],
                            uint8_t output[kHandshakeRequestSize]);
void encodeHandshakeResponse(uint8_t output[kHandshakeResponseSize]);
bool validHandshakeRequest(const uint8_t *request, size_t requestSize,
                           const uint8_t token[kTokenSize]);

size_t encodeBootstrap(const char *deviceId, const uint8_t ip[4], uint16_t port,
                       const uint8_t token[kTokenSize], uint8_t *output,
                       size_t outputCapacity);

class AudioSequence {
public:
  size_t encode(uint32_t sessionId, const uint8_t *pcm, size_t pcmSize,
                uint8_t *output, size_t outputCapacity);
  void reset() { _next = 0; }
  uint32_t next() const { return _next; }

private:
  uint32_t _next = 0;
};

} // namespace MacLinkProtocol
