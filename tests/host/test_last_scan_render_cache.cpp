#include <cassert>
#include <cstdio>
#include <cstring>
#include "mesflow_last_scan_display_cache.h"

struct CountingRenderer {
  mflcd::LastScanRenderCache cache;
  unsigned headerPaints = 0;
  unsigned detailPaints = 0;
  unsigned restPaints = 0;

  void header(const char* text, uint16_t color) {
    cache.paintHeader(text, color, [&]() { ++headerPaints; });
  }
  void detail(const char* text, uint16_t color) {
    cache.paintReadyDetail(text, color, [&]() { ++detailPaints; });
  }
  void rest(const char* text, uint16_t color) {
    cache.paintRestNotice(text, color, [&]() { ++restPaints; });
  }
};

int main() {
  mflcd::TextPaintCache<8> boundedText;
  char oversized[40];
  std::memset(oversized, 'X', sizeof(oversized));
  oversized[sizeof(oversized) - 1] = '\0';
  assert(boundedText.shouldPaint(oversized, 1));
  assert(boundedText.shouldPaint(oversized, 1));

  CountingRenderer renderer;
  assert(renderer.cache.setScreenOwner(true));

  renderer.header("UART OTHER QR 14B UNKNOWN_QR", 1);
  renderer.detail("UART OTHER QR 14B UNKNOWN_QR", 2);
  renderer.rest("", 0);
  assert(renderer.headerPaints == 1 && renderer.detailPaints == 1 && renderer.restPaints == 1);

  // Repeated one-second service ticks with unchanged content must not invoke
  // any display painter, even though health ages continue to advance.
  for (unsigned second = 1; second <= 10; ++second) {
    renderer.header("UART OTHER QR 14B UNKNOWN_QR", 1);
    renderer.detail("UART OTHER QR 14B UNKNOWN_QR", 2);
    renderer.rest("", 0);
  }
  assert(renderer.headerPaints == 1 && renderer.detailPaints == 1 && renderer.restPaints == 1);

  renderer.header("UART EMP **42 LOOKUP", 3);  // new frame / preview / color
  renderer.detail("UART EMP **42 LOOKUP", 3);
  assert(renderer.headerPaints == 2 && renderer.detailPaints == 2);

  renderer.header("UART EMP **42 SUCCESS", 4);  // result update
  renderer.detail("UART EMP **42 SUCCESS", 4);
  assert(renderer.headerPaints == 3 && renderer.detailPaints == 3);

  renderer.header("UART LAST 14B UNKNOWN_QR", 2);  // privacy expiry
  renderer.detail("UART LAST 14B UNKNOWN_QR", 2);
  assert(renderer.headerPaints == 4 && renderer.detailPaints == 4);

  renderer.cache.invalidate();  // full-screen redraw clears the painted regions
  renderer.header("UART LAST 14B UNKNOWN_QR", 2);
  renderer.detail("UART LAST 14B UNKNOWN_QR", 2);
  renderer.rest("", 0);
  assert(renderer.headerPaints == 5 && renderer.detailPaints == 5 && renderer.restPaints == 2);

  assert(renderer.cache.setScreenOwner(false));
  renderer.header("UART LAST 14B UNKNOWN_QR", 2);
  renderer.detail("UART LAST 14B UNKNOWN_QR", 2);
  renderer.rest("TẠM NGHỈ QUÉT", 5);
  assert(renderer.headerPaints == 5 && renderer.detailPaints == 5 && renderer.restPaints == 2);

  assert(renderer.cache.setScreenOwner(true));  // ownership return invalidates stale pixels
  renderer.header("UART LAST 14B UNKNOWN_QR", 2);
  renderer.detail("UART LAST 14B UNKNOWN_QR", 2);
  renderer.rest("TẠM NGHỈ QUÉT", 5);
  assert(renderer.headerPaints == 6 && renderer.detailPaints == 6 && renderer.restPaints == 3);

  renderer.rest("", 0);  // suppression ended: clear only the rest notice region
  assert(renderer.restPaints == 4);
  std::puts("last-scan renderer cache: unchanged ticks, frame/result, privacy, redraw and ownership passed");
}
