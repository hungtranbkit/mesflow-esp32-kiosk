#include <cassert>
#include <cstring>
#include <cstdio>
#include "mesflow_last_scan_policy.h"
#include "mesflow_recovery_hold_policy.h"

int main() {
  using namespace mfls;
  unsigned checks = 0;
  unsigned failures = 0;
  auto check = [&](bool condition, const char* label) {
    ++checks;
    if (!condition) {
      ++failures;
      std::fprintf(stderr, "FAIL: %s\n", label);
    }
  };

  // This is the same helper sequence used by handleSerialLine: snapshot caller
  // source, record/summarize the new frame, then publish its safe preview.
  bool lastVirtual = false, lastKeypad = false;
  char preview[24] = "";
  const uint8_t virtualQr[] = "WF|EMP|QA-01";
  const auto virtualContext = captureInputContext(false, true, false, Source::UART);
  const Summary virtualSummary = summarize(virtualQr, sizeof(virtualQr) - 1, 256);
  applyAcceptedInputMetadata(virtualContext, virtualSummary, lastVirtual,
                             lastKeypad, preview, sizeof(preview));
  check(virtualContext.source == Source::USB_VIRTUAL && lastVirtual &&
        !lastKeypad && std::strcmp(preview, "EMP **01") == 0,
        "virtual scan uses current source and current masked summary");

  const uint8_t physicalQr[] = "WF|OPID|3730";
  const auto physicalContext = captureInputContext(false, false, false,
                                                    Source::USB_VIRTUAL);
  const Summary physicalSummary = summarize(physicalQr, sizeof(physicalQr) - 1, 256);
  applyAcceptedInputMetadata(physicalContext, physicalSummary, lastVirtual,
                             lastKeypad, preview, sizeof(preview));
  check(physicalContext.source == Source::USB_SERIAL && !lastVirtual &&
        !lastKeypad && std::strcmp(preview, "OPID 3730") == 0,
        "physical scan after virtual scan cannot inherit source or preview");

  const auto uartContext = captureInputContext(true, true, false, Source::UART);
  check(uartContext.source == Source::UART,
        "active UART dispatch source overrides stale direct-input flags");
  const auto virtualAfterKeypad = captureInputContext(false, true, true, Source::KEYPAD);
  check(virtualAfterKeypad.source == Source::USB_VIRTUAL,
        "current virtual input overrides stale keypad metadata");

  // Explicit scan outcome is independent of UI state changes: successful
  // same-state offline lookups/selections are accepted; failures are not.
  WorkflowOutcome outcome;
  outcome.begin();
  const bool sameWorkerStateBefore = true, sameWorkerStateAfter = true;
  const bool offlineWorkerLookupSucceeded = recordWorkflowLookup(outcome, [&]() {
    return true;  // cached worker found; the handler leaves WORKER_OK unchanged
  });
  check(offlineWorkerLookupSucceeded && sameWorkerStateBefore == sameWorkerStateAfter &&
        scanCompletionResult(0, false, outcome.accepted, false) == Result::SUCCESS,
        "successful same-state offline worker lookup is accepted");

  outcome.begin();
  const bool sameOperationStateBefore = true, sameOperationStateAfter = true;
  const bool cachedOperationSelectionSucceeded = recordWorkflowLookup(outcome, [&]() {
    return true;  // existing cached operation selected; INPUT_GOOD is unchanged
  });
  check(cachedOperationSelectionSucceeded && sameOperationStateBefore == sameOperationStateAfter &&
        scanCompletionResult(0, false, outcome.accepted, false) == Result::SUCCESS,
        "successful same-state offline operation selection is accepted");

  outcome.begin();
  const bool rejectedLookupSucceeded = recordWorkflowLookup(outcome, [&]() {
    return false;  // cache miss: no outcome acceptance is recorded
  });
  check(!rejectedLookupSucceeded &&
        scanCompletionResult(0, false, outcome.accepted, false) == Result::REJECTED,
        "rejected same-state input remains rejected");

  // Exercise the exact abort helper wired to the multikey/other-key branch.
  bool holdActive = true, holdTriggered = false;
  uint32_t holdStartedAt = 1234;
  int countdownShown = 2;
  unsigned productionRedraws = 0;
  const bool restored = mfrecovery::cancelWifiSetupHold(
      holdActive, holdTriggered, holdStartedAt, countdownShown, false,
      [&]() { ++productionRedraws; });
  check(restored && !holdActive && !holdTriggered && holdStartedAt == 0 &&
        countdownShown == -1 && productionRedraws == 1,
        "multikey abort clears countdown ownership and restores production UI");

  holdActive = true;
  holdTriggered = false;
  holdStartedAt = 99;
  countdownShown = 1;
  const bool overlayRestored = mfrecovery::cancelWifiSetupHold(
      holdActive, holdTriggered, holdStartedAt, countdownShown, true,
      [&]() { ++productionRedraws; });
  check(!overlayRestored && countdownShown == -1 && productionRedraws == 1,
        "abort clears stale ownership without drawing over another overlay");

  std::printf("%u last-scan/recovery runtime checks, %u failures\n", checks, failures);
  return failures ? 1 : 0;
}
