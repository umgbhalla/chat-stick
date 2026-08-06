#include "services/MacLinkProtocol.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>

using namespace MacLinkProtocol;

int main() {
  assert(static_cast<uint8_t>(Transport::Bluetooth) == 1);
  assert(static_cast<uint8_t>(Transport::WiFi) == 2);
  assert(audioBackpressureAction(0) == AudioBackpressureAction::SendNow);
  assert(audioBackpressureAction(1) == AudioBackpressureAction::Queue);
  assert(audioBackpressureAction(2) == AudioBackpressureAction::Overflow);
  assert(stopQueueAction(0) == StopQueueAction::SendNow);
  assert(stopQueueAction(1) == StopQueueAction::WaitForAudio);
  assert(stopQueueAction(2) == StopQueueAction::WaitForAudio);
  assert(bleNotificationValueSize(517) == 512);
  assert(bleNotificationValueSize(23) == 20);
  assert(bleNotificationValueSize(3) == 0);
  assert(activeSessionMustFail(true, Transport::WiFi,
                               LinkTeardown::WiFi));
  assert(!activeSessionMustFail(false, Transport::WiFi,
                                LinkTeardown::WiFi));
  assert(!activeSessionMustFail(true, Transport::Bluetooth,
                                LinkTeardown::WiFi));
  assert(activeSessionMustFail(true, Transport::WiFi,
                               LinkTeardown::BleLink));
  assert(activeSessionMustFail(true, Transport::Bluetooth,
                               LinkTeardown::BleLink));
  SessionState claimedState{};
  setBleSecurity(claimedState, true);
  setSubscription(claimedState, Subscription::Events, true);
  setSubscription(claimedState, Subscription::Audio, true);
  assert(selectTransport(claimedState, Transport::Bluetooth));
  const SessionToken firstSession = beginSession(claimedState, 77);
  assert(firstSession.admitted);
  const AudioClaim firstAudioClaim = claimAudio(claimedState);
  assert(firstAudioClaim.admitted && firstAudioClaim.sequence == 0);
  assert(!beginSession(claimedState, 78).admitted);
  const AudioClaim secondAudioClaim = claimAudio(claimedState);
  assert(secondAudioClaim.admitted && secondAudioClaim.sequence == 1);
  finishAudio(claimedState, firstAudioClaim.generation);
  finishAudio(claimedState, secondAudioClaim.generation);
  const TerminalClaim firstClaim =
      claimTerminal(claimedState, firstSession.generation);
  assert(firstClaim.claimed);
  assert(firstClaim.transport == Transport::Bluetooth);
  assert(firstClaim.sessionId == 77);
  assert(firstClaim.nextAudioSequence == 2);
  assert(!claimedState.active);
  const TerminalClaim secondClaim =
      claimTerminal(claimedState, firstSession.generation);
  assert(!secondClaim.claimed);
  finishTerminal(claimedState, firstClaim.generation);

  // A stale STOP prepared for session A cannot terminate a newer session B.
  const SessionToken sessionA = beginSession(claimedState, 100);
  assert(sessionA.admitted);
  const TerminalClaim endA =
      claimTerminal(claimedState, sessionA.generation);
  assert(endA.claimed);
  finishTerminal(claimedState, endA.generation);
  const SessionToken sessionB = beginSession(claimedState, 101);
  assert(sessionB.admitted && sessionB.generation != sessionA.generation);
  assert(!claimTerminal(claimedState, sessionA.generation).claimed);
  assert(claimedState.active && claimedState.sessionId == 101);

  // Stale AUDIO work from A cannot send, queue, or fail B. An admitted audio
  // operation also keeps the next generation closed until it has returned.
  const TerminalClaim endB =
      claimTerminal(claimedState, sessionB.generation);
  assert(endB.claimed);
  finishTerminal(claimedState, endB.generation);
  const SessionToken audioA = beginSession(claimedState, 200);
  const AudioClaim audioLease = claimAudio(claimedState);
  assert(audioLease.admitted);
  const TerminalClaim stopAudioA =
      claimTerminal(claimedState, audioA.generation);
  assert(stopAudioA.claimed);
  assert(canFinishAudio(claimedState, audioLease.generation));
  finishTerminal(claimedState, stopAudioA.generation);
  assert(!beginSession(claimedState, 201).admitted);
  assert(!canContinueSession(claimedState, audioA.generation));
  finishAudio(claimedState, audioLease.generation);
  const SessionToken audioB = beginSession(claimedState, 201);
  assert(audioB.admitted);
  assert(!canContinueSession(claimedState, audioA.generation));
  assert(!claimAudioContinuation(claimedState, audioA.generation));
  assert(!claimTerminal(claimedState, audioA.generation).claimed);
  assert(claimedState.active && claimedState.generation == audioB.generation);
  const TerminalClaim endAudioB =
      claimTerminal(claimedState, audioB.generation);
  finishTerminal(claimedState, endAudioB.generation);

  // Teardown closes admission and invalidates readiness before returning the
  // old session's terminal claim, so a reentrant START cannot strand session B.
  assert(selectTransport(claimedState, Transport::Bluetooth));
  const SessionToken teardownA = beginSession(claimedState, 300);
  assert(teardownA.admitted);
  const TeardownClaim teardown =
      beginTeardown(claimedState, LinkTeardown::BleLink);
  assert(teardown.started && teardown.terminal.claimed);
  assert(claimedState.tearingDown);
  assert(!ready(claimedState));
  assert(claimedState.selected == Transport::None);
  assert(!beginSession(claimedState, 301).admitted);
  finishTerminal(claimedState, teardown.terminal.generation);
  finishTeardown(claimedState);
  assert(!claimedState.tearingDown);
  assert(!ready(claimedState));
  assert(!beginSession(claimedState, 301).admitted);

  // Link loss owns and completes an already-claimed terminal generation too;
  // otherwise a queued Wi-Fi STOP would leave START admission closed forever.
  setBleSecurity(claimedState, true);
  setSubscription(claimedState, Subscription::Events, true);
  setTcpAuthenticated(claimedState, true);
  assert(selectTransport(claimedState, Transport::WiFi));
  const SessionToken pendingStop = beginSession(claimedState, 400);
  const TerminalClaim pendingStopClaim =
      claimTerminal(claimedState, pendingStop.generation);
  assert(pendingStopClaim.claimed);
  assert(beginTerminalIo(claimedState, pendingStopClaim.generation));
  const TeardownClaim pendingStopTeardown =
      beginTeardown(claimedState, LinkTeardown::WiFi);
  assert(pendingStopTeardown.started);
  assert(pendingStopTeardown.waitingForTerminal);
  assert(!pendingStopTeardown.terminal.claimed);
  assert(claimedState.tearingDown);
  assert(!beginSession(claimedState, 401).admitted);
  const TeardownCompletion stopCompletion =
      finishTerminal(claimedState, pendingStopClaim.generation);
  assert(stopCompletion.ready);
  assert(stopCompletion.teardown == LinkTeardown::WiFi);
  assert(claimedState.tearingDown);
  assert(!beginSession(claimedState, 401).admitted);
  finishTeardown(claimedState);
  assert(!claimedState.terminalPending);
  assert(!ready(claimedState));
  setBleSecurity(claimedState, true);
  setSubscription(claimedState, Subscription::Events, true);
  setTcpAuthenticated(claimedState, true);
  assert(selectTransport(claimedState, Transport::WiFi));
  const SessionToken restoredB = beginSession(claimedState, 401);
  assert(restoredB.admitted);
  const TerminalClaim restoredBEnd =
      claimTerminal(claimedState, restoredB.generation);
  finishTerminal(claimedState, restoredBEnd.generation);

  // CANCEL has the same single-owner rule. Teardown waits, the original owner
  // finishes once, and a duplicate finish cannot claim cleanup a second time.
  setSubscription(claimedState, Subscription::Audio, true);
  assert(selectTransport(claimedState, Transport::Bluetooth));
  const SessionToken cancelA = beginSession(claimedState, 500);
  const TerminalClaim cancelOwner =
      claimTerminal(claimedState, cancelA.generation);
  assert(beginTerminalIo(claimedState, cancelOwner.generation));
  const TeardownClaim cancelTeardown =
      beginTeardown(claimedState, LinkTeardown::BleLink);
  assert(cancelTeardown.waitingForTerminal);
  assert(!cancelTeardown.terminal.claimed);
  assert(!claimTerminal(claimedState, cancelA.generation).claimed);
  const TeardownCompletion cancelCompletion =
      finishTerminal(claimedState, cancelOwner.generation);
  assert(cancelCompletion.ready);
  assert(cancelCompletion.teardown == LinkTeardown::BleLink);
  assert(!finishTerminal(claimedState, cancelOwner.generation).ready);
  finishTeardown(claimedState);
  std::array<uint8_t, kMaxWireFrameSize> wire{};
  const uint8_t text[] = {'h', 'i'};
  const size_t textSize =
      encodeFrame(FrameType::TextUtf8, 0x1234, 0x01020304, text,
                  sizeof(text), wire.data(), wire.size());
  assert(textSize == 14);
  assert((wire[0] == 0 && wire[1] == 0 && wire[2] == 0 && wire[3] == 10));
  assert((wire[4] == 1 && wire[5] == uint8_t(FrameType::TextUtf8)));
  assert((wire[6] == 0x12 && wire[7] == 0x34));
  assert((wire[8] == 1 && wire[9] == 2 && wire[10] == 3 && wire[11] == 4));
  assert((wire[12] == 'h' && wire[13] == 'i'));

  std::array<uint8_t, kMaxGattAttributeSize> maximumFragment{};
  constexpr size_t maximumFragmentPayload =
      kMaxGattAttributeSize - kBleFragmentHeaderSize;
  assert(encodeBleFragment(9, 0, kMaxLogicalFrameSize, wire.data(),
                           maximumFragmentPayload, maximumFragment.data(),
                           maximumFragment.size()) == kMaxGattAttributeSize);
  assert(readU16(maximumFragment.data() + 2) == 0);
  assert(encodeBleFragment(
             9, maximumFragmentPayload, kMaxLogicalFrameSize,
             wire.data() + maximumFragmentPayload, maximumFragmentPayload,
             maximumFragment.data(), maximumFragment.size()) ==
         kMaxGattAttributeSize);
  assert(readU16(maximumFragment.data() + 2) == maximumFragmentPayload);

  std::array<uint8_t, kMaxPayloadSize> maximum{};
  assert(encodeFrame(FrameType::TextUtf8, 0, 1, maximum.data(),
                     maximum.size(), wire.data(), wire.size()) ==
         kMaxWireFrameSize);
  assert(encodeFrame(FrameType::TextUtf8, 0, 1, maximum.data(),
                     maximum.size() + 1, wire.data(), wire.size()) == 0);

  AudioSequence audio;
  std::array<uint8_t, 32> firstAudio{};
  std::array<uint8_t, 32> secondAudio{};
  const uint8_t pcm[] = {0x34, 0x12, 0x78, 0x56};
  const size_t firstSize = audio.encode(7, pcm, sizeof(pcm), firstAudio.data(),
                                        firstAudio.size());
  const size_t secondSize = audio.encode(7, pcm, sizeof(pcm),
                                         secondAudio.data(), secondAudio.size());
  assert(firstSize == 20 && secondSize == 20);
  assert(readU32(firstAudio.data() + 12) == 0);
  assert(readU32(secondAudio.data() + 12) == 1);
  audio.reset();
  assert(audio.next() == 0);

  std::array<uint8_t, 15> fragment{};
  const size_t fragmentSize =
      encodeBleFragment(0xbeef, 5, 20, wire.data() + 5, 9, fragment.data(),
                        fragment.size());
  assert(fragmentSize == 15);
  assert((fragment[0] == 0xbe && fragment[1] == 0xef));
  assert((fragment[2] == 0 && fragment[3] == 5));
  assert((fragment[4] == 0 && fragment[5] == 20));
  assert(std::memcmp(fragment.data() + kBleFragmentHeaderSize, wire.data() + 5,
                     9) == 0);
  assert(encodeBleFragment(1, 19, 20, wire.data(), 2, fragment.data(),
                           fragment.size()) == 0);

  const std::array<uint8_t, kTokenSize> token = {
      0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  std::array<uint8_t, kHandshakeRequestSize> request{};
  std::array<uint8_t, kHandshakeResponseSize> response{};
  encodeHandshakeRequest(token.data(), request.data());
  encodeHandshakeResponse(response.data());
  assert(std::memcmp(request.data(), "MLNK\x01", 5) == 0);
  assert(std::memcmp(request.data() + 5, token.data(), token.size()) == 0);
  assert(validHandshakeRequest(request.data(), request.size(), token.data()));
  assert(!validHandshakeRequest(request.data(), request.size() - 1,
                                token.data()));
  request.back() ^= 0xff;
  assert(!validHandshakeRequest(request.data(), request.size(), token.data()));
  request.front() = 'X';
  assert(!validHandshakeRequest(request.data(), request.size(), token.data()));
  assert((response[0] == 'M' && response[1] == 'L' && response[2] == 'N' &&
          response[3] == 'K' && response[4] == 1));

  std::array<uint8_t, kMaxBootstrapSize> bootstrap{};
  const uint8_t ip[] = {192, 168, 1, 23};
  const char device[] = "Chat Stick";
  const size_t bootstrapSize =
      encodeBootstrap(device, ip, kTcpPort, token.data(), bootstrap.data(),
                      bootstrap.size());
  assert(bootstrapSize == 5 + 1 + std::strlen(device) + 4 + 2 + kTokenSize);
  assert(std::memcmp(bootstrap.data(), "MLNK\x01", 5) == 0);
  assert(bootstrap[5] == std::strlen(device));
  const size_t portOffset = 6 + std::strlen(device) + 4;
  assert((bootstrap[portOffset] == 0xbc && bootstrap[portOffset + 1] == 0x3d));
  assert(encodeBootstrap(device, ip, kTcpPort, token.data(), bootstrap.data(),
                         bootstrapSize - 1) == 0);
}
