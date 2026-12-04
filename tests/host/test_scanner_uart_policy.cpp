#include "mesflow_scanner_uart_policy.h"
#include "mesflow_scanner_qr_policy.h"

#include <cassert>
#include <cstdint>
#include <cstdio>

using namespace mfuart;

static Conditions idle() { return {true, false, false, false, false, false}; }

static Action burst(Policy& policy, uint32_t at, bool line = true, bool bytes = false) {
  ErrorBatch batch;
  batch.record(line ? Error::LINE : Error::OVERFLOW, at);
  policy.observe(batch, bytes, idle());
  assert(policy.poll(at + 299, idle()) == Action::NONE);
  return policy.poll(at + 300, idle());
}

int main() {
  Policy p;
  // Silence, even after a saved baud is loaded, is never error evidence.
  p.configure(false, true);
  assert(p.confirmed && !p.manual);
  assert(p.poll(60000, idle()) == Action::NONE);
  assert(burst(p, 61000) == Action::NONE);
  assert(p.errorEvents == 1 && p.zeroByteErrorEvents == 1);
  assert(burst(p, 62000) == Action::NEXT_BAUD);
  assert(!p.confirmed && p.recoveries == 1);
  assert(p.poll(100000, idle()) == Action::NONE);

  // A storm is one observation, including a long burst across loop drains.
  p = Policy{};
  ErrorBatch storm;
  for (unsigned i = 0; i < 100; ++i) storm.record(Error::LINE, 100 + i);
  p.observe(storm, false, idle());
  assert(p.poll(400, idle()) == Action::NONE);
  ErrorBatch tail;
  tail.record(Error::LINE, 450);
  p.observe(tail, false, idle());
  assert(p.poll(750, idle()) == Action::NONE);
  assert(p.errorEvents == 101 && p.zeroByteErrorEvents == 101);
  assert(p.observations == 1 && p.streak == 1);
  assert(burst(p, 1000, true, true) == Action::NEXT_BAUD);
  assert(p.zeroByteErrorEvents == 101);

  // Manual mode survives both errors and valid-frame confirmation. Only an
  // explicit auto command may permit a different baud; legacy saves are auto.
  p = Policy{};
  p.configure(true, true);
  assert(burst(p, 100) == Action::NONE);
  assert(burst(p, 1000) == Action::RESTART_SAME_BAUD);
  assert(p.manual && p.confirmed);
  p.validFrame();
  assert(p.manual && p.confirmed);
  p.configure(false, false);
  assert(!p.manual && !p.confirmed);

  // Buffer overflow is pressure evidence, not evidence for a baud change.
  p = Policy{};
  assert(burst(p, 100, false) == Action::NONE);
  assert(burst(p, 1000, false) == Action::RESTART_SAME_BAUD);
  assert(p.overflowEvents == 2 && p.lineEvents == 0);

  // The same UTF-8 printed frame remains valid transport evidence even when
  // business dispatch suppresses it as an exact duplicate.
  p = Policy{};
  assert(burst(p, 100) == Action::NONE);
  const char* qr = u8"WF|OP|PO6391-( GHẾ CÓ TAY )-OP01";
  assert(mfqr::isMesflowQr(qr));
  assert(mfqr::isRecentRepeat(qr, qr, 20));
  p.validFrame();
  assert(p.streak == 0 && p.confirmed);
  assert(burst(p, 1000) == Action::NONE);
  // Also cancel an in-progress burst, not just the completed streak.
  ErrorBatch pending;
  pending.record(Error::LINE, 2000);
  p.observe(pending, true, idle());
  p.validFrame();
  assert(p.poll(2300, idle()) == Action::NONE);

  // Every safety gate cancels stale evidence, rather than queuing a surprise
  // recovery when rest/maintenance/safe mode/pending work/input ends.
  for (int gate = 0; gate != 5; ++gate) {
    p = Policy{};
    assert(burst(p, 100) == Action::NONE);
    Conditions blocked = idle();
    switch (gate) {
      case 0: blocked.profileVerified = false; break;
      case 1: blocked.rest = true; break;
      case 2: blocked.maintenance = true; break;
      case 3: blocked.safeMode = true; break;
      case 4: blocked.pendingWork = true; break;
    }
    p.observe(pending, false, blocked);
    assert(p.poll(2300, blocked) == Action::NONE);
    assert(p.errorEvents == 2);
    assert(p.poll(2400, idle()) == Action::NONE);
    assert(burst(p, 3000) == Action::NONE);
  }

  p = Policy{};
  assert(burst(p, 100) == Action::NONE);
  p.observe(pending, true, idle());
  Conditions reading = idle();
  reading.inputBusy = true;
  assert(p.poll(2300, reading) == Action::NONE);
  p.validFrame();
  assert(p.poll(2400, idle()) == Action::NONE);

  // Two isolated errors far apart do not corroborate; recovery is rate limited.
  p = Policy{};
  assert(burst(p, 100) == Action::NONE);
  assert(burst(p, 12000) == Action::NONE);
  assert(burst(p, 13000) == Action::NEXT_BAUD);
  assert(burst(p, 14000) == Action::NONE);
  assert(burst(p, 15000) == Action::NONE);
  assert(p.poll(18299, idle()) == Action::NONE);
  assert(p.poll(18300, idle()) == Action::NEXT_BAUD);
  assert(p.recoveries == 2);

  // Wrap-safe quiet time and saturating callback counters.
  p = Policy{};
  assert(burst(p, UINT32_MAX - 200) == Action::NONE);
  assert(burst(p, 1000) == Action::NEXT_BAUD);
  ErrorBatch saturated{UINT32_MAX, UINT32_MAX, UINT32_MAX, 0};
  saturated.record(Error::LINE, 7);
  assert(saturated.events == UINT32_MAX && saturated.lineEvents == UINT32_MAX);
  assert(saturated.lastAt == 7);
  assert(nextBaud(115200) == 9600 && nextBaud(19200) == 115200);
  assert(nextBaud(1200) == 115200);

  // AUTO alternates only between the two field GM65 speeds (one step each way).
  assert(nextBaud(9600) == 115200 && nextBaud(57600) == 115200 && nextBaud(38400) == 115200);

  // Field incident 2026-12-04: module at 115200, NVS saved 9600 (unproven this
  // boot). Two corroborated line-error scans recover in ONE step to 115200.
  p = Policy{};
  p.configure(false, true);
  assert(burst(p, 100) == Action::NONE);
  assert(burst(p, 1000) == Action::NEXT_BAUD);
  assert(nextBaud(9600) == 115200 && !p.confirmed && !p.proven);
  p.validFrame();   // first MESFlow frame at 115200: proven + persisted by the caller
  assert(p.confirmed && p.proven);

  // Mirror case: module at factory 9600, saved 115200 -> one step to 9600.
  p = Policy{};
  p.configure(false, true);
  assert(burst(p, 100) == Action::NONE);
  assert(burst(p, 1000) == Action::NEXT_BAUD);
  assert(nextBaud(115200) == 9600);

  // A baud proven by a valid frame this boot is never rotated away; repeated
  // errors only restart the receiver at the same baud (both speeds).
  for (int speed = 0; speed != 2; ++speed) {
    p = Policy{};
    p.configure(false, true);
    p.validFrame();
    assert(burst(p, 100) == Action::NONE);
    assert(burst(p, 1000) == Action::RESTART_SAME_BAUD);
    assert(p.proven && p.confirmed);
    assert(burst(p, 7000) == Action::NONE);
    assert(burst(p, 8000) == Action::RESTART_SAME_BAUD);
  }
  // Re-configuration (boot, console command) clears the proof, not the save.
  p.configure(false, true);
  assert(!p.proven && p.confirmed);
  std::puts("scanner UART behavioral policy: PASS");
}
