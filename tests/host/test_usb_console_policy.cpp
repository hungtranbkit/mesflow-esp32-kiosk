// USB command classification regression; this policy never executes scanner/business input.
#include <cstdio>
#include "mesflow_usb_console_policy.h"

int main() {
  using mfusb::KeypadCommand;
  int failures = 0;
  auto check = [&](bool ok, const char* label) {
    if (!ok) { ++failures; std::printf("FAIL %s\n", label); }
  };
  check(mfusb::classifyKeypadCommand("keypad-test confirm") == KeypadCommand::TEST_CONFIRM, "confirm");
  check(mfusb::classifyKeypadCommand("test-keypad confirm") == KeypadCommand::TEST_CONFIRM, "confirm alias");
  check(mfusb::classifyKeypadCommand("keypad-test stop") == KeypadCommand::TEST_STOP, "stop");
  check(mfusb::classifyKeypadCommand("test-keypad stop") == KeypadCommand::TEST_STOP, "stop alias");
  check(mfusb::classifyKeypadCommand("keypad-test next") == KeypadCommand::TEST_NEXT, "next");
  check(mfusb::classifyKeypadCommand("keypad-test grid") == KeypadCommand::TEST_GRID, "grid");
  check(mfusb::classifyKeypadCommand("test-keypad grid") == KeypadCommand::TEST_GRID, "grid alias");
  check(mfusb::classifyKeypadCommand("keypad-test nonsense") == KeypadCommand::REJECT_DIAGNOSTIC, "unknown keypad test rejected");
  check(mfusb::classifyKeypadCommand("keypad-calibrate confirm") == KeypadCommand::NOT_KEYPAD_COMMAND, "existing calibration route preserved");
  check(mfusb::classifyKeypadCommand("calibrate-keypad confirm") == KeypadCommand::NOT_KEYPAD_COMMAND, "calibration alias preserved");
  check(mfusb::classifyKeypadCommand("WF|EMP|E001") == KeypadCommand::NOT_KEYPAD_COMMAND, "employee QR remains input");
  check(mfusb::classifyKeypadCommand("WF|OPID|3730") == KeypadCommand::NOT_KEYPAD_COMMAND, "operation QR remains input");
  check(mfusb::classifyKeypadCommand("scan WF|OPID|3730") == KeypadCommand::NOT_KEYPAD_COMMAND, "other input not swallowed");
  check(mfusb::classifyKeypadCommand(nullptr) == KeypadCommand::NOT_KEYPAD_COMMAND, "null");
  std::printf("%d USB command routing checks %s\n", 14 - failures, failures ? "failed" : "passed");
  return failures ? 1 : 0;
}
