#pragma once

#include <cstring>

namespace mfusb {

enum class KeypadCommand {
  NOT_KEYPAD_COMMAND,
  TEST_CONFIRM,
  TEST_STOP,
  TEST_NEXT,
  TEST_GRID,
  REJECT_DIAGNOSTIC,
};

// Input must already be trimmed and lower-case by the caller.
inline KeypadCommand classifyKeypadCommand(const char* command) {
  if (!command) return KeypadCommand::NOT_KEYPAD_COMMAND;
  if (std::strcmp(command, "keypad-test confirm") == 0 ||
      std::strcmp(command, "test-keypad confirm") == 0)
    return KeypadCommand::TEST_CONFIRM;
  if (std::strcmp(command, "keypad-test stop") == 0 ||
      std::strcmp(command, "test-keypad stop") == 0)
    return KeypadCommand::TEST_STOP;
  if (std::strcmp(command, "keypad-test next") == 0)
    return KeypadCommand::TEST_NEXT;
  if (std::strcmp(command, "keypad-test grid") == 0 ||
      std::strcmp(command, "test-keypad grid") == 0)
    return KeypadCommand::TEST_GRID;
  if (std::strncmp(command, "keypad-test", 11) == 0 ||
      std::strncmp(command, "test-keypad", 11) == 0)
    return KeypadCommand::REJECT_DIAGNOSTIC;
  return KeypadCommand::NOT_KEYPAD_COMMAND;
}

}  // namespace mfusb
