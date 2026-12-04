#pragma once
#include <cstddef>
#include <cstdint>

// Bounded, progress-gated copy of the offline-snapshot (catalog) HTTP body.
//
// Measured on the M910 DEV board (5.6.17, 324,771-byte snapshot): a single
// synchronous refresh took 29.5 s inside one loop() iteration -- 13.2 s in
// HTTPClient::writeToStream() and 10.4 s parsing straight from LittleFS --
// against a 40 s task watchdog, and the board reset twice with TASK-WDT while
// the last network phase was CATALOG/HTTP_RESPONSE.
//
// This copy loop never blocks on a read (it only reads what is available),
// calls `kick` ONLY after real bytes were written, and fails closed on an idle
// stall or a hard total deadline. A hung peer therefore stops feeding the
// watchdog after at most `idleMs`, which must stay below the WDT timeout.
namespace mfcatalog {

constexpr uint32_t kWatchdogTimeoutMs = 40000;   // esp_task_wdt timeout in setup()
constexpr uint32_t kIdleStallMs = 15000;          // no new body bytes -> abort
constexpr uint32_t kTotalDeadlineMs = 120000;     // whole body, however slow
constexpr size_t kMaxBodyBytes = 1536U * 1024U;   // LittleFS is 1.5 MB in total

// Catalog request bounds: connect + response-header wait must complete within
// one watchdog period, because HTTPClient::GET() cannot feed the watchdog.
// mfdns::configureVerifiedTls() caps the TLS handshake at 10 s.
constexpr uint16_t kConnectTimeoutMs = 10000;
constexpr uint32_t kTlsHandshakeMaxMs = 10000;
constexpr uint16_t kHeaderTimeoutMs = 15000;
constexpr size_t kCopyBufferBytes = 2048;  // heap, never the 8 KiB loopTask stack
static_assert(kIdleStallMs < kWatchdogTimeoutMs, "a stalled body must abort before the WDT fires");
static_assert(uint32_t(kConnectTimeoutMs) + kTlsHandshakeMaxMs + kHeaderTimeoutMs < kWatchdogTimeoutMs,
              "GET() is unfeedable: connect + TLS handshake + header wait must fit inside one WDT period");

enum class CopyResult : uint8_t { OK, STALLED, DEADLINE, OVERSIZE, SHORT, READ_FAIL, WRITE_FAIL, CANCELLED };

inline const char* copyResultName(CopyResult r) {
  switch (r) {
    case CopyResult::OK: return "OK";
    case CopyResult::STALLED: return "STALLED";
    case CopyResult::DEADLINE: return "DEADLINE";
    case CopyResult::OVERSIZE: return "OVERSIZE";
    case CopyResult::SHORT: return "SHORT";
    case CopyResult::READ_FAIL: return "READ_FAIL";
    case CopyResult::WRITE_FAIL: return "WRITE_FAIL";
    case CopyResult::CANCELLED: return "CANCELLED";
  }
  return "UNKNOWN";
}

struct CopyLimits {
  uint32_t idleMs = kIdleStallMs;
  uint32_t totalMs = kTotalDeadlineMs;
  size_t maxBytes = kMaxBodyBytes;
};

// Src:  size_t available(); int read(uint8_t*, size_t); bool connected();
// Dst:  size_t write(const uint8_t*, size_t);
// now:  uint32_t();  kick: void() after progress;  idle: void() when no data.
// declared < 0 means close-delimited (HTTP/1.0 without Content-Length).
// `cancelled` is polled once per iteration (cooperative cancellation for the
// background refresh); the overload below keeps the original signature.
template <class Src, class Dst, class Now, class Kick, class Idle, class Cancelled>
CopyResult copyBody(Src& src, Dst& dst, long declared, const CopyLimits& limits,
                    Now now, Kick kick, Idle idle, Cancelled cancelled, uint8_t* buffer,
                    size_t bufferSize, size_t& written) {
  written = 0;
  if (!buffer || !bufferSize) return CopyResult::WRITE_FAIL;
  if (declared > 0 && static_cast<unsigned long>(declared) > limits.maxBytes) return CopyResult::OVERSIZE;
  const uint32_t started = now();
  uint32_t lastData = started;
  for (;;) {
    if (declared >= 0 && written == static_cast<size_t>(declared)) return CopyResult::OK;
    if (cancelled()) return CopyResult::CANCELLED;
    const uint32_t t = now();
    if (uint32_t(t - started) >= limits.totalMs) return CopyResult::DEADLINE;
    const size_t avail = src.available();
    if (avail) {
      size_t want = avail < bufferSize ? avail : bufferSize;
      if (declared >= 0) {
        const size_t remaining = static_cast<size_t>(declared) - written;
        if (want > remaining) want = remaining;
      }
      if (written + want > limits.maxBytes) return CopyResult::OVERSIZE;
      const int got = src.read(buffer, want);
      if (got <= 0) return CopyResult::READ_FAIL;
      const size_t n = static_cast<size_t>(got);
      if (dst.write(buffer, n) != n) return CopyResult::WRITE_FAIL;
      written += n;
      lastData = now();
      kick();
      continue;
    }
    if (!src.connected()) {
      if (declared < 0) return written ? CopyResult::OK : CopyResult::SHORT;
      return CopyResult::SHORT;
    }
    if (uint32_t(t - lastData) >= limits.idleMs) return CopyResult::STALLED;
    idle();
  }
}

// Download straight into PSRAM (#50 follow-up). Writing the 325 KB body to a
// LittleFS temp file costs ~80 sector erases per refresh (every 15 min);
// each flash erase/write suspends the instruction/PSRAM cache on BOTH cores,
// stalling loopTask. The body is then read back into PSRAM for parsing
// anyway, so with a known Content-Length it now goes to PSRAM directly.
// Returns the buffer size to allocate (declared + NUL) or 0 to use the file
// path: unknown/oversized length, or not enough PSRAM left after `reserve`
// (JSON document + margin).
inline size_t memoryBodyCapacity(long declared, uint32_t freePsram, uint32_t reserve,
                                 size_t maxBytes = kMaxBodyBytes) {
  if (declared <= 0 || static_cast<unsigned long>(declared) > maxBytes) return 0;
  const uint64_t need = static_cast<uint64_t>(declared) + 1U;
  if (static_cast<uint64_t>(freePsram) < need + reserve) return 0;
  return static_cast<size_t>(need);
}

// Bounded memory sink: never writes past `capacity - 1` (room for the NUL the
// parser needs); a short write makes copyBody() return WRITE_FAIL.
struct MemorySink {
  uint8_t* buffer = nullptr;
  size_t capacity = 0;
  size_t total = 0;
  size_t write(const uint8_t* data, size_t length) {
    if (!buffer || capacity == 0 || length > capacity - 1 - total) return 0;
    for (size_t i = 0; i < length; ++i) buffer[total + i] = data[i];
    total += length;
    return length;
  }
};

template <class Src, class Dst, class Now, class Kick, class Idle>
CopyResult copyBody(Src& src, Dst& dst, long declared, const CopyLimits& limits,
                    Now now, Kick kick, Idle idle, uint8_t* buffer, size_t bufferSize,
                    size_t& written) {
  return copyBody(src, dst, declared, limits, now, kick, idle, []() { return false; },
                  buffer, bufferSize, written);
}

}  // namespace mfcatalog
