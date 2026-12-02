#include "mesflow_catalog_transfer_policy.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace mfcatalog;

// Simulated TLS body: delivers `chunk` bytes every `periodMs`, optionally
// stalls forever after `stallAfter` bytes, and closes after `closeAfter`.
struct FakeClock { uint32_t ms = 0; };

struct FakeSource {
  FakeClock* clock;
  size_t total, chunk;
  uint32_t periodMs;
  size_t stallAfter = SIZE_MAX;   // stop delivering (connection stays open)
  bool closeAtEnd = true;
  size_t delivered = 0, consumed = 0;
  uint32_t nextAt = 0;
  bool readFails = false;
  void pump() {
    while (delivered < total && delivered < stallAfter && clock->ms >= nextAt) {
      delivered += (total - delivered) < chunk ? (total - delivered) : chunk;
      if (delivered > stallAfter) delivered = stallAfter;
      nextAt += periodMs;
    }
  }
  size_t available() { pump(); return delivered - consumed; }
  int read(uint8_t* b, size_t n) {
    if (readFails) return -1;
    pump();
    size_t a = delivered - consumed; if (n > a) n = a;
    for (size_t i = 0; i < n; ++i) b[i] = uint8_t('a' + (consumed + i) % 26);
    consumed += n; return int(n);
  }
  bool connected() { pump(); return !(closeAtEnd && delivered == total && consumed == total); }
};

struct FakeSink {
  size_t bytes = 0; size_t failAt = SIZE_MAX; uint8_t last = 0;
  size_t write(const uint8_t* b, size_t n) {
    if (bytes + n > failAt) return 0;
    bytes += n; last = b[n - 1]; return n;
  }
};

// Watchdog model: the longest interval between kicks (or since start) must
// stay below the real 40 s timeout for every successful/aborted copy.
struct Run { CopyResult r; size_t written; uint32_t elapsed; uint32_t maxKickGap; uint32_t kicks; };

static Run run(FakeSource src, long declared, CopyLimits lim = {}, size_t failAt = SIZE_MAX) {
  FakeClock clock; src.clock = &clock;
  FakeSink sink; sink.failAt = failAt;
  uint32_t lastKick = 0, maxGap = 0, kicks = 0;
  uint8_t buf[2048];
  size_t written = 0;
  auto now = [&]() { return clock.ms; };
  auto kick = [&]() { uint32_t g = clock.ms - lastKick; if (g > maxGap) maxGap = g; lastKick = clock.ms; ++kicks; };
  auto idle = [&]() { clock.ms += 1; };
  CopyResult r = copyBody(src, sink, declared, lim, now, kick, idle, buf, sizeof(buf), written);
  uint32_t tail = clock.ms - lastKick; if (tail > maxGap) maxGap = tail;
  assert(sink.bytes == written);
  return {r, written, clock.ms, maxGap, kicks};
}

static FakeSource body(size_t total, size_t chunk, uint32_t periodMs) {
  FakeSource s{}; s.total = total; s.chunk = chunk; s.periodMs = periodMs; return s;
}

