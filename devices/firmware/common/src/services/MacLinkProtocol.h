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

enum class Subscription : uint8_t {
  Events,
  Audio,
};

using SessionGeneration = uint64_t;

struct SessionState {
  bool active = false;
  bool terminalPending = false;
  bool terminalIoComplete = false;
  bool terminalIoInFlight = false;
  bool tearingDown = false;
  bool teardownWaitingForTerminal = false;
  bool linkSecured = false;
  bool eventSubscribed = false;
  bool audioSubscribed = false;
  bool tcpAuthenticated = false;
  Transport selected = Transport::None;
  Transport transport = Transport::None;
  uint32_t sessionId = 0;
  SessionGeneration generation = 0;
  SessionGeneration nextGeneration = 1;
  uint32_t nextAudioSequence = 0;
  uint16_t audioInFlight = 0;
  LinkTeardown deferredTeardown = LinkTeardown::WiFi;
};

struct SessionToken {
  bool admitted = false;
  Transport transport = Transport::None;
  uint32_t sessionId = 0;
  SessionGeneration generation = 0;
  uint32_t nextAudioSequence = 0;
};

struct AudioClaim {
  bool admitted = false;
  Transport transport = Transport::None;
  uint32_t sessionId = 0;
  SessionGeneration generation = 0;
  uint32_t sequence = 0;
};

struct TerminalClaim {
  bool claimed = false;
  Transport transport = Transport::None;
  uint32_t sessionId = 0;
  SessionGeneration generation = 0;
  uint32_t nextAudioSequence = 0;
};

struct TeardownClaim {
  bool started = false;
  bool waitingForTerminal = false;
  TerminalClaim terminal;
};

struct TeardownCompletion {
  bool ready = false;
  LinkTeardown teardown = LinkTeardown::WiFi;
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
void setBleSecurity(SessionState &state, bool secured);
void setSubscription(SessionState &state, Subscription subscription,
                     bool subscribed);
void setTcpAuthenticated(SessionState &state, bool authenticated);
bool transportAvailable(const SessionState &state, Transport transport);
bool ready(const SessionState &state);
bool selectTransport(SessionState &state, Transport transport);
SessionToken sessionToken(const SessionState &state);
SessionToken beginSession(SessionState &state, uint32_t sessionId);
AudioClaim claimAudio(SessionState &state);
bool claimAudioContinuation(SessionState &state,
                            SessionGeneration generation);
bool canContinueSession(const SessionState &state,
                        SessionGeneration generation);
bool canFinishAudio(const SessionState &state,
                    SessionGeneration generation);
TeardownCompletion finishAudio(SessionState &state,
                               SessionGeneration generation);
TerminalClaim claimTerminal(SessionState &state,
                            SessionGeneration expectedGeneration);
bool beginTerminalIo(SessionState &state, SessionGeneration generation);
void endTerminalIo(SessionState &state, SessionGeneration generation);
TeardownCompletion finishTerminal(SessionState &state,
                                  SessionGeneration generation);
TeardownClaim beginTeardown(SessionState &state, LinkTeardown teardown);
void finishTeardown(SessionState &state);

size_t encodeFrame(FrameType type, uint16_t flags, uint32_t sessionId,
                   const uint8_t *payload, size_t payloadSize, uint8_t *output,
                   size_t outputCapacity);

size_t encodeAudioFrame(uint32_t sessionId, uint32_t sequence,
                        const uint8_t *pcm, size_t pcmSize, uint8_t *output,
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
