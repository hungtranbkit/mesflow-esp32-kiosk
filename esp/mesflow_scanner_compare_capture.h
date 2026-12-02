#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "mesflow_scanner_framer_compare.h"

// One-frame, RAM-only, capture-and-compare state machine. It deliberately has
// no callback into the scanner/business dispatcher and retains only the
// bounded summary after a frame is complete.
namespace mfscancap {

using Guards = mfframecmp::Guards;
using Comparison = mfframecmp::Comparison;

enum class State : uint8_t { IDLE, ARMED, RESULT, ABORTED, EXPIRED };
enum class Poll : uint8_t { WAITING, COMPLETE, ABORTED, EXPIRED, NOT_ARMED };

class Capture {
 public:
  static constexpr uint32_t kQuietGapMs = mfframecmp::kQuietGapMs;
  static constexpr uint32_t kMaxArmMs = 10000;
  static constexpr size_t kMaxCaptureBytes = mfframecmp::kMaxInputBytes;

  bool arm(uint32_t nowMs, const Guards& guards) {
    clearBytes();
    result_ = {};
    count_ = 0;
    hasResult_ = false;
    armedAtMs_ = nowMs;
    lastByteAtMs_ = nowMs;
    state_ = mfframecmp::dispatchBlocked(guards) ? State::IDLE : State::ARMED;
    return state_ == State::ARMED;
  }

  bool push(uint8_t value, uint32_t atMs) {
    if (state_ != State::ARMED) return false;
    if (count_ < kMaxCaptureBytes) bytes_[count_] = {value, atMs};
    if (count_ <= kMaxCaptureBytes) ++count_;  // max+1 is the overflow marker.
    lastByteAtMs_ = atMs;
    return true;
  }

  Poll poll(uint32_t nowMs, const Guards& guards) {
    if (state_ != State::ARMED) return Poll::NOT_ARMED;
    if (mfframecmp::dispatchBlocked(guards)) {
      clearBytes();
      hasResult_ = false;
      result_ = {};
      state_ = State::ABORTED;
      return Poll::ABORTED;
    }
    const bool hasBytes = count_ != 0;
    const bool quiet = hasBytes &&
        static_cast<uint32_t>(nowMs - lastByteAtMs_) >= kQuietGapMs;
    const bool timedOut =
        static_cast<uint32_t>(nowMs - armedAtMs_) >= kMaxArmMs;
    if (quiet || timedOut) {
      if (hasBytes) {
        result_ = mfframecmp::compare(bytes_, count_, quiet, guards);
        hasResult_ = true;
        clearBytes();
        state_ = State::RESULT;
        return Poll::COMPLETE;
      }
      clearBytes();
      state_ = State::EXPIRED;
      return Poll::EXPIRED;
    }
    return Poll::WAITING;
  }

  void cancel() {
    clearBytes();
    result_ = {};
    count_ = 0;
    hasResult_ = false;
    state_ = State::IDLE;
  }

  State state() const { return state_; }
  const Comparison* result() const { return hasResult_ ? &result_ : nullptr; }
  bool bufferCleared() const {
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(bytes_);
    for (size_t i = 0; i < sizeof(bytes_); ++i)
      if (bytes[i] != 0) return false;
    return true;
  }

 private:
  void clearBytes() {
    // Volatile byte stores make the diagnostic's temporary QR capture
    // explicitly short-lived even under an optimizing firmware build.
    volatile uint8_t* bytes = reinterpret_cast<volatile uint8_t*>(bytes_);
    for (size_t i = 0; i < sizeof(bytes_); ++i) bytes[i] = 0;
  }

  mfframecmp::TimedByte bytes_[kMaxCaptureBytes]{};
  size_t count_ = 0;
  uint32_t armedAtMs_ = 0;
  uint32_t lastByteAtMs_ = 0;
  Comparison result_{};
  State state_ = State::IDLE;
  bool hasResult_ = false;
};

}  // namespace mfscancap
