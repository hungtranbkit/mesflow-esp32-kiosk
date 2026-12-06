"""Execute the actual firmware scheduling functions with fake IO/clock.

These tests measure deterministic scheduling, not ESP32 DNS/TLS latency.
Each scenario runs in a fresh process so firmware static retry timers start clean.
"""
from pathlib import Path
import subprocess
import pytest
from tools.test_scanner_uart_firmware import function

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text()

STUBS = r"""
#include <cassert>
#include <algorithm>
#include <cstdint>
#include <string>
#include "mesflow_background_turn_policy.h"
#include "mesflow_link_state_policy.h"
#include "mesflow_sleep_ota_gate.h"
int otaSleepMux=0;
void portENTER_CRITICAL(int*) {}
void portEXIT_CRITICAL(int*) {}
mfks::OtaSleepGate otaSleepGate;
using std::min;
using String = std::string;
uint32_t now = 100000;
uint32_t millis() { return now; }
struct SerialMock {
 int bytes = 0;
 int available() { return bytes; }
 template<class... T> void printf(const char*, T...) {}
 void println(const char*) {}
} Serial, ScannerSerial;
constexpr int WL_CONNECTED = 3;
struct WifiMock {
 bool connected = true;
 int scans = 0;
 int status() { return connected ? WL_CONNECTED : 0; }
 int scanNetworks(bool async, bool) { assert(!async); ++scans; now += 2000; return 0; }
 void scanDelete() {}
 void reconnect() {}
} WiFi;
struct { bool bound = true, online = true; } rt;
enum class UiState { READY, BINDING };
UiState uiState = UiState::READY;
enum class ServerLinkState { WIFI_DOWN, UNKNOWN, AVAILABLE };
ServerLinkState serverLinkState = ServerLinkState::AVAILABLE;
bool safeDegradedMode = false, setupPortalActive = false, maintenanceMode = false;
bool keypadTestActive = false, keypadCalibrationRequested = false;
bool keypadCalibrationInProgress = false, recoveryMenuActive = false;
bool keypadAvailable = true, keypadMappingReady = true;
int keypadCandidatePair = -1, keypadEmittedPair = -1, scannerFrameLength = 0;
bool otaCheckTaskRunning = false, otaInstallInProgress = false;
bool otaLinkReady = true, otaCheckSucceeded = false, otaAvailableWaitingIdle = false;
bool offlineMode = false, pending = false, extraWifi = false;
constexpr bool AUTO_BIND = true;
uint16_t queueCount = 0, wifiDropCount = 0;
uint8_t offlineSyncFailures = 0;
uint32_t lastUserActionAt = 0, lastWebCommandAcceptedAt = 0, lastHeartbeatAt = 0;
uint32_t wifiLostAt = 0, lastWifiDropAt = 0, lastWifiRecoveredAt = 0, longestWifiOutageMs = 0;
uint32_t lastOtaCheckAt = 0, lastPendingRetryAt = 0, lastOfflineSyncAt = 0, offlineNextSyncAt = 0;
uint32_t lastCatalogAutoRefreshAt = now, lastCatalogAutoAttemptAt = 0;
constexpr uint32_t HEARTBEAT_MS = 15000, PENDING_RETRY_MS = 5000;
constexpr uint32_t OFFLINE_ENTER_AFTER_MS = 45000, WIFI_SWITCH_AFTER_MS = 30000;
constexpr uint32_t CATALOG_EMPTY_RETRY_MS = 60000, CATALOG_FAIL_RETRY_MS = 60000;
int workerCacheCount = 1, operationCacheCount = 1, wifiSlot = 0;
const char WIFI_SSID[] = "test";
const char offlineSnapshotRevision[] = "test";
int binds = 0, syncs = 0, offlineSyncs = 0, catalogs = 0, heartbeats = 0, otaSchedules = 0;
bool wifiExtraNetworks() { return extraWifi; }
int8_t pickKnownNetwork(int16_t) { return -1; }
namespace mfwifi { constexpr int8_t SLOT_COUNT = 8; int8_t nextConfiguredNetwork(const bool*, int) { return 1; } }
void wifiUsableSlots(bool* configured) { for (int k = 0; k < mfwifi::SLOT_COUNT; ++k) configured[k] = k < 2; }
const char* wifiSlotSsid(int) { return "test2"; }
void wifiBeginSlot(int slot) { wifiSlot = slot; }
void esp_task_wdt_reset() {}
void recordServerResult(bool, bool, int, const char*) {}
void drawReady(int) {}
void setUi(UiState state) { uiState = state; }
bool bindKiosk() { ++binds; now += 20; return false; }
bool hasPendingTransaction() { return pending; }
void syncPendingTransaction(bool) { ++syncs; now += 30; }
uint16_t countPendingOfflineEvents() { return queueCount; }
bool syncOneOfflineEvent() { ++offlineSyncs; now += 40; return false; }
uint32_t esp_random() { return 0; }
void compactEventLogIfNeeded() { assert(false); }
bool refreshCatalogFromMes(String&, uint16_t&, uint16_t&) { ++catalogs; now += 15000; return true; }
// #50: PSRAM boards only START the background catalog job inside the turn.
bool catalogBusy = false;
bool catalogJobBusy() { return catalogBusy; }
bool psramFound() { return true; }
bool startCatalogRefreshAsync(String& message) { ++catalogs; catalogBusy = true; now += 3; message = "queued"; return true; }
bool canSendHeartbeat() { return true; }
void sendHeartbeat() { ++heartbeats; lastHeartbeatAt = now; now += 25; }
void scheduleOtaCheck() { ++otaSchedules; }
void serviceWifiPreferredNetwork() {}
// Same-SSID roam / DHCP-retry hooks (covered by test_wifi_roam_firmware.py).
bool wifiScanBusy() { return false; }
bool wifiNoIpScanPending() { return false; }
void wifiNoteLinkDown() {}
void wifiNoteLinkUp() {}
bool wifiServiceNoIpScan() { return false; }
void wifiReconnectTick() { WiFi.reconnect(); }
static mfbackground::Turn backgroundTurn;
"""

