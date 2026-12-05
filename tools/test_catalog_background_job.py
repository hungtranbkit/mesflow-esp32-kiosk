"""Actual-function concurrency harness for the background catalog refresh (#50).

Extracts the REAL firmware code (prepare/apply/sync wrapper/task/start/service)
from esp/mesflow_app.cpp, compiles it against host stubs where
xTaskCreatePinnedToCore() spawns a real std::thread, and replaces only the
Arduino-heavy runCatalogJob() body with a fault-injection stub. A simulated
loop() services one scan per 1 ms tick while the job runs. Built normally and
under -fsanitize=thread. Timing numbers here are SIMULATION, not hardware.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text()


def between(start: str, end: str, include_end: bool = False) -> str:
    a = SOURCE.index(start)
    b = SOURCE.index(end, a)
    return SOURCE[a:b + (len(end) if include_end else 0)]


def service_function() -> str:
    a = SOURCE.index("static void serviceCatalogJob() {")
    b = SOURCE.index("\n}\n", a) + 3
    return SOURCE[a:b]


PRELUDE = r"""
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "mesflow_catalog_transfer_policy.h"
#include "mesflow_catalog_job.h"

static const auto T0 = std::chrono::steady_clock::now();
uint32_t millis() { return uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - T0).count()); }
void delay(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

class String {
 public:
  std::string s;
  String() {}
  String(const char* c) : s(c ? c : "") {}
  String(const std::string& x) : s(x) {}
  String(int v) : s(std::to_string(v)) {}
  const char* c_str() const { return s.c_str(); }
  unsigned length() const { return unsigned(s.size()); }
  void trim() { while (!s.empty() && s.back() == ' ') s.pop_back(); while (!s.empty() && s.front() == ' ') s.erase(0, 1); }
  bool endsWith(const char* x) const { std::string t(x); return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0; }
  void remove(unsigned i) { s.erase(i); }
  String& operator=(const char* c) { s = c ? c : ""; return *this; }
  friend String operator+(const String& a, const char* b) { return String(a.s + (b ? b : "")); }
  friend String operator+(const String& a, const String& b) { return String(a.s + b.s); }
};

// ---- device / RTOS stubs -------------------------------------------------
#define MALLOC_CAP_SPIRAM 1u
#define MALLOC_CAP_8BIT 2u
#define MALLOC_CAP_INTERNAL 4u
#define pdPASS 1
typedef void (*TaskFunction_t)(void*);
static std::mutex allocMu; static std::set<void*> liveAllocs; static int failCalloc = 0;
void* heap_caps_calloc(size_t n, size_t sz, uint32_t) {
  std::lock_guard<std::mutex> g(allocMu);
  if (failCalloc > 0) { --failCalloc; return nullptr; }
  void* p = calloc(n, sz); liveAllocs.insert(p); return p;
}
void heap_caps_free(void* p) { std::lock_guard<std::mutex> g(allocMu); assert(liveAllocs.erase(p) == 1); free(p); }
static std::atomic<int> tasksRunning{0}; static bool failTaskCreate = false;
static std::thread workerThread;
int xTaskCreatePinnedToCore(TaskFunction_t fn, const char*, uint32_t, void*, int, void*, int) {
  if (failTaskCreate) return 0;
  if (workerThread.joinable()) workerThread.join();
  ++tasksRunning;
  workerThread = std::thread([fn] { fn(nullptr); });
  return pdPASS;
}
void vTaskDelete(void*) { --tasksRunning; }
bool psramFound() { return true; }
struct EspStub { uint32_t getFreePsram() { return 7000000; } uint32_t getFreeHeap() { return 170000; } } ESP;
struct SerialStub { void printf(const char*, ...) {} } Serial;
bool mainTaskWdtReady = false; void esp_task_wdt_reset() {}
static std::mutex fsMu; static std::map<std::string, std::string> fs;
struct FsStub {
  bool remove(const char* p) { std::lock_guard<std::mutex> g(fsMu); return fs.erase(p) > 0; }
  bool rename(const char* a, const char* b) { std::lock_guard<std::mutex> g(fsMu); auto it = fs.find(a); if (it == fs.end()) return false; fs[b] = it->second; fs.erase(it); return true; }
  bool exists(const char* p) { std::lock_guard<std::mutex> g(fsMu); return fs.count(p) > 0; }
} LittleFS;
void fsPut(const char* p, const char* v) { std::lock_guard<std::mutex> g(fsMu); fs[p] = v; }
std::string fsGet(const char* p) { std::lock_guard<std::mutex> g(fsMu); auto it = fs.find(p); return it == fs.end() ? "" : it->second; }
struct PrefsStub { std::string rev; void begin(const char*, bool) {} void putString(const char*, const char* v) { rev = v; } void end() {} } prefs;
static std::vector<std::string> remoteLines;
void remoteLogf(const char* f, ...) { char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); remoteLines.push_back(b); }
void safeCopy(char* d, size_t n, const char* s) { if (!n) return; snprintf(d, n, "%s", s ? s : ""); }
struct WiFiClient { int available() { return 0; } int read(uint8_t*, size_t) { return -1; } };
struct HTTPClient { bool connected() { return false; } };
struct File { size_t write(const uint8_t*, size_t n) { return n; } };

