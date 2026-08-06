#include "services/MacLinkProtocol.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>

using namespace MacLinkProtocol;

namespace {
void makeBleReady(CallbackInbox &callbacks, OwnerState &owner,
                  CaptureInbox &capture) {
  publishBleConnected(callbacks);
  publishBleSecurity(callbacks, true);
  publishSubscription(callbacks, Subscription::Events, true);
  publishSubscription(callbacks, Subscription::Audio, true);
  publishSelection(callbacks, Transport::Bluetooth);
  owner.applyCallbacks(callbacks, capture);
}

void makeWiFiReady(CallbackInbox &callbacks, OwnerState &owner,
                   CaptureInbox &capture) {
  publishBleConnected(callbacks);
  publishBleSecurity(callbacks, true);
  publishSubscription(callbacks, Subscription::Events, true);
  publishSubscription(callbacks, Subscription::Audio, true);
  owner.applyCallbacks(callbacks, capture);
  owner.setTcpAuthenticated(true, capture);
  publishSelection(callbacks, Transport::WiFi);
  owner.applyCallbacks(callbacks, capture);
}

OwnerAction next(OwnerState &owner, CaptureInbox &capture,
                 size_t bleValueSize = kMaxGattAttributeSize) {
  return owner.nextAction(capture, bleValueSize);
}

void finish(OwnerState &owner, CaptureInbox &capture,
            const OwnerAction &action) {
  assert(action.target != IoTarget::None);
  owner.completeAction(capture, IoResult::Success, action.size);
}

FrameType tcpType(const OwnerAction &action) {
  assert(action.target == IoTarget::Tcp && action.size >= 6);
  return static_cast<FrameType>(action.bytes[5]);
}

FrameType bleType(const OwnerAction &action) {
  assert((action.target == IoTarget::BleEvents ||
          action.target == IoTarget::BleAudio) &&
         action.size >= kBleFragmentHeaderSize + 2);
  return static_cast<FrameType>(action.bytes[kBleFragmentHeaderSize + 1]);
}

void finishCurrentFrame(OwnerState &owner, CaptureInbox &capture,
                        size_t bleValueSize = kMaxGattAttributeSize) {
  OwnerAction action = next(owner, capture, bleValueSize);
  assert(action.target != IoTarget::None);
  do {
    finish(owner, capture, action);
    action = owner.hasPendingAction() ? next(owner, capture, bleValueSize)
                                      : OwnerAction{};
  } while (action.target != IoTarget::None);
}

void ownerModelChecks() {
  const uint8_t firstPcm[] = {1, 2, 3, 4};
  const uint8_t secondPcm[] = {5, 6, 7, 8};

  // START and two AUDIO admissions drain in strict FIFO order.
  CallbackInbox callbacks{};
  CaptureInbox capture{};
  OwnerState owner{};
  makeWiFiReady(callbacks, owner, capture);
  assert(admitStart(capture, owner.view(), 77));
  assert(admitAudio(capture, firstPcm, sizeof(firstPcm)));
  assert(admitAudio(capture, secondPcm, sizeof(secondPcm)));
  OwnerAction action = next(owner, capture);
  assert(tcpType(action) == FrameType::Start);
  finish(owner, capture, action);
  action = next(owner, capture);
  assert(tcpType(action) == FrameType::Audio);
  assert(readU32(action.bytes + 12) == 0);
  finish(owner, capture, action);
  action = next(owner, capture);
  assert(tcpType(action) == FrameType::Audio);
  assert(readU32(action.bytes + 12) == 1);
  finish(owner, capture, action);

  // Once a blocked Wi-Fi stream retains two AUDIO frames, the third latches
  // one cancellation. Repeated EAGAIN cannot keep the current AUDIO or the
  // session alive, and the next recording can use the already-ready BLE link.
  assert(admitAudio(capture, firstPcm, sizeof(firstPcm)));
  assert(admitAudio(capture, secondPcm, sizeof(secondPcm)));
  action = next(owner, capture);
  assert(tcpType(action) == FrameType::Audio);
  owner.completeAction(capture, IoResult::WouldBlock, 0);
  action = next(owner, capture);
  assert(tcpType(action) == FrameType::Audio);
  owner.completeAction(capture, IoResult::WouldBlock, 0);
  assert(!admitAudio(capture, firstPcm, sizeof(firstPcm)));
  assert(capture.audioCount == kMaxPendingAudioFrames);
  assert(capture.terminal == TerminalIntent::Cancel);
  assert(!admitAudio(capture, firstPcm, sizeof(firstPcm)));
  assert(!admitStop(capture));
  BootstrapState dirtyBootstrap{};
  for (int i = 0; i < 2; ++i) {
    const uint32_t attempt = dirtyBootstrap.beginNotify();
    dirtyBootstrap.completeImmediate(attempt, false);
    assert(dirtyBootstrap.pending(true, true));
  }
  assert(pollPriority(owner.hasUrgentWork(capture),
                      owner.hasActiveWork(capture),
                      dirtyBootstrap.pending(true, true), true) ==
         PollWork::UrgentOwner);
  assert(owner.applyUrgent(capture));
  assert(!owner.view().sessionActive);
  assert(capture.audioCount == 0);
  assert(capture.terminal == TerminalIntent::None);
  assert(owner.takeCloseTcp());
  assert(owner.takeFailure() == OwnerFailure::Backpressure);
  assert(next(owner, capture).target == IoTarget::None);
  assert(!owner.takeCloseTcp());
  assert(owner.takeFailure() == OwnerFailure::None);
  assert(owner.view().selected == Transport::Bluetooth);
  assert(admitStart(capture, owner.view(), 78));
  action = next(owner, capture);
  assert(action.target == IoTarget::BleEvents);
  finish(owner, capture, action);

  // TCP partial writes and EAGAIN retain the same frame before STOP.
  admitCancel(capture, 1);
  action = next(owner, capture);
  finish(owner, capture, action);
  owner.setTcpAuthenticated(true, capture);
  publishSelection(callbacks, Transport::WiFi);
  owner.applyCallbacks(callbacks, capture);
  assert(admitStart(capture, owner.view(), 79));
  action = next(owner, capture);
  finish(owner, capture, action);
  assert(admitAudio(capture, firstPcm, sizeof(firstPcm)));
  assert(admitStop(capture));
  action = next(owner, capture);
  assert(tcpType(action) == FrameType::Audio);
  owner.completeAction(capture, IoResult::Success, 5);
  const OwnerAction partial = next(owner, capture);
  assert(partial.bytes == action.bytes + 5);
  owner.completeAction(capture, IoResult::WouldBlock, 0);
  const OwnerAction retry = next(owner, capture);
  assert(retry.bytes == partial.bytes && retry.size == partial.size);
  finish(owner, capture, retry);
  action = next(owner, capture);
  assert(tcpType(action) == FrameType::Stop);

  // A partial STOP followed by Wi-Fi loss abandons the old TX and admits a
  // fresh later START on BLE; the old session never splices transports.
  owner.completeAction(capture, IoResult::Success, 4);
  owner.tcpLost(capture);
  assert(!owner.view().sessionActive);
  assert(owner.view().selected == Transport::Bluetooth);
  assert(next(owner, capture).target == IoTarget::None);
  assert(admitStart(capture, owner.view(), 80));
  action = next(owner, capture);
  assert(action.target == IoTarget::BleEvents);
  assert(bleType(action) == FrameType::Start);
  finish(owner, capture, action);

  // A disconnect published during a BLE notify is applied before the next
  // fragment, so no later fragment is notified.
  std::array<uint8_t, 64> longPcm{};
  assert(admitAudio(capture, longPcm.data(), longPcm.size()));
  action = next(owner, capture, 20);
  assert(action.target == IoTarget::BleAudio);
  publishBleDisconnected(callbacks);
  finish(owner, capture, action);
  owner.applyCallbacks(callbacks, capture);
  assert(next(owner, capture, 20).target == IoTarget::None);
  assert(!owner.view().sessionActive);
  assert(owner.takeRotateToken());

  // AUDIO unsubscribe cancels Bluetooth recording, but a Wi-Fi recording
  // remains owned by Wi-Fi and continues without a mid-session splice.
  callbacks = {};
  capture = {};
  owner = {};
  makeBleReady(callbacks, owner, capture);
  assert(admitStart(capture, owner.view(), 80));
  finishCurrentFrame(owner, capture);
  publishSubscription(callbacks, Subscription::Audio, false);
  owner.applyCallbacks(callbacks, capture);
  assert(!owner.view().sessionActive);

  callbacks = {};
  capture = {};
  owner = {};
  makeWiFiReady(callbacks, owner, capture);
  assert(admitStart(capture, owner.view(), 81));
  finishCurrentFrame(owner, capture);
  publishSubscription(callbacks, Subscription::Audio, false);
  owner.applyCallbacks(callbacks, capture);
  assert(owner.view().sessionActive);
  assert(owner.view().activeTransport == Transport::WiFi);

  // Security and event loss both synchronously clear owner state at the next
  // poll boundary and request TCP closure.
  publishBleSecurity(callbacks, false);
  owner.applyCallbacks(callbacks, capture);
  assert(!owner.view().sessionActive && owner.takeCloseTcp());
  makeWiFiReady(callbacks, owner, capture);
  assert(admitStart(capture, owner.view(), 82));
  finishCurrentFrame(owner, capture);
  publishSubscription(callbacks, Subscription::Events, false);
  owner.applyCallbacks(callbacks, capture);
  assert(!owner.view().sessionActive && owner.takeCloseTcp());

  // A disconnect/reconnect completed between polls still tears down the old
  // session because the loss epoch is retained, then honors only a newer
  // transport selection for a fresh START.
  callbacks = {};
  capture = {};
  owner = {};
  makeBleReady(callbacks, owner, capture);
  assert(admitStart(capture, owner.view(), 83));
  finishCurrentFrame(owner, capture);
  publishBleDisconnected(callbacks);
  publishBleConnected(callbacks);
  publishBleSecurity(callbacks, true);
  publishSubscription(callbacks, Subscription::Events, true);
  publishSubscription(callbacks, Subscription::Audio, true);
  publishSelection(callbacks, Transport::Bluetooth);
  owner.applyCallbacks(callbacks, capture);
  assert(!owner.view().sessionActive);
  assert(owner.view().ready);
  assert(owner.view().selected == Transport::Bluetooth);
  assert(admitStart(capture, owner.view(), 84));
}

void captureServiceBudgetChecks() {
  const uint8_t pcm[kAudioChunkBytes] = {};
  constexpr size_t bleValueSize = kMaxGattAttributeSize;
  assert(captureServiceActionBudget(Transport::WiFi, 2, true,
                                    bleValueSize) == 3);
  assert(captureServiceActionBudget(Transport::WiFi, 1, false,
                                    bleValueSize) == 1);
  assert(captureServiceActionBudget(Transport::Bluetooth, 2, true,
                                    bleValueSize) == 15);
  assert(captureServiceActionBudget(Transport::Bluetooth, 1, false,
                                    bleValueSize) == 7);

  for (const Transport transport : {Transport::WiFi,
                                    Transport::Bluetooth}) {
    CallbackInbox callbacks{};
    CaptureInbox capture{};
    OwnerState owner{};
    if (transport == Transport::WiFi) {
      makeWiFiReady(callbacks, owner, capture);
    } else {
      makeBleReady(callbacks, owner, capture);
    }
    assert(admitStart(capture, owner.view(), 90));
    assert(admitAudio(capture, pcm, sizeof(pcm)));
    assert(admitAudio(capture, pcm, sizeof(pcm)));
    size_t actions = captureServiceActionBudget(
        transport, capture.audioCount, capture.startPending, bleValueSize);
    while (actions-- > 0 &&
           (capture.startPending || owner.hasActiveWork(capture) ||
            owner.hasPendingAction())) {
      const OwnerAction action = next(owner, capture, bleValueSize);
      assert(action.target != IoTarget::None);
      finish(owner, capture, action);
    }
    assert(capture.audioCount == 0);
    assert(!owner.hasPendingAction());
    assert(admitAudio(capture, pcm, sizeof(pcm)));

    for (int chunk = 0; chunk < 8; ++chunk) {
      actions = captureServiceActionBudget(transport, capture.audioCount,
                                           false, bleValueSize);
      while (actions-- > 0 &&
             (capture.startPending || owner.hasActiveWork(capture) ||
              owner.hasPendingAction())) {
        const OwnerAction action = next(owner, capture, bleValueSize);
        assert(action.target != IoTarget::None);
        finish(owner, capture, action);
      }
      assert(capture.audioCount == 0);
      assert(!owner.hasPendingAction());
      assert(admitAudio(capture, pcm, sizeof(pcm)));
    }
  }

  // ATT MTU 185 yields a 182-byte characteristic value. START plus two PCM
  // frames requires 39 notifications, so a 30-action service slice is
  // legitimately Pending rather than failed.
  constexpr size_t mtu185ValueSize = 182;
  assert(captureServiceActionBudget(Transport::Bluetooth, 2, true,
                                    mtu185ValueSize) == 39);
  CallbackInbox callbacks{};
  CaptureInbox capture{};
  OwnerState owner{};
  makeBleReady(callbacks, owner, capture);
  assert(admitStart(capture, owner.view(), 91));
  assert(admitAudio(capture, pcm, sizeof(pcm)));
  assert(admitAudio(capture, pcm, sizeof(pcm)));
  const Transport initialTransport = owner.view().selected;
  for (size_t actionIndex = 0; actionIndex < 30; ++actionIndex) {
    const OwnerAction action = next(owner, capture, mtu185ValueSize);
    assert(action.target != IoTarget::None);
    finish(owner, capture, action);
  }
  assert(classifyCaptureService(owner.view(), initialTransport,
                                false, false) ==
         CaptureServiceResult::Pending);
  assert(capture.audioCount == 1);

  // The next 100 ms frame still enters the two-slot queue. Another bounded
  // slice catches up, and repeated cadence remains bounded without aborting.
  assert(admitAudio(capture, pcm, sizeof(pcm)));
  assert(capture.audioCount == kMaxPendingAudioFrames);
  for (size_t actionIndex = 0; actionIndex < 30; ++actionIndex) {
    if (!owner.hasActiveWork(capture) && !owner.hasPendingAction()) {
      break;
    }
    const OwnerAction action = next(owner, capture, mtu185ValueSize);
    assert(action.target != IoTarget::None);
    finish(owner, capture, action);
  }
  assert(classifyCaptureService(owner.view(), initialTransport,
                                capture.audioCount == 0 &&
                                    !owner.hasPendingAction(),
                                false) != CaptureServiceResult::Failed);
  for (int chunk = 0; chunk < 8; ++chunk) {
    assert(admitAudio(capture, pcm, sizeof(pcm)));
    for (size_t actionIndex = 0; actionIndex < 30; ++actionIndex) {
      if (!owner.hasActiveWork(capture) && !owner.hasPendingAction()) {
        break;
      }
      const OwnerAction action = next(owner, capture, mtu185ValueSize);
      assert(action.target != IoTarget::None);
      finish(owner, capture, action);
    }
    assert(capture.audioCount <= kMaxPendingAudioFrames);
    assert(classifyCaptureService(owner.view(), initialTransport,
                                  capture.audioCount == 0 &&
                                      !owner.hasPendingAction(),
                                  false) != CaptureServiceResult::Failed);
  }

  // A real third-slot admission failure remains fatal, as does owner/session
  // loss; neither is confused with a healthy deadline yield.
  assert(admitAudio(capture, pcm, sizeof(pcm)));
  assert(admitAudio(capture, pcm, sizeof(pcm)));
  assert(!admitAudio(capture, pcm, sizeof(pcm)));
  assert(classifyCaptureService(owner.view(), initialTransport,
                                false, true) ==
         CaptureServiceResult::Failed);

  OwnerView lostSelection = owner.view();
  lostSelection.sessionActive = false;
  lostSelection.activeTransport = Transport::None;
  lostSelection.selected = Transport::None;
  assert(classifyCaptureService(lostSelection, initialTransport,
                                false, false) ==
         CaptureServiceResult::Failed);
  OwnerView closedSession = lostSelection;
  closedSession.ready = false;
  assert(classifyCaptureService(closedSession, initialTransport,
                                true, false) ==
         CaptureServiceResult::Failed);
}

void bootstrapStateChecks() {
  CallbackInbox callbacks{};
  BootstrapState bootstrap{};

  bootstrap.applyCallbacks(callbacks);
  assert(!bootstrap.pending(true, false));
  publishSubscription(callbacks, Subscription::Events, true);
  bootstrap.applyCallbacks(callbacks);
  assert(bootstrap.pending(true, true));

  const uint32_t failedAttempt = bootstrap.beginNotify();
  assert(armEventNotify(callbacks, EventNotifyKind::Bootstrap,
                        failedAttempt));
  publishEventNotifyStatus(callbacks, true);
  bootstrap.completeImmediate(failedAttempt,
                              callbacks.eventImmediateAccepted);
  assert(!bootstrap.pending(true, true));
  publishEventNotifyStatus(callbacks, false);
  bootstrap.applyCallbacks(callbacks);
  assert(bootstrap.pending(true, true));

  const uint32_t successfulAttempt = bootstrap.beginNotify();
  assert(armEventNotify(callbacks, EventNotifyKind::Bootstrap,
                        successfulAttempt));
  publishEventNotifyStatus(callbacks, true);
  bootstrap.completeImmediate(successfulAttempt,
                              callbacks.eventImmediateAccepted);
  publishEventNotifyStatus(callbacks, true);
  bootstrap.applyCallbacks(callbacks);
  assert(!bootstrap.pending(true, true));

  // A deferred owner-event failure, a stale event status, and an AUDIO status
  // never re-arm a successfully completed bootstrap.
  assert(armEventNotify(callbacks, EventNotifyKind::Owner));
  publishEventNotifyStatus(callbacks, true);
  publishEventNotifyStatus(callbacks, false);
  bootstrap.applyCallbacks(callbacks);
  assert(!bootstrap.pending(true, true));
  publishEventNotifyStatus(callbacks, false);
  publishNotifyResult(callbacks, false);
  bootstrap.applyCallbacks(callbacks);
  assert(!bootstrap.pending(true, true));

  // A complete unsubscribe/resubscribe between polls retains the positive
  // edge even though the latest callback state is subscribed again.
  publishSubscription(callbacks, Subscription::Events, false);
  publishSubscription(callbacks, Subscription::Events, true);
  bootstrap.applyCallbacks(callbacks);
  assert(bootstrap.pending(true, true));
}

void eventNotifyStatusIsolationChecks() {
  CallbackInbox callbacks{};
  BootstrapState bootstrap{};
  publishSubscription(callbacks, Subscription::Events, true);
  bootstrap.applyCallbacks(callbacks);

  // An older AUDIO notification is still outstanding when bootstrap starts.
  publishNotifyResult(callbacks, true);
  const uint32_t failedAttempt = bootstrap.beginNotify();
  const uint32_t beforeFailure = callbacks.eventImmediateEpoch;
  assert(armEventNotify(callbacks, EventNotifyKind::Bootstrap,
                        failedAttempt));
  publishEventNotifyStatus(callbacks, false);
  publishNotifyResult(callbacks, true);
  const bool failedAccepted = eventNotifyImmediateAccepted(
      callbacks, EventNotifyKind::Bootstrap, failedAttempt, beforeFailure);
  bootstrap.completeImmediate(failedAttempt, failedAccepted);
  assert(bootstrap.pending(true, true));
  assert(callbacks.outstandingEventNotify == EventNotifyKind::None);

  const uint32_t successfulAttempt = bootstrap.beginNotify();
  const uint32_t beforeSuccess = callbacks.eventImmediateEpoch;
  assert(armEventNotify(callbacks, EventNotifyKind::Bootstrap,
                        successfulAttempt));
  publishEventNotifyStatus(callbacks, true);
  publishNotifyResult(callbacks, false);
  const bool successfulAccepted = eventNotifyImmediateAccepted(
      callbacks, EventNotifyKind::Bootstrap, successfulAttempt,
      beforeSuccess);
  bootstrap.completeImmediate(successfulAttempt, successfulAccepted);
  assert(!bootstrap.pending(true, true));
  assert(callbacks.outstandingEventNotify == EventNotifyKind::Bootstrap);
  assert(callbacks.outstandingEventNotifyAttempt == successfulAttempt);

  publishEventNotifyStatus(callbacks, false);
  bootstrap.applyCallbacks(callbacks);
  assert(bootstrap.pending(true, true));
}
} // namespace

int main() {
  assert(static_cast<uint8_t>(Transport::Bluetooth) == 1);
  assert(static_cast<uint8_t>(Transport::WiFi) == 2);
  assert(bleNotificationValueSize(517) == 512);
  assert(bleNotificationValueSize(23) == 20);
  assert(bleNotificationValueSize(3) == 0);
  ownerModelChecks();
  captureServiceBudgetChecks();
  bootstrapStateChecks();
  eventNotifyStatusIsolationChecks();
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
