"""Execute the REAL server-switch code of esp/mesflow_app.cpp under fault injection (#60, #57).

The firmware functions are extracted verbatim and compiled against a model
of NVS (Preferences) and LittleFS in which any single mutating call can fail
or be followed by a power cut. After each schedule the test boots: it runs
the real recoverServerSwitchAtBoot() and checks that NVS and the files are
EXACTLY the old state or EXACTLY the new state. It also checks that the
maintenance HTTP status says what is actually durable (#57), and that the RAM
never runs ahead of NVS. Built mutations prove the harness catches each
safeguard being removed.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text(encoding="utf-8")


def block(source: str, signature: str) -> str:
    """Definition starting at `signature` up to its matching brace (+ ';' for types)."""
    start = source.index(signature)
    i = source.index("{", start)
    depth = 0
    for j in range(i, len(source)):
        depth += {"{": 1, "}": -1}.get(source[j], 0)
        if depth == 0:
            end = j + 1
            if source[end:end + 1] == ";":
                end += 1
            return source[start:end] + "\n"
    raise AssertionError(signature)


def line(source: str, prefix: str) -> str:
    m = re.search(r"^" + re.escape(prefix) + r".*$", source, re.M)
    assert m, prefix
    return m.group(0) + "\n"


def extract(source: str) -> str:
    parts = [line(source, p) for p in (
        "const char* WORKER_CACHE_FILE", "const char* OP_CACHE_FILE", "const char* SESSION_FILE",
        "const char* EVENT_LOG_FILE", "const char* EVENT_LOG_TMP_FILE", "const char* EVENT_LOG_BAK_FILE",
        "constexpr char ACTION_QUEUE_PATH[]", "constexpr char ACTION_QUEUE_TMP_PATH[]",
        "constexpr char ACTION_QUEUE_BAK_PATH[]",
        "static const char* CATALOG_TEMP_PATH", "static const char* WORKER_CACHE_STAGED_FILE",
        "static const char* OP_CACHE_STAGED_FILE", "static const char* EVENT_LOG_PREV_ORIGIN_FILE",
        "static const char* EVENT_LOG_PREV_ORIGIN_BAK_FILE", "static const char* ACTION_QUEUE_QUARANTINE_PATH")]
    parts.append(block(source, "enum class SwitchStatus : uint8_t {"))
    for sig in (
        "static bool putVerifiedString(Preferences& p, const char* key, const char* value) {",
        "static bool removeIfPresent(const char* path) {",
        "static bool moveAside(const char* from, const char* to) {",
        "static bool purgeCatalogCacheFiles() {",
        "static bool quarantineTelemetryQueue() {",
        "static bool purgeOriginBoundLocalData() {",
        "struct NvsSwitchStore {",
        "static void readStoredCredentials(mfswitch::CredentialSlots& c) {",
        "static bool unsentBusinessRecords() {",
        "static void enterServerSwitchFailClosed(const char* state) {",
        "static const char* switchStatusName(SwitchStatus s) {",
        "static bool switchStatusReboots(SwitchStatus s) {",
        "static void adoptSwitchedRuntime(",
        "static SwitchStatus commitServerSwitch(",
        "static void migrateInsecureServerUrlAtBoot() {",
        "static void recoverServerSwitchAtBoot() {",
        "static bool stampDataOrigin() {",
        "static void applyDataOriginPolicyAtBoot() {",
        "static void handleMaintenanceApiUrl() {",
    ):
        parts.append(block(source, sig))
    return "".join(parts)


PRELUDE = r'''
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "mesflow_ota_policy.h"
#include "mesflow_server_switch.h"

// ---------------------------------------------------------------- Arduino-ish
struct String {
  std::string s;
  String() {}
  String(const char* c) : s(c ? c : "") {}
  String(const std::string& x) : s(x) {}
  const char* c_str() const { return s.c_str(); }
  size_t length() const { return s.size(); }
  void trim() { size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
                s = a == std::string::npos ? "" : s.substr(a, b - a + 1); }
  bool operator==(const char* o) const { return s == (o ? o : ""); }
  bool operator==(const String& o) const { return s == o.s; }
  bool operator!=(const char* o) const { return !(*this == o); }
  String operator+(const char* o) const { return String(s + (o ? o : "")); }
  String operator+(const String& o) const { return String(s + o.s); }
};
struct SerialStub { void println(const char*) {} void printf(const char*, ...) {} } Serial;
struct PowerCut {};
struct Reboot {};
struct EspStub { void restart() { throw Reboot{}; } } ESP;
void delay(unsigned) {}
unsigned long millis() { return 1000; }
void safeCopy(char* d, size_t n, const char* s) { std::snprintf(d, n, "%s", s ? s : ""); }

// ---------------------------------------------------------------- fault model
static int mutOps = 0, failAt = -1, failFrom = -1, cutAfter = -1;
static bool mutFails() { const int n = mutOps++; return n == failAt || (failFrom >= 0 && n >= failFrom); }
static void afterMut() { if (mutOps - 1 == cutAfter) throw PowerCut{}; }

static std::map<std::string, std::map<std::string, std::string>> nvs;   // ns -> key -> tagged value
struct Preferences {
  std::string ns; bool open = false;
  bool begin(const char* n, bool readOnly) {
    if (readOnly && !nvs.count(n)) return false;
    ns = n; open = true; nvs[ns]; return true;
  }
  void end() { open = false; }
  size_t putString(const char* k, const char* v) {
    if (mutFails()) return 0;
    nvs[ns][k] = std::string("s") + v; afterMut(); return std::strlen(v);
  }
  size_t putString(const char* k, const String& v) { return putString(k, v.c_str()); }
  String getString(const char* k, const char* d) {
    auto it = nvs[ns].find(k);
    return it == nvs[ns].end() || it->second[0] != 's' ? String(d) : String(it->second.substr(1));
  }
  bool isKey(const char* k) { return nvs[ns].count(k) > 0; }
  bool remove(const char* k) {
    if (mutFails()) return false;
    nvs[ns].erase(k); afterMut(); return true;
  }
  size_t putBytes(const char* k, const void* p, size_t n) {
    if (mutFails()) return 0;
    nvs[ns][k] = std::string("b") + std::string(static_cast<const char*>(p), n); afterMut(); return n;
  }
  size_t getBytesLength(const char* k) { auto it = nvs[ns].find(k); return it == nvs[ns].end() ? 0 : it->second.size() - 1; }
  size_t getBytes(const char* k, void* p, size_t n) {
    auto it = nvs[ns].find(k);
    if (it == nvs[ns].end() || it->second.size() - 1 != n) return 0;
    std::memcpy(p, it->second.data() + 1, n); return n;
  }
  size_t putUChar(const char* k, uint8_t v) {
    if (mutFails()) return 0;
    nvs[ns][k] = std::string("u") + static_cast<char>(v); afterMut(); return 1;
  }
  uint8_t getUChar(const char* k, uint8_t d) {
    auto it = nvs[ns].find(k);
    return it == nvs[ns].end() || it->second[0] != 'u' ? d : static_cast<uint8_t>(it->second[1]);
  }
};

struct FsStub {
  std::map<std::string, std::string> files;
  bool mountOk = true;
  bool begin(bool) { return mountOk; }
  bool exists(const char* p) { return files.count(p) > 0; }
  bool remove(const char* p) { if (mutFails()) return false; files.erase(p); afterMut(); return true; }
  bool rename(const char* a, const char* b) {
    if (mutFails() || !files.count(a)) return false;
    files[b] = files[a]; files.erase(a); afterMut(); return true;
  }
} LittleFS;

// ---------------------------------------------------------------- JSON stub
struct DeserializationError { bool bad; explicit operator bool() const { return bad; } };
struct DynamicJsonDocument {
  std::map<std::string, std::string> v;
  explicit DynamicJsonDocument(size_t) {}
  struct Ref {
    DynamicJsonDocument& d; std::string k;
    String operator|(const char* def) const { auto it = d.v.find(k); return it == d.v.end() ? String(def) : String(it->second); }
    Ref& operator=(bool b) { d.v[k] = b ? "true" : "false"; return *this; }
    Ref& operator=(const char* s) { d.v[k] = std::string("\"") + s + "\""; return *this; }
    Ref& operator=(const String& s) { return *this = s.c_str(); }
    Ref& operator=(std::nullptr_t) { d.v[k] = "null"; return *this; }
  };
  Ref operator[](const char* k) { return Ref{*this, k}; }
};
static DeserializationError deserializeJson(DynamicJsonDocument& d, const String& body) {
  // flat {"k":"v",...} only: enough for the maintenance request
  const std::string& s = body.s;
  size_t i = s.find('{');
  if (i == std::string::npos) return {true};
  while (true) {
    size_t a = s.find('"', i); if (a == std::string::npos) break;
    size_t b = s.find('"', a + 1); size_t c = s.find('"', b + 1); size_t e = s.find('"', c + 1);
    if (b == std::string::npos || c == std::string::npos || e == std::string::npos) return {true};
    d.v[s.substr(a + 1, b - a - 1)] = s.substr(c + 1, e - c - 1); i = e + 1;
  }
  return {false};
}
static void serializeJson(DynamicJsonDocument& d, String& out) {
  std::string o = "{"; bool first = true;
  for (auto& kv : d.v) { if (!first) o += ","; first = false; o += "\"" + kv.first + "\":" + kv.second; }
  out = String(o + "}");
}
struct WebStub {
  String body; int status = 0; String sent;
  String arg(const char*) { return body; }
  void send(int code, const char*, const char* b) { status = code; sent = String(b); }
  void send(int code, const char* t, const String& b) { send(code, t, b.c_str()); }
} maintenanceWeb;

// ---------------------------------------------------------------- kiosk state
char SERVER_BASE[192] = "", OTA_AGENT_BASE[192] = "", OTA_AGENT_ORIGIN[192] = "", DATA_ORIGIN[192] = "";
char STATION_CODE[40] = "LASER-01";
struct { char kioskToken[128] = ""; bool bound = false; char lastError[64] = ""; } rt;
static mfota::AgentSource otaAgentSource = mfota::AgentSource::NONE;
bool dataOriginQuarantined = false, serverSwitchFailClosed = false;
const char* serverSwitchRecoveryState = "NONE";
uint32_t serverChangeGeneration = 0, lastOtaCheckAt = 5;
bool otaCheckSucceeded = true, otaAvailableWaitingIdle = true, otaCheckTaskRunning = false, otaInstallInProgress = false;
bool maintenanceMode = true; unsigned long lastMaintenanceActivityAt = 0;
bool enrollmentPending = true; char enrollmentCode[7] = "123456";
struct { int n = 0; void numbered() { ++n; } } identityDisplayChanges;
int selectionsCleared = 0; void clearRuntimeSelection() { ++selectionsCleared; }
bool catalogBusy = false; static bool catalogJobBusy() { return catalogBusy; }
bool pendingTx = false; bool hasPendingTransaction() { return pendingTx; }
uint16_t pendingEvents = 0; uint16_t countPendingOfflineEvents() { return pendingEvents; }
static bool hasServerConfig() { return mfswitch::serverUrlAcceptable(SERVER_BASE); }
uint16_t workerCacheCount = 0, operationCacheCount = 0, offlineSessionCount = 0;
int openOps = 0; void clearOpenOps() { openOps = 0; }
bool pendingOfflineCountCacheValid = true;
bool fsReady = true, offlineBuffersReady = true;
char offlineSnapshotRevision[32] = "rev-dev";
uint32_t lastCatalogAutoRefreshAt = 0, lastCatalogAutoAttemptAt = 0;
'''

TESTS = r'''
static int fails = 0;
#define EXPECT(c, m) do { if (!(c)) { ++fails; std::printf("FAIL %s (line %d)\n", m, __LINE__); } } while (0)

typedef std::map<std::string, std::map<std::string, std::string>> Nvs;
typedef std::map<std::string, std::string> Files;

static const char* DEV = "https://dev.mesflow.net";
static const char* PROD = "https://mesflow.net:443";

static void seedDevBoundWithProdSpare() {
  nvs.clear(); LittleFS.files.clear(); LittleFS.mountOk = true;
  mutOps = 0; failAt = failFrom = cutAfter = -1;
  auto put = [](const char* ns, const char* k, const char* v) { nvs[ns][k] = std::string("s") + v; };
  put("mesflow", "token", "DEVTOKEN"); put("mesflow", "token_srv", DEV); put("mesflow", "station", "LASER-01");
  put("mesflow", "alt_srv", PROD); put("mesflow", "alt_token", "PRODTOKEN"); put("mesflow", "alt_station", "LASER-01");
  put("mesflow", "snap_rev", "rev-dev");
  put("mesflow_cfg", "server", DEV); put("mesflow_cfg", "ota_agent", "https://dev.mesflow.net/agent");
  put("mesflow_cfg", "data_origin", DEV); put("mesflow_cfg", "station", "LASER-01");
  nvs["mf_ota"]["agent_src"] = std::string("u") + static_cast<char>(3);
  for (const char* f : {"/workers.bin", "/operations.bin", "/offline_sessions.bin", "/offline_events.log",
                        "/kiosk_action_queue.jsonl", "/catalog_debug.tmp"})
    LittleFS.files[f] = std::string("DEV:") + f;
  safeCopy(SERVER_BASE, 192, DEV); safeCopy(OTA_AGENT_BASE, 192, "https://dev.mesflow.net/agent");
  OTA_AGENT_ORIGIN[0] = 0; safeCopy(DATA_ORIGIN, 192, DEV); safeCopy(STATION_CODE, 40, "LASER-01");
  safeCopy(rt.kioskToken, 128, "DEVTOKEN"); rt.bound = true; rt.lastError[0] = 0;
  otaAgentSource = mfota::AgentSource::MANUAL;
  dataOriginQuarantined = false; serverSwitchFailClosed = false; serverSwitchRecoveryState = "NONE";
  serverChangeGeneration = 4; catalogBusy = false; pendingTx = false; pendingEvents = 0;
  fsReady = true; offlineBuffersReady = true;
  otaCheckTaskRunning = otaInstallInProgress = false;
  workerCacheCount = 26; operationCacheCount = 320; offlineSessionCount = 1; openOps = 2;
  lastCatalogAutoRefreshAt = 900; lastCatalogAutoAttemptAt = 950;
  maintenanceWeb.status = 0; maintenanceWeb.sent = String("");
}

static int post(const char* server, const char* agent) {
  maintenanceWeb.body = String(std::string("{\"server_url\":\"") + server + "\",\"ota_agent_url\":\"" + agent + "\"}");
  handleMaintenanceApiUrl();
  return maintenanceWeb.status;
}

static void bootRecover() {   // what setup() does first, with RAM lost
  OTA_AGENT_BASE[0] = 0; rt.kioskToken[0] = 0; rt.bound = false;
  serverSwitchFailClosed = false; serverSwitchRecoveryState = "NONE";
  recoverServerSwitchAtBoot();
}

static void expectRamUnchangedOnDev(const char* what) {
  EXPECT(!std::strcmp(SERVER_BASE, DEV) && !std::strcmp(rt.kioskToken, "DEVTOKEN") && rt.bound, what);
  EXPECT(!std::strcmp(OTA_AGENT_BASE, "https://dev.mesflow.net/agent") && serverChangeGeneration == 4, what);
  EXPECT(workerCacheCount == 26 && operationCacheCount == 320, what);
}

static Nvs OLD_NVS, NEW_NVS; static Files OLD_FILES, NEW_FILES;
// An opened-but-empty namespace is not state (NVS creates it on first open).
static Nvs norm(Nvs v) { for (auto it = v.begin(); it != v.end();) it = it->second.empty() ? v.erase(it) : std::next(it); return v; }
#define SAME_NVS(a, b) (norm(a) == norm(b))

static void incidentRequestRefused() {
  seedDevBoundWithProdSpare();
  const Nvs before = nvs; const Files fb = LittleFS.files;
  EXPECT(post(PROD, "https://dev.mesflow.net/agent") == 409, "incident pairing must be refused (409)");
  EXPECT(SAME_NVS(nvs, before) && LittleFS.files == fb && mutOps == 0, "refusal changed storage");
  expectRamUnchangedOnDev("refusal changed RAM");
  EXPECT(post("http://mesflow.net", "") == 400, "public plain-HTTP server must be refused");
  EXPECT(SAME_NVS(nvs, before) && mutOps == 0, "plain-HTTP refusal changed storage");
}

static void cleanSwitch() {
  seedDevBoundWithProdSpare();
  OLD_NVS = nvs; OLD_FILES = LittleFS.files;
  EXPECT(post(PROD, "") == 200, "clean switch must return 200");
  EXPECT(maintenanceWeb.sent.s.find("\"outcome\":\"APPLIED\"") != std::string::npos, "outcome APPLIED");
  NEW_NVS = nvs; NEW_FILES = LittleFS.files;
  auto s = [](const char* ns, const char* k) { auto it = nvs[ns].find(k); return it == nvs[ns].end() ? std::string("<none>") : it->second.substr(1); };
  EXPECT(s("mesflow_cfg", "server") == PROD && s("mesflow_cfg", "data_origin") == PROD, "server/data origin");
  EXPECT(s("mesflow", "token") == "PRODTOKEN" && s("mesflow", "token_srv") == PROD, "restored credential pair");
  EXPECT(s("mesflow", "alt_token") == "DEVTOKEN" && s("mesflow", "alt_srv") == DEV, "DEV credential stashed");
  EXPECT(s("mesflow_cfg", "ota_agent") == "<none>" && s("mesflow_cfg", "agent_origin") == "<none>", "old Agent dropped");
  EXPECT(nvs["mf_ota"]["agent_src"] == std::string("u") + static_cast<char>(0), "agent source NONE");
  EXPECT(!nvs["mf_switch"].count("journal"), "journal removed");
  EXPECT(s("mesflow", "snap_rev") == "<none>", "snapshot revision of the old server dropped");
  for (const char* f : {"/workers.bin", "/operations.bin", "/offline_sessions.bin", "/catalog_debug.tmp",
                        "/offline_events.log", "/kiosk_action_queue.jsonl"})
    EXPECT(!LittleFS.files.count(f), (std::string("old-origin file left live: ") + f).c_str());
  EXPECT(LittleFS.files["/kiosk_action_queue.prev_origin.jsonl"] == "DEV:/kiosk_action_queue.jsonl", "telemetry quarantined, not sent");
  EXPECT(LittleFS.files["/offline_events.prev_origin.log"] == "DEV:/offline_events.log", "journal archived, not deleted");
  // RAM follows NVS
  EXPECT(!std::strcmp(SERVER_BASE, PROD) && !std::strcmp(rt.kioskToken, "PRODTOKEN") && rt.bound, "RAM server/token");
  EXPECT(!OTA_AGENT_BASE[0] && otaAgentSource == mfota::AgentSource::NONE, "RAM Agent dropped");
  EXPECT(!*mfota::effectiveAgentBase(OTA_AGENT_BASE, otaAgentSource, SERVER_BASE, OTA_AGENT_ORIGIN), "no effective Agent");
  EXPECT(serverChangeGeneration == 5, "generation bumped (old catalog job discarded)");
  EXPECT(lastCatalogAutoRefreshAt == 0 && lastCatalogAutoAttemptAt == 0, "new server's catalog due immediately");
  EXPECT(workerCacheCount == 0 && operationCacheCount == 0 && offlineSessionCount == 0 && openOps == 0, "RAM cache purged");
  EXPECT(!std::strcmp(DATA_ORIGIN, PROD) && !serverSwitchFailClosed && !enrollmentPending, "origin/flags");
}

static void powerCutSweep() {
  int n = 0, completedRuns = 0;
  for (;; ++n) {
    seedDevBoundWithProdSpare();
    cutAfter = n;
    bool cut = false;
    try { post(PROD, ""); } catch (const PowerCut&) { cut = true; }
    cutAfter = -1;
    if (!cut) { ++completedRuns; break; }
    bootRecover();
    const bool isOld = SAME_NVS(nvs, OLD_NVS) && LittleFS.files == OLD_FILES;
    const bool isNew = SAME_NVS(nvs, NEW_NVS) && LittleFS.files == NEW_FILES;
    char m[96]; std::snprintf(m, sizeof m, "power cut after op %d: state is neither old nor new", n);
    EXPECT(isOld || isNew, m);
    EXPECT(!serverSwitchFailClosed, "recovery after power cut must complete");
  }
  std::printf("power-cut schedules: %d\n", n);
  EXPECT(n >= 15, "sweep too short: the switch must journal, purge and apply");
}

static void failureSweep() {
  for (int n = 0; ; ++n) {
    seedDevBoundWithProdSpare();
    failAt = n;
    bool rebooted = false; int status = 0;
    try { status = post(PROD, ""); } catch (const Reboot&) { rebooted = true; status = maintenanceWeb.status; }
    failAt = -1;
    char m[120];
    if (status == 200) {
      // 200 is only true if the durable state IS the new state (a failed
      // write of a value that was already stored verifies by read-back).
      std::snprintf(m, sizeof m, "200 after failed write %d but state is not the new state", n);
      EXPECT(SAME_NVS(nvs, NEW_NVS) && LittleFS.files == NEW_FILES, m);
      if (mutOps <= n) break;      // the failure was never reached: sweep done
      continue;
    }
    if (n == 0) {
      std::snprintf(m, sizeof m, "op %d: journal write failed must be 500 NOT_COMMITTED, got %d", n, status);
      EXPECT(status == 500 && !rebooted, m);
      EXPECT(maintenanceWeb.sent.s.find("\"changed\":false") != std::string::npos, "500 must say nothing changed");
      EXPECT(SAME_NVS(nvs, OLD_NVS) && LittleFS.files == OLD_FILES, "NOT_COMMITTED changed storage");
      expectRamUnchangedOnDev("NOT_COMMITTED changed RAM");
      continue;
    }
    std::snprintf(m, sizeof m, "op %d: post-commit failure must be 503 + reboot, got %d", n, status);
    EXPECT(status == 503 && rebooted, m);
    EXPECT(maintenanceWeb.sent.s.find("\"changed\":true") != std::string::npos, "503 must say committed");
    EXPECT(serverSwitchFailClosed && !rt.kioskToken[0] && !rt.bound && !OTA_AGENT_BASE[0], "RAM must fail closed until reboot");
    bootRecover();
    EXPECT(SAME_NVS(nvs, NEW_NVS) && LittleFS.files == NEW_FILES, "boot must complete the committed switch");
  }
}

static void deadStorageFailsClosed() {
  seedDevBoundWithProdSpare();
  failFrom = 1;
  try { post(PROD, ""); } catch (const Reboot&) {}
  bootRecover();                       // storage still dead
  EXPECT(serverSwitchFailClosed && !std::strcmp(serverSwitchRecoveryState, "FAILED"), "dead NVS must fail closed");
  failFrom = -1;
  bootRecover();
  EXPECT(!serverSwitchFailClosed && SAME_NVS(nvs, NEW_NVS), "recovers once storage works");
  // corrupt journal at rest
  seedDevBoundWithProdSpare();
  failFrom = 1;
  try { post(PROD, ""); } catch (const Reboot&) {}
  failFrom = -1;
  nvs["mf_switch"]["journal"][40] ^= 0x10;
  bootRecover();
  EXPECT(serverSwitchFailClosed && !std::strcmp(serverSwitchRecoveryState, "CORRUPT"), "corrupt journal must fail closed");
  EXPECT(nvs["mesflow_cfg"]["server"] == std::string("s") + DEV, "corrupt journal must not be applied");
}

static void busyAndInFlight() {
  seedDevBoundWithProdSpare(); pendingEvents = 2;
  EXPECT(post(PROD, "") == 409 && nvs["mesflow_cfg"]["server"] == std::string("s") + DEV, "unsent events must refuse");
  seedDevBoundWithProdSpare(); pendingTx = true;
  EXPECT(post(PROD, "") == 409 && mutOps == 0, "pending transaction must refuse");
  // no PSRAM buffers: the journal cannot be counted, so an existing log counts as unsent
  seedDevBoundWithProdSpare(); offlineBuffersReady = false;
  EXPECT(post(PROD, "") == 409 && mutOps == 0, "uncountable journal must refuse");
  seedDevBoundWithProdSpare(); catalogBusy = true;
  EXPECT(post(PROD, "") == 409 && mutOps == 0, "running catalog job must refuse");
  seedDevBoundWithProdSpare(); otaCheckTaskRunning = true;
  EXPECT(post(PROD, "") == 409 && mutOps == 0, "running OTA check must refuse");
  // quarantine exit: unsent DEV events while on PROD may go back to DEV, unpurged
  seedDevBoundWithProdSpare();
  safeCopy(SERVER_BASE, 192, PROD); nvs["mesflow_cfg"]["server"] = std::string("s") + PROD;
  dataOriginQuarantined = true; pendingEvents = 3; rt.kioskToken[0] = 0; rt.bound = false;
  EXPECT(post(DEV, "") == 200, "switch back to the data's own server allowed");
  EXPECT(!dataOriginQuarantined && LittleFS.files.count("/offline_events.log"), "unsent journal kept, quarantine ended");
}

static void bootOriginPolicy() {
  // unknown origin (first boot of this firmware): catalog dropped, sessions/journal kept
  seedDevBoundWithProdSpare(); nvs["mesflow_cfg"].erase("data_origin"); DATA_ORIGIN[0] = 0;
  applyDataOriginPolicyAtBoot();
  EXPECT(!LittleFS.files.count("/workers.bin") && LittleFS.files.count("/offline_sessions.bin") &&
         LittleFS.files.count("/offline_events.log") && !std::strcmp(DATA_ORIGIN, DEV), "STAMP_PURGE_CATALOG");
  // another server's data, nothing unsent: purged
  seedDevBoundWithProdSpare(); safeCopy(SERVER_BASE, 192, PROD);
  applyDataOriginPolicyAtBoot();
  EXPECT(!LittleFS.files.count("/workers.bin") && !LittleFS.files.count("/kiosk_action_queue.jsonl") &&
         !std::strcmp(DATA_ORIGIN, PROD) && !dataOriginQuarantined, "PURGE_ALL");
  // another server's data WITH unsent records: quarantined, never sent
  seedDevBoundWithProdSpare(); safeCopy(SERVER_BASE, 192, PROD); pendingEvents = 1;
  applyDataOriginPolicyAtBoot();
  EXPECT(dataOriginQuarantined && LittleFS.files.count("/offline_events.log") && workerCacheCount == 0 &&
         !LittleFS.files.count("/kiosk_action_queue.jsonl") && !std::strcmp(DATA_ORIGIN, DEV), "QUARANTINE");
}


// ------------------------------------------------ #63 review blocker 1
static const char* HDEV = "http://dev.mesflow.net";
// A kiosk of older firmware: public http:// stored everywhere; the token was
// not loaded at boot (URL unacceptable), so RAM is unbound.
static void seedHttpDev(bool prodSpare, bool legacyOrigin) {
  seedDevBoundWithProdSpare();
  auto put = [](const char* ns, const char* k, const char* v) { nvs[ns][k] = std::string("s") + v; };
  put("mesflow", "token_srv", HDEV); put("mesflow_cfg", "server", HDEV);
  if (legacyOrigin) { nvs["mesflow_cfg"].erase("data_origin"); DATA_ORIGIN[0] = 0; }
  else { put("mesflow_cfg", "data_origin", HDEV); safeCopy(DATA_ORIGIN, 192, HDEV); }
  if (!prodSpare) { nvs["mesflow"].erase("alt_srv"); nvs["mesflow"].erase("alt_token"); nvs["mesflow"].erase("alt_station"); }
  safeCopy(SERVER_BASE, 192, HDEV); rt.kioskToken[0] = 0; rt.bound = false;
  safeCopy(rt.lastError, 64, "SERVER_URL_INSECURE");
}
static std::string nv(const char* ns, const char* k) { auto it = nvs[ns].find(k); return it == nvs[ns].end() ? std::string("<none>") : it->second.substr(1); }

// Credentials are never lost and never carry another server's label.
static void expectCredentialsIntact(bool prodSpare, const char* what) {
  const std::string t = nv("mesflow", "token"), ts = nv("mesflow", "token_srv");
  EXPECT(t == "DEVTOKEN" && (ts == HDEV || ts == DEV), (std::string("DEV credential lost/mislabelled: ") + what).c_str());
  if (prodSpare) EXPECT(nv("mesflow", "alt_token") == "PRODTOKEN" && nv("mesflow", "alt_srv") == PROD,
                        (std::string("PROD credential lost/mislabelled: ") + what).c_str());
}

static void expectMigrated(bool prodSpare, bool events, const char* what) {
  std::string w(what);
  EXPECT(nv("mesflow_cfg", "server") == DEV && nv("mesflow", "token") == "DEVTOKEN" && nv("mesflow", "token_srv") == DEV,
         ("migration relabels the DEV credential: " + w).c_str());
  EXPECT(nv("mesflow_cfg", "data_origin") == DEV, ("migration relabels the data origin: " + w).c_str());
  if (prodSpare) EXPECT(nv("mesflow", "alt_token") == "PRODTOKEN" && nv("mesflow", "alt_srv") == PROD,
                        ("migration keeps the PROD spare: " + w).c_str());
  EXPECT(nv("mesflow_cfg", "ota_agent") == "https://dev.mesflow.net/agent", ("migration kept Agent: " + w).c_str());
  EXPECT(LittleFS.files.count("/offline_events.log") && LittleFS.files.count("/kiosk_action_queue.jsonl") &&
         LittleFS.files.count("/workers.bin"), ("migration kept queue and cache: " + w).c_str());
  EXPECT(!std::strcmp(SERVER_BASE, DEV) && rt.bound && !std::strcmp(rt.kioskToken, "DEVTOKEN") &&
         !serverSwitchFailClosed && hasServerConfig(), ("migrated kiosk bound over https: " + w).c_str());
  (void)events;
}

static void httpsMigration() {
  // the reviewer's three cases, at boot
  seedHttpDev(true, false); pendingEvents = 2;   // unsent events + PROD spare
  migrateInsecureServerUrlAtBoot();
  expectMigrated(true, true, "events+spare");
  seedHttpDev(true, false);                      // PROD spare only
  migrateInsecureServerUrlAtBoot();
  expectMigrated(true, false, "spare");
  seedHttpDev(false, true);                      // no events, no spare, legacy (empty) data origin
  migrateInsecureServerUrlAtBoot();
  expectMigrated(false, false, "plain");
  // the same correction through maintenance (operator types https://)
  seedHttpDev(true, false); pendingEvents = 2;
  EXPECT(post(DEV, "https://dev.mesflow.net/agent") == 200, "maintenance http->https correction must apply (200)");
  expectMigrated(true, true, "maintenance");
  // a LAN http server is acceptable and is never touched
  seedHttpDev(false, false); safeCopy(SERVER_BASE, 192, "http://192.168.1.10:8000");
  migrateInsecureServerUrlAtBoot();
  EXPECT(mutOps == 0, "LAN http server must not be migrated");

  // power cut after every write of the boot migration: old or migrated, credentials intact
  seedHttpDev(true, false); pendingEvents = 1;
  const Nvs oldN = nvs; const Files oldF = LittleFS.files;
  migrateInsecureServerUrlAtBoot();
  const Nvs newN = nvs; const Files newF = LittleFS.files;
  int n = 0;
  for (;; ++n) {
    seedHttpDev(true, false); pendingEvents = 1; cutAfter = n;
    bool cut = false;
    try { migrateInsecureServerUrlAtBoot(); } catch (const PowerCut&) { cut = true; }
    cutAfter = -1;
    if (!cut) break;
    safeCopy(SERVER_BASE, 192, HDEV); bootRecover();
    EXPECT((SAME_NVS(nvs, oldN) && LittleFS.files == oldF) || (SAME_NVS(nvs, newN) && LittleFS.files == newF),
           "migration power cut: neither old nor migrated");
    expectCredentialsIntact(true, "migration power cut");
  }
  std::printf("migration power-cut schedules: %d\n", n);
  EXPECT(n >= 6, "migration sweep too short");
  // NVS failure at every write: never a credential loss; reboot replays
  for (int f = 0; f < n + 2; ++f) {
    seedHttpDev(true, false); pendingEvents = 1; failAt = f;
    bool rebooted = false;
    try { migrateInsecureServerUrlAtBoot(); } catch (const Reboot&) { rebooted = true; }
    failAt = -1;
    expectCredentialsIntact(true, "migration write failure");
    if (rebooted) { bootRecover(); EXPECT(SAME_NVS(nvs, newN), "migration completes after reboot"); }
    else EXPECT(SAME_NVS(nvs, oldN) || SAME_NVS(nvs, newN), "migration failure: neither old nor migrated");
    if (!rebooted && SAME_NVS(nvs, oldN))
      EXPECT(!hasServerConfig() && !rt.bound && !rt.kioskToken[0], "unmigrated kiosk stays unbound (no insecure use)");
  }
}

// ------------------------------------------------ #63 review blocker 4
// What setup() does after recovery: loadDeviceConfig() + the gated token load.
static void loadConfigLikeBoot() {
  safeCopy(SERVER_BASE, 192, nv("mesflow_cfg", "server") == "<none>" ? "" : nv("mesflow_cfg", "server").c_str());
  safeCopy(DATA_ORIGIN, 192, nv("mesflow_cfg", "data_origin") == "<none>" ? "" : nv("mesflow_cfg", "data_origin").c_str());
  const std::string ag = nv("mesflow_cfg", "ota_agent");
  safeCopy(OTA_AGENT_BASE, 192, ag == "<none>" ? "" : ag.c_str());
  rt.kioskToken[0] = 0; rt.bound = false;
  if (!serverSwitchFailClosed && hasServerConfig() && nv("mesflow", "token") != "<none>" &&
      mfcred::tokenUsableFor(true, nv("mesflow", "token_srv").c_str(), SERVER_BASE)) {
    safeCopy(rt.kioskToken, 128, nv("mesflow", "token").c_str()); rt.bound = true;
  }
}

static void reapplyAfterFailedRecovery() {
  int cuts = 0;
  for (int n = 0; ; ++n) {
    seedDevBoundWithProdSpare(); cutAfter = n;
    bool cut = false;
    try { post(PROD, ""); } catch (const PowerCut&) { cut = true; }
    cutAfter = -1;
    if (!cut) break;
    ++cuts;
    const bool journalPending = nvs["mf_switch"].count("journal") > 0;
    failFrom = mutOps;                                  // storage dead for the boot replay
    bootRecover();
    failFrom = -1;
    loadConfigLikeBoot();
    if (journalPending) EXPECT(serverSwitchFailClosed, "failed replay must fail closed");
    // operator re-applies (back to DEV) while the kiosk is fail-closed / journal pending
    bool rebooted = false; int status = 0;
    try { status = post(DEV, ""); } catch (const Reboot&) { rebooted = true; status = maintenanceWeb.status; }
    char m[160];
    std::snprintf(m, sizeof m, "cut %d: re-apply over an unfinished switch returned %d (must be 503 + reboot)", n, status);
    if (journalPending) {
      EXPECT(status == 503 && rebooted, m);
      EXPECT(maintenanceWeb.sent.s.find("RECOVERED_PREVIOUS_SWITCH") != std::string::npos, "recovered outcome named");
      EXPECT(SAME_NVS(nvs, NEW_NVS), "the earlier switch is completed, never re-planned from half-written slots");
    }
    if (status == 200) EXPECT(!serverSwitchFailClosed, "200 APPLIED while fail-closed");
    if (rebooted) {
      EXPECT(maintenanceWeb.sent.s.find("\"request_applied\":false") != std::string::npos, "recovered: request not applied");
      bootRecover(); loadConfigLikeBoot();
      EXPECT(!serverSwitchFailClosed, "recovered kiosk boots clean");
      try { status = post(DEV, ""); } catch (const Reboot&) { status = -1; }
      EXPECT(status == 200, "second re-apply after the reboot applies");
    }
    // final: on DEV with both credentials, each under its own label
    EXPECT(nv("mesflow", "token") == "DEVTOKEN" && nv("mesflow", "token_srv") == DEV &&
           nv("mesflow", "alt_token") == "PRODTOKEN" && nv("mesflow", "alt_srv") == PROD &&
           nv("mesflow_cfg", "server") == DEV, "credential lost or mislabelled after re-apply");
  }
  std::printf("re-apply schedules: %d\n", cuts);
  // corrupt journal: refused, truthful, nothing touched
  seedDevBoundWithProdSpare(); failFrom = 1;
  try { post(PROD, ""); } catch (const Reboot&) {}
  failFrom = -1; nvs["mf_switch"]["journal"][40] ^= 0x10; bootRecover();
  const Nvs before = nvs; mutOps = 0;
  EXPECT(post(DEV, "") == 503, "corrupt journal: re-apply must be 503");
  EXPECT(maintenanceWeb.sent.s.find("\"outcome\":\"RECOVERY_REQUIRED\"") != std::string::npos &&
         maintenanceWeb.sent.s.find("\"changed\":null") != std::string::npos &&
         maintenanceWeb.sent.s.find("\"fail_closed\":true") != std::string::npos, "corrupt journal: truthful body");
  EXPECT(SAME_NVS(nvs, before) && serverSwitchFailClosed && !rt.kioskToken[0], "corrupt journal: nothing applied, still fail-closed");
  // fail-closed runtime without a journal: never NO_CHANGE 200
  seedDevBoundWithProdSpare(); serverSwitchFailClosed = true; rt.kioskToken[0] = 0; rt.bound = false;
  bool rebooted = false; int status = 0;
  try { status = post(DEV, ""); } catch (const Reboot&) { rebooted = true; status = maintenanceWeb.status; }
  EXPECT(status == 503 && rebooted && mutOps == 0, "fail-closed kiosk must not report 200 (REBOOT_REQUIRED)");
}

// commitServerSwitch itself refuses an unpaired Agent (other callers than the handler)
static void innerPairingCheck() {
  seedDevBoundWithProdSpare();
  String error;
  const SwitchStatus st = commitServerSwitch(String(PROD), true, String("https://dev.mesflow.net/agent"), error);
  EXPECT(st == SwitchStatus::REFUSED && mutOps == 0, "inner pairing check: foreign Agent must be refused");
  const SwitchStatus st2 = commitServerSwitch(String(DEV), true, String("https://dev.mesflow.net:8443/agent"), error);
  EXPECT(st2 == SwitchStatus::REFUSED && mutOps == 0, "inner pairing check: other port must be refused");
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);   // a mutation that aborts still reports what failed
  incidentRequestRefused(); cleanSwitch(); powerCutSweep(); failureSweep();
  deadStorageFailsClosed(); busyAndInFlight(); bootOriginPolicy();
  httpsMigration(); reapplyAfterFailedRecovery(); innerPairingCheck();
  std::printf("%d failures\n", fails);
  return fails ? 1 : 0;
}
'''

MUTATIONS = {
    # each safeguard removed -> a named check must fail
    "journal-purge": ('  bool purgeLocalData() { return purgeOriginBoundLocalData(); }',
                      '  bool purgeLocalData() { return true; }', "old-origin file left live"),
    "telemetry-quarantine": ('  bool ok = moveAside(ACTION_QUEUE_PATH, ACTION_QUEUE_QUARANTINE_PATH);',
                             '  bool ok = true;', "telemetry quarantined"),
    "agent-kept": ('    built &= mfswitch::putOrRemove(j, mfswitch::Ns::CFG, "ota_agent", agent.c_str());',
                   '    built &= mfswitch::putOrRemove(j, mfswitch::Ns::CFG, "ota_agent", OTA_AGENT_BASE);',
                   "old Agent dropped"),
    "busy-ignored": ('  const bool busy = unsentBusinessRecords() && !toDataOrigin;',
                     '  const bool busy = false;', "unsent events must refuse"),
    "inflight-ignored": ('  if (otaCheckTaskRunning || otaInstallInProgress || catalogJobBusy()) {',
                         '  if (false) {', "running catalog job must refuse"),
    "ram-not-fail-closed": ('    enterServerSwitchFailClosed("PENDING_REBOOT");', '',
                            "RAM must fail closed"),
    "status-lies": ('st == SwitchStatus::NOT_COMMITTED ? 500 : 503', 'st == SwitchStatus::NOT_COMMITTED ? 200 : 503',
                    "200 after failed write 0"),
    "recovery-not-fail-closed": ('    serverSwitchFailClosed = true;\n    Serial.printf("[SWITCH] recovery %s',
                                 '    Serial.printf("[SWITCH] recovery %s', "dead NVS must fail closed"),
    "no-generation": ('    serverChangeGeneration = j.generation;  // a catalog job of the old server is never published',
                      '', "generation bumped"),
    "uncountable-journal": ('         (fsReady && !offlineBuffersReady && LittleFS.exists(EVENT_LOG_FILE));',
                            '         false;', "uncountable journal must refuse"),
    "catalog-not-due": ('    lastCatalogAutoRefreshAt = 0; lastCatalogAutoAttemptAt = 0;  // fetch the new server\'s catalog now',
                        '', "new server's catalog due immediately"),
    # #63 review fixes
    "recover-first-gone": ('    if (present) {\n      const mfswitch::Recovery r = mfswitch::recover(pendingStore, pending);',
                           '    if (false) {\n      const mfswitch::Recovery r = mfswitch::recover(pendingStore, pending);',
                           "never re-planned from half-written slots"),
    "fail-closed-no-change": ('    if (serverSwitchFailClosed) {\n      error = "Kiosk',
                              '    if (false) {\n      error = "Kiosk', "fail-closed kiosk must not report 200"),
    "migration-purges": ('serverChanges && !migration && !toDataOrigin);', 'serverChanges && !toDataOrigin);',
                         "migration kept queue and cache"),
    "migration-drops-agent": ('const bool agentChanges = setAgent || (serverChanges && !migration);',
                              'const bool agentChanges = setAgent || serverChanges;', "migration kept Agent"),
    "no-boot-migration": ('  const SwitchStatus st = commitServerSwitch(String(upgraded), false, String(""), error);',
                          '  const SwitchStatus st = SwitchStatus::REFUSED; (void)upgraded;',
                          "migration relabels the DEV credential"),
    "inner-pairing-gone": ('  if (setAgent && !mfota::manualAgentAllowedForServer(agentUrl.c_str(), newServer.c_str())) {',
                           '  if (false) {', "inner pairing check"),
    "status-name-lies": ('    case SwitchStatus::RECOVERY_REQUIRED: return "RECOVERY_REQUIRED";',
                         '    case SwitchStatus::RECOVERY_REQUIRED: return "APPLIED";', "corrupt journal: truthful body"),
    "https-only-gone": ('  return mfswitch::serverUrlAcceptable(value.c_str(), sizeof(SERVER_BASE));',
                        '  return value.length() > 0;', "public plain-HTTP server must be refused"),
}


def run(source: str):
    validate = ""
    if "static bool validServerBase(const String& value) {" in source:
        validate = block(source, "static bool validServerBase(const String& value) {")
    with tempfile.TemporaryDirectory(prefix="server-switch-fw-") as d:
        d = Path(d)
        (d / "harness.cpp").write_text(PRELUDE + validate + extract(source) + TESTS, encoding="utf-8")
        exe = d / "t"
        c = subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                            "-I", str(ROOT / "esp"), str(d / "harness.cpp"), "-o", str(exe)],
                           capture_output=True, text=True)
        if c.returncode:
            raise AssertionError("harness compile failed:\n" + c.stderr[-3000:])
        return subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)


class ServerSwitchFirmware(unittest.TestCase):
    def test_real_switch_under_fault_injection(self):
        r = run(SOURCE)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("0 failures", r.stdout)
        self.assertIn("power-cut schedules:", r.stdout)

    def test_every_safeguard_is_load_bearing(self):
        for name, (old, new, expect) in MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(SOURCE.count(old), 1, name)
                r = run(SOURCE.replace(old, new))
                self.assertNotEqual(r.returncode, 0, f"{name} survived:\n{r.stdout}")
                self.assertIn(expect, r.stdout, name)


if __name__ == "__main__":
    unittest.main()
