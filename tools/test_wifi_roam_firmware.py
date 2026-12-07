"""Executable harness: the REAL firmware Wi-Fi station code (wifiStartStation,
wifiBeginSlot, async scan ownership, same-SSID candidate pick, roaming in
serviceWifiPreferredNetwork, and the disconnected branch of maintainConnection)
against a MOCK ESP-IDF driver with several APs of the same SSID.

The mock models IDF 5.5 behaviour as documented (all-channel scan sorted by
RSSI, failure_retry_cnt -> next AP, bssid_set pin, Arduino auto-reconnect).
It is a unit/mock test, NOT a radio test: real RF/AP behaviour is hardware
acceptance. No NVS API is provided to the harness at all, so the code under
test provably cannot read or write NVS (it would not compile)."""
from __future__ import annotations

import re
import subprocess
from pathlib import Path

from test_enrollment_display import function

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp" / "mesflow_app.cpp").read_text()
GXX = ["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-parameter"]

MOCK = r'''
#include <algorithm>
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "mesflow_wifi_failover_policy.h"
#include "mesflow_wifi_roam_policy.h"
struct String : std::string {
  using std::string::string;
  String() = default;
  String(const std::string& s) : std::string(s) {}
};
size_t strlcpy(char* d, const char* s, size_t n) { std::snprintf(d, n, "%s", s); return std::strlen(s); }
static uint32_t nowMs = 1000;
static uint32_t blockedMs = 0;               // time spent inside delay() by the code under test
uint32_t millis() { return nowMs; }
void delay(uint32_t ms) { nowMs += ms; blockedMs += ms; }
void esp_task_wdt_reset() {}
std::string serialOut;
struct { void printf(const char* f, ...) { char b[512]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); serialOut += b; }
         void println(const char* s = "") { serialOut += s; serialOut += "\n"; } } Serial;

// ---- ESP-IDF / Arduino surface ------------------------------------------------
typedef int esp_err_t;
constexpr esp_err_t ESP_OK = 0, ESP_FAIL = -1;
enum wifi_interface_t { WIFI_IF_STA = 0 };
enum wifi_scan_method_t { WIFI_FAST_SCAN = 0, WIFI_ALL_CHANNEL_SCAN };
enum wifi_sort_method_t { WIFI_CONNECT_AP_BY_SIGNAL = 0, WIFI_CONNECT_AP_BY_SECURITY };
enum wifi_auth_mode_t { WIFI_AUTH_OPEN = 0, WIFI_AUTH_WEP, WIFI_AUTH_WPA_PSK, WIFI_AUTH_WPA2_PSK, WIFI_AUTH_WPA_WPA2_PSK,
  WIFI_AUTH_ENTERPRISE, WIFI_AUTH_WPA3_PSK, WIFI_AUTH_WPA2_WPA3_PSK, WIFI_AUTH_WAPI_PSK, WIFI_AUTH_OWE,
  WIFI_AUTH_WPA3_ENT_192, WIFI_AUTH_WPA3_EXT_PSK, WIFI_AUTH_WPA3_EXT_PSK_MIXED_MODE };
struct wifi_sta_config_t { uint8_t ssid[32]; uint8_t password[64]; wifi_scan_method_t scan_method; bool bssid_set;
  uint8_t bssid[6]; wifi_sort_method_t sort_method; uint8_t failure_retry_cnt; };
union wifi_config_t { wifi_sta_config_t sta; };
struct wifi_ap_record_t { uint8_t bssid[6]; int8_t rssi; };
enum wl_status_t { WL_IDLE_STATUS = 0, WL_NO_SSID_AVAIL = 1, WL_CONNECTED = 3, WL_CONNECT_FAILED = 4, WL_DISCONNECTED = 6 };
constexpr int16_t WIFI_SCAN_RUNNING = -1, WIFI_SCAN_FAILED = -2;

struct Ap { std::string ssid; uint8_t bssid[6]; int32_t rssi; uint8_t auth; std::string pass; bool dhcp; bool up; };
static std::vector<Ap> aps;
struct Driver {
  wifi_config_t conf{};
  bool configured = false;
  int assoc = -1;          // index into aps, -1 = not associated
  bool gotIp = false;
  wifi_scan_method_t scanMethod = WIFI_FAST_SCAN;   // Arduino STA default
  wifi_sort_method_t sortMethod = WIFI_CONNECT_AP_BY_SIGNAL;
  bool wantConnect = false;   // Arduino auto-reconnect keeps trying
  uint32_t nextTryAt = 0;
  int scanState = 0;          // 0 none, 1 running, 2 done
  uint32_t scanDoneAt = 0;
  std::vector<Ap> results;
  int connectAttempts = 0, scansStarted = 0, syncScans = 0, reconnectCalls = 0;
} drv;
static void driverAttempt();
static void dropLink() { drv.assoc = -1; drv.gotIp = false; }

struct WiFiClass {
  wl_status_t status() { return drv.assoc >= 0 && drv.gotIp ? WL_CONNECTED : WL_DISCONNECTED; }
  int32_t RSSI() { return drv.assoc >= 0 ? aps[drv.assoc].rssi : 0; }
  uint8_t* BSSID(uint8_t* out) { if (drv.assoc < 0) return nullptr; memcpy(out, aps[drv.assoc].bssid, 6); return out; }
  String SSID() { return drv.assoc >= 0 ? String(aps[drv.assoc].ssid) : String(""); }
  void setScanMethod(wifi_scan_method_t m) { drv.scanMethod = m; }
  void setSortMethod(wifi_sort_method_t m) { drv.sortMethod = m; }
  wl_status_t begin(const char* ssid, const char* pass, int32_t, const uint8_t* bssid, bool tryConnect) {
    dropLink();                                   // STA.connect(): disconnect if connected
    memset(&drv.conf, 0, sizeof drv.conf);        // Arduino memsets the whole config
    strncpy(reinterpret_cast<char*>(drv.conf.sta.ssid), ssid, 32);
    strncpy(reinterpret_cast<char*>(drv.conf.sta.password), pass ? pass : "", 63);
    drv.conf.sta.scan_method = drv.scanMethod; drv.conf.sta.sort_method = drv.sortMethod;
    if (bssid) { drv.conf.sta.bssid_set = true; memcpy(drv.conf.sta.bssid, bssid, 6); }
    drv.configured = true;
    if (tryConnect) { drv.wantConnect = true; driverAttempt(); }
    return status();
  }
  bool disconnect(bool, bool) { dropLink(); drv.wantConnect = false; return true; }
  bool reconnect() { ++drv.reconnectCalls; dropLink(); drv.wantConnect = true; driverAttempt(); return true; }
  int16_t scanNetworks(bool async, bool = false) {
    if (drv.scanState == 1) return WIFI_SCAN_RUNNING;
    ++drv.scansStarted;
    drv.results.clear();
    for (const auto& a : aps) if (a.up) drv.results.push_back(a);
    if (!async) { ++drv.syncScans; nowMs += 2500; blockedMs += 2500; drv.scanState = 2; return (int16_t)drv.results.size(); }
    drv.scanState = 1; drv.scanDoneAt = nowMs + 2500; return WIFI_SCAN_RUNNING;
  }
  int16_t scanComplete() {
    if (drv.scanState == 1) return nowMs >= drv.scanDoneAt ? (drv.scanState = 2, (int16_t)drv.results.size()) : WIFI_SCAN_RUNNING;
    return drv.scanState == 2 ? (int16_t)drv.results.size() : WIFI_SCAN_FAILED;
  }
  void scanDelete() { drv.results.clear(); drv.scanState = 0; }
  bool getNetworkInfo(uint8_t i, String& ssid, uint8_t& auth, int32_t& rssi, uint8_t*& bssid, int32_t& ch) {
    if (drv.scanState != 2 || i >= drv.results.size()) return false;
    ssid = drv.results[i].ssid; auth = drv.results[i].auth; rssi = drv.results[i].rssi; bssid = drv.results[i].bssid; ch = 1;
    return true;
  }
  String SSID(int16_t i) { return drv.scanState == 2 && i < (int16_t)drv.results.size() ? String(drv.results[i].ssid) : String(""); }
  int32_t RSSI(int16_t i) { return drv.scanState == 2 && i < (int16_t)drv.results.size() ? drv.results[i].rssi : -127; }
} WiFi;

esp_err_t esp_wifi_get_config(wifi_interface_t, wifi_config_t* c) { if (!drv.configured) return ESP_FAIL; *c = drv.conf; return ESP_OK; }
esp_err_t esp_wifi_set_config(wifi_interface_t, wifi_config_t* c) { drv.conf = *c; return ESP_OK; }
esp_err_t esp_wifi_connect() { drv.wantConnect = true; driverAttempt(); return ESP_OK; }
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t* r) {
  if (drv.assoc < 0) return ESP_FAIL;
  memcpy(r->bssid, aps[drv.assoc].bssid, 6); r->rssi = (int8_t)aps[drv.assoc].rssi; return ESP_OK;
}
static bool driverAuthOk(const Ap& a) {
  const bool hasPw = drv.conf.sta.password[0];
  if (!hasPw) return a.auth == WIFI_AUTH_OPEN;
  return a.auth >= WIFI_AUTH_WPA2_PSK && a.auth != WIFI_AUTH_ENTERPRISE && a.pass == reinterpret_cast<const char*>(drv.conf.sta.password);
}
// IDF connect: FAST_SCAN = first matching AP heard (list order); ALL_CHANNEL
// = sorted by RSSI; failure_retry_cnt > 0 moves to the next AP on auth failure.
static void driverAttempt() {
  if (!drv.wantConnect || !drv.configured || drv.assoc >= 0) return;
  ++drv.connectAttempts;
  std::vector<int> c;
  for (int i = 0; i < (int)aps.size(); ++i) {
    if (!aps[i].up || aps[i].ssid != reinterpret_cast<const char*>(drv.conf.sta.ssid)) continue;
    if (drv.conf.sta.bssid_set && memcmp(aps[i].bssid, drv.conf.sta.bssid, 6)) continue;
    c.push_back(i);
  }
  if (drv.conf.sta.scan_method == WIFI_ALL_CHANNEL_SCAN)
    std::stable_sort(c.begin(), c.end(), [](int a, int b) { return aps[a].rssi > aps[b].rssi; });
  else if (c.size() > 1) c.resize(1);
  for (size_t k = 0; k < c.size(); ++k) {
    if (driverAuthOk(aps[c[k]])) { drv.assoc = c[k]; drv.gotIp = aps[c[k]].dhcp; return; }
    if (!(drv.conf.sta.scan_method == WIFI_ALL_CHANNEL_SCAN && drv.conf.sta.failure_retry_cnt > 0)) break;
  }
  drv.nextTryAt = nowMs + 3000;   // auto-reconnect retries
}
// One simulated second of radio/driver time (auto-reconnect, AP loss, DHCP).
static void radioTick() {
  if (drv.assoc >= 0 && !aps[drv.assoc].up) dropLink();
  if (drv.assoc >= 0 && !drv.gotIp && aps[drv.assoc].dhcp) drv.gotIp = true;
  if (drv.assoc < 0 && drv.wantConnect && nowMs >= drv.nextTryAt) driverAttempt();
}

// ---- Firmware context (read-only stubs; no NVS, no queue mutation API) ----
enum class UiState : uint8_t { BOOT, WIFI, READY, WORKER_OK, ERROR_STATE };
UiState uiState = UiState::READY;
uint32_t stateEnteredAt = 0;
bool safeDegradedMode = false, offlineMode = false, otaLinkReady = false;
volatile bool otaCheckTaskRunning = false, otaInstallInProgress = false;
bool pendingTx = false; uint16_t queuedEvents = 0; uint16_t scannerFrameLength = 0;
uint32_t lastUserActionAt = 0; bool catalogBusy = false;
bool hasPendingTransaction() { return pendingTx; }
uint16_t countPendingOfflineEvents() { return queuedEvents; }
static bool catalogJobBusy() { return catalogBusy; }
struct { int available() { return scannerBytes; } int scannerBytes = 0; } ScannerSerial;
uint32_t wifiLostAt = 0, lastWifiDropAt = 0; uint16_t wifiDropCount = 0;
constexpr uint32_t OFFLINE_ENTER_AFTER_MS = 45000;
constexpr uint32_t WIFI_SWITCH_AFTER_MS = 45000;
constexpr uint32_t WIFI_PRIMARY_RECHECK_MS = 10UL * 60UL * 1000UL;
int serverResults = 0;
void recordServerResult(bool, bool, int, const char*) { ++serverResults; }
void drawReady(int) {}
namespace mfbackground { enum class Work { WIFI_SCAN }; }
bool tryStartBackgroundWork(mfbackground::Work) { return true; }
struct BackgroundWorkTiming { ~BackgroundWorkTiming() {} };
'''

