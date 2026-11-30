#include <cassert>
#include <cstdint>
#include <cstdio>
#include "mesflow_background_turn_policy.h"
using namespace mfbackground;

int main() {
  Turn turn;
  Inputs idle{};
  // A slow catalog must yield an input-service turn before heartbeat/telemetry.
  turn.beginLoop();
  assert(turn.tryStart(Work::CATALOG, idle, 100));
  turn.finish(15100);
  assert(!turn.tryStart(Work::HEARTBEAT, idle, 15100));
  assert(!turn.tryStart(Work::TELEMETRY, idle, 15100));
  assert(turn.used());
  assert(turn.lastMs() == 15000 && turn.maxMs() == 15000);
  assert(turn.maxWork() == Work::CATALOG && turn.slowCount() == 1);
  turn.beginLoop();
  Inputs uart = idle; uart.scannerPending = true;
  assert(!turn.tryStart(Work::BIND, uart, 15102));
  assert(!turn.used());  // Deferred work cannot reserve an unused slot.
  Inputs key = idle; key.keypadPending = true;
  assert(!turn.tryStart(Work::WIFI_SCAN, key, 15102));
  Inputs recent = idle; recent.recentAction = true;
  assert(!turn.tryStart(Work::OFFLINE_SYNC, recent, 15102));
  Inputs ota = idle; ota.otaBusy = true;
  assert(!turn.tryStart(Work::PENDING_RETRY, ota, 15102));
  Inputs suspended = idle; suspended.suspended = true;
  assert(!turn.tryStart(Work::HEARTBEAT, suspended, 15102));
  // Business retry gets the slot; heartbeat remains eligible in a later
  // backoff turn (the budget does not treat a durable backlog as busy).
  assert(turn.tryStart(Work::PENDING_RETRY, idle, 15200));
  turn.finish(15400);
  assert(!turn.tryStart(Work::HEARTBEAT, idle, 15400));
  turn.beginLoop();
  assert(turn.tryStart(Work::HEARTBEAT, idle, 16000));
  turn.finish(16020);
  assert(turn.lastMs() == 20 && turn.maxMs() == 15000);
  assert(turn.dispatchCount() == 3 && turn.slowCount() == 2);
  // millis wrap must produce elapsed time, not a massive false stall.
  turn.beginLoop();
  assert(turn.tryStart(Work::TELEMETRY, idle, UINT32_MAX - 19));
  turn.finish(30);
  assert(turn.lastMs() == 50 && turn.maxMs() == 15000);
  assert(!keypadPending(false, true, 2, 2));
  assert(!keypadPending(true, false, 2, 2));
  assert(!keypadPending(true, true, -2, -3));
  assert(keypadPending(true, true, 0, -1));
  assert(keypadPending(true, true, -1, 0));
  std::puts("background turn: PASS (fake 15000ms catalog yields before next work; NOT a hardware latency bound)");
}
