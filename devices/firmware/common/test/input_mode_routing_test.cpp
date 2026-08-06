#include "state/InputMode.h"

#include <cassert>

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
}
