#pragma once
// Pure keypad grid-test state machine (no Arduino dependency), host tested in
// tests/host/test_keypad_grid_test.cpp.
//
// The grid test is a diagnostic overlay of the existing keypad test mode: it
// shows the 3x4 matrix, highlights the key that is down, remembers which keys
// were seen, and never produces business input, NVS writes or calibration.
//
// '*' is the only key with a second meaning, so it is resolved on release:
//   * pressed and released before STAR_EXIT_HOLD_MS -> registered as a key;
//   * held for STAR_EXIT_HOLD_MS                    -> EXIT (fires while held).
// After EXIT the firmware must swallow the rest of the hold (release latch) so
// the production '*' hold (recovery menu at 5 s, Wi-Fi portal at 10 s) cannot
// start from the same press.
#include <stdint.h>

namespace mfkgt {

static const uint8_t KEY_COUNT = 12;
static const char KEYS[KEY_COUNT + 1] = "123456789*0#";  // row-major 3x4
static const uint8_t COLS = 3;
static const uint8_t ROWS = 4;
static const uint8_t STAR_INDEX = 9;
static const uint32_t STAR_EXIT_HOLD_MS = 2000UL;
static const uint32_t IDLE_TIMEOUT_MS = 120UL * 1000UL;
static const char NO_KEY = '\0';      // nothing pressed (a release)
static const char AMBIGUOUS = '?';    // several keys or an unmapped pair

inline int8_t keyIndex(char key) {
  for (uint8_t i = 0; i < KEY_COUNT; ++i)
    if (KEYS[i] == key) return static_cast<int8_t>(i);
  return -1;
}

enum class Event : uint8_t {
  NONE,
  KEY_DOWN,         // a key is now held; `registered` says whether it counted yet
  KEY_UP,           // the held key was released (it was already counted)
  STAR_REGISTERED,  // short '*': counted on release
  STAR_CANCELLED,   // '*' interrupted by another key or a multi-key state; not counted
  EXIT,             // long '*'
};

struct Step {
  Event event;
  int8_t index;     // key index for the event, -1 if none
  bool registered;  // the event added a press to the counters
};

struct State {
  uint16_t testedMask = 0;
  uint32_t presses = 0;
  char lastKey = '-';
  int8_t downIndex = -1;
  bool starDown = false;
  uint32_t starDownAt = 0;
  bool exited = false;
};

inline uint8_t uniqueCount(const State& s) {
  uint8_t n = 0;
  for (uint8_t i = 0; i < KEY_COUNT; ++i) n += (s.testedMask >> i) & 1U;
  return n;
}

inline void registerKey(State& s, int8_t index) {
  s.testedMask = static_cast<uint16_t>(s.testedMask | (1U << index));
  ++s.presses;
  s.lastKey = KEYS[index];
}

// Feed one debounced sample: the mapped key that is down, NO_KEY (nothing is
// pressed) or AMBIGUOUS (several keys / an unmapped pair). I2C errors must NOT
// be fed here: they are neither a press nor a release.
inline Step step(State& s, char key, uint32_t nowMs) {
  if (s.exited) return {Event::NONE, -1, false};
  const int8_t index = (key == NO_KEY || key == AMBIGUOUS) ? -1 : keyIndex(key);
  if (index == STAR_INDEX) {
    if (!s.starDown) {
      s.starDown = true;
      s.starDownAt = nowMs;
      s.downIndex = STAR_INDEX;
      return {Event::KEY_DOWN, STAR_INDEX, false};
    }
    if (static_cast<uint32_t>(nowMs - s.starDownAt) >= STAR_EXIT_HOLD_MS) {
      s.exited = true;
      s.starDown = false;
      s.downIndex = -1;
      return {Event::EXIT, STAR_INDEX, false};
    }
    return {Event::NONE, STAR_INDEX, false};
  }
  if (s.starDown) {
    // Anything but '*' while '*' is down: drop the '*' (never counted).
    s.starDown = false;
    s.downIndex = -1;
    if (index < 0) {
      if (key == NO_KEY && static_cast<uint32_t>(nowMs - s.starDownAt) < STAR_EXIT_HOLD_MS) {
        registerKey(s, STAR_INDEX);
        return {Event::STAR_REGISTERED, STAR_INDEX, true};
      }
      return {Event::STAR_CANCELLED, STAR_INDEX, false};
    }
    // Fall through: the new key is handled as a fresh press below.
  }
  if (index >= 0) {
    if (s.downIndex == index) return {Event::NONE, index, false};
    s.downIndex = index;
    registerKey(s, index);
    return {Event::KEY_DOWN, index, true};
  }
  if (key == AMBIGUOUS) return {Event::NONE, -1, false};  // keep the held key highlighted
  if (s.downIndex >= 0) {
    const int8_t released = s.downIndex;
    s.downIndex = -1;
    return {Event::KEY_UP, released, false};
  }
  return {Event::NONE, -1, false};
}

inline bool idleTimedOut(uint32_t lastActivityMs, uint32_t nowMs) {
  return static_cast<uint32_t>(nowMs - lastActivityMs) >= IDLE_TIMEOUT_MS;
}

}  // namespace mfkgt
