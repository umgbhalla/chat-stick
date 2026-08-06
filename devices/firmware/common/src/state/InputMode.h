#pragma once

#include <cstdint>

enum class InputMode : uint8_t { Chat, BleKeyboard, MacLink };

enum class InputRoute : uint8_t { Reject, LiveSession, MacLink };

enum class PendingTurnAction : uint8_t {
  ModeChange,
  ServiceStop,
  NewConversation,
  ResumeConversation,
  WiFiSetup,
  FirmwareCheck,
  FirmwareInstall,
  Restart,
  PowerOff,
};

struct InputModeChangePlan {
  bool accepted = false;
  bool changed = false;
  bool disconnectLive = false;
  bool connectLive = false;
};

constexpr InputMode inputModeFromStoredByte(uint8_t stored) {
  return stored <= static_cast<uint8_t>(InputMode::MacLink)
             ? static_cast<InputMode>(stored)
             : InputMode::Chat;
}

constexpr InputRoute selectInputRoute(InputMode mode, bool liveReady,
                                      bool keyboardReady,
                                      bool macLinkReady) {
  if (mode == InputMode::MacLink) {
    return macLinkReady ? InputRoute::MacLink : InputRoute::Reject;
  }
  if (!liveReady ||
      (mode == InputMode::BleKeyboard && !keyboardReady)) {
    return InputRoute::Reject;
  }
  return InputRoute::LiveSession;
}

constexpr bool shouldDeliverTranscriptToKeyboard(InputMode turnMode) {
  return turnMode == InputMode::BleKeyboard;
}

constexpr bool shouldEnterLiveConnecting(InputMode currentMode,
                                         bool appInError) {
  return currentMode != InputMode::MacLink && !appInError;
}

constexpr bool canChangeInputMode(InputMode current, InputMode requested,
                                  bool turnPinned) {
  return current == requested || !turnPinned;
}

constexpr bool canPerformPendingTurnAction(PendingTurnAction action,
                                           bool turnPinned) {
  (void)action;
  return !turnPinned;
}

constexpr InputModeChangePlan planInputModeChange(InputMode current,
                                                  InputMode requested,
                                                  bool turnPinned,
                                                  bool wifiConnected) {
  if (!canChangeInputMode(current, requested, turnPinned)) {
    return {};
  }
  if (current == requested) {
    return {true, false, false, false};
  }
  return {true, true, requested == InputMode::MacLink,
          current == InputMode::MacLink && wifiConnected};
}

struct InputTurnTerminal {
  InputMode mode = InputMode::Chat;
  bool active = false;
  bool keyboard = false;
};

inline void pinInputTurn(InputMode selected, InputMode &turnMode,
                         bool &active, bool &dictationOnly) {
  turnMode = selected;
  active = true;
  dictationOnly = false;
}

inline bool commitInputTurn(InputMode turnMode, bool active,
                            bool &dictationOnly) {
  dictationOnly = active && turnMode == InputMode::BleKeyboard;
  return dictationOnly;
}

inline void clearInputTurn(InputMode &turnMode, bool &active,
                           bool &dictationOnly) {
  turnMode = InputMode::Chat;
  active = false;
  dictationOnly = false;
}

inline InputTurnTerminal consumeInputTurn(InputMode &turnMode, bool &active,
                                          bool &dictationOnly) {
  const InputTurnTerminal terminal{
      turnMode, active, active && turnMode == InputMode::BleKeyboard};
  clearInputTurn(turnMode, active, dictationOnly);
  return terminal;
}

inline InputTurnTerminal interruptInputTurnForConnectionTransition(
    InputMode &turnMode, bool &active, bool &dictationOnly) {
  return active ? consumeInputTurn(turnMode, active, dictationOnly)
                : InputTurnTerminal{};
}

constexpr bool shouldDisplayLiveError(const InputTurnTerminal &terminal,
                                      InputMode currentMode) {
  const InputMode errorMode = terminal.active ? terminal.mode : currentMode;
  return errorMode != InputMode::MacLink;
}

constexpr bool shouldAbortRecording(InputRoute route, bool sendAdmitted,
                                    bool captureFailed) {
  return route == InputRoute::MacLink &&
         (!sendAdmitted || captureFailed);
}
