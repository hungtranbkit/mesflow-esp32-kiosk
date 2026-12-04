// Real-thread concurrency test for mfdns::resolveHostWithDeadline admission
// (#50 follow-up). A "loop" caller (admission wait 0, must never block) and a
// "background" caller (catalog/OTA task, bounded wait) share one resolver
// worker thread, exactly like loopTask + mesflow-catalog + mesflow-dns.
// Build with -pthread; CI also runs it under -fsanitize=thread.
#include "mesflow_bounded_dns_policy.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;
const auto T0 = Clock::now();
uint32_t nowMs() {
  return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - T0).count());
}

struct Request { uint32_t sequence = 0; char host[64] = {}; };
struct Result { uint32_t sequence = 0; bool ok = false; std::string address; };

// One-slot queues with the FreeRTOS semantics the firmware uses
// (request: xQueueSend(...,0); result: xQueueOverwrite / xQueueReceive(wait)).
struct Shared {
  std::timed_mutex slot;
  std::mutex mu;
  std::condition_variable cv;
  bool hasRequest = false; Request request;
  bool hasResult = false; Result result;
  std::atomic<bool> busy{false};
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> sequence{0};
  uint32_t latencyMs = 25;
};

std::string addressFor(const char* host) { return std::string("addr:") + host; }

void resolverWorker(Shared& s) {
  for (;;) {
    Request r;
    {
      std::unique_lock<std::mutex> g(s.mu);
      s.cv.wait(g, [&] { return s.hasRequest || s.stop.load(); });
      if (s.stop.load() && !s.hasRequest) return;
      r = s.request; s.hasRequest = false;
      s.busy.store(true);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(s.latencyMs));
    {
      std::lock_guard<std::mutex> g(s.mu);
      s.result = Result{r.sequence, true, addressFor(r.host)}; s.hasResult = true;  // overwrite
      s.busy.store(false);
    }
    s.cv.notify_all();
  }
}

struct ThreadDriver {
  using Result = ::Result;
  Shared& s;
  uint32_t waitMs;
  size_t hostCapacity() const { return 64; }
  bool parseLiteral(const char*, std::string&) const { return false; }
  bool workerReady() const { return true; }
  uint32_t admissionWaitMs() const { return waitMs; }
  bool tryAcquire(uint32_t w) {
    return w ? s.slot.try_lock_for(std::chrono::milliseconds(w)) : s.slot.try_lock();
  }
  void release() { s.slot.unlock(); }
  bool workerBusy() const { std::lock_guard<std::mutex> g(s.mu); return s.busy.load() || s.hasRequest; }
  void pauseMs(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
  void drainResults() { std::lock_guard<std::mutex> g(s.mu); s.hasResult = false; }
  uint32_t nextSequence() { return ++s.sequence; }
  bool sendRequest(uint32_t seq, const char* host) {
    { std::lock_guard<std::mutex> g(s.mu);
      if (s.hasRequest) return false;
      s.request = Request{}; s.request.sequence = seq; std::strncpy(s.request.host, host, 63); s.hasRequest = true; }
    s.cv.notify_all();
    return true;
  }
  uint32_t nowMs() const { return ::nowMs(); }
  bool receiveResult(Result& out, uint32_t w) {
    std::unique_lock<std::mutex> g(s.mu);
    if (!s.cv.wait_for(g, std::chrono::milliseconds(w), [&] { return s.hasResult; })) return false;
    out = s.result; s.hasResult = false;
    return true;
  }
  uint32_t resultSequence(const Result& r) const { return r.sequence; }
  bool resultSucceeded(const Result& r) const { return r.ok; }
  std::string resultAddress(const Result& r) const { return r.address; }
  void markWait() {}
  void markFailure() {}
  void markReady() {}
  void recordDuration(uint32_t) {}
};

}  // namespace

int main() {
  Shared shared;
  std::thread worker(resolverWorker, std::ref(shared));

  std::atomic<bool> backgroundDone{false};
  std::atomic<int> backgroundOk{0}, backgroundWrong{0};
  std::atomic<int> loopCalls{0}, loopOk{0}, loopFastFail{0}, loopWrong{0};
  std::atomic<uint32_t> loopAdmissionFailMaxMs{0};

  // Background (catalog/OTA task): 40 lookups, each must succeed.
  std::thread background([&] {
    ThreadDriver d{shared, 2500};
    for (int i = 0; i < 40; ++i) {
      const std::string host = "bg" + std::to_string(i) + ".dev.example";
      std::string address;
      if (mfdns::resolveHostWithDeadline(host.c_str(), 1200, d, address)) {
        ++backgroundOk;
        if (address != addressFor(host.c_str())) ++backgroundWrong;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(40));  // connect/TLS/body between lookups
    }
    backgroundDone = true;
  });

  // loopTask (heartbeat/telemetry): wait 0. When it loses admission it must
  // return immediately; when it wins it must get its own host's answer.
  std::thread loop([&] {
    ThreadDriver d{shared, 0};
    int i = 0;
    while (!backgroundDone.load()) {
      const std::string host = "hb" + std::to_string(i++) + ".dev.example";
      std::string address;
      const uint32_t t = nowMs();
      const bool ok = mfdns::resolveHostWithDeadline(host.c_str(), 1200, d, address);
      const uint32_t took = nowMs() - t;
      ++loopCalls;
      if (ok) { ++loopOk; if (address != addressFor(host.c_str())) ++loopWrong; }
      else if (took < shared.latencyMs) {
        ++loopFastFail;
        uint32_t prev = loopAdmissionFailMaxMs.load();
        while (took > prev && !loopAdmissionFailMaxMs.compare_exchange_weak(prev, took)) {}
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
  });

  background.join();
  loop.join();
  shared.stop = true; shared.cv.notify_all(); worker.join();

  std::printf("background ok=%d/40 wrong=%d | loop calls=%d ok=%d fast_fail=%d wrong=%d max_fast_fail_ms=%u\n",
              backgroundOk.load(), backgroundWrong.load(), loopCalls.load(), loopOk.load(), loopFastFail.load(),
              loopWrong.load(), loopAdmissionFailMaxMs.load());
  assert(backgroundOk == 40);           // background never loses a collision
  assert(backgroundWrong == 0 && loopWrong == 0);  // no cross-delivered answers
  assert(loopFastFail > 0);             // contention actually happened
  assert(loopOk > 0);                   // the loop still resolves when free
  assert(loopAdmissionFailMaxMs < 15);  // loop never waits on the background caller
  std::puts("bounded dns concurrency: all tests passed");
  return 0;
}
