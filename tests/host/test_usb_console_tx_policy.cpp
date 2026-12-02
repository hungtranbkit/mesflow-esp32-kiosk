#include "mesflow_usb_console_tx_policy.h"

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

// Models the 3.3.11 HWCDC write() backpressure loop: each failed ring send
// waits tx_timeout_ms; after 20 consecutive failures write() returns short.
struct FakeHwcdc {
  std::vector<std::string> calls;
  size_t txBuffer = 0; uint32_t timeoutMs = 100; bool begun = false;
  size_t setTxBufferSize(size_t n) { calls.push_back(begun ? "buf-after-begin" : "buf"); txBuffer = n; return n; }
  void begin(unsigned long) { calls.push_back("begin"); if (!txBuffer) txBuffer = 256; begun = true; }
  void setTxTimeoutMs(uint32_t t) { calls.push_back("timeout" + std::to_string(t)); timeoutMs = t; }
  // HWCDC 3.3.11 flush(): `tries = tx_timeout_ms` no-progress ms, then drop.
  uint32_t flushBudgetMs = 0;
  void flush() { calls.push_back("flush"); flushBudgetMs = timeoutMs; }
  // Host stopped reading: ring is full, every send times out.
  uint32_t blockedWriteMs() const { return mfconsole::kHwcdcMaxConsecTimeouts * timeoutMs; }
};

int main() {
  // Unconfigured core default reproduces the measured ~2.0 s per print.
  { FakeHwcdc c; c.begin(115200);
    assert(c.txBuffer == 256 && c.blockedWriteMs() == 2000); }

  // Bounded init: buffer preset before begin, timeout after begin.
  { FakeHwcdc c; mfconsole::beginBoundedConsole(c, 115200);
    assert((c.calls == std::vector<std::string>{"buf", "begin", "timeout1"}));
    assert(c.txBuffer == mfconsole::kTxBufferBytes && c.txBuffer >= 4096);
    assert(c.blockedWriteMs() <= 20);
    // A catalog refresh issues ~8 console prints: worst case now <= 160 ms
    // instead of the measured ~16 s.
    assert(8 * c.blockedWriteMs() <= 160); }

  // Flush keeps the core 100 ms no-progress budget, then restores the bound.
  { FakeHwcdc c; mfconsole::beginBoundedConsole(c, 115200); c.calls.clear();
    mfconsole::flushBounded(c);
    assert((c.calls == std::vector<std::string>{"timeout100", "flush", "timeout1"}));
    assert(c.flushBudgetMs == 100 && c.timeoutMs == 1); }

  std::puts("usb console tx policy: all tests passed");
  return 0;
}
