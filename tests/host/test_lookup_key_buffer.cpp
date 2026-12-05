// Host test: keys typed during the blocking employee lookup.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "mesflow_lookup_key_buffer.h"
using namespace mflkb;

// Fake 3x4 keypad: pair id = index+1; key table below.
static const char KEYS[] = "123456789*0#";
static char toKey(int pair) { return (pair >= 1 && pair <= 12) ? KEYS[pair - 1] : 0; }
static int pairOf(char k) { return static_cast<int>(std::strchr(KEYS, k) - KEYS) + 1; }

struct Press { uint32_t at, hold; char key; };

// Sample every 12 ms for lookupMs (sampler task), operator presses as given.
// httpBudgetMs = 2 attempts x (4 s connect + 6 s request) + 300 ms retry gap.
static Buffer runLookup(uint32_t gen, uint32_t lookupMs, const std::vector<Press>& presses,
                        bool& completed, int heldAtStart = -1) {
  constexpr uint32_t httpBudgetMs = 2 * (4000 + 6000) + 300;
  const uint32_t ends = lookupMs < httpBudgetMs ? lookupMs : httpBudgetMs;
  completed = lookupMs < httpBudgetMs;
  Buffer b; b.begin(gen);
  Debounce d; d.candidate = heldAtStart; d.emitted = heldAtStart; d.since = 0;
  for (uint32_t t = 0; t <= ends; t += 12) {
    int pair = heldAtStart;
    if (heldAtStart >= 0 && t > 60) pair = -1;   // held key released after 60 ms
    for (const Press& p : presses)
      if (t >= p.at && t < p.at + p.hold) pair = pairOf(p.key);
    if (char k = d.sample(pair, t, toKey)) b.push(k);
  }
  return b;
}

static std::string digits(const Buffer& b) { return std::string(b.digits, b.count); }

int main() {
  const Outcome qtyOk{7, true, true, true};
  // 0.5 s / 5 s lookups: "12" typed right after the beep is replayed, never submitted.
  for (uint32_t ms : {500u, 5000u}) {
    bool done = false;
    Buffer b = runLookup(7, ms, {{100, 90, '1'}, {260, 90, '2'}, {400, 90, '#'}}, done);
    assert(done && digits(b) == "12" && b.submitDropped == 1);
    assert(decide(b, qtyOk) == Verdict::APPLY);
  }
  // 30 s network stall exceeds the HTTP budget: lookup fails, keys are discarded.
  {
    bool done = true;
    Buffer b = runLookup(7, 30000, {{100, 90, '5'}}, done);
    assert(!done && digits(b) == "5");
    assert(decide(b, Outcome{7, false, false, false}) == Verdict::DISCARD_REJECTED);
  }
  // Offline / rejected badge (404) / not a quantity screen (several open ops).
  {
    bool done = false;
    Buffer b = runLookup(8, 2500, {{300, 80, '9'}}, done);
    assert(decide(b, Outcome{8, false, false, false}) == Verdict::DISCARD_REJECTED);
    assert(decide(b, Outcome{8, true, false, false}) == Verdict::DISCARD_NOT_QTY);   // WORKER_OK
    assert(decide(b, Outcome{8, true, true, false}) == Verdict::DISCARD_NOT_QTY);    // no session
  }
  // Cancel during lookup wins over digits typed before or after it.
  {
    bool done = false;
    Buffer b = runLookup(9, 2500, {{100, 80, '3'}, {300, 80, '*'}, {500, 80, '4'}}, done);
    assert(b.cancelled && b.count == 0 && decide(b, Outcome{9, true, true, true}) == Verdict::DISCARD_CANCELLED);
  }
  // Repeated scan: keys of an older scan never reach the newer one.
  {
    bool done = false;
    Buffer b = runLookup(10, 2500, {{100, 80, '6'}}, done);
    assert(decide(b, Outcome{11, true, true, true}) == Verdict::DISCARD_STALE);
  }
  // A key held across the scan (pressed before) is not a new press; bounce < 40 ms ignored.
  {
    bool done = false;
    Buffer b = runLookup(12, 2500, {{1000, 30, '8'}}, done, pairOf('7'));
    assert(b.count == 0 && decide(b, Outcome{12, true, true, true}) == Verdict::EMPTY);
  }
  // Holding a digit does not auto-repeat; overflow bounded to the field's 6 digits.
  {
    bool done = false;
    std::vector<Press> many;
    for (uint32_t i = 0; i < 9; ++i) many.push_back({100 + i * 150, 80, static_cast<char>('1' + i)});
    many.push_back({2000, 400, '0'});
    Buffer b = runLookup(13, 2500, many, done);
    assert(b.count == CAPACITY && b.overflow && digits(b) == "123456");
  }
  // Exactly once: after begin(0) nothing remains to apply.
  {
    Buffer b; b.begin(14); b.push('4'); assert(decide(b, Outcome{14, true, true, true}) == Verdict::APPLY);
    b.begin(0); assert(decide(b, Outcome{14, true, true, true}) == Verdict::EMPTY && !b.hasInput());
  }
  // No keys: nothing logged or applied (normal flow unchanged).
  { Buffer b; b.begin(15); assert(!b.hasInput() && decide(b, qtyOk) == Verdict::EMPTY); }
  std::puts("lookup key buffer: 0.5/5/30 s lookups, reject/offline, cancel, stale, held key, overflow, once PASS");
}
