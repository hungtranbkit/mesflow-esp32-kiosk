// Compile the real USB dispatcher; replace only Arduino and device boundaries.
#include <cassert>
#include <cctype>
#include <cstdio>
#include <string>
#include "mesflow_maintenance_policy.h"
#include "mesflow_usb_console_policy.h"

struct String : std::string {
  using std::string::string;
  String(const std::string& value) : std::string(value) {}
  void trim() {
    const auto first = find_first_not_of(" \t\r\n");
    if (first == npos) { clear(); return; }
    *this = substr(first, find_last_not_of(" \t\r\n") - first + 1);
  }
  void toLowerCase() {
    for (char& c : *this) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  bool startsWith(const char* prefix) const { return rfind(prefix, 0) == 0; }
  String substring(size_t start) const { return substr(start); }
};
struct SerialStub { void println(const char*) {} } Serial;
bool maintenanceMode = false, keypadTestActive = false, allowStart = true;
unsigned keypadTestPage = 0, starts = 0, stops = 0, draws = 0;
unsigned consoleCalls = 0, businessCalls = 0, helloCalls = 0;
unsigned lastMaintenanceActivityAt = 0, lastInputAtMs = 0;
std::string businessInput;
unsigned millis() { return 123; }
unsigned scannerAbCalls=0;
void handleScannerAbCommand(const String&) { ++scannerAbCalls; }
void handleUsbProvisionHello() { ++helloCalls; }
void handleUsbProvisionProof(String) {}
void handleUsbProvisionCommit(String) {}
void handleUsbProvisionConfig(String) {}
void exitMaintenanceMode() { maintenanceMode = false; }
bool startKeypadTestMode() { ++starts; keypadTestActive = allowStart; return allowStart; }
void stopKeypadTestMode() { ++stops; keypadTestActive = false; }
unsigned gridStarts = 0;
bool startKeypadGridTest(const char*) { ++gridStarts; keypadTestActive = allowStart; return allowStart; }
void drawKeypadTestMode() { ++draws; }
bool handleConsoleCommand(String line) {
  ++consoleCalls;
  return line == "keypad-calibrate" || line == "calibrate-keypad";
}
void handleSerialLine(String line) { ++businessCalls; businessInput = line; }

#include "usb_console_function.h"

int main() {
  handleUsbConsoleLine("  KeYpAd-TeSt CoNfIrM \r\n");
  assert(starts == MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS);
  assert(consoleCalls == 0 && businessCalls == 0);
  keypadTestActive = true;
  keypadTestPage = 3;
  handleUsbConsoleLine("keypad-test next");
  assert(draws == MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS);
  assert(keypadTestPage == (MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS ? 0U : 3U));
  handleUsbConsoleLine("test-keypad stop");
  assert(stops == MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS);
  handleUsbConsoleLine("keypad-test grid");
  assert(gridStarts == MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS);
  assert(consoleCalls == 0 && businessCalls == 0);
  handleUsbConsoleLine("test-keypad stop");
  assert(stops == 2U * MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS);
  keypadTestActive = false;
  const unsigned previousDraws = draws;
  handleUsbConsoleLine("keypad-test next");
  assert(draws == previousDraws);
  allowStart = false;
  handleUsbConsoleLine("test-keypad confirm");
  assert(!keypadTestActive);
  for (const char* invalid : {"keypad-test", "keypad-test nonsense", "test-keypad next"})
    handleUsbConsoleLine(invalid);
  assert(consoleCalls == 0 && businessCalls == 0);

  maintenanceMode = true;
  handleUsbConsoleLine("scanner-ab arm confirm");
  assert(scannerAbCalls==1 && businessCalls==0 && consoleCalls==0);
  const unsigned previousStarts = starts;
  handleUsbConsoleLine("keypad-test confirm");
  handleUsbConsoleLine("WF|OPID|3730");
  assert(starts == previousStarts && businessCalls == 0);
  handleUsbConsoleLine("maintenance exit");
  assert(!maintenanceMode);
  handleUsbConsoleLine("usb-provision-hello");
  assert(helloCalls == 1 && businessCalls == 0);
  handleUsbConsoleLine("keypad-calibrate");
  handleUsbConsoleLine("calibrate-keypad");
  assert(consoleCalls == 2 && businessCalls == 0 && lastInputAtMs == 123);

  // PR26/27 still receive the original QR bytes through the existing dispatcher.
  for (const char* qr : {"WF|EMP|E001", "WF|OPID|3730",
       "WF|OP|6391 - NEWARK ARM CHAIR ( GHẾ CÓ TAY )-KM-967-232006L-01-OP01"}) {
    const unsigned before = businessCalls;
    handleUsbConsoleLine(qr);
    assert(businessCalls == before + 1 && businessInput == qr);
  }
  std::puts("USB dispatcher isolation and QR preservation: PASS");
}
