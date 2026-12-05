// Host test: Wi-Fi setup entry decision and the bounded OTA-check wait.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "mesflow_setup_entry_policy.h"
using namespace mfsetup;

int main() {
  Inputs idle;
  assert(decide(idle) == Entry::ALLOW);
  Inputs in = idle; in.otaCheckRunning = true; in.otaReservationHeld = true;
  assert(decide(in) == Entry::WAIT_OTA_CHECK);              // passive check: wait, not refuse
  in.otaInstall = true; assert(decide(in) == Entry::REFUSE_OTA_INSTALL);   // install never waited out
  in = idle; in.otaReservationHeld = true; assert(decide(in) == Entry::REFUSE_OTA_INSTALL);
  in = idle; in.otaUpdateStaged = true; in.otaCheckRunning = true; assert(decide(in) == Entry::REFUSE_UPDATE);
  // Every workflow / transaction guard outranks the check wait.
  in = idle; in.otaCheckRunning = true; in.workflowActive = true; assert(decide(in) == Entry::REFUSE_WORKFLOW);
  in = idle; in.readyOrOffline = false; assert(decide(in) == Entry::REFUSE_WORKFLOW);
  in = idle; in.otaCheckRunning = true; in.pendingTransaction = true; assert(decide(in) == Entry::REFUSE_PENDING);
  in = idle; in.scannerFrame = true; assert(decide(in) == Entry::REFUSE_SCAN);
  in = idle; in.keypadService = true; assert(decide(in) == Entry::REFUSE_KEYPAD);
  for (Entry e : {Entry::REFUSE_OTA_INSTALL, Entry::REFUSE_UPDATE, Entry::REFUSE_WORKFLOW, Entry::REFUSE_PENDING,
                  Entry::REFUSE_SCAN, Entry::REFUSE_KEYPAD, Entry::WAIT_OTA_CHECK})
    assert(std::strlen(reasonText(e)) > 0 && std::strcmp(name(e), "?") != 0);

  Deferred d;
  assert(tick(d, true, 0) == Tick::IDLE);
  d.begin(1000, "Recovery menu");
  assert(tick(d, true, 1500) == Tick::KEEP_WAITING);
  assert(tick(d, false, 1600) == Tick::RETRY_ENTRY && !d.active);
  d.begin(0xFFFFF000u, "wrap");                              // millis() wrap-safe
  assert(tick(d, true, 0xFFFFF000u + WAIT_OTA_CHECK_MAX_MS - 1) == Tick::KEEP_WAITING);
  assert(tick(d, true, 0xFFFFF000u + WAIT_OTA_CHECK_MAX_MS) == Tick::TIMED_OUT && !d.active);
  d.begin(5, "x"); d.cancel(); assert(tick(d, false, 10) == Tick::IDLE);

  assert(otaCheckMayStart(false, false, 0));
  assert(!otaCheckMayStart(true, false, 0xFFFFFFFFu));             // portal / waiting entry: always
  assert(!otaCheckMayStart(false, true, 0));                       // menu in use
  assert(!otaCheckMayStart(false, true, MENU_OTA_DEFER_MAX_MS - 1));
  assert(otaCheckMayStart(false, true, MENU_OTA_DEFER_MAX_MS));    // abandoned menu: no starvation
  std::puts("setup entry policy PASS");
}
