#pragma once
#include <atomic>
#include <cstdint>

// Single-owner handoff for the background catalog refresh (#50).
//
// loopTask owns every live cache array, the cache files' final paths, NVS,
// the LCD and the remote log. The catalog worker task owns ONLY the job's
// staged arrays/files between tryBegin() and finish(). Ownership changes
// hands exclusively through `state_` with acquire/release ordering:
//
//   IDLE --tryBegin (loop, CAS)--> RUNNING --finish (worker)--> READY | FAILED
//   READY|FAILED --consume (loop, after apply/discard)--> IDLE
//
// The loop never reads the staged output while RUNNING; the worker never
// touches it after finish(). A second start (auto + manual) loses the CAS.
namespace mfcatjob {

enum class State : uint8_t { IDLE = 0, RUNNING = 1, READY = 2, FAILED = 3 };

inline const char* stateName(State s) {
  switch (s) {
    case State::IDLE: return "IDLE";
    case State::RUNNING: return "RUNNING";
    case State::READY: return "READY";
    case State::FAILED: return "FAILED";
  }
  return "UNKNOWN";
}

// A READY result waits for an idle apply window; after this it is discarded
// (stale cache kept) rather than applied into an unrelated later state.
constexpr uint32_t kReadyApplyWindowMs = 15UL * 60UL * 1000UL;
// Diagnostic only: a job still RUNNING after this is reported as overdue.
// Every network/parse step is individually bounded (mfcatalog limits).
constexpr uint32_t kOverdueMs = 4UL * 60UL * 1000UL;

// Internal-heap floor re-checked WHILE the job runs (#50 follow-up).
// backgroundMemoryAllowed() gates only the start (56 KB / 32 KB block). The
// worker's TLS session then takes ~40 KB of internal heap, and loopTask may
// open its own heartbeat/telemetry TLS session concurrently. If free heap or
// the largest block falls below this floor after TLS is up, during the body
// copy, or around the parse, the job aborts ("fail-low-memory") and the stale
// cache stays live, so the loop keeps the headroom it needs for its own TLS
// record buffers (~16 KB contiguous).
constexpr uint32_t kRunningHeapFloorBytes = 32UL * 1024UL;
constexpr uint32_t kRunningBlockFloorBytes = 16UL * 1024UL;
inline bool runningHeapOk(uint32_t freeHeapBytes, uint32_t largestBlockBytes) {
  return freeHeapBytes >= kRunningHeapFloorBytes && largestBlockBytes >= kRunningBlockFloorBytes;
}

class Owner {
 public:
  // loopTask: claim the single refresh slot. False if any job is active or a
  // finished result has not been consumed yet.
  bool tryBegin(uint32_t nowMs) {
    uint8_t expected = static_cast<uint8_t>(State::IDLE);
    if (!state_.compare_exchange_strong(expected, static_cast<uint8_t>(State::RUNNING),
                                        std::memory_order_acq_rel, std::memory_order_acquire))
      return false;
    cancel_.store(false, std::memory_order_relaxed);
    startedAt_ = nowMs;
    finishedAt_ = 0;
    bytes_.store(0, std::memory_order_relaxed);
    if (starts_ != UINT32_MAX) ++starts_;
    return true;
  }
  // worker: publish the staged output (release) and give it back to the loop.
  void finish(bool ok, uint32_t nowMs) {
    finishedAt_ = nowMs;
    state_.store(static_cast<uint8_t>(ok ? State::READY : State::FAILED), std::memory_order_release);
  }
  State state() const { return static_cast<State>(state_.load(std::memory_order_acquire)); }
  bool busy() const { return state() != State::IDLE; }
  bool running() const { return state() == State::RUNNING; }
  // loopTask, after it applied or discarded a READY/FAILED result.
  void consume() {
    const State s = state();
    if (s == State::READY || s == State::FAILED)
      state_.store(static_cast<uint8_t>(State::IDLE), std::memory_order_release);
  }

  void requestCancel() { cancel_.store(true, std::memory_order_relaxed); }
  bool cancelRequested() const { return cancel_.load(std::memory_order_relaxed); }

  void noteBytes(uint32_t bytes) { bytes_.store(bytes, std::memory_order_relaxed); }
  uint32_t bytes() const { return bytes_.load(std::memory_order_relaxed); }
  uint32_t startedAt() const { return startedAt_; }
  uint32_t finishedAt() const { return finishedAt_; }
  uint32_t starts() const { return starts_; }

  bool readyExpired(uint32_t nowMs) const {
    return state() == State::READY && uint32_t(nowMs - finishedAt_) >= kReadyApplyWindowMs;
  }
  bool overdue(uint32_t nowMs) const {
    return running() && uint32_t(nowMs - startedAt_) >= kOverdueMs;
  }

 private:
  std::atomic<uint8_t> state_{static_cast<uint8_t>(State::IDLE)};
  std::atomic<bool> cancel_{false};
  std::atomic<uint32_t> bytes_{0};
  // Written only by the side that currently owns the job (see header).
  volatile uint32_t startedAt_ = 0;
  volatile uint32_t finishedAt_ = 0;
  uint32_t starts_ = 0;  // loopTask only
};

// When may the loop swap a READY result into the live caches? Only at an idle
// business point: same conditions the old synchronous refresh required to
// START, so no worker/operation selection, transaction or scan is in flight.
struct ApplyInputs {
  bool uiReady = false;
  bool pendingTransaction = false;
  bool scannerDispatchInProgress = false;
  bool scannerFramePending = false;
  bool otaInstalling = false;
};
inline bool applyAllowed(const ApplyInputs& in) {
  return in.uiReady && !in.pendingTransaction && !in.scannerDispatchInProgress &&
         !in.scannerFramePending && !in.otaInstalling;
}

}  // namespace mfcatjob
