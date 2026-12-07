"""Recovery menu (5.6.21+, grid since 5.6.22): 4 = keypad test (3x4 grid when calibrated), 8 = scanner test, footer '# QUAY LẠI'.

Executes the REAL drawRecoveryMenu / handleRecoveryMenuKey / openRecoveryMenu /
openQrDiagFromRecoveryMenu / serviceStateWatchdog bodies against host stubs,
plus source contracts for the guards that keep both tests local-only.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text(encoding="utf-8")


def function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    masked = re.sub(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
                    lambda m: " " * len(m.group()), source, flags=re.S)
    depth, end = 1, brace + 1
    while depth:
        depth += (masked[end] == "{") - (masked[end] == "}")
        end += 1
    return source[start:end] + "\n"


HARNESS = r'''
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#define F(x) x
struct SerialStub {
  std::string out;
  void println(const char* s) { out += s; out += "\n"; }
  template <typename... A> void printf(const char* f, A... a) { char b[256]; std::snprintf(b, sizeof b, f, a...); out += b; }
} Serial;
struct WiFiStub { int status() { return 3; } void reconnect() {} } WiFi;
const int WL_CONNECTED = 3;
struct TftStub { void fillScreen(int) {} } tft;
enum class UiState { READY, OFFLINE, OTHER };
enum class TextAlign { LEFT, CENTER };
const int C_BG = 0, C_OK = 1, C_ERR = 2, C_INFO = 3, C_WARN = 4;
const int SCREEN_LEFT_MARGIN = 12, FONT_TITLE = 3;
const uint32_t STATE_WATCHDOG_CHECK_MS = 1000;
uint32_t nowMs = 100000;
uint32_t millis() { return nowMs; }
void delay(uint32_t) {}
struct QrScreen { bool active = false; void open(uint32_t) { active = true; } void close() { active = false; } } qrDiagScreen;
UiState uiState = UiState::READY;
bool recoveryMenuActive = false, recoveryInfoActive = false, keypadTestActive = false, keypadStartAllowed = true;
uint32_t lastUserActionAt = 0, lastHeartbeatAt = 0, lastOfflineSyncAt = 0, offlineNextSyncAt = 0;
uint32_t lastCatalogAutoRefreshAt = 0, lastCatalogAutoAttemptAt = 0;
uint32_t lastStateWatchdogAt = 0, stateEnteredAt = 0;
std::vector<std::pair<std::string, int>> rows;
std::string footerLeft, footerRight, events;
unsigned menuDraws = 0, infoDraws = 0, qrDraws = 0, productionDraws = 0, recovered = 0;
void drawIndustrialHeader(int) {}
void drawCenteredTextFit(const char*, int, int, int, int, int, int, int, int, bool) {}
void drawOptionRow(const char* n, const char* label, int16_t y, int16_t h) {
  rows.push_back({std::string(n) + " " + label, y}); assert(h == 26);
}
void drawFooter(const char* l, const char* r) { footerLeft = l; footerRight = r; }
void drawSimple(const char*, const char*, const char*, const char*, int) {}
void drawRecoveryInfo() { ++infoDraws; }
void drawQrDiagScreen() { ++qrDraws; }
void redrawProductionUi() { ++productionDraws; }
void syncOneOfflineEvent() { events += "sync;"; }
void startSetupPortal(const char*) { events += "portal;"; }
void enterMaintenanceMode(bool) { events += "maint;"; }
struct EspStub { void restart() { events += "restart;"; } } ESP;
bool keypadMappingReady = true;
bool startKeypadTestMode() { if (!keypadStartAllowed) return false; keypadTestActive = true; events += "kptest;"; return true; }
bool startKeypadGridTest(const char*) { if (!keypadMappingReady || !keypadStartAllowed) return false; keypadTestActive = true; events += "grid;"; return true; }
void stopKeypadTestMode() { keypadTestActive = false; events += "kpstop;"; }
uint32_t maxStateDurationMs(UiState s) { return s == UiState::OFFLINE ? 30000 : 0; }
void recoverUiFromStuck(const char*, bool) { ++recovered; }
static void drawRecoveryMenu();
static void closeRecoveryMenu();
static void openRecoveryMenu();
'''

TEST_MAIN = r'''
int main() {
  drawRecoveryMenu();
  const char* expected[] = {"1 Thử lại mạng", "2 Đồng bộ lại", "3 Cài đặt Wi-Fi", "4 Kiểm tra bàn phím",
                            "5 Khởi động lại", "6 Thông tin thiết bị", "7 Bảo trì (đổi server)", "8 Kiểm tra máy quét"};
  assert(rows.size() == 8);
  for (int i = 0; i < 8; i++) assert(rows[i].first == expected[i]);
  // Layout: below the title (ends y=60), last row ends at or above FOOTER_Y=272.
  assert(rows[0].second >= 60 && rows[7].second + 26 <= 272);
  assert(footerLeft == "* GIỮ: WI-FI" && footerRight == "# QUAY LẠI");

  // 4 (calibrated): closes the menu and starts the 3x4 grid test (# and * testable, hold * exits).
  recoveryMenuActive = true; handleRecoveryMenuKey('4');
  assert(!recoveryMenuActive && keypadTestActive && events == "grid;");
  openRecoveryMenu(); assert(recoveryMenuActive && !keypadTestActive && events == "grid;kpstop;");
  // 4 (uncalibrated): the existing raw/paged keypad test.
  events.clear(); keypadMappingReady = false; handleRecoveryMenuKey('4');
  assert(!recoveryMenuActive && keypadTestActive && events == "kptest;");
  // Holding * (openRecoveryMenu) is the keypad-test exit: test stopped first.
  openRecoveryMenu(); assert(recoveryMenuActive && !keypadTestActive && events == "kptest;kpstop;");
  keypadMappingReady = true;
  // 4 refused (not READY / pending): warning, menu reopened, nothing started.
  events.clear(); keypadStartAllowed = false; handleRecoveryMenuKey('4');
  assert(recoveryMenuActive && !keypadTestActive && events.empty());
  keypadStartAllowed = true;

  // 8: scanner test (QR diag) directly from the menu; menu stays the parent.
  handleRecoveryMenuKey('8'); assert(qrDiagScreen.active && recoveryMenuActive && qrDraws == 1);
  qrDiagScreen.close();
  // 6 > 8 still opens the same scanner test (existing path kept).
  handleRecoveryMenuKey('6'); assert(recoveryInfoActive && infoDraws == 1);
  handleRecoveryMenuKey('8'); assert(qrDiagScreen.active && !recoveryInfoActive && qrDraws == 2);
  qrDiagScreen.close();

  // # and * still leave the menu; 4 is no longer an exit.
  handleRecoveryMenuKey('#'); assert(!recoveryMenuActive);
  openRecoveryMenu(); handleRecoveryMenuKey('*'); assert(!recoveryMenuActive);
  // Other items unchanged.
  events.clear(); openRecoveryMenu(); handleRecoveryMenuKey('3'); assert(events == "portal;");
  events.clear(); openRecoveryMenu(); handleRecoveryMenuKey('7'); assert(events == "maint;" && !recoveryMenuActive);

  // State watchdog never recovers (no STUCK_STATE event) under a local test.
  uiState = UiState::OFFLINE; stateEnteredAt = 0;
  qrDiagScreen.open(0); nowMs += 60000; serviceStateWatchdog(); assert(recovered == 0);
  qrDiagScreen.close(); keypadTestActive = true; nowMs += 2000; serviceStateWatchdog(); assert(recovered == 0);
  keypadTestActive = false; nowMs += 2000; serviceStateWatchdog(); assert(recovered == 1);
  std::puts("recovery menu shortcuts: all tests passed");
  return 0;
}
'''


def harness_source():
    parts = [
        function(SOURCE, "static void drawRecoveryMenu() {"),
        function(SOURCE, "static void openRecoveryMenu() {"),
        function(SOURCE, "static void closeRecoveryMenu() {"),
        function(SOURCE, "static void openQrDiagFromRecoveryMenu() {"),
        function(SOURCE, "static void handleRecoveryMenuKey(char key) {"),
        function(SOURCE, "void serviceStateWatchdog() {"),
    ]
    return HARNESS + "\n".join(parts) + TEST_MAIN


class RecoveryMenuShortcuts(unittest.TestCase):
    def test_menu_behaviour(self):
        with tempfile.TemporaryDirectory(prefix="recovery-menu-") as d:
            src = Path(d) / "t.cpp"
            src.write_text(harness_source(), encoding="utf-8")
            binary = Path(d) / "t"
            subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                            str(src), "-o", str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("all tests passed", result.stdout)

    def test_keypad_test_is_ready_only_and_has_existing_exits(self):
        menu = function(SOURCE, "static void handleRecoveryMenuKey(char key) {")
        self.assertIn('keypadMappingReady ? !startKeypadGridTest("RECOVERY_MENU") : !startKeypadTestMode()', menu)
        grid = function(SOURCE, "static bool startKeypadGridTest(const char* source) {")
        self.assertIn("if (!startKeypadTestMode()) return false;", grid)  # same READY/pending guard
        start = function(SOURCE, "static bool startKeypadTestMode() {")
        self.assertIn("uiState != UiState::READY || hasPendingTransaction()", start)
        handler = function(SOURCE, "static void handleKeypadTestKey(char key) {")
        # # and * are both testable on the number page; exit stays the existing
        # last-page '#', page-0 '*', USB 'keypad-test stop', idle timeout, or hold '*'.
        self.assertIn("} else if (key == '*' && keypadTestDigitCount) {", handler)
        self.assertIn("} else if (key == '#') keypadTestPage = 2;", handler)
        self.assertIn("stopKeypadTestMode();  // Never leave a kiosk in the test view indefinitely.", SOURCE)

    def test_grid_status_band_stays_above_footer(self):
        # rows end at 66 + 4*40 + 3*6 = 244; band 246..272; text ends 246+15+8 = 269.
        self.assertIn("KGT_TOP + mfkgt::ROWS * KGT_CELL_H + (mfkgt::ROWS - 1) * KGT_GAP + 2;", SOURCE)
        self.assertIn("static constexpr int16_t KGT_STATUS_H = FOOTER_Y - KGT_STATUS_Y;", SOURCE)
        self.assertIn('static_assert(KGT_STATUS_H >= 26,', SOURCE)
        status = function(SOURCE, "static void drawKeypadGridStatus() {")
        self.assertIn("tft.fillRect(0, y, SW, KGT_STATUS_H, C_BG);", status)
        self.assertIn(", y + 15);", status)

    def test_tests_own_the_lcd(self):
        ready = function(SOURCE, "void drawReady(uint8_t frame) {")
        self.assertIn("if (keypadTestActive || qrDiagScreen.active) return;", ready)
        self.assertIn("if (keypadTestActive) drawKeypadTestMode();  // countdown aborted", SOURCE)

    def test_scanner_test_bypasses_rest_window_display_only(self):
        rest = function(SOURCE, "static void finishSuppressedScannerFrame(const char* reason) {")
        diag_only = rest[rest.index("if (qrDiagScreen.active) {"):rest.index("const mfls::Result result")]
        self.assertIn('qrDiagRing.finish(seq, "DIAG_ONLY", 0, 0, true);', diag_only)
        for business in ("handleSerialLine", "dispatchScannerFrame", "recordLastScan", "sendKioskEvent", "emitActionEvent"):
            self.assertNotIn(business, diag_only)
        self.assertNotIn("dispatchScannerFrame", rest)
        self.assertNotIn("handleSerialLine", rest)
        dispatch = function(SOURCE, "void dispatchScannerFrame(const char* reason) {")
        diag = dispatch.index("if (qrDiagScreen.active) {")
        self.assertLess(diag, dispatch.index("handleSerialLine(scannerText);"))
        self.assertIn('qrDiagRing.finish(seq, "DIAG_ONLY", 0, 0, true);', dispatch[diag:diag + 400])


if __name__ == "__main__":
    unittest.main()
