#pragma once

#include <cstdint>

namespace mfuart {

inline void addSaturated(uint32_t& value, uint32_t amount = 1) {
  const uint32_t room = UINT32_MAX - value;
  value += amount > room ? room : amount;
}

enum class Error : uint8_t { LINE, OVERFLOW };
enum class Action : uint8_t { NONE, RESTART_SAME_BAUD, NEXT_BAUD };

// Owned by the UART event task under the application's short critical section.
// No payload, allocation, UART call or recovery work belongs in this mailbox.
struct ErrorBatch {
  uint32_t events = 0;
  uint32_t lineEvents = 0;
  uint32_t overflowEvents = 0;
  uint32_t lastAt = 0;
  void record(Error error, uint32_t now) {
    addSaturated(events);
    addSaturated(error == Error::LINE ? lineEvents : overflowEvents);
    lastAt = now;
  }
};

struct Conditions {
  bool profileVerified;
  bool rest;
  bool maintenance;
  bool safeMode;
  bool pendingWork;
  bool inputBusy;
  bool permitted() const {
    return profileVerified && !rest && !maintenance && !safeMode && !pendingWork;
  }
};

// AUTO recovery only alternates between the two speeds GM65 modules ship with
// in the field (factory 9600, MESFlow-configured 115200). Any other speed is an
// explicit operator choice (`scanner-baud <n>` = MANUAL_FIXED), never a guess.
inline uint32_t nextBaud(uint32_t current) {
  return current == 115200 ? 9600 : 115200;
}

// Main-loop owned. Two separate quiet-delimited UART error observations within
// 10 seconds corroborate recovery, not its cause. Silence/garbage alone never
// authorizes a baud change. One action per 5 seconds, always after input drains.
// A baud proven by a valid MESFlow frame during this boot is never rotated away:
// later errors only restart the receiver at that baud (noise, not a wrong speed).
struct Policy {
  static constexpr uint32_t quietMs = 300;
  static constexpr uint32_t evidenceMs = 10000;
  static constexpr uint32_t cooldownMs = 5000;
  bool manual = false;
  bool confirmed = false;   // saved in NVS or proven; persistence state
  bool proven = false;      // a valid frame was read at this baud since boot/reattach
  uint32_t errorEvents = 0, lineEvents = 0, overflowEvents = 0;
  uint32_t zeroByteErrorEvents = 0, observations = 0, recoveries = 0;
  uint8_t streak = 0;

  void configure(bool fixedManual, bool savedBaud) {
    manual = fixedManual;
    confirmed = savedBaud;
    proven = false;
    clearEvidence();
  }
  void clearEvidence() {
    burst_ = false;
    burstLine_ = false;
    streak = lineStreak_ = 0;
  }
  void validFrame() {
    confirmed = true;
    proven = true;
    clearEvidence();
  }
  void observe(const ErrorBatch& batch, bool bytesPresent, const Conditions& in) {
    addSaturated(errorEvents, batch.events);
    addSaturated(lineEvents, batch.lineEvents);
    addSaturated(overflowEvents, batch.overflowEvents);
    // This is a loop observation: no queued bytes or partial frame when the
    // mailbox was drained. It is not proof that no electrical RX activity occurred.
    if (!bytesPresent) addSaturated(zeroByteErrorEvents, batch.events);
    if (!in.permitted()) { clearEvidence(); return; }
    if (!batch.events) return;
    burst_ = true;
    burstLine_ = burstLine_ || batch.lineEvents != 0;
    lastErrorAt_ = batch.lastAt;
  }
  Action poll(uint32_t now, const Conditions& in) {
    if (!in.permitted()) { clearEvidence(); return Action::NONE; }
    if (in.inputBusy) return Action::NONE;
    if (streak && uint32_t(now - lastObservationAt_) > evidenceMs) {
      streak = lineStreak_ = 0;
    }
    if (burst_) {
      if (uint32_t(now - lastErrorAt_) < quietMs) return Action::NONE;
      // Discard evidence left over from a stalled or suppressed foreground.
      if (uint32_t(now - lastErrorAt_) > evidenceMs) { clearEvidence(); return Action::NONE; }
      addSaturated(observations);
      if (streak < 2) ++streak;
      lineStreak_ = burstLine_ ? (lineStreak_ < 2 ? lineStreak_ + 1 : 2) : 0;
      lastObservationAt_ = lastErrorAt_;
      burst_ = burstLine_ = false;
    }
    if (streak < 2 || (recovered_ && uint32_t(now - lastRecoveryAt_) < cooldownMs))
      return Action::NONE;
    const Action action = !manual && !proven && lineStreak_ >= 2
        ? Action::NEXT_BAUD : Action::RESTART_SAME_BAUD;
    if (action == Action::NEXT_BAUD) confirmed = false;
    clearEvidence();
    recovered_ = true;
    lastRecoveryAt_ = now;
    addSaturated(recoveries);
    return action;
  }

 private:
  bool burst_ = false, burstLine_ = false, recovered_ = false;
  uint8_t lineStreak_ = 0;
  uint32_t lastErrorAt_ = 0, lastObservationAt_ = 0, lastRecoveryAt_ = 0;
};

}  // namespace mfuart
