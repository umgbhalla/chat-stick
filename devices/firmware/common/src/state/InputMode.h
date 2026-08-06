#pragma once

#include <cstdint>

enum class InputMode : uint8_t { Chat, BleKeyboard, MacLink };

enum class InputRoute : uint8_t { Reject, LiveSession, MacLink };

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
