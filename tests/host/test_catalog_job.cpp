// Host tests for mfcatjob::Owner (single-owner handoff for the background
// catalog refresh). Build with -pthread; CI also runs it under
// -fsanitize=thread so any unsynchronised payload access is reported.
#include "mesflow_catalog_job.h"

#include <atomic>
#include <cassert>
#include <cstdio>
#include <thread>
#include <vector>

using namespace mfcatjob;

struct Payload { int generation = 0; int values[64] = {}; };

int main() {
  // 1. State machine basics and single owner.
  { Owner o;
    assert(o.state() == State::IDLE && !o.busy());
    assert(o.tryBegin(10) && o.running() && o.starts() == 1);
    assert(!o.tryBegin(11));                       // second start loses
    o.finish(true, 20);
    assert(o.state() == State::READY && o.busy());
    assert(!o.tryBegin(21));                       // unconsumed result blocks a new job
    o.consume();
    assert(o.state() == State::IDLE && o.tryBegin(30));
    o.finish(false, 31); assert(o.state() == State::FAILED);
    o.consume(); assert(!o.busy()); }

  // 2. Concurrent starters (auto scheduler + manual web refresh): exactly one wins.
  for (int round = 0; round < 200; ++round) {
    Owner o; std::atomic<int> winners{0}; std::atomic<bool> go{false};
    std::vector<std::thread> ts;
    for (int t = 0; t < 8; ++t) ts.emplace_back([&] { while (!go.load()) {} if (o.tryBegin(1)) ++winners; });
    go = true; for (auto& t : ts) t.join();
    assert(winners == 1 && o.running());
  }

  // 3. Publication: the loop observes the worker's payload only after finish()
  //    (acquire/release). TSan flags this test if ordering is missing.
  for (int round = 0; round < 200; ++round) {
    Owner o; Payload p;
    assert(o.tryBegin(0));
    std::thread worker([&] {
      for (int i = 0; i < 64; ++i) p.values[i] = round + i;
      p.generation = round + 1;
      o.finish(true, 5);
    });
    while (o.state() == State::RUNNING) {}
    assert(o.state() == State::READY && p.generation == round + 1);
    for (int i = 0; i < 64; ++i) assert(p.values[i] == round + i);
    worker.join();
    o.consume();
  }

  // 4. Cooperative cancellation reaches a running worker; cleared on next start.
  { Owner o; assert(o.tryBegin(0));
    std::atomic<bool> sawCancel{false};
    std::thread worker([&] { while (!o.cancelRequested()) {} sawCancel = true; o.finish(false, 9); });
    o.requestCancel(); worker.join();
    assert(sawCancel && o.state() == State::FAILED);
    o.consume(); assert(o.tryBegin(10) && !o.cancelRequested()); o.finish(false, 11); o.consume(); }

  // 5. Progress counter is readable while RUNNING.
  { Owner o; assert(o.tryBegin(0));
    std::thread worker([&] { for (uint32_t b = 1; b <= 324945; b += 4096) o.noteBytes(b); o.noteBytes(324945); o.finish(true, 1); });
    while (o.running()) (void)o.bytes();
    worker.join(); assert(o.bytes() == 324945); o.consume(); }

  // 6. READY result expires after the apply window; overdue diagnostic; millis wrap.
  { Owner o; assert(o.tryBegin(UINT32_MAX - 100));
    assert(!o.overdue(UINT32_MAX - 100 + kOverdueMs - 1) && o.overdue(UINT32_MAX - 100 + kOverdueMs));
    o.finish(true, UINT32_MAX - 10);
    assert(!o.readyExpired(UINT32_MAX - 10 + kReadyApplyWindowMs - 1));
    assert(o.readyExpired(UINT32_MAX - 10 + kReadyApplyWindowMs));
    o.consume(); }

  // 7. Apply gate: only at an idle business point.
  { ApplyInputs in; assert(!applyAllowed(in));
    in.uiReady = true; assert(applyAllowed(in));
    in.pendingTransaction = true; assert(!applyAllowed(in)); in.pendingTransaction = false;
    in.scannerDispatchInProgress = true; assert(!applyAllowed(in)); in.scannerDispatchInProgress = false;
    in.scannerFramePending = true; assert(!applyAllowed(in)); in.scannerFramePending = false;
    in.otaInstalling = true; assert(!applyAllowed(in)); }

  // 8. Running heap floor (re-checked after TLS / per copy chunk).
  { assert(runningHeapOk(79156, 40000));                        // soak heap_min: continue
    assert(runningHeapOk(kRunningHeapFloorBytes, kRunningBlockFloorBytes));
    assert(!runningHeapOk(kRunningHeapFloorBytes - 1, 60000));   // total too low
    assert(!runningHeapOk(90000, kRunningBlockFloorBytes - 1));  // fragmented
    static_assert(kRunningHeapFloorBytes < 56UL * 1024UL, "floor sits below the start gate"); }

  std::puts("catalog job owner: all tests passed");
  return 0;
}
