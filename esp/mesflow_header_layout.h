#pragma once

#include <cstdint>

namespace mflcd {

// The TFT library's legacy font branch treats size >= 4 as a pixel multiplier.
// Header text must stay on the bounded Mesflow bitmap-font path.
constexpr uint8_t kLegacyTftTextScaleThreshold = 4;

struct Rect {
  int16_t x;
  int16_t y;
  int16_t width;
  int16_t height;
};

struct TextRegion {
  Rect bounds;
  uint8_t minScale;
  uint8_t maxScale;
};

struct HeaderLayout {
  Rect screen;
  Rect header;
  TextRegion deviceName;
  TextRegion deviceNumber;
  TextRegion clock;
  TextRegion build;
  Rect networkIndicator;
  TextRegion lastScan;
  Rect pageTitle;
  Rect sectionLabel;
};

enum class ScreenOwner : uint8_t {
  PRODUCTION,
  BOOT,
  WIFI_SETUP,
  BINDING,
  TOUCH_DIAGNOSTIC,
};

struct OverlayOwners {
  bool maintenance;
  bool setupPortal;
  bool keypadTest;
  bool keypadCalibration;
  bool recoveryMenu;
  bool recoveryCountdown;
  bool enrollment;
  bool otaInstall;
};

constexpr bool lastScanMayDraw(ScreenOwner screen, OverlayOwners overlays) {
  return screen == ScreenOwner::PRODUCTION && !overlays.maintenance &&
         !overlays.setupPortal && !overlays.keypadTest &&
         !overlays.keypadCalibration && !overlays.recoveryMenu &&
         !overlays.recoveryCountdown && !overlays.enrollment &&
         !overlays.otaInstall;
}

constexpr bool rectInside(Rect inner, Rect outer) {
  return inner.width > 0 && inner.height > 0 && outer.width > 0 &&
         outer.height > 0 && inner.x >= outer.x && inner.y >= outer.y &&
         inner.x + inner.width <= outer.x + outer.width &&
         inner.y + inner.height <= outer.y + outer.height;
}

constexpr bool rectanglesOverlap(Rect a, Rect b) {
  return a.x < b.x + b.width && b.x < a.x + a.width &&
         a.y < b.y + b.height && b.y < a.y + a.height;
}

constexpr HeaderLayout headerLayout240x320() {
  return {
      {0, 0, 240, 320},
      {0, 0, 240, 36},
      {{10, 3, 116, 16}, 1, 1},   // machine name (glyph-bearing margin)
      {{10, 20, 108, 16}, 1, 1},  // assigned ID
      {{152, 0, 54, 17}, 1, 1},   // local clock
      {{128, 18, 80, 16}, 1, 1},  // firmware/build suffix
      {210, 9, 25, 21},            // Wi-Fi/MES indicator paint bounds
      {{6, 36, 228, 16}, 1, 1},   // Last Scan status row
      {6, 52, 228, 58},            // Page title region
      {10, 52, 220, 16},           // Section label region (non-title screens)
  };
}

}  // namespace mflcd