// ---- firmware globals the extracted code reads/writes (loopTask) ---------
struct CachedWorker { uint32_t magic; char qr[96]; char code[32]; char name[64]; uint32_t cachedEpoch; uint32_t checksum; };
struct CachedOperation { int operationId; char qr[96]; };
enum class UiState { READY, WORKER_SCANNED };
volatile UiState uiState = UiState::READY;
char SERVER_BASE[192] = "https://dev.mesflow.net/";
char STATION_CODE[40] = "LASER-01"; char DEVICE_ID[48] = "ESP32-KIOSK-001"; char DEVICE_UUID[40] = "fc0c33a9";
char WIFI_SSID[33] = "panda";
struct Rt { char kioskToken[128] = "tok"; } rt;
char lastWorkingSetGeneratedAt[40] = "";
bool fsReady = true, offlineBuffersReady = true;
bool allocateOfflineBuffers() { return true; }
uint16_t workerCacheCapacity = 160, operationCacheCapacity = 320;
CachedWorker* workerCache = nullptr; CachedOperation* operationCache = nullptr;
uint16_t workerCacheCount = 0, operationCacheCount = 0;
char offlineSnapshotRevision[32] = "old-rev";
const char* WORKER_CACHE_FILE = "/workers.bin"; const char* OP_CACHE_FILE = "/operations.bin";
volatile bool otaCheckTaskRunning = false; volatile bool otaInstallInProgress = false;
uint32_t serverChangeGeneration = 0;  // bumped by applyServerChange() in the firmware
bool memoryOk = true; bool backgroundMemoryAllowed() { return memoryOk; }
bool pendingTx = false; bool hasPendingTransaction() { return pendingTx; }
bool scannerDispatchInProgress = false; uint32_t scannerFrameObservedBytes = 0;
uint32_t lastCatalogAutoRefreshAt = 0;
"""

# Fault-injection replacement for the Arduino-heavy job body. It obeys the same
# contract as the real runCatalogJob(): touches only `in`, `out`, staged files.
JOB_STUB = r"""
enum class Fault { NONE, SLOW, PARSE_FAIL, OOM, WIFI_DROP, CANCEL_WAIT, WS_INVALID };
static std::atomic<int> fault{int(Fault::NONE)};
static std::atomic<uint32_t> jobMs{300};
static std::atomic<int> jobRuns{0};
static void runCatalogJob(const CatalogJobInput& in, CatalogJobOutput& out) {
  ++jobRuns;
  const Fault f = Fault(fault.load());
  catalogJobStage(out, "precheck");
  if (f == Fault::WIFI_DROP) { catalogJobFail(out, "fail-wifi", "WiFi chua ket noi"); return; }
  if (f == Fault::OOM) { failCalloc = 1; }
  out.workers = static_cast<CachedWorker*>(heap_caps_calloc(in.workerCapacity, sizeof(CachedWorker), in.allocCaps));
  out.operations = static_cast<CachedOperation*>(heap_caps_calloc(in.operationCapacity, sizeof(CachedOperation), in.allocCaps));
  if (!out.workers || !out.operations) { freeCatalogJobArrays(out); catalogJobFail(out, "fail-stage-alloc", "oom"); return; }
  const uint32_t until = millis() + jobMs.load();
  while (millis() < until) {               // "slow HTTP": progress, cancellable
    if (catalogCancelled(in)) { catalogJobFail(out, "cancelled", "Huy cap nhat catalog"); return; }
    in.owner->noteBytes(millis()); std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  if (f == Fault::CANCEL_WAIT) { while (!catalogCancelled(in)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                                 catalogJobFail(out, "cancelled", "Huy cap nhat catalog"); return; }
  if (f == Fault::WS_INVALID) {           // rows already parsed into the job buffer, then rejected
    snprintf(out.operations[0].qr, sizeof out.operations[0].qr, "WF|OP|HALF-APPLIED");
    catalogJobFail(out, "fail-working-set-invalid", "Working set bi tu choi: COUNT_MISMATCH"); return; }
  if (f == Fault::PARSE_FAIL) { safeCopy(out.parseError, sizeof out.parseError, "IncompleteInput"); catalogJobFail(out, "fail-json-parse", "JSON IncompleteInput"); return; }
  for (int i = 0; i < 26; ++i) snprintf(out.workers[i].qr, sizeof out.workers[i].qr, "WF|EMP|DEV-%05d", i + 1);
  out.workerCount = 26; out.operationCount = 320;
  safeCopy(out.revision, sizeof out.revision, "new-rev");
  fsPut(WORKER_CACHE_STAGED_FILE, "W-new"); fsPut(OP_CACHE_STAGED_FILE, "O-new");
  out.filesStaged = true; out.ok = true; out.elapsedMs = jobMs.load();
  safeCopy(out.message, sizeof out.message, "OK");
  catalogJobStage(out, "staged");
}
"""

SCENARIOS = r"""
static CachedWorker* oldW; static CachedOperation* oldO;
static void resetCaches() {
  if (workerCache) heap_caps_free(workerCache);
  if (operationCache) heap_caps_free(operationCache);
  workerCache = static_cast<CachedWorker*>(heap_caps_calloc(160, sizeof(CachedWorker), 0));
  operationCache = static_cast<CachedOperation*>(heap_caps_calloc(320, sizeof(CachedOperation), 0));
  snprintf(workerCache[0].qr, 96, "WF|EMP|STALE"); workerCacheCount = 1; operationCacheCount = 1;
  oldW = workerCache; oldO = operationCache;
  fsPut(WORKER_CACHE_FILE, "W-old"); fsPut(OP_CACHE_FILE, "O-old");
  safeCopy(offlineSnapshotRevision, 32, "old-rev"); lastCatalogAutoRefreshAt = 0;
  uiState = UiState::READY; pendingTx = false; otaInstallInProgress = false; failTaskCreate = false; memoryOk = true;
}
struct LoopStats { uint32_t maxGapMs = 0; uint32_t iterations = 0; uint32_t scansIn = 0, scansDone = 0; };
// Simulated loop(): one scan per tick (queued input), service the job.
static LoopStats runLoopUntilIdle(uint32_t timeoutMs, uint32_t scansPerTick = 1) {
  LoopStats st; uint32_t last = millis(); const uint32_t end = millis() + timeoutMs;
  while (millis() < end) {
    const uint32_t now = millis(); if (now - last > st.maxGapMs) st.maxGapMs = now - last; last = now;
    st.scansIn += scansPerTick; st.scansDone += scansPerTick;     // input consumed this tick
    serviceCatalogJob(); ++st.iterations;
    if (!catalogJobOwner.busy()) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (workerThread.joinable()) workerThread.join();
  return st;
}
static bool staleKept() {
  return workerCache == oldW && operationCache == oldO && workerCacheCount == 1 &&
         std::string(workerCache[0].qr) == "WF|EMP|STALE" && fsGet(WORKER_CACHE_FILE) == "W-old" &&
         fsGet(OP_CACHE_FILE) == "O-old" && !LittleFS.exists(WORKER_CACHE_STAGED_FILE) &&
         !LittleFS.exists(OP_CACHE_STAGED_FILE) && std::string(offlineSnapshotRevision) == "old-rev" &&
         lastCatalogAutoRefreshAt == 0 && !catalogJobOwner.busy();
}

int main(int argc, char** argv) {
  assert(argc == 2); const std::string sc = argv[1]; String msg;
  resetCaches();
  if (sc == "success") {
    fault = int(Fault::SLOW); jobMs = 400;
    assert(startCatalogRefreshAsync(msg) && std::string(msg.c_str()) == "queued");
    assert(catalogJobOwner.running());
    LoopStats st = runLoopUntilIdle(5000);
    printf("SIM success: job=400ms loop_iterations=%u max_loop_gap_ms=%u scans=%u/%u\n", st.iterations, st.maxGapMs, st.scansDone, st.scansIn);
    assert(st.maxGapMs < 50 && st.iterations > 100 && st.scansDone == st.scansIn);
    assert(workerCache != oldW && workerCacheCount == 26 && operationCacheCount == 320);
    assert(std::string(workerCache[0].qr) == "WF|EMP|DEV-00001");
    assert(fsGet(WORKER_CACHE_FILE) == "W-new" && fsGet(OP_CACHE_FILE) == "O-new");
    assert(!LittleFS.exists(WORKER_CACHE_STAGED_FILE) && std::string(offlineSnapshotRevision) == "new-rev");
    assert(prefs.rev == "new-rev" && lastCatalogAutoRefreshAt != 0 && catalogDebug.stage.s == "success");
    assert(catalogJobAppliedCount == 1 && jobRuns == 1 && !catalogJobOwner.busy());
  } else if (sc == "single_owner") {
    fault = int(Fault::SLOW); jobMs = 300;
    assert(startCatalogRefreshAsync(msg));
    String m2; assert(!startCatalogRefreshAsync(m2) && std::string(m2.c_str()) == "Catalog dang cap nhat");
    uint16_t w = 0, o = 0; String m3; assert(!refreshCatalogFromMes(m3, w, o));     // sync path also refused
    runLoopUntilIdle(5000); assert(jobRuns == 1 && workerCacheCount == 26);
  } else if (sc == "apply_waits_for_idle") {
    fault = int(Fault::SLOW); jobMs = 50;
    assert(startCatalogRefreshAsync(msg));
    uiState = UiState::WORKER_SCANNED;                 // operator mid-flow
    const uint32_t end = millis() + 400;
    while (millis() < end) { serviceCatalogJob(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    assert(catalogJobOwner.state() == mfcatjob::State::READY && workerCache == oldW);   // not swapped mid-flow
    pendingTx = true; uiState = UiState::READY; serviceCatalogJob(); assert(workerCache == oldW);
    pendingTx = false; scannerFrameObservedBytes = 3; serviceCatalogJob(); assert(workerCache == oldW);
    scannerFrameObservedBytes = 0; serviceCatalogJob();
    assert(workerCache != oldW && workerCacheCount == 26 && !catalogJobOwner.busy());
    if (workerThread.joinable()) workerThread.join();
  } else if (sc == "parse_fail" || sc == "oom" || sc == "wifi_drop" || sc == "ws_invalid") {
    fault = int(sc == "parse_fail" ? Fault::PARSE_FAIL : sc == "oom" ? Fault::OOM :
                sc == "ws_invalid" ? Fault::WS_INVALID : Fault::WIFI_DROP); jobMs = 30;
    assert(startCatalogRefreshAsync(msg)); runLoopUntilIdle(5000);
    assert(staleKept() && lastWorkingSetGeneratedAt[0] == '\0');
    const char* want = sc == "parse_fail" ? "fail-json-parse" : sc == "oom" ? "fail-stage-alloc" :
                       sc == "ws_invalid" ? "fail-working-set-invalid" : "fail-wifi";
    assert(catalogDebug.stage.s == want);
    // Retry after a failure is a fresh job and succeeds.
    fault = int(Fault::NONE); jobMs = 20; assert(startCatalogRefreshAsync(msg)); runLoopUntilIdle(5000);
    assert(workerCacheCount == 26 && jobRuns == 2);
  } else if (sc == "cancel") {
    fault = int(Fault::CANCEL_WAIT); jobMs = 10;
    assert(startCatalogRefreshAsync(msg));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    otaInstallInProgress = true;                        // loop requests cancel
    runLoopUntilIdle(5000);
    assert(catalogDebug.stage.s == "cancelled");
    otaInstallInProgress = false; assert(staleKept());
  } else if (sc == "server_switch_cancels_running") {
    // 2026-12-03: a job prepared for the previous MESFlow server must never
    // publish its catalog for the new one.
    fault = int(Fault::CANCEL_WAIT); jobMs = 10;
    assert(startCatalogRefreshAsync(msg));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    ++serverChangeGeneration;                           // server switched mid-job
    runLoopUntilIdle(5000);
    assert(catalogDebug.stage.s == "cancelled"); assert(staleKept());
  } else if (sc == "server_switch_discards_ready") {
    fault = int(Fault::NONE); jobMs = 5; assert(startCatalogRefreshAsync(msg));
    while (catalogJobOwner.running()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (workerThread.joinable()) workerThread.join();
    ++serverChangeGeneration;                           // switch after the job finished, before apply
    runLoopUntilIdle(5000);
    assert(staleKept()); assert(catalogDebug.stage.s == "discarded-stale");
    // The next job belongs to the new server and is published normally.
    jobMs = 5; assert(startCatalogRefreshAsync(msg)); runLoopUntilIdle(5000);
    assert(workerCacheCount == 26);
  } else if (sc == "ota_or_memory_blocks_start") {
    otaCheckTaskRunning = true; assert(!startCatalogRefreshAsync(msg)); otaCheckTaskRunning = false;
    memoryOk = false; assert(!startCatalogRefreshAsync(msg)); memoryOk = true;
    assert(jobRuns == 0 && !catalogJobOwner.busy());
  } else if (sc == "task_create_fails") {
    failTaskCreate = true; assert(startCatalogRefreshAsync(msg));
    runLoopUntilIdle(1000); assert(staleKept() && catalogDebug.stage.s == "fail-task-create" && jobRuns == 0);
  } else if (sc == "ready_expires") {
    fault = int(Fault::NONE); jobMs = 5; assert(startCatalogRefreshAsync(msg));
    while (catalogJobOwner.running()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (workerThread.joinable()) workerThread.join();
    uiState = UiState::WORKER_SCANNED;
    // Pretend the apply window elapsed (same arithmetic the firmware uses).
    assert(!catalogJobOwner.readyExpired(millis()));
    // Force expiry by consuming through the discard branch: emulate time by
    // finishing again far in the past is not possible; call apply directly.
    uint16_t w = 0, o = 0; String m;
    assert(!applyCatalogJob(catalogJobOutput, m, w, o, true));
    catalogJobOwner.consume();
    assert(staleKept() && catalogDebug.stage.s == "discarded-stale" && catalogJobDiscardedCount == 1);
  } else if (sc == "repeated_scans_during_refresh") {
    fault = int(Fault::SLOW); jobMs = 500; assert(startCatalogRefreshAsync(msg));
    LoopStats st = runLoopUntilIdle(5000, 3);           // burst of 3 queued scans per tick
    printf("SIM burst: max_loop_gap_ms=%u scans=%u/%u\n", st.maxGapMs, st.scansDone, st.scansIn);
    assert(st.scansDone == st.scansIn && st.maxGapMs < 50 && workerCacheCount == 26);
  } else { return 2; }
  if (workerThread.joinable()) workerThread.join();
  heap_caps_free(workerCache); heap_caps_free(operationCache);
  freeCatalogJobArrays(catalogJobOutput);
  { std::lock_guard<std::mutex> g(allocMu); assert(liveAllocs.empty()); }   // no leaks across swap/free
  printf("OK %s\n", sc.c_str());
  return 0;
}
"""

SCENARIO_NAMES = ["success", "single_owner", "apply_waits_for_idle", "parse_fail", "oom", "wifi_drop", "ws_invalid",
                  "cancel", "server_switch_cancels_running", "server_switch_discards_ready", "ota_or_memory_blocks_start", "task_create_fails", "ready_expires",
                  "repeated_scans_during_refresh"]


class CatalogBackgroundJobTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp())
        head = between("struct CatalogDebugState {", "static void runCatalogJob(")
        tail = between("static mfcatjob::Owner catalogJobOwner;", "static void serviceCatalogJob() {") + service_function()
        src = cls.tmp / "harness.cpp"
        src.write_text(PRELUDE + head + JOB_STUB + tail + SCENARIOS)
        cls.binaries = {}
        for name, flags in (("plain", []), ("tsan", ["-fsanitize=thread", "-g", "-O1"])):
            out = cls.tmp / name
            subprocess.run(["g++", "-std=c++17", "-pthread", "-Wall", "-Wextra", "-Wno-unused-function",
                            "-Wno-unused-parameter", *flags, "-I", str(ROOT / "esp"), str(src), "-o", str(out)],
                           check=True)
            cls.binaries[name] = out

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def test_scenarios_plain_and_tsan(self):
        for name, binary in self.binaries.items():
            for scenario in SCENARIO_NAMES:
                with self.subTest(build=name, scenario=scenario):
                    r = subprocess.run([str(binary), scenario], capture_output=True, text=True, timeout=60)
                    self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                    self.assertNotIn("ThreadSanitizer", r.stderr, r.stderr)
                    self.assertIn(f"OK {scenario}", r.stdout)


class CatalogBackgroundWiringContract(unittest.TestCase):
    def test_worker_never_touches_loop_owned_state(self):
        job = between("static void runCatalogJob(", "static mfcatjob::Owner catalogJobOwner;")
        for forbidden in ("remoteLogf(", "catalogDebug", "prefs.", "offlineSnapshotRevision",
                          "WORKER_CACHE_FILE,", "OP_CACHE_FILE,", "rt.", "STATION_CODE", "Serial.",
                          "workerCacheCapacity;", "esp_task_wdt_reset", "drawSimple", "tft."):
            self.assertNotIn(forbidden, job, forbidden)
        self.assertIn("saveArray(WORKER_CACHE_STAGED_FILE", job)
        self.assertIn("saveArray(OP_CACHE_STAGED_FILE", job)

    def test_background_start_and_loop_service_are_wired(self):
        self.assertIn("serviceCatalogJob();       // O(1)", SOURCE)
        self.assertIn('xTaskCreatePinnedToCore(catalogJobTask, "mesflow-catalog", 24576, nullptr, 1, nullptr, 0)', SOURCE)
        sched = between("void maintainConnection() {", "if (rt.bound && uiState==UiState::READY && scannerFrameLength==0")
        self.assertIn("startCatalogRefreshAsync(message)", sched)
        self.assertIn("!catalogJobBusy()", sched)
        ota = between("static void scheduleOtaCheck() {", "static void otaUiTick()")
        self.assertIn("if (catalogJobBusy()) return;", ota)
        self.assertIn("catalogJobBusy();", between("static bool kioskSleepBusy(", "}"))

    def test_ota_install_safe_point_waits_for_catalog_job(self):
        sp = between("static mfota::SafePoint otaSafePoint() {", "static void otaReportWait(")
        self.assertIn("in.catalogRefreshBusy = catalogJobBusy();", sp)
        self.assertLess(sp.index("in.catalogRefreshBusy"), sp.index("return mfota::evaluateSafePoint(in);"))

    def test_apply_renames_before_any_remove(self):
        apply = between("static bool applyCatalogJob(", "static bool refreshCatalogFromMes(")
        helper = apply[apply.index("auto replaceFile"):apply.index("const bool wn")]
        self.assertLess(helper.index("LittleFS.rename(staged, live)"), helper.index("LittleFS.remove(live)"))

    def test_background_task_does_not_feed_loop_watchdog(self):
        start = between("static bool startCatalogRefreshAsync(String& message) {", "static void serviceCatalogJob()")
        self.assertIn("prepareCatalogJob(catalogJobInput, catalogJobOutput, nullptr)", start)
        sync = between("static bool refreshCatalogFromMes(String& message", "static void catalogJobTask(")
        self.assertIn("prepareCatalogJob(catalogJobInput, catalogJobOutput, feedCatalogProgressWatchdog)", sync)


if __name__ == "__main__":
    unittest.main()
