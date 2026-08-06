#include "state/InputMode.h"

#include <cassert>
#include <initializer_list>

int main() {
  assert(inputModeFromStoredByte(0) == InputMode::Chat);
  assert(inputModeFromStoredByte(1) == InputMode::BleKeyboard);
  assert(inputModeFromStoredByte(2) == InputMode::MacLink);
  assert(inputModeFromStoredByte(255) == InputMode::Chat);

  assert(selectInputRoute(InputMode::Chat, true, false, false) ==
         InputRoute::LiveSession);
  assert(selectInputRoute(InputMode::Chat, false, true, true) ==
         InputRoute::Reject);

  assert(selectInputRoute(InputMode::BleKeyboard, true, true, false) ==
         InputRoute::LiveSession);
  assert(selectInputRoute(InputMode::BleKeyboard, true, false, true) ==
         InputRoute::Reject);

  assert(selectInputRoute(InputMode::MacLink, true, true, true) ==
         InputRoute::MacLink);
  assert(selectInputRoute(InputMode::MacLink, true, true, false) ==
         InputRoute::Reject);

  InputMode persistedMode = InputMode::BleKeyboard;
  const InputMode turnMode = persistedMode;
  persistedMode = InputMode::Chat;
  assert(shouldDeliverTranscriptToKeyboard(turnMode));
  assert(!shouldDeliverTranscriptToKeyboard(persistedMode));

  assert(shouldAbortRecording(InputRoute::MacLink, false, false));
  assert(shouldAbortRecording(InputRoute::MacLink, true, true));
  assert(!shouldAbortRecording(InputRoute::MacLink, true, false));
  assert(!shouldAbortRecording(InputRoute::LiveSession, false, false));

  // Terminal callbacks consume the mode pinned when capture began, never the
  // mutable page mode selected while the result was pending.
  bool turnPinned = false;
  bool dictationOnly = false;
  InputMode callbackTurnMode = InputMode::Chat;
  pinInputTurn(InputMode::BleKeyboard, callbackTurnMode, turnPinned,
               dictationOnly);
  assert(commitInputTurn(callbackTurnMode, turnPinned, dictationOnly));
  persistedMode = InputMode::MacLink;

  InputMode activeMode = InputMode::BleKeyboard;
  bool liveDisconnected = false;
  InputModeChangePlan blocked = planInputModeChange(
      activeMode, InputMode::MacLink, turnPinned, true);
  assert(!canChangeInputMode(activeMode, InputMode::MacLink, turnPinned));
  assert(!blocked.accepted && !blocked.disconnectLive);
  if (blocked.accepted) {
    activeMode = InputMode::MacLink;
    liveDisconnected = blocked.disconnectLive;
  }
  assert(activeMode == InputMode::BleKeyboard);
  assert(!liveDisconnected);
  for (const PendingTurnAction action : {
           PendingTurnAction::ModeChange,
           PendingTurnAction::ServiceStop,
           PendingTurnAction::NewConversation,
           PendingTurnAction::ResumeConversation,
           PendingTurnAction::WiFiSetup,
           PendingTurnAction::FirmwareCheck,
           PendingTurnAction::FirmwareInstall,
           PendingTurnAction::Restart,
           PendingTurnAction::PowerOff,
       }) {
    assert(!canPerformPendingTurnAction(action, turnPinned));
  }

  InputTurnTerminal success = consumeInputTurn(
      callbackTurnMode, turnPinned, dictationOnly);
  assert(success.active && success.mode == InputMode::BleKeyboard);
  assert(success.keyboard);
  assert(shouldDisplayLiveError(success, persistedMode));
  assert(!turnPinned && !dictationOnly);
  assert(callbackTurnMode == InputMode::Chat);
  InputModeChangePlan afterSuccess = planInputModeChange(
      activeMode, InputMode::MacLink, turnPinned, true);
  assert(afterSuccess.accepted && afterSuccess.disconnectLive);
  assert(canPerformPendingTurnAction(PendingTurnAction::NewConversation,
                                    turnPinned));
  assert(canPerformPendingTurnAction(PendingTurnAction::ResumeConversation,
                                    turnPinned));
  assert(canPerformPendingTurnAction(PendingTurnAction::WiFiSetup,
                                    turnPinned));
  assert(canPerformPendingTurnAction(PendingTurnAction::ServiceStop,
                                    turnPinned));

  // A second terminal callback cannot reuse the consumed HID pin, and a new
  // Chat turn is not contaminated by the previous keyboard turn.
  const InputTurnTerminal duplicate = consumeInputTurn(
      callbackTurnMode, turnPinned, dictationOnly);
  assert(!duplicate.active && !duplicate.keyboard);
  assert(!shouldDisplayLiveError(duplicate, persistedMode));

  pinInputTurn(InputMode::BleKeyboard, callbackTurnMode, turnPinned,
               dictationOnly);
  assert(commitInputTurn(callbackTurnMode, turnPinned, dictationOnly));
  const InputTurnTerminal error = consumeInputTurn(
      callbackTurnMode, turnPinned, dictationOnly);
  assert(error.active && error.keyboard);
  assert(shouldDisplayLiveError(error, persistedMode));
  assert(!turnPinned && !dictationOnly);
  InputModeChangePlan afterError = planInputModeChange(
      activeMode, InputMode::MacLink, turnPinned, true);
  assert(afterError.accepted && afterError.disconnectLive);
  assert(canPerformPendingTurnAction(PendingTurnAction::FirmwareInstall,
                                    turnPinned));
  assert(canPerformPendingTurnAction(PendingTurnAction::Restart,
                                    turnPinned));

  pinInputTurn(InputMode::Chat, callbackTurnMode, turnPinned,
               dictationOnly);
  assert(!dictationOnly);
  const InputTurnTerminal nextTurn = consumeInputTurn(
      callbackTurnMode, turnPinned, dictationOnly);
  assert(nextTurn.active && nextTurn.mode == InputMode::Chat);
  assert(!nextTurn.keyboard);

  // A live connection transition interrupts a pending HID result exactly
  // once before the controller enters Connecting. Ready/timeout and later
  // actions observe the cleared pin.
  pinInputTurn(InputMode::BleKeyboard, callbackTurnMode, turnPinned,
               dictationOnly);
  assert(commitInputTurn(callbackTurnMode, turnPinned, dictationOnly));
  assert(shouldEnterLiveConnecting(InputMode::BleKeyboard, false));
  const InputTurnTerminal interrupted =
      interruptInputTurnForConnectionTransition(
          callbackTurnMode, turnPinned, dictationOnly);
  assert(interrupted.active && interrupted.keyboard);
  assert(!turnPinned && !dictationOnly);
  const bool timeoutSawPinnedTurn = turnPinned;
  assert(!timeoutSawPinnedTurn);
  const InputTurnTerminal duplicateReconnect =
      interruptInputTurnForConnectionTransition(
          callbackTurnMode, turnPinned, dictationOnly);
  assert(!duplicateReconnect.active && !duplicateReconnect.keyboard);
  assert(canPerformPendingTurnAction(PendingTurnAction::ModeChange,
                                    turnPinned));
  assert(!shouldEnterLiveConnecting(InputMode::MacLink, false));
  assert(!shouldEnterLiveConnecting(InputMode::BleKeyboard, true));
}
