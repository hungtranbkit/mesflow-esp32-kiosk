// Host unit tests for esp/mesflow_keypad_grid_test.h (pure logic, not a hardware test).
// Build+run: g++ -std=c++17 -Wall -Wextra -Werror -I esp tests/host/test_keypad_grid_test.cpp -o /tmp/g && /tmp/g
#include <cstdio>
#include "mesflow_keypad_grid_test.h"

using namespace mfkgt;
static int fails = 0, total = 0;
#define CHECK(c) do { total++; if (!(c)) { fails++; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

int main() {
  // Layout: 3x4 row-major, '*' at index 9.
  CHECK(KEY_COUNT == COLS * ROWS);
  CHECK(keyIndex('1') == 0 && keyIndex('9') == 8 && keyIndex('*') == STAR_INDEX);
  CHECK(keyIndex('0') == 10 && keyIndex('#') == 11 && keyIndex('A') == -1);

  {  // Normal key: counted once on press, highlight cleared on release.
    State s;
    Step a = step(s, '5', 0);
    CHECK(a.event == Event::KEY_DOWN && a.index == 4 && a.registered);
    CHECK(step(s, '5', 20).event == Event::NONE);           // held: no repeat count
    Step b = step(s, NO_KEY, 40);
    CHECK(b.event == Event::KEY_UP && b.index == 4 && !b.registered);
    CHECK(s.presses == 1 && uniqueCount(s) == 1 && s.lastKey == '5');
    step(s, '5', 100); step(s, NO_KEY, 120);                 // same key again
    CHECK(s.presses == 2 && uniqueCount(s) == 1);
  }
  {  // Short '*' registers on release, not on press.
    State s;
    Step a = step(s, '*', 0);
    CHECK(a.event == Event::KEY_DOWN && a.index == STAR_INDEX && !a.registered);
    CHECK(s.presses == 0);
    Step b = step(s, NO_KEY, STAR_EXIT_HOLD_MS - 1);
    CHECK(b.event == Event::STAR_REGISTERED && b.registered);
    CHECK(s.presses == 1 && s.lastKey == '*' && uniqueCount(s) == 1 && !s.exited);
  }
  {  // Long '*' exits while still held, never counted; later samples are inert.
    State s;
    step(s, '*', 1000);
    CHECK(step(s, '*', 1000 + STAR_EXIT_HOLD_MS - 1).event == Event::NONE);
    Step e = step(s, '*', 1000 + STAR_EXIT_HOLD_MS);
    CHECK(e.event == Event::EXIT && !e.registered && s.exited);
    CHECK(s.presses == 0);
    CHECK(step(s, NO_KEY, 5000).event == Event::NONE);      // release after exit: nothing
    CHECK(step(s, '1', 6000).event == Event::NONE);
  }
  {  // millis() wrap during a '*' hold.
    State s;
    step(s, '*', 0xFFFFFF00UL);
    CHECK(step(s, '*', 0x00000010UL).event == Event::NONE);  // 0x110 ms held
    CHECK(step(s, '*', static_cast<uint32_t>(0xFFFFFF00UL + STAR_EXIT_HOLD_MS)).event == Event::EXIT);
  }
  {  // '*' interrupted by another key: '*' dropped, the other key counts.
    State s;
    step(s, '*', 0);
    Step b = step(s, '2', 50);
    CHECK(b.event == Event::KEY_DOWN && b.index == 1 && b.registered);
    CHECK(s.presses == 1 && s.lastKey == '2' && !((s.testedMask >> STAR_INDEX) & 1U));
  }
  {  // '*' + ambiguous (multi-key / unmapped) is cancelled, never counted.
    State s;
    step(s, '*', 0);
    Step b = step(s, AMBIGUOUS, 30);
    CHECK(b.event == Event::STAR_CANCELLED && !b.registered && s.presses == 0);
    CHECK(step(s, NO_KEY, 60).event == Event::NONE);
    CHECK(s.presses == 0);
  }
  {  // Ambiguous while a normal key is held keeps the highlight; no count.
    State s;
    step(s, '7', 0);
    CHECK(step(s, AMBIGUOUS, 20).event == Event::NONE && s.downIndex == 6);
    CHECK(step(s, NO_KEY, 40).event == Event::KEY_UP && s.presses == 1);
  }
  {  // Direct switch between keys counts both.
    State s;
    step(s, '1', 0);
    Step b = step(s, '3', 10);
    CHECK(b.event == Event::KEY_DOWN && b.index == 2 && s.presses == 2 && uniqueCount(s) == 2);
  }
  {  // All 12 keys -> 12/12, short '*' included.
    State s;
    uint32_t t = 0;
    for (uint8_t i = 0; i < KEY_COUNT; ++i) { step(s, KEYS[i], t); t += 30; step(s, NO_KEY, t); t += 30; }
    CHECK(uniqueCount(s) == KEY_COUNT && s.presses == KEY_COUNT && s.testedMask == 0x0FFF && !s.exited);
  }
  // Idle timeout is bounded and wrap-safe.
  CHECK(!idleTimedOut(1000, 1000 + IDLE_TIMEOUT_MS - 1));
  CHECK(idleTimedOut(1000, 1000 + IDLE_TIMEOUT_MS));
  CHECK(!idleTimedOut(0xFFFFFF00UL, 0x00000010UL));
  // Exit hold stays well below the production recovery-menu hold (5 s).
  CHECK(STAR_EXIT_HOLD_MS < 5000UL);
  std::printf("%d/%d checks passed\n", total - fails, total);
  return fails ? 1 : 0;
}
