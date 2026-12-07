#pragma once
#include <stdint.h>

// Single-flight GM65 scan admission (5.6.24 hotfix).
//
// The business transaction for a scanner frame is synchronous: loop() is
// blocked until it completes or hits the existing HTTP timeout, while the
// GM65 keeps sending into the UART RX buffer. Without a gate, that backlog was
// dispatched as new transactions (or overwrote the LCD with DUPLICATE) once
// the slow call returned.
//
// BUSY: from admission until the transaction returns (every terminal path).
// COOLDOWN: COOLDOWN_MS after the result. Every frame seen while BUSY or
// cooling is dropped silently: no queue, no replay, no LCD/error/buzzer.
// Wrap-safe: only unsigned differences of millis(); expire() runs every loop
// so an old cooldown can never re-open after a millis() wrap.
namespace mfadmit {

constexpr uint32_t COOLDOWN_MS = 500;
// Same bound reattachScanner() uses for discarding RX bytes.
constexpr uint32_t DRAIN_MAX_BYTES = 1024;

struct Gate {
  bool busy = false;
  bool cooling = false;
  uint32_t releasedAt = 0;
  uint32_t dropped = 0;

  void expire(uint32_t now) {
    if (cooling && static_cast<uint32_t>(now - releasedAt) >= COOLDOWN_MS) cooling = false;
  }
  bool blocked(uint32_t now) {
    expire(now);
    return busy || cooling;
  }
  bool tryAcquire(uint32_t now) {
    if (blocked(now)) return false;
    busy = true;
    return true;
  }
  void release(uint32_t now) {
    if (!busy) return;
    busy = false;
    cooling = true;
    releasedAt = now;
  }
};

}  // namespace mfadmit
