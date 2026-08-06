#include "MacLinkProtocol.h"

#include <cstring>

namespace MacLinkProtocol {
namespace {
constexpr uint8_t kMagicAndVersion[] = {'M', 'L', 'N', 'K', kVersion};

TeardownCompletion settleTerminal(SessionState &state) {
  if (!state.terminalPending || !state.terminalIoComplete ||
      state.terminalIoInFlight || state.audioInFlight) {
    return {};
  }
  state.terminalPending = false;
  state.terminalIoComplete = false;
  state.terminalIoInFlight = false;
  state.transport = Transport::None;
  state.sessionId = 0;
  if (state.teardownWaitingForTerminal) {
    state.teardownWaitingForTerminal = false;
    return {true, state.deferredTeardown};
  }
  return {};
}

void invalidateForTeardown(SessionState &state, LinkTeardown teardown) {
  if (teardown == LinkTeardown::BleLink) {
    state.linkSecured = false;
    state.eventSubscribed = false;
    state.audioSubscribed = false;
    state.tcpAuthenticated = false;
    state.selected = Transport::None;
  } else {
    state.tcpAuthenticated = false;
    if (state.selected == Transport::WiFi) {
      state.selected = Transport::None;
    }
  }
}

void encodeLogicalHeader(FrameType type, uint16_t flags, uint32_t sessionId,
                         uint8_t *output) {
  output[0] = kVersion;
  output[1] = static_cast<uint8_t>(type);
  writeU16(output + 2, flags);
  writeU32(output + 4, sessionId);
}
} // namespace

void writeU16(uint8_t *output, uint16_t value) {
  output[0] = static_cast<uint8_t>(value >> 8);
  output[1] = static_cast<uint8_t>(value);
}

void writeU32(uint8_t *output, uint32_t value) {
  output[0] = static_cast<uint8_t>(value >> 24);
  output[1] = static_cast<uint8_t>(value >> 16);
  output[2] = static_cast<uint8_t>(value >> 8);
  output[3] = static_cast<uint8_t>(value);
}

uint16_t readU16(const uint8_t *input) {
  return (static_cast<uint16_t>(input[0]) << 8) | input[1];
}

uint32_t readU32(const uint8_t *input) {
  return (static_cast<uint32_t>(input[0]) << 24) |
         (static_cast<uint32_t>(input[1]) << 16) |
         (static_cast<uint32_t>(input[2]) << 8) | input[3];
}

AudioBackpressureAction audioBackpressureAction(size_t pendingAudioFrames) {
  if (pendingAudioFrames == 0) {
    return AudioBackpressureAction::SendNow;
  }
  return pendingAudioFrames < kMaxPendingAudioFrames
             ? AudioBackpressureAction::Queue
             : AudioBackpressureAction::Overflow;
}

StopQueueAction stopQueueAction(size_t pendingAudioFrames) {
  return pendingAudioFrames == 0 ? StopQueueAction::SendNow
                                 : StopQueueAction::WaitForAudio;
}

size_t bleNotificationValueSize(size_t attMtu) {
  if (attMtu <= 3) {
    return 0;
  }
  const size_t attPayload = attMtu - 3;
  return attPayload < kMaxGattAttributeSize ? attPayload
                                             : kMaxGattAttributeSize;
}

bool activeSessionMustFail(bool sessionActive, Transport activeTransport,
                           LinkTeardown teardown) {
  if (!sessionActive) {
    return false;
  }
  return teardown == LinkTeardown::BleLink || activeTransport == Transport::WiFi;
}

void setBleSecurity(SessionState &state, bool secured) {
  if (secured && state.tearingDown) {
    return;
  }
  state.linkSecured = secured;
  if (!secured && !state.active && !state.terminalPending) {
    state.selected = Transport::None;
  }
}

void setSubscription(SessionState &state, Subscription subscription,
                     bool subscribed) {
  if (subscribed && state.tearingDown) {
    return;
  }
  if (subscription == Subscription::Events) {
    state.eventSubscribed = subscribed;
  } else {
    state.audioSubscribed = subscribed;
  }
  if (!subscribed && !state.active && !state.terminalPending &&
      !transportAvailable(state, state.selected)) {
    state.selected = Transport::None;
  }
}

void setTcpAuthenticated(SessionState &state, bool authenticated) {
  if (authenticated && state.tearingDown) {
    return;
  }
  state.tcpAuthenticated = authenticated;
  if (!authenticated && !state.active && !state.terminalPending &&
      state.selected == Transport::WiFi) {
    state.selected = Transport::None;
  }
}

bool transportAvailable(const SessionState &state, Transport transport) {
  if (!state.linkSecured || !state.eventSubscribed) {
    return false;
  }
  if (transport == Transport::Bluetooth) {
    return state.audioSubscribed;
  }
  return transport == Transport::WiFi && state.tcpAuthenticated;
}

bool ready(const SessionState &state) {
  return !state.tearingDown && !state.terminalPending &&
         transportAvailable(state, state.selected);
}

bool selectTransport(SessionState &state, Transport transport) {
  if (state.active || state.terminalPending || state.tearingDown) {
    return false;
  }
  if (!transportAvailable(state, transport)) {
    transport = Transport::None;
  }
  state.selected = transport;
  return true;
}

SessionToken sessionToken(const SessionState &state) {
  if (!state.active) {
    return {};
  }
  return {true, state.transport, state.sessionId, state.generation,
          state.nextAudioSequence};
}

SessionToken beginSession(SessionState &state, uint32_t sessionId) {
  if (state.active || state.terminalPending || state.tearingDown ||
      state.audioInFlight || !transportAvailable(state, state.selected)) {
    return {};
  }
  SessionGeneration generation = state.nextGeneration++;
  if (generation == 0) {
    generation = state.nextGeneration++;
  }
  state.active = true;
  state.transport = state.selected;
  state.sessionId = sessionId;
  state.generation = generation;
  state.nextAudioSequence = 0;
  return sessionToken(state);
}

AudioClaim claimAudio(SessionState &state) {
  if (!state.active || state.tearingDown || state.audioInFlight == UINT16_MAX) {
    return {};
  }
  const AudioClaim claim{true, state.transport, state.sessionId,
                         state.generation, state.nextAudioSequence++};
  state.audioInFlight++;
  return claim;
}

bool claimAudioContinuation(SessionState &state,
                            SessionGeneration generation) {
  if (!canFinishAudio(state, generation) ||
      state.audioInFlight == UINT16_MAX) {
    return false;
  }
  state.audioInFlight++;
  return true;
}

bool canContinueSession(const SessionState &state,
                        SessionGeneration generation) {
  return state.active && !state.tearingDown && state.generation == generation;
}

bool canFinishAudio(const SessionState &state,
                    SessionGeneration generation) {
  return !state.tearingDown && state.generation == generation &&
         (state.active || state.terminalPending);
}

TeardownCompletion finishAudio(SessionState &state,
                               SessionGeneration generation) {
  if (state.generation != generation || !state.audioInFlight) {
    return {};
  }
  state.audioInFlight--;
  return settleTerminal(state);
}

TerminalClaim claimTerminal(SessionState &state,
                            SessionGeneration expectedGeneration) {
  if (!state.active || state.generation != expectedGeneration) {
    return {};
  }
  const TerminalClaim claim{true, state.transport, state.sessionId,
                            state.generation, state.nextAudioSequence};
  state.active = false;
  state.terminalPending = true;
  state.terminalIoComplete = false;
  state.terminalIoInFlight = false;
  return claim;
}

bool beginTerminalIo(SessionState &state, SessionGeneration generation) {
  if (!state.terminalPending || state.terminalIoComplete ||
      state.terminalIoInFlight || state.tearingDown ||
      state.generation != generation) {
    return false;
  }
  state.terminalIoInFlight = true;
  return true;
}

void endTerminalIo(SessionState &state, SessionGeneration generation) {
  if (state.terminalPending && state.generation == generation) {
    state.terminalIoInFlight = false;
  }
}

TeardownCompletion finishTerminal(SessionState &state,
                                  SessionGeneration generation) {
  if (!state.terminalPending || state.generation != generation) {
    return {};
  }
  state.terminalIoInFlight = false;
  state.terminalIoComplete = true;
  return settleTerminal(state);
}

TeardownClaim beginTeardown(SessionState &state, LinkTeardown teardown) {
  if (state.tearingDown) {
    invalidateForTeardown(state, teardown);
    if (state.teardownWaitingForTerminal &&
        teardown == LinkTeardown::BleLink) {
      state.deferredTeardown = LinkTeardown::BleLink;
    }
    return {};
  }
  state.tearingDown = true;
  invalidateForTeardown(state, teardown);

  TeardownClaim claim;
  claim.started = true;
  if (state.active && activeSessionMustFail(true, state.transport, teardown)) {
    claim.terminal = claimTerminal(state, state.generation);
  } else if (state.terminalPending) {
    state.teardownWaitingForTerminal = true;
    state.deferredTeardown = teardown;
    claim.waitingForTerminal = true;
  }
  return claim;
}

void finishTeardown(SessionState &state) {
  if (state.terminalPending || state.teardownWaitingForTerminal) {
    return;
  }
  state.tearingDown = false;
}

size_t encodeFrame(FrameType type, uint16_t flags, uint32_t sessionId,
                   const uint8_t *payload, size_t payloadSize, uint8_t *output,
                   size_t outputCapacity) {
  const size_t logicalSize = kLogicalHeaderSize + payloadSize;
  const size_t wireSize = 4 + logicalSize;
  if (!output || payloadSize > kMaxPayloadSize || outputCapacity < wireSize ||
      (payloadSize && !payload)) {
    return 0;
  }
  writeU32(output, static_cast<uint32_t>(logicalSize));
  encodeLogicalHeader(type, flags, sessionId, output + 4);
  if (payloadSize) {
    std::memcpy(output + 4 + kLogicalHeaderSize, payload, payloadSize);
  }
  return wireSize;
}

size_t encodeAudioFrame(uint32_t sessionId, uint32_t sequence,
                        const uint8_t *pcm, size_t pcmSize, uint8_t *output,
                        size_t outputCapacity) {
  const size_t payloadSize = 4 + pcmSize;
  const size_t logicalSize = kLogicalHeaderSize + payloadSize;
  const size_t wireSize = 4 + logicalSize;
  if (!pcm || !output || payloadSize > kMaxPayloadSize ||
      outputCapacity < wireSize) {
    return 0;
  }
  writeU32(output, static_cast<uint32_t>(logicalSize));
  encodeLogicalHeader(FrameType::Audio, 0, sessionId, output + 4);
  writeU32(output + 4 + kLogicalHeaderSize, sequence);
  std::memcpy(output + 4 + kLogicalHeaderSize + 4, pcm, pcmSize);
  return wireSize;
}

size_t encodeBleFragment(uint16_t frameId, uint16_t offset,
                         uint16_t totalLength, const uint8_t *payload,
                         size_t payloadSize, uint8_t *output,
                         size_t outputCapacity) {
  if (!output || !payload || totalLength < kLogicalHeaderSize ||
      totalLength > kMaxLogicalFrameSize || offset > totalLength ||
      payloadSize > totalLength - offset ||
      outputCapacity < kBleFragmentHeaderSize + payloadSize) {
    return 0;
  }
  writeU16(output, frameId);
  writeU16(output + 2, offset);
  writeU16(output + 4, totalLength);
  std::memcpy(output + kBleFragmentHeaderSize, payload, payloadSize);
  return kBleFragmentHeaderSize + payloadSize;
}

void encodeHandshakeRequest(const uint8_t token[kTokenSize],
                            uint8_t output[kHandshakeRequestSize]) {
  std::memcpy(output, kMagicAndVersion, sizeof(kMagicAndVersion));
  std::memcpy(output + sizeof(kMagicAndVersion), token, kTokenSize);
}

void encodeHandshakeResponse(uint8_t output[kHandshakeResponseSize]) {
  std::memcpy(output, kMagicAndVersion, sizeof(kMagicAndVersion));
}

bool validHandshakeRequest(const uint8_t *request, size_t requestSize,
                           const uint8_t token[kTokenSize]) {
  if (!request || !token || requestSize != kHandshakeRequestSize ||
      std::memcmp(request, kMagicAndVersion, sizeof(kMagicAndVersion)) != 0) {
    return false;
  }
  uint8_t difference = 0;
  for (size_t i = 0; i < kTokenSize; ++i) {
    difference |= request[sizeof(kMagicAndVersion) + i] ^ token[i];
  }
  return difference == 0;
}

size_t encodeBootstrap(const char *deviceId, const uint8_t ip[4], uint16_t port,
                       const uint8_t token[kTokenSize], uint8_t *output,
                       size_t outputCapacity) {
  if (!deviceId || !ip || !token || !output) {
    return 0;
  }
  const size_t deviceIdSize = std::strlen(deviceId);
  const size_t size = 5 + 1 + deviceIdSize + 4 + 2 + kTokenSize;
  if (deviceIdSize > kMaxDeviceIdSize || outputCapacity < size) {
    return 0;
  }
  std::memcpy(output, kMagicAndVersion, sizeof(kMagicAndVersion));
  output[5] = static_cast<uint8_t>(deviceIdSize);
  std::memcpy(output + 6, deviceId, deviceIdSize);
  std::memcpy(output + 6 + deviceIdSize, ip, 4);
  writeU16(output + 10 + deviceIdSize, port);
  std::memcpy(output + 12 + deviceIdSize, token, kTokenSize);
  return size;
}

size_t AudioSequence::encode(uint32_t sessionId, const uint8_t *pcm,
                             size_t pcmSize, uint8_t *output,
                             size_t outputCapacity) {
  const size_t wireSize = encodeAudioFrame(sessionId, _next, pcm, pcmSize,
                                           output, outputCapacity);
  if (wireSize) {
    _next++;
  }
  return wireSize;
}

} // namespace MacLinkProtocol
