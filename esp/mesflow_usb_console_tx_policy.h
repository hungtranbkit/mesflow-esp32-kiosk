#pragma once
#include <cstddef>
#include <cstdint>

// USB Serial/JTAG console (HWCDC) TX bound.
//
// Proven on DEV M910 :39:6C (5.6.17 g eaa90418e2): with the USB cable
// enumerated but no host reading, every Serial.print() took ~2.0 s, because
// Arduino-ESP32 3.3.11 HWCDC::write() retries xRingbufferSend() with
// tx_timeout_ms (default 100 ms) up to 20 consecutive times before returning
// a short write. A catalog refresh went 20.4 s -> 31.0 s and post-reboot
// loop gaps reached 83-119 s. A passive reader removed the stalls (A/B).
//
// Bounded fix: a larger TX ring (so a live reader never sees drops in normal
// bursts) and a 1 ms per-chunk timeout, so a stalled host costs at most
// kHwcdcMaxConsecTimeouts * kTxTimeoutMs per write instead of 2 s. Console
// output is diagnostic; bytes nobody reads may be dropped.
namespace mfconsole {

constexpr size_t kTxBufferBytes = 4096;
constexpr uint32_t kTxTimeoutMs = 1;
constexpr uint32_t kHwcdcMaxConsecTimeouts = 20;   // HWCDC.cpp max_consec_timeouts (3.3.11)
constexpr uint32_t kCoreDefaultTxTimeoutMs = 100;  // HWCDC.cpp tx_timeout_ms default

constexpr uint32_t worstCaseWriteBlockMs(uint32_t timeoutMs) {
  return kHwcdcMaxConsecTimeouts * timeoutMs;
}
static_assert(worstCaseWriteBlockMs(kCoreDefaultTxTimeoutMs) == 2000, "matches the measured 2.0 s stall");
static_assert(worstCaseWriteBlockMs(kTxTimeoutMs) <= 20, "a stalled host may cost at most 20 ms per write");

// Buffer must be sized BEFORE begin() (HWCDC keeps a preset ring); the
// timeout is applied right after begin().
template <class Console>
void beginBoundedConsole(Console& console, unsigned long baud) {
  console.setTxBufferSize(kTxBufferBytes);
  console.begin(baud);
  console.setTxTimeoutMs(kTxTimeoutMs);
}

// HWCDC::flush() waits up to `tx_timeout_ms` no-progress milliseconds and, on
// expiry, marks the port disconnected and DROPS the queued TX bytes
// (HWCDC.cpp 3.3.11 flush(): `tries = tx_timeout_ms`). With the 1 ms write
// bound that would truncate handoff markers such as USB_CONFIG_APPLIED before
// a restart even with a live reader, so a flush temporarily restores the
// core's 100 ms budget and then re-applies the write bound.
constexpr uint32_t kFlushTimeoutMs = kCoreDefaultTxTimeoutMs;
static_assert(kFlushTimeoutMs >= 100, "flush must keep the core's no-progress budget");

template <class Console>
void flushBounded(Console& console) {
  console.setTxTimeoutMs(kFlushTimeoutMs);
  console.flush();
  console.setTxTimeoutMs(kTxTimeoutMs);
}

}  // namespace mfconsole
