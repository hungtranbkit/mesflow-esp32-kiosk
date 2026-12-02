// Executable regression for the production 240x320 kiosk header layout.
#include <array>
#include <cstdio>
#include "mesflow_header_layout.h"

int main() {
  using namespace mflcd;
  const HeaderLayout layout = headerLayout240x320();
  const std::array<TextRegion, 5> text = {
      layout.deviceName, layout.deviceNumber, layout.clock, layout.build,
      layout.lastScan};
  int failures = 0;
  int checks = 0;
  auto check = [&](bool ok, const char* name) {
    ++checks;
    if (!ok) {
      ++failures;
      std::printf("FAIL %s\n", name);
    }
  };

  for (size_t i = 0; i < text.size(); ++i) {
    check(rectInside(text[i].bounds, layout.screen), "text region inside screen");
    check(text[i].minScale >= 1 && text[i].minScale <= text[i].maxScale,
          "font scale range ordered");
    check(text[i].maxScale < kLegacyTftTextScaleThreshold,
          "header uses bounded UI font, not TFT scale mode");
    check(!rectanglesOverlap(text[i].bounds, layout.networkIndicator),
          "text region does not overlap network indicator");
    for (size_t j = i + 1; j < text.size(); ++j)
      check(!rectanglesOverlap(text[i].bounds, text[j].bounds),
            "header text regions do not overlap");
  }

  check(layout.header.y == 0 && layout.header.height == 36,
        "header remains inside the established 36px band");
  check(layout.lastScan.bounds.y >= layout.header.y + layout.header.height,
        "last scan is in a separate row below the header");
  check(layout.networkIndicator.width > 0 &&
            rectInside(layout.networkIndicator, layout.screen),
        "network indicator stays on screen");
  check(rectInside(layout.pageTitle, layout.screen),
        "page title stays inside screen");
  check(rectInside(layout.sectionLabel, layout.screen),
        "section label stays inside screen");
  check(!rectanglesOverlap(layout.lastScan.bounds, layout.pageTitle),
        "Last Scan row does not overlap page title");
  check(!rectanglesOverlap(layout.lastScan.bounds, layout.sectionLabel),
        "Last Scan row does not overlap section label");
  check(layout.lastScan.bounds.y + layout.lastScan.bounds.height <=
            layout.pageTitle.y,
        "Last Scan row ends before title starts");
  check(layout.lastScan.bounds.y + layout.lastScan.bounds.height <=
            layout.sectionLabel.y,
        "Last Scan row ends before section label starts");
  check(layout.deviceName.bounds.height >= 16 &&
            layout.deviceNumber.bounds.height >= 16 &&
            layout.clock.bounds.height >= 16 && layout.build.bounds.height >= 16 &&
            layout.lastScan.bounds.height >= 16 &&
            layout.sectionLabel.height >= 16,
        "bitmap-font rows fit the 16px font line height");

  const OverlayOwners clear{false, false, false, false,
                            false, false, false, false};
  check(lastScanMayDraw(ScreenOwner::PRODUCTION, clear),
        "production screen owns Last Scan row");
  check(!lastScanMayDraw(ScreenOwner::BOOT, clear),
        "boot screen retains display ownership");
  check(!lastScanMayDraw(ScreenOwner::WIFI_SETUP, clear),
        "Wi-Fi setup retains display ownership");
  check(!lastScanMayDraw(ScreenOwner::BINDING, clear),
        "binding screen retains display ownership");
  check(!lastScanMayDraw(ScreenOwner::TOUCH_DIAGNOSTIC, clear),
        "touch diagnostics retain display ownership");
  check(!lastScanMayDraw(ScreenOwner::PRODUCTION,
                         {true, false, false, false, false, false, false, false}),
        "maintenance blocks Last Scan redraw");
  check(!lastScanMayDraw(ScreenOwner::PRODUCTION,
                         {false, true, false, false, false, false, false, false}),
        "setup portal blocks Last Scan redraw");
  check(!lastScanMayDraw(ScreenOwner::PRODUCTION,
                         {false, false, true, false, false, false, false, false}),
        "keypad test blocks Last Scan redraw");
  check(!lastScanMayDraw(ScreenOwner::PRODUCTION,
                         {false, false, false, true, false, false, false, false}),
        "keypad calibration blocks Last Scan redraw");
  check(!lastScanMayDraw(ScreenOwner::PRODUCTION,
                         {false, false, false, false, true, false, false, false}),
        "recovery menu blocks Last Scan redraw");
  check(!lastScanMayDraw(ScreenOwner::PRODUCTION,
                         {false, false, false, false, false, true, false, false}),
        "recovery countdown blocks Last Scan redraw");
  check(!lastScanMayDraw(ScreenOwner::PRODUCTION,
                         {false, false, false, false, false, false, true, false}),
        "enrollment blocks Last Scan redraw");
  check(!lastScanMayDraw(ScreenOwner::PRODUCTION,
                         {false, false, false, false, false, false, false, true}),
        "OTA screen blocks Last Scan redraw");

  std::printf("%d/%d bounded header layout checks passed\n", checks - failures,
              checks);
  return failures ? 1 : 0;
}