SCENARIOS = r"""
int main(int argc, char** argv) {
 assert(argc == 2);
 const std::string scenario = argv[1];
 if (scenario == "catalog") {
  lastCatalogAutoRefreshAt = 0;
  backgroundTurn.beginLoop(); maintainConnection();
  assert(catalogs == 1 && heartbeats == 0 && otaSchedules == 0);
  // Starting the background job costs milliseconds, not the 15 s refresh.
  assert(backgroundTurn.maxMs() == 3);
  assert(!tryStartBackgroundWork(mfbackground::Work::TELEMETRY));
  // The next input-service turn can run the previously due heartbeat.
  backgroundTurn.beginLoop(); maintainConnection();
  assert(catalogs == 1 && heartbeats == 1);
  assert(backgroundTurn.lastMs() == 25 && backgroundTurn.maxMs() == 25);
  // While the job is busy no second catalog start is attempted.
  lastCatalogAutoRefreshAt = 0; lastCatalogAutoAttemptAt = 0;
  backgroundTurn.beginLoop(); maintainConnection(); assert(catalogs == 1);
 } else if (scenario == "bind") {
  rt.bound = false; ScannerSerial.bytes = 1;
  backgroundTurn.beginLoop(); maintainConnection();
  assert(binds == 0 && !backgroundTurn.used());
  // Same timestamp: a rejected dispatch must not consume the 15s bind retry.
  ScannerSerial.bytes = 0;
  backgroundTurn.beginLoop(); maintainConnection(); assert(binds == 1);
 } else if (scenario == "pending") {
  pending = true; otaCheckTaskRunning = true;
  backgroundTurn.beginLoop(); maintainConnection();
  assert(syncs == 0 && lastPendingRetryAt == 0);
  otaCheckTaskRunning = false;
  backgroundTurn.beginLoop(); maintainConnection();
  assert(syncs == 1 && lastPendingRetryAt == 100000 && heartbeats == 0);
  backgroundTurn.beginLoop(); maintainConnection();
  assert(syncs == 1 && heartbeats == 1 && !rt.online);
 } else if (scenario == "offline") {
  queueCount = 1; keypadCandidatePair = 0;
  backgroundTurn.beginLoop(); maintainConnection();
  assert(offlineSyncs == 0 && offlineSyncFailures == 0);
  assert(lastOfflineSyncAt == 0 && offlineNextSyncAt == 0);
  // A keypad fault sentinel must not permanently suppress retries.
  keypadCandidatePair = -2;
  backgroundTurn.beginLoop(); maintainConnection();
  assert(offlineSyncs == 1 && offlineSyncFailures == 1);
  assert(lastOfflineSyncAt == 100000 && offlineNextSyncAt > now);
  backgroundTurn.beginLoop(); maintainConnection();
  assert(offlineSyncs == 1 && heartbeats == 1 && queueCount == 1 && !rt.online);
 } else if (scenario == "scan") {
  WiFi.connected = false; extraWifi = true;
  backgroundTurn.beginLoop(); maintainConnection(); // start grace period
  now += 60000; keypadEmittedPair = 1;
  backgroundTurn.beginLoop(); maintainConnection();
  assert(WiFi.scans == 0 && !backgroundTurn.used());
  keypadEmittedPair = -1;
  backgroundTurn.beginLoop(); maintainConnection();
  assert(WiFi.scans == 1 && backgroundTurn.lastMs() == 2000);
 } else { assert(false); }
}
"""

@pytest.fixture(scope="module")
def scheduler_binary(tmp_path_factory):
    directory = tmp_path_factory.mktemp("background-dispatch")
    harness = directory / "scheduler.cpp"
    start = SOURCE.index("static bool tryStartBackgroundWork(")
    end = SOURCE.index("// Arduino setup/loop", start)
    harness.write_text(STUBS + function(SOURCE, "static void noteOtaLinkReady()") + SOURCE[start:end] + SCENARIOS)
    binary = directory / "scheduler"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    "-I", str(ROOT / "esp"), str(harness), "-o", str(binary)], check=True)
    return binary

@pytest.mark.parametrize("scenario", ["catalog", "bind", "pending", "offline", "scan"])
def test_firmware_dispatch(scheduler_binary, scenario):
    subprocess.run([str(scheduler_binary), scenario], check=True)


def test_loop_services_input_before_shared_background_budget():
    loop = SOURCE[SOURCE.index("void loop() {"):]
    assert loop.index("backgroundTurn.beginLoop();") < loop.index("readScannerCommands();")
    assert loop.index("readScannerCommands();") < loop.index("maintainConnection();")
    production = loop[loop.index("serviceKioskSleep();"):]
    assert production.index("serviceKeypad();") < production.index("maintainConnection();")
    telemetry = loop[loop.index("// Background telemetry"):loop.index("drawTopClock();")]
    assert telemetry.index("tryStartBackgroundWork(mfbackground::Work::TELEMETRY)") < telemetry.index("serviceActionEventQueue();")
    assert "BackgroundWorkTiming timing;" in telemetry