MAIN = r'''
static void maintainWifiOnly() {
@@DISCONNECTED_BLOCK@@
  disconnectObservedAt = 0;
  wifiLostAt = 0;
}
// One loop turn per simulated second: radio, then firmware.
static void runFor(uint32_t secs) {
  for (uint32_t i = 0; i < secs; ++i) {
    nowMs += 1000; radioTick();
    const uint32_t before = blockedMs;
    maintainWifiOnly();
    if (WiFi.status() == WL_CONNECTED) serviceWifiPreferredNetwork();
    assert(blockedMs - before <= 2100);   // worst case = wifiBeginSlot's 3x(150+500) retry; never a sync scan
  }
}
static void setAps(std::vector<Ap> v) { aps = v; }
static Ap ap(const char* ssid, uint8_t id, int32_t rssi, const char* pass = "fixture-pass-1", bool dhcp = true, uint8_t auth = WIFI_AUTH_WPA2_PSK) {
  Ap a{ssid, {0xB0, 0, 0, 0, 0, id}, rssi, auth, pass, dhcp, true}; return a;
}
static int cur() { return drv.assoc >= 0 ? aps[drv.assoc].bssid[5] : -1; }
static void freshKiosk() {
  drv = Driver{}; serialOut.clear(); nowMs = 1000; blockedMs = 0;
  wifiRoam = mfroam::RoamTracker{}; wifiNoIp = mfroam::NoIpTracker{}; wifiScanOwner = WifiScanOwner::NONE; wifiStationPinned = false;
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) wifiSsidBuf(k)[0] = wifiPassBuf(k)[0] = '\0';
  strcpy(WIFI_SSID, "mesflow"); strcpy(WIFI_PASSWORD, "fixture-pass-1"); wifiProvisioned = 0; wifiSlot = 0;
  uiState = UiState::READY; stateEnteredAt = 0; pendingTx = false; queuedEvents = 0; ScannerSerial.scannerBytes = 0;
  catalogBusy = false; otaCheckTaskRunning = otaInstallInProgress = false; lastUserActionAt = 0; wifiPreferredCheckAt = nowMs;
}
static void checkCredentialsUntouched() {
  assert(!strcmp(WIFI_SSID, "mesflow") && !strcmp(WIFI_PASSWORD, "fixture-pass-1"));
}
int main() {
  // 1. Fresh init, 2 APs same SSID, weak one heard FIRST: joins the strongest.
  freshKiosk();
  setAps({ap("mesflow", 1, -82), ap("mesflow", 2, -55), ap("other-strong", 9, -30, "x")});
  wifiBeginSlot(0); runFor(3);
  assert(WiFi.status() == WL_CONNECTED && cur() == 2);
  assert(drv.conf.sta.scan_method == WIFI_ALL_CHANNEL_SCAN && drv.conf.sta.sort_method == WIFI_CONNECT_AP_BY_SIGNAL);
  assert(drv.conf.sta.failure_retry_cnt == mfroam::AP_FAILURE_RETRY_CNT && !drv.conf.sta.bssid_set);
  // (Arduino's default FAST_SCAN would have joined AP 1: proven by the mock.)
  { Driver keep = drv; drv = Driver{}; WiFi.begin("mesflow", "fixture-pass-1", 0, nullptr, true); assert(cur() == 1); drv = keep; }

  // 2. Stable good link for 15 min: no scan, no switch, no reconnect.
  const int scans0 = drv.scansStarted, att0 = drv.connectAttempts;
  runFor(900);
  assert(drv.scansStarted == scans0 && drv.connectAttempts == att0 && cur() == 2);

  // 3. RSSI fluctuating around the threshold (-82 / -70): never roams, never scans.
  for (int k = 0; k < 30; ++k) { aps[1].rssi = -82; runFor(20); aps[1].rssi = -70; runFor(1); }
  assert(drv.scansStarted == scans0 && cur() == 2);

  // 4. Weak AP for a long time, a 25 dB better AP of the same SSID: one switch,
  //    after >= 30 s of weakness, unpinned; then cooldown >= 120 s.
  aps[1].rssi = -84; aps[0].rssi = -59;
  const uint32_t weakFrom = nowMs;
  runFor(29); assert(cur() == 2 && drv.scansStarted == scans0);
  while (cur() == 2 && nowMs - weakFrom < 60000) runFor(1);
  assert(cur() == 1 && WiFi.status() == WL_CONNECTED && !drv.conf.sta.bssid_set);
  assert(nowMs - weakFrom >= 30000);
  const uint32_t switchedAt = nowMs - 1000;   // switch happened inside the last 1 s turn
  // Immediately the new AP degrades and the old one is great: cooldown holds.
  aps[0].rssi = -86; aps[1].rssi = -50;
  while (cur() == 1 && nowMs - switchedAt < 400000) runFor(1);
  assert(cur() == 2 && nowMs - switchedAt >= mfroam::ROAM_COOLDOWN_MS);
  checkCredentialsUntouched();

  // 5. Weak AP, candidate only 10 dB better: stay; scans limited by the cooldown.
  aps[1].rssi = -80; aps[0].rssi = -70;
  const int scans5 = drv.scansStarted; const uint32_t t5 = nowMs;
  runFor(600);
  assert(cur() == 2);
  assert(drv.scansStarted - scans5 <= (int)((nowMs - t5) / mfroam::ROAM_COOLDOWN_MS) + 1);

  // 6. Never a proactive switch while anything is in flight / waiting.
  aps[1].rssi = -88; aps[0].rssi = -50;
  for (int c = 0; c < 6; ++c) {
    pendingTx = c == 0; queuedEvents = c == 1 ? 3 : 0; ScannerSerial.scannerBytes = c == 2 ? 5 : 0;
    catalogBusy = c == 3; otaInstallInProgress = c == 4; uiState = c == 5 ? UiState::WORKER_OK : UiState::READY;
    runFor(400);
    assert(cur() == 2);
  }
  pendingTx = false; queuedEvents = 0; ScannerSerial.scannerBytes = 0; catalogBusy = false; otaInstallInProgress = false; uiState = UiState::READY;
  runFor(200); assert(cur() == 1);   // once idle, it roams
  assert(queuedEvents == 0 && !pendingTx);

  // 7. AP lost right after a roam: reconnect is NOT held by the roam cooldown.
  aps[0].up = false;
  const uint32_t lost = nowMs;
  runFor(1);   // the radio notices the loss
  while (WiFi.status() != WL_CONNECTED && nowMs - lost < 60000) runFor(1);
  assert(WiFi.status() == WL_CONNECTED && cur() == 2 && nowMs - lost <= 10000);
  aps[0].up = true;

  // 8. Strongest AP not usable (rejects the password): the driver moves to the next.
  freshKiosk();
  setAps({ap("mesflow", 1, -70), ap("mesflow", 2, -45, "fixture-other-pass")});
  wifiBeginSlot(0); runFor(3);
  assert(WiFi.status() == WL_CONNECTED && cur() == 1);

  // 9. Strongest AP associates but DHCP fails: after 2 checks the next AP is
  //    tried once (pinned for that attempt only), then the pin is dropped.
  freshKiosk();
  setAps({ap("mesflow", 1, -72), ap("mesflow", 2, -48, "fixture-pass-1", false)});
  wifiBeginSlot(0);
  uint32_t t9 = nowMs;
  while (WiFi.status() != WL_CONNECTED && nowMs - t9 < 180000) runFor(1);
  assert(WiFi.status() == WL_CONNECTED && cur() == 1 && wifiStationPinned && drv.conf.sta.bssid_set);
  assert(serialOut.find("Associated without IP") != std::string::npos);
  // Link drops later: the next reconnect check starts unpinned (no permanent BSSID).
  aps[0].up = false; aps[1].dhcp = true;
  t9 = nowMs;
  runFor(1);   // the radio notices the loss
  while (WiFi.status() != WL_CONNECTED && nowMs - t9 < 120000) runFor(1);
  assert(WiFi.status() == WL_CONNECTED && cur() == 2 && !drv.conf.sta.bssid_set && !wifiStationPinned);

  // 10. No AP of the SSID at all (a stronger unknown SSID present): never joins
  //     a foreign SSID, reconnect requests stay bounded, credentials unchanged.
  freshKiosk();
  setAps({ap("other-strong", 9, -30, "fixture-pass-1"), ap("mesflow-guest", 8, -35, "fixture-pass-1")});
  wifiBeginSlot(0);
  runFor(600);
  assert(WiFi.status() != WL_CONNECTED && cur() == -1);
  assert(drv.reconnectCalls <= 600 / 20 + 1);
  checkCredentialsUntouched();
  // AP comes back: reconnects without any manual step.
  aps.push_back(ap("mesflow", 3, -66));
  runFor(30); assert(WiFi.status() == WL_CONNECTED && cur() == 3);

  // 11. No password in Serial output; no synchronous scan from the new code.
  assert(serialOut.find("fixture-pass") == std::string::npos && serialOut.find("fixture-other") == std::string::npos);
  assert(drv.syncScans == 0);
  puts("wifi roam firmware: fresh strongest, stable, fluctuation, weak+margin, cooldown, in-flight guard, AP lost, auth/DHCP next AP, no pin, foreign SSID, bounded reconnect PASS");
}
'''