int main() {
  const size_t kSnapshot = 324771;  // exact DEV body that preceded the TASK-WDT resets

  // 1. Measured rate (~13 s for the body) completes, feeding the WDT often.
  { Run x = run(body(kSnapshot, 1460, 58), long(kSnapshot));
    assert(x.r == CopyResult::OK && x.written == kSnapshot);
    assert(x.elapsed > 12000 && x.elapsed < 14500);
    assert(x.maxKickGap < 1000 && x.kicks > 100); }

  // 2. Regression: a slow but healthy link (~45 s body, longer than the whole
  //    40 s WDT) now completes; the old single writeToStream() could not feed.
  { Run x = run(body(kSnapshot, 1460, 200), long(kSnapshot));
    assert(x.r == CopyResult::OK && x.written == kSnapshot);
    assert(x.elapsed > uint32_t(kWatchdogTimeoutMs));
    assert(x.maxKickGap < kWatchdogTimeoutMs); }

  // 3. Fail closed: peer stops sending mid-body and keeps the socket open.
  //    The copy aborts after the idle limit, BEFORE the watchdog would fire,
  //    and no kick happens during the stall.
  { FakeSource s = body(kSnapshot, 1460, 58); s.stallAfter = 150000;
    Run x = run(s, long(kSnapshot));
    assert(x.r == CopyResult::STALLED && x.written == 150000);
    assert(x.maxKickGap >= kIdleStallMs && x.maxKickGap < kWatchdogTimeoutMs); }

  // 4. Trickle that never stalls past idle but exceeds the hard deadline.
  { Run x = run(body(kSnapshot, 64, 1000), long(kSnapshot));
    assert(x.r == CopyResult::DEADLINE && x.elapsed >= kTotalDeadlineMs);
    assert(x.written < kSnapshot); }

  // 5. Connection closes early with Content-Length -> SHORT, not OK.
  { FakeSource s = body(1000, 100, 10);
    Run x = run(s, 5000);
    assert(x.r == CopyResult::SHORT && x.written == 1000); }

  // 6. Close-delimited body (no Content-Length) is accepted when non-empty.
  { Run x = run(body(kSnapshot, 1460, 58), -1);
    assert(x.r == CopyResult::OK && x.written == kSnapshot); }
  { Run x = run(body(0, 1460, 58), -1);
    assert(x.r == CopyResult::SHORT && x.written == 0); }

  // 7. Oversize declared or streamed bodies are rejected before filling flash.
  { Run x = run(body(10, 10, 1), long(kMaxBodyBytes) + 1);
    assert(x.r == CopyResult::OVERSIZE && x.written == 0); }
  { CopyLimits lim; lim.maxBytes = 4096;
    Run x = run(body(10000, 1000, 1), -1, lim);
    assert(x.r == CopyResult::OVERSIZE && x.written <= 4096); }

  // 8. Never reads past Content-Length even if the peer sends extra bytes.
  { Run x = run(body(5000, 1460, 1), 3000);
    assert(x.r == CopyResult::OK && x.written == 3000); }

  // 9. Read and write failures propagate.
  { FakeSource s = body(1000, 100, 1); s.readFails = true;
    Run x = run(s, 1000); assert(x.r == CopyResult::READ_FAIL); }
  { Run x = run(body(5000, 1000, 1), 5000, CopyLimits{}, 2500);
    assert(x.r == CopyResult::WRITE_FAIL && x.written == 2000); }

  // 10. Request bounds encoded in the header fit one WDT period.
  static_assert(kConnectTimeoutMs + kTlsHandshakeMaxMs + kHeaderTimeoutMs < kWatchdogTimeoutMs, "bounds");
  assert(std::strcmp(copyResultName(CopyResult::STALLED), "STALLED") == 0);

  // 11. PSRAM download plan: only with a known, bounded length and enough
  //     PSRAM left for the JSON document; otherwise fall back to the file.
  { const uint32_t reserve = 640U * 1024U;
    assert(memoryBodyCapacity(324945, 7000000, reserve) == 324946);
    assert(memoryBodyCapacity(-1, 7000000, reserve) == 0);           // chunked/close-delimited
    assert(memoryBodyCapacity(0, 7000000, reserve) == 0);
    assert(memoryBodyCapacity(long(kMaxBodyBytes) + 1, 7000000, reserve) == 0);
    assert(memoryBodyCapacity(long(kMaxBodyBytes), 7000000, reserve) == kMaxBodyBytes + 1);
    assert(memoryBodyCapacity(324945, 324946 + reserve - 1, reserve) == 0);
    assert(memoryBodyCapacity(324945, 324946 + reserve, reserve) == 324946);
    assert(memoryBodyCapacity(324945, 0, 0) == 0); }

  // 12. MemorySink is bounded (keeps one byte for the NUL); the real copy loop
  //     fills it to exactly Content-Length and reports WRITE_FAIL on overflow.
  { std::vector<uint8_t> mem(325000 + 1, 0xEE);
    MemorySink sink{mem.data(), mem.size()};
    FakeClock clock; FakeSource src = body(325000, 1460, 58); src.clock = &clock;
    uint8_t buf[2048]; size_t written = 0;
    const CopyResult r = copyBody(src, sink, 325000L, CopyLimits{}, [&]() { return clock.ms; }, [] {},
                                  [&]() { clock.ms += 1; }, [] { return false; }, buf, sizeof buf, written);
    assert(r == CopyResult::OK && written == 325000 && sink.total == 325000);
    for (size_t i = 0; i < 325000; i += 997) assert(mem[i] == uint8_t('a' + i % 26));
    assert(mem[325000] == 0xEE);                                     // NUL slot untouched
    MemorySink small{mem.data(), 101};
    FakeClock c2; FakeSource s2 = body(1000, 64, 1); s2.clock = &c2; size_t w2 = 0;
    const CopyResult r2 = copyBody(s2, small, -1L, CopyLimits{}, [&]() { return c2.ms; }, [] {},
                                   [&]() { c2.ms += 1; }, [] { return false; }, buf, sizeof buf, w2);
    assert(r2 == CopyResult::WRITE_FAIL && small.total <= 100);
    MemorySink none{};
    const uint8_t one = 1; assert(none.write(&one, 1) == 0); }

  std::puts("catalog transfer policy: all tests passed");
  return 0;
}
