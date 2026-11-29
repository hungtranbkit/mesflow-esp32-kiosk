// Compile-only display adapter proof for the separately identified JC4827W543
// test board. This sketch is intentionally outside the kiosk application and
// release profile set. Never flash it to a production device.
#include <Arduino_GFX_Library.h>

namespace {
constexpr int kBacklightPin = 1;
Arduino_DataBus *const bus = new Arduino_ESP32QSPI(45, 47, 21, 48, 40, 39);
Arduino_GFX *const display = new Arduino_NV3041A(
    bus, GFX_NOT_DEFINED, 0, true);
}

void setup() {
  pinMode(kBacklightPin, OUTPUT);
  digitalWrite(kBacklightPin, LOW);
  display->begin();
  display->fillScreen(0x0000);
  digitalWrite(kBacklightPin, HIGH);
}

void loop() {}