def _disconnected_block() -> str:
    body = function(SOURCE, "void maintainConnection() {")
    start = body.index("  static uint32_t lastWifiAttempt = 0;")
    end_marker = "  wifiNoteLinkUp();\n"
    end = body.index(end_marker) + len(end_marker)
    return body[start:end]


def _harness() -> str:
    globals_ = SOURCE[SOURCE.index("char WIFI_SSID[33]"):SOURCE.index("// NVS keys:")]
    station = SOURCE[SOURCE.index("static_assert(mfroam::AUTH_OPEN == WIFI_AUTH_OPEN"):
                     SOURCE.index("static void wifiSyncSlotFromDriver() {")]
    roam = SOURCE[SOURCE.index("static mfroam::RoamTracker wifiRoam;"):
                  SOURCE.index("// Recheck hardware input at the actual dispatch boundary")]
    parts = [
        "int8_t wifiSlot = 0;" if "int8_t wifiSlot" not in globals_ else "",
        SOURCE[SOURCE.index("static const char* wifiSlotSsid(int8_t i) {"):SOURCE.index("static bool wifiDriverSsidIs(const char* ssid) {")],
        "static bool wifiDriverSsidIs(const char* ssid) { return drv.configured && !strncmp(reinterpret_cast<const char*>(drv.conf.sta.ssid), ssid, 32); }",
        station,
        function(SOURCE, "static int8_t pickKnownNetwork(int16_t n) {"),
        roam,
    ]
    return MOCK + globals_ + "\n".join(parts) + MAIN.replace("@@DISCONNECTED_BLOCK@@", _disconnected_block())


