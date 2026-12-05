// Keys pressed while an employee lookup is in flight.
//
// Measured (production telemetry, Máy 1/2, fw 5.6.17, 2026-12-05): the second
// badge scan (the one that ends work) blocks loopTask in /api/lookup for
// p50 2539 ms / p95 2662 ms / max 2673 ms before the quantity screen appears.
// The keypad was not polled during that time, so digits typed right after the
// beep were lost, and the screen showed no sign the scan was received.
//
// During the lookup a sampler task owns the keypad I2C bus (loopTask is
// blocked in HTTP and never touches I2C then). Its keys land here, tagged with
// the scan's generation. They are applied only when that same scan reached its
// quantity screen with a session selected, and only through the normal keypad
// path. '#' (confirm) is never buffered: a quantity can never be submitted
// before the operator sees it. '*' cancels the buffered input. Pure logic.
#pragma once
#include <cstdint>

namespace mflkb {

constexpr uint8_t CAPACITY = 6;   // the quantity field's own digit limit

enum class Verdict : uint8_t {
  EMPTY = 0,          // nothing typed
  APPLY,              // replay digits into the quantity field (no submit)
  DISCARD_STALE,      // keys belong to a different scan
  DISCARD_CANCELLED,  // operator pressed '*' during the lookup
  DISCARD_REJECTED,   // lookup failed / badge rejected / offline error
  DISCARD_NOT_QTY,    // the scan did not open a quantity screen (e.g. choose operation)
};

struct Buffer {
  uint32_t generation = 0;
  char digits[CAPACITY] = {};
  uint8_t count = 0;
  bool cancelled = false;
  bool overflow = false;
  uint8_t submitDropped = 0;   // '#' presses ignored during lookup
  uint8_t otherDropped = 0;

  void begin(uint32_t gen) {
    generation = gen; count = 0; cancelled = false; overflow = false;
    submitDropped = 0; otherDropped = 0;
  }
  void push(char key) {
    if (key >= '0' && key <= '9') {
      if (cancelled) return;
      if (count < CAPACITY) digits[count++] = key;
      else overflow = true;
    } else if (key == '*') {
      cancelled = true; count = 0;
    } else if (key == '#') {
      if (submitDropped < 255) ++submitDropped;
    } else if (otherDropped < 255) {
      ++otherDropped;
    }
  }
  bool hasInput() const { return count > 0 || cancelled || submitDropped || otherDropped; }
};

struct Outcome {
  uint32_t generation = 0;      // generation of the scan whose lookup just ended
  bool lookupOk = false;
  bool quantityScreen = false;  // UI is INPUT_GOOD
  bool sessionSelected = false; // rt.activeSessionId != 0 with a worker
};

inline Verdict decide(const Buffer& b, const Outcome& o) {
  if (b.count == 0 && !b.cancelled) return Verdict::EMPTY;
  if (b.generation != o.generation) return Verdict::DISCARD_STALE;
  if (b.cancelled) return Verdict::DISCARD_CANCELLED;
  if (!o.lookupOk) return Verdict::DISCARD_REJECTED;
  if (!o.quantityScreen || !o.sessionSelected) return Verdict::DISCARD_NOT_QTY;
  return Verdict::APPLY;
}

inline const char* name(Verdict v) {
  switch (v) {
    case Verdict::EMPTY: return "EMPTY";
    case Verdict::APPLY: return "APPLY";
    case Verdict::DISCARD_STALE: return "DISCARD_STALE";
    case Verdict::DISCARD_CANCELLED: return "DISCARD_CANCELLED";
    case Verdict::DISCARD_REJECTED: return "DISCARD_REJECTED";
    case Verdict::DISCARD_NOT_QTY: return "DISCARD_NOT_QTY";
  }
  return "?";
}

// Sampler debounce, identical to the main keypad loop (stable >= 40 ms, one
// emit per press, a held key never repeats). Returns the key to emit or 0.
struct Debounce {
  int candidate = -1;
  int emitted = -1;
  uint32_t since = 0;

  template <typename PairToKey>
  char sample(int pair, uint32_t now, PairToKey pairToKey) {
    if (pair != candidate) { candidate = pair; since = now; return 0; }
    if (now - since < 40) return 0;
    if (pair == -1) { emitted = -1; return 0; }
    if (pair >= 0 && pair != emitted) { emitted = pair; return pairToKey(pair); }
    return 0;
  }
};

}  // namespace mflkb
