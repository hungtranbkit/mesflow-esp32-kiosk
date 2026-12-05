// Wi-Fi setup portal entry decision (recovery menu 3, maintenance 1, hold * 10 s).
//
// Root cause (Máy 2 live capture 2026-12-05): the background OTA *check* runs
// every 12 s and holds the OTA reservation for the few seconds its TLS GET
// takes. setupPortalEntryAllowed() refused on otaCheckTaskRunning and the
// refusal was silent (the menu was simply redrawn), so "menu 3" worked or
// failed by timing alone: first entry OK, second entry "dead key".
//
// A read-only update check is not work to protect: the portal waits for it to
// finish (bounded) and then opens. Genuine safety guards (a workflow, a pending
// transaction, an OTA install, a staged update) still refuse, now with a
// visible reason. Pure logic, host-tested.
#pragma once
#include <cstdint>

namespace mfsetup {

enum class Entry : uint8_t {
  ALLOW = 0,
  WAIT_OTA_CHECK,      // read-only OTA check in flight: wait, then open
  REFUSE_OTA_INSTALL,  // firmware is being written
  REFUSE_UPDATE,       // an update is staged and waiting for idle
  REFUSE_WORKFLOW,     // worker/operation/session selected or screen not idle
  REFUSE_PENDING,      // a transaction is not yet acknowledged
  REFUSE_SCAN,         // scanner bytes are being framed
  REFUSE_KEYPAD,       // keypad test / calibration owns the keypad
};

struct Inputs {
  bool readyOrOffline = true;
  bool workflowActive = false;     // worker, operation, session, open ops, deferred finish, web command
  bool pendingTransaction = false;
  bool scannerFrame = false;
  bool keypadService = false;
  bool otaInstall = false;
  bool otaUpdateStaged = false;
  bool otaCheckRunning = false;    // only the read-only check task
  bool otaReservationHeld = false; // otaSleepGate busy (check, install or sleep)
};

inline Entry decide(const Inputs& in) {
  if (in.otaInstall) return Entry::REFUSE_OTA_INSTALL;
  if (!in.readyOrOffline || in.workflowActive) return Entry::REFUSE_WORKFLOW;
  if (in.pendingTransaction) return Entry::REFUSE_PENDING;
  if (in.scannerFrame) return Entry::REFUSE_SCAN;
  if (in.keypadService) return Entry::REFUSE_KEYPAD;
  if (in.otaUpdateStaged) return Entry::REFUSE_UPDATE;
  if (in.otaCheckRunning) return Entry::WAIT_OTA_CHECK;
  // Reservation held but no check task: an install or sleep we cannot wait out.
  if (in.otaReservationHeld) return Entry::REFUSE_OTA_INSTALL;
  return Entry::ALLOW;
}

inline const char* name(Entry e) {
  switch (e) {
    case Entry::ALLOW: return "ALLOW";
    case Entry::WAIT_OTA_CHECK: return "WAIT_OTA_CHECK";
    case Entry::REFUSE_OTA_INSTALL: return "OTA_BUSY";
    case Entry::REFUSE_UPDATE: return "UPDATE_STAGED";
    case Entry::REFUSE_WORKFLOW: return "ACTIVE_WORKFLOW";
    case Entry::REFUSE_PENDING: return "PENDING_TRANSACTION";
    case Entry::REFUSE_SCAN: return "SCAN_IN_PROGRESS";
    case Entry::REFUSE_KEYPAD: return "KEYPAD_SERVICE";
  }
  return "?";
}

// Second LCD line under "CHƯA MỞ ĐƯỢC WI-FI" (UTF-8, LCD font glyphs only).
inline const char* reasonText(Entry e) {
  switch (e) {
    case Entry::REFUSE_OTA_INSTALL: return "ĐANG CẬP NHẬT FIRMWARE";
    case Entry::REFUSE_UPDATE: return "CÓ BẢN CẬP NHẬT CHỜ CÀI";
    case Entry::REFUSE_WORKFLOW: return "ĐANG CÓ PHIÊN LÀM VIỆC";
    case Entry::REFUSE_PENDING: return "CÒN DỮ LIỆU CHƯA GỬI";
    case Entry::REFUSE_SCAN: return "ĐANG NHẬN MÃ QUÉT";
    case Entry::REFUSE_KEYPAD: return "ĐANG KIỂM TRA BÀN PHÍM";
    case Entry::WAIT_OTA_CHECK: return "MÁY CHỦ CHƯA TRẢ LỜI";
    default: return "";
  }
}

// A deferred "open Wi-Fi setup" request, owned by loopTask only.
constexpr uint32_t WAIT_OTA_CHECK_MAX_MS = 20000;
constexpr uint32_t REFUSAL_NOTICE_MS = 3000;

struct Deferred {
  bool active = false;
  uint32_t since = 0;
  const char* reason = "";

  void begin(uint32_t now, const char* why) { active = true; since = now; reason = why; }
  void cancel() { active = false; since = 0; reason = ""; }
  bool expired(uint32_t now) const { return active && now - since >= WAIT_OTA_CHECK_MAX_MS; }
};

enum class Tick : uint8_t { IDLE, KEEP_WAITING, RETRY_ENTRY, TIMED_OUT };

// Called every loop turn while deferred: retry as soon as the check task ends.
inline Tick tick(Deferred& d, bool otaCheckRunning, uint32_t now) {
  if (!d.active) return Tick::IDLE;
  if (!otaCheckRunning) { d.active = false; return Tick::RETRY_ENTRY; }
  if (d.expired(now)) { d.active = false; return Tick::TIMED_OUT; }
  return Tick::KEEP_WAITING;
}

// The background OTA check must not start while the setup portal owns Wi-Fi
// or an entry is waiting. Under an operator menu it is deferred only while
// the menu is in use: a menu left open for MENU_OTA_DEFER_MAX_MS without input
// no longer starves update discovery (a later '3' simply waits, bounded).
constexpr uint32_t MENU_OTA_DEFER_MAX_MS = 5UL * 60UL * 1000UL;

inline bool otaCheckMayStart(bool portalOrEntry, bool menuOpen, uint32_t msSinceLastInput) {
  if (portalOrEntry) return false;
  return !(menuOpen && msSinceLastInput < MENU_OTA_DEFER_MAX_MS);
}

}  // namespace mfsetup
