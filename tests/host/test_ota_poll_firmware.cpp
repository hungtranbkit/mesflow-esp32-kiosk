// Execute production poll, scheduler, worker cleanup and reconnect reset code.
#include <cstdint>
#include <initializer_list>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <map>
#include <variant>
#include <mutex>
#include "mesflow_sleep_ota_gate.h"
#include "mesflow_setup_entry_policy.h"
#include "mesflow_qr_diag.h"
#define assert(c) do { if (!(c)) { std::fprintf(stderr, "BEHAVIOR ASSERTION: %s line %d\n", #c, __LINE__); std::_Exit(77); } } while (false)
struct DynamicJsonDocument {
  using Value=std::variant<bool,long,std::string>;
  std::map<std::string,Value> values;
  explicit DynamicJsonDocument(size_t) {}
  struct Slot {
    Value& value;
    bool operator|(bool fallback) { auto p=std::get_if<bool>(&value); return p ? *p : fallback; }
    long operator|(long fallback) { auto p=std::get_if<long>(&value); return p ? *p : fallback; }
    int operator|(int fallback) { return static_cast<int>(*this | static_cast<long>(fallback)); }
    const char* operator|(const char* fallback) { auto p=std::get_if<std::string>(&value); return p ? p->c_str() : fallback; }
  };
  Slot operator[](const char* key) { return {values[key]}; }
};
uint32_t now=100000;
uint32_t millis() { return now; }
uint32_t epoch=1800000000;
constexpr uint32_t MIN_VALID_EPOCH=1700000000;
uint32_t currentEpoch() { return epoch; }
struct { bool bound=true, online=true; int lastHttpStatus=200; } rt;
constexpr int WL_CONNECTED=3, pdPASS=1;
struct { bool connected=true; int status() { return connected ? WL_CONNECTED : 0; } } WiFi;
struct { template<class... T> void printf(const char*,T...) {} void println(const char*) {} } Serial;
struct { int bytes=0; int available() { return bytes; } } ScannerSerial;
enum class UiState { READY, BUSY };
UiState uiState=UiState::READY;
bool safeDegradedMode=false, memoryAllowed=true;
int scannerFrameLength=0;
uint32_t lastUserActionAt=0;
bool backgroundMemoryAllowed() { return memoryAllowed; }
bool catalogBusy=false;
bool catalogJobBusy() { return catalogBusy; }  // #50 background catalog job
// Operator menus / setup entry: the OTA check must not start under them.
bool recoveryMenuActive=false, recoveryInfoActive=false, maintenanceMode=false;
bool setupPortalActive=false, wifiSetupHoldActive=false;
mfsetup::Deferred setupEntryDeferred;
mfqrdiag::Screen qrDiagScreen;
std::string agent="https://agent.example";
const char* otaAgentBase() { return agent.c_str(); }
const char MESFLOW_ROOT_CA_PEM[]="test-ca";
const char DEVICE_UUID[]="uuid-test", DEVICE_ID[]="kiosk-test";
const char FW_VERSION[]="5.6.17", FW_BUILD_ID[]="build-test", HW_MODEL[]="ES3C28P", HW_PROFILE[]="profile-test";
uint32_t lastOtaCheckAt=0;
bool otaCheckSucceeded=false, otaAvailableWaitingIdle=false, otaLinkReady=false;
volatile bool otaCheckTaskRunning=false;
uint8_t otaCheckFailures=0;
// Pull cadence constants from source as well, so accidental changes fail below.
#include "ota_cadence.h"
std::mutex otaSleepMux;
unsigned lockDepth=0, locks=0;
void portENTER_CRITICAL(std::mutex* lock) { lock->lock(); assert(lockDepth++==0); ++locks; }
void portEXIT_CRITICAL(std::mutex* lock) { assert(--lockDepth==0); lock->unlock(); }
mfks::OtaSleepGate otaSleepGate;
bool otaBootReportPending=false, suppressNetworkUiErrors=false, otaForce=false, otaAllowDowngrade=false;
char otaRunningArtifact[40]="running-test", otaClaimId[40]="", otaTargetProfile[80]="";
char otaFirmwareId[40]="", otaTargetVersion[40]="", otaTargetBuild[40]="";
char otaDownloadUrl[384]="", otaExpectedSha256[65]="";
long otaTargetId=0;
size_t otaExpectedSize=0;
uint32_t otaAvailableSince=0;
void safeCopy(char* dest,size_t size,const char* value) { std::snprintf(dest,size,"%s",value); }
unsigned bootConfirms=0, installs=0, events=0, gets=0;
void confirmPendingOtaBoot() { ++bootConfirms; }
bool performOtaUpdate() { assert(otaSleepGate.ota && otaCheckTaskRunning); ++installs; return false; }
bool otaEvent(const char*,const char*,const char*) { ++events; return true; }
void reconnectForTest();
bool getOk=true, updateAvailable=false, reconnectDuringGet=false, wrongProfile=false;
bool httpGetJson(const char* path,DynamicJsonDocument& response,bool auth,void* filter,const char* base,bool track) {
  assert(otaSleepGate.ota && otaCheckTaskRunning && lockDepth==0);
  assert(auth && !filter && !track && std::string(base)==agent);
  assert(std::string(path).find("hardware_profile=profile-test")!=std::string::npos);
  ++gets;
  if (reconnectDuringGet) { otaLinkReady=false; reconnectForTest(); }
  now+=25;
  response.values["update_available"]=updateAvailable;
  response.values["hardware_model"]=std::string(HW_MODEL);
  response.values["hardware_profile"]=std::string(wrongProfile ? "wrong" : HW_PROFILE);
  response.values["target_id"]=42L;
  response.values["claim_id"]=std::string("claim-test");
  response.values["version"]=std::string("6.0.0");
  return getOk;
}
void (*pendingTask)(void*)=nullptr;
unsigned taskCreates=0, taskDeletes=0;
bool createOk=true;
int xTaskCreatePinnedToCore(void (*task)(void*),const char*,unsigned stack,void*,int priority,void*,int core) {
  assert(otaSleepGate.ota && otaCheckTaskRunning && lockDepth==0);
  assert(stack==24576 && priority==1 && core==0);
  ++taskCreates; if (!createOk) return 0; pendingTask=task; return pdPASS;
}
void vTaskDelete(void*) { assert(!otaSleepGate.ota && !otaCheckTaskRunning && lockDepth==0); ++taskDeletes; }
#include "ota_functions.h"
void reset() {
  assert(lockDepth==0); otaSleepGate={}; otaCheckTaskRunning=false;
  lastOtaCheckAt=0; otaCheckSucceeded=otaAvailableWaitingIdle=otaLinkReady=false;
  otaCheckFailures=0; otaAvailableSince=0; otaTargetId=0;
  now=100000; epoch=1800000000; rt.bound=rt.online=WiFi.connected=true;
  getOk=createOk=memoryAllowed=true; updateAvailable=reconnectDuringGet=wrongProfile=false;
  safeDegradedMode=otaBootReportPending=false; uiState=UiState::READY;
  scannerFrameLength=ScannerSerial.bytes=0; lastUserActionAt=0;
  gets=taskCreates=taskDeletes=bootConfirms=installs=events=0; pendingTask=nullptr;
}
int main() {
  assert(OTA_CHECK_INTERVAL_MS==12000 && OTA_RETRY_INTERVAL_MS==25000);
  // #50: never start a second background TLS client while the catalog job runs.
  { reset(); catalogBusy=true; scheduleOtaCheck(); assert(taskCreates==0 && !otaSleepGate.ota);
    catalogBusy=false; scheduleOtaCheck(); assert(taskCreates==1); }
  // Settings (recovery/maintenance menu, '*' hold, setup portal or a waiting
  // Wi-Fi entry) defers the passive check: option 3 never meets a held gate.
  for (bool* flag : {&recoveryMenuActive, &recoveryInfoActive, &maintenanceMode,
                     &setupPortalActive, &wifiSetupHoldActive, &setupEntryDeferred.active,
                     &qrDiagScreen.active}) {
    reset(); *flag=true; lastUserActionAt=now-10000; scheduleOtaCheck(); assert(taskCreates==0 && !otaSleepGate.ota);
    *flag=false; scheduleOtaCheck(); assert(taskCreates==1);
  }
  // A menu left open without input stops deferring after 5 min (no starvation);
  // the setup portal / a waiting entry always defer.
  { reset(); recoveryMenuActive=true; lastUserActionAt=now;
    now+=mfsetup::MENU_OTA_DEFER_MAX_MS-1; scheduleOtaCheck(); assert(taskCreates==0);
    ++now; scheduleOtaCheck(); assert(taskCreates==1); releaseOtaCheck(); recoveryMenuActive=false; }
  { reset(); setupEntryDeferred.active=true; lastUserActionAt=now; now+=60UL*60UL*1000UL;
    scheduleOtaCheck(); assert(taskCreates==0); setupEntryDeferred.active=false; }
  // Reconnect consumes the edge while a reservation is held, without touching
  // an in-flight result or its successful/retry cadence after completion.
  for (bool success : {false,true}) {
    reset(); otaCheckSucceeded=success; otaAvailableWaitingIdle=true;
    scheduleOtaCheck(); assert(taskCreates==1 && otaSleepGate.ota);
    lastOtaCheckAt=now; otaCheckFailures=3;
    const unsigned beforeLocks=locks;
    reconnectForTest();
    assert(locks>beforeLocks && otaLinkReady && lastOtaCheckAt==now);
    assert(otaCheckSucceeded==success && otaAvailableWaitingIdle && otaCheckFailures==3);
    scheduleOtaCheck(); assert(taskCreates==1);
    getOk=success; reconnectDuringGet=true;
    // Make this owned poll due; test mutation must not bypass the owner gate.
    lastOtaCheckAt=0; pendingTask(nullptr);
    assert(taskDeletes==1 && !otaSleepGate.ota && !otaCheckTaskRunning);
    assert(otaCheckSucceeded==success && otaLinkReady);
    const uint32_t completedAt=lastOtaCheckAt;
    reconnectForTest(); assert(lastOtaCheckAt==completedAt);
    scheduleOtaCheck(); assert(taskCreates==1);
    const uint32_t interval=success ? 12000 : otaRetryIntervalMs();
    now=completedAt+interval-1; scheduleOtaCheck(); assert(taskCreates==1);
    ++now; scheduleOtaCheck(); assert(taskCreates==2);
    releaseOtaCheck();
  }
  // Reservation itself is authoritative, including the pre-task window.
  reset(); assert(reserveOtaCheck()); otaCheckTaskRunning=false;
  lastOtaCheckAt=77; otaCheckSucceeded=true; otaAvailableWaitingIdle=true;
  reconnectForTest(); assert(lastOtaCheckAt==77 && otaCheckSucceeded && otaAvailableWaitingIdle);
  lastOtaCheckAt=0; assert(!reserveOtaCheck()); releaseOtaCheck();
  // Link-ready without an owner resets once, even immediately after completion.
  reset(); lastOtaCheckAt=now; otaCheckSucceeded=otaAvailableWaitingIdle=true;
  reconnectForTest(); assert(lastOtaCheckAt==0 && !otaCheckSucceeded && !otaAvailableWaitingIdle);
  lastOtaCheckAt=88; reconnectForTest(); assert(lastOtaCheckAt==88);
  // Every failed launch returns ownership; sleep/setup exclusion is retained.
  reset(); createOk=false; scheduleOtaCheck();
  assert(taskCreates==1 && !otaSleepGate.ota && !otaCheckTaskRunning && lastOtaCheckAt==0);
  assert(otaSleepGate.beginSleep()); scheduleOtaCheck(); assert(taskCreates==1); otaSleepGate.endSleep();
  assert(otaSleepGate.beginSetup()); scheduleOtaCheck(); assert(taskCreates==1); otaSleepGate.endSetup();
  createOk=true; scheduleOtaCheck(); assert(taskCreates==2); releaseOtaCheck();
  // Worker early returns release reservation without consuming a poll interval.
  reset(); epoch=0; scheduleOtaCheck(); pendingTask(nullptr);
  assert(!otaSleepGate.ota && !otaCheckTaskRunning && gets==0 && lastOtaCheckAt==0);
  reset(); scheduleOtaCheck(); WiFi.connected=false; pendingTask(nullptr);
  assert(!otaSleepGate.ota && !otaCheckTaskRunning && gets==0 && lastOtaCheckAt==0);
  // Authenticated scoped GET, waiting availability, boot ACK and profile gates.
  reset(); otaBootReportPending=true; updateAvailable=true; reconnectDuringGet=true;
  scheduleOtaCheck(); pendingTask(nullptr);
  assert(bootConfirms==1 && installs==1 && otaAvailableWaitingIdle && otaTargetId==42);
  assert(otaAvailableSince!=0 && otaCheckSucceeded && otaLinkReady && !suppressNetworkUiErrors);
  scheduleOtaCheck(); assert(taskCreates==1);
  reset(); updateAvailable=true; wrongProfile=true; scheduleOtaCheck(); pendingTask(nullptr);
  assert(events==1 && installs==0 && !otaSleepGate.ota);
  for (int gate=0;gate<7;++gate) {
    reset();
    switch(gate) {
      case 0: safeDegradedMode=true; break;
      case 1: uiState=UiState::BUSY; break;
      case 2: scannerFrameLength=1; break;
      case 3: ScannerSerial.bytes=1; break;
      case 4: lastUserActionAt=now; break;
      case 5: rt.bound=false; break;
      case 6: memoryAllowed=false; break;
    }
    scheduleOtaCheck(); assert(taskCreates==0 && !otaSleepGate.ota);
  }
  std::puts("OTA poll ownership, reconnect interleavings, cadence and gates: PASS");
}