def test_real_station_code_against_mock_multi_ap_driver(tmp_path):
    cpp = tmp_path / "roam.cpp"
    cpp.write_text(_harness())
    binary = tmp_path / "roam"
    subprocess.run(GXX + ["-I", str(ROOT / "esp"), str(cpp), "-o", str(binary)], check=True)
    result = subprocess.run([str(binary)], check=True, capture_output=True, text=True, timeout=120)
    assert "PASS" in result.stdout


def test_every_station_start_goes_through_the_native_ap_selection_helper():
    starts = [ln for ln in SOURCE.splitlines() if "WiFi.begin(" in ln and not ln.lstrip().startswith("//")]
    helper = function(SOURCE, "static void wifiStartStation(const char* ssid, const char* pass, const uint8_t* bssid = nullptr) {")
    assert len(starts) == 1 and "WiFi.begin(" in helper
    assert "WIFI_ALL_CHANNEL_SCAN" in helper and "WIFI_CONNECT_AP_BY_SIGNAL" in helper and "failure_retry_cnt" in helper
    assert "WiFi.persistent(false);" in function(SOURCE, "bool connectWifi() {")


def test_new_wifi_code_never_touches_nvs_queue_or_identity_and_never_blocks_on_scans():
    new_code = (SOURCE[SOURCE.index("static_assert(mfroam::AUTH_OPEN == WIFI_AUTH_OPEN"):
                       SOURCE.index("static void wifiSyncSlotFromDriver() {")] +
                SOURCE[SOURCE.index("static mfroam::RoamTracker wifiRoam;"):
                       SOURCE.index("// Recheck hardware input at the actual dispatch boundary")] + _disconnected_block())
    for banned in ("Preferences", "prefs.", "putString", "putUChar", "LittleFS", "clearPendingTransaction",
                   "clearNamespace", "kioskToken", "DEVICE_UUID", "kp_cal", "syncOneOfflineEvent", "new ", "malloc("):
        assert banned not in new_code, banned
    roam = SOURCE[SOURCE.index("static mfroam::RoamTracker wifiRoam;"):
                  SOURCE.index("// Recheck hardware input at the actual dispatch boundary")]
    assert "scanNetworks(false" not in roam and "WiFi.scanNetworks(true)" in function(SOURCE, "static bool wifiScanStart(WifiScanOwner owner) {")
    for line in new_code.splitlines():
        if "Serial.print" in line:
            assert "Pass" not in line and "password" not in line.lower().split("serial.print", 1)[1], line
