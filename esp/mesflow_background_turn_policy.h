#pragma once
#include <cstdint>

namespace mfbackground {

enum class Work : uint8_t { NONE, BIND, WIFI_SCAN, PENDING_RETRY, OFFLINE_SYNC, CATALOG, HEARTBEAT, TELEMETRY };

inline const char* name(Work work) {
  switch (work) {
    case Work::BIND: return "bind";
    case Work::WIFI_SCAN: return "wifi_scan";
    case Work::PENDING_RETRY: return "pending_retry";
    case Work::OFFLINE_SYNC: return "offline_sync";
    case Work::CATALOG: return "catalog";
    case Work::HEARTBEAT: return "heartbeat";
    case Work::TELEMETRY: return "telemetry_service";
    default: return "none";
  }
}

struct Inputs {
  bool scannerPending = false;
  bool keypadPending = false;
  bool recentAction = false;
  bool otaBusy = false;
  bool suspended = false;
};

inline bool keypadPending(bool available, bool mapped, int candidate, int emitted) {
  return available && mapped && (candidate >= 0 || emitted >= 0);
}

// Owned only by loopTask: a dispatch-count budget, NOT an HTTP/DNS/TLS
// deadline. A synchronous operation keeps its existing retries and ACK rules.
class Turn {
 public:
  void beginLoop() { used_ = false; }
  bool tryStart(Work work, const Inputs& in, uint32_t now) {
    if (used_ || in.scannerPending || in.keypadPending || in.recentAction ||
        in.otaBusy || in.suspended) return false;
    used_ = true;
    lastWork_ = work;
    startedAt_ = now;
    if (dispatchCount_ != UINT32_MAX) ++dispatchCount_;
    return true;
  }
  void finish(uint32_t now) {
    lastMs_ = now - startedAt_;
    if (lastMs_ > maxMs_) { maxMs_ = lastMs_; maxWork_ = lastWork_; }
    if (lastMs_ >= 100 && slowCount_ != UINT32_MAX) ++slowCount_;
  }
  bool used() const { return used_; }
  Work lastWork() const { return lastWork_; }
  Work maxWork() const { return maxWork_; }
  uint32_t lastMs() const { return lastMs_; }
  uint32_t maxMs() const { return maxMs_; }
  uint32_t dispatchCount() const { return dispatchCount_; }
  uint32_t slowCount() const { return slowCount_; }
 private:
  bool used_ = false;
  Work lastWork_ = Work::NONE, maxWork_ = Work::NONE;
  uint32_t startedAt_ = 0, lastMs_ = 0, maxMs_ = 0, dispatchCount_ = 0, slowCount_ = 0;
};

}  // namespace mfbackground
