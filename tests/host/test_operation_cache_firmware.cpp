// Compiled by tools/test_operation_cache_firmware.py against extracted REAL
// firmware functions; only hardware/storage/UI boundaries are replaced.
#include <cassert>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include "mesflow_operation_cache.h"
#include "mesflow_scanner_qr_policy.h"
#include "b06_types.h"
static_assert(sizeof(OfflineSession) == 548, "v1 session ABI changed");
static_assert(sizeof(OfflineLogRecord) == 480, "v1 event ABI changed");

std::map<std::string, std::vector<uint8_t>> disk;
struct File {
  std::vector<uint8_t>* data = nullptr; size_t pos = 0;
  explicit operator bool() const { return data != nullptr; }
  size_t read(uint8_t* dst, size_t size) {
    const size_t n = std::min(size, data->size() - pos);
    std::memcpy(dst, data->data() + pos, n); pos += n; return n;
  }
  void seek(size_t value) { pos=value; }
  void close() {}
};
struct {
  File open(const char* path, const char*) {
    const auto found=disk.find(path);
    return found==disk.end()?File{}:File{&found->second,0};
  }
} LittleFS;
struct { template<typename... T> void printf(const char*, T...) {} } Serial;
struct {
  bool hasOperation=false; int operationId=0; int activeSessionId=0;
  char workerQr[96]="WF|EMP|1", workerName[64]="Worker";
  char operationQr[96]="", operationName[72]="", po[40]="", part[40]="", activeGroupId[56]="";
} rt;
constexpr uint8_t MAX_OPEN_OPS=6;
OpenOp openOps[MAX_OPEN_OPS]; uint8_t openOpCount=0;
CachedOperation operationCache[4]; uint16_t operationCacheCount=0, operationCacheCapacity=4;
OfflineSession offlineSessions[6]; uint16_t offlineSessionCount=0, offlineSessionCapacity=6;
char offlineAckScratch[6][64]; uint16_t offlineAckCapacity=6;
bool fsReady=true, offlineBuffersReady=true, offlineMode=false;
bool dataOriginQuarantined=false;  // #60 origin gate (not quarantined here)
uint32_t bootId=42, sequence=0;
char STATION_CODE[32]="CUT";
const char* DEVICE_ID="TEST";
int lastError=0, demoGoodQty=0, demoReworkQty=0, demoDefectQty=0;
constexpr int OP_REVIEW_HOLD_MS=0, C_WARN=0;
enum class UiState { INPUT_GOOD, OPERATION_OK };
UiState ui=UiState::OPERATION_OK;
std::vector<OfflineLogRecord> events;
void safeCopy(char* dst,size_t size,const char* src) { std::snprintf(dst,size,"%s",src?src:""); }
void setError(int code,const char*) { lastError=code; }
void setUi(UiState state) { ui=state; }
void delay(int) {}
void drawSimple(const char*,const char*,const char*,const char*,int) {}
void resetForNextWorker() { openOpCount=0; }
uint32_t currentEpoch() { return 1800000000; }
uint32_t nextDeviceSequence() { return ++sequence; }
bool eventAnswered(const char*) { return false; }
uint16_t countPendingOfflineEvents() { return events.size(); }
bool eventExistsInLog(const char* id) {
  for(const auto& e:events) if(!strcmp(e.eventId,id)) return true;
  return false;
}
bool appendLogRecord(const OfflineLogRecord& e) { events.push_back(e); return true; }
bool atomicWrite(const char* path,const uint8_t* data,size_t len) {
  disk[path]=std::vector<uint8_t>(data,data+len); return true;
}
#include "b06_functions.h"

template<typename T> void put(const char* path,const T& value) {
  auto& out=disk[path]; const auto* first=reinterpret_cast<const uint8_t*>(&value);
  out.insert(out.end(),first,first+sizeof(value));
}
void learn(int id=83001,const char* qr="WF|OP|OLD",const char* code="OP01") {
  cacheOperationNow(qr,id,code,"Cut","PO1","PART1");
}
void reset() {
  disk.clear(); events.clear(); operationCacheCount=offlineSessionCount=openOpCount=0;
  sequence=0; lastError=0; std::strcpy(STATION_CODE,"CUT");
}
int main() {
  // Old binary -> in-memory migration -> new-format save -> reload.
  reset(); mfoc::LegacyOperation old{};
  std::strcpy(old.qr,"WF|OP|OLD"); std::strcpy(old.station,"CUT");
  old.cachedEpoch=123; sealObject(old); put(OP_CACHE_FILE,old);
  auto original=disk[OP_CACHE_FILE];
  operationCacheCount=loadOperationCache(); assert(operationCacheCount==1);
  assert(operationCache[0].operationId==0); assert(disk[OP_CACHE_FILE]==original);
  assert(findCachedOperation("WF|OP|OLD")); assert(!findCachedOperation("WF|OPID|83001"));
  learn(); assert(operationCacheCount==1); operationCacheCount=loadOperationCache();
  assert(operationCacheCount==1 && operationCache[0].operationId==83001);
  assert(findCachedOperation("WF|OP|OLD")==findCachedOperation("WF|OPID|83001"));
  // Cache checksum corruption is rejected; partial tail is not a record.
  auto v2=disk[OP_CACHE_FILE]; disk[OP_CACHE_FILE][20]^=1; assert(loadOperationCache()==0);
  disk[OP_CACHE_FILE]=v2; disk[OP_CACHE_FILE].push_back(0x42); assert(loadOperationCache()==1);
  // Switching station never widens scope; same label at different stations coexists.
  std::strcpy(STATION_CODE,"WELD"); assert(!findCachedOperation("WF|OPID|83001"));
  learn(83002); assert(operationCacheCount==2); assert(findCachedOperation("WF|OP|OLD")->operationId==83002);
  std::strcpy(STATION_CODE,"CUT"); assert(findCachedOperation("WF|OP|OLD")->operationId==83001);

  // Online legacy lookup teaches ID; offline OPID START freezes that ID.
  reset(); learn();
  assert(offlineLookupOperationAndStart("WF|OPID|83001"));
  assert(events.size()==1 && offlineSessionCount==1 && sequence==1);
  assert(!strcmp(events[0].operationQr,"WF|OPID|83001"));
  const auto event=events[0]; const auto session=offlineSessions[0];
  // Alternate legacy label selects existing local work instead of a new START.
  mergeLocalOpenOps(rt.workerQr,false);
  assert(offlineLookupOperationAndStart("WF|OP|OLD"));
  assert(ui==UiState::INPUT_GOOD && events.size()==1 && sequence==1);
  assert(!memcmp(&event,&events[0],sizeof(event)));
  assert(!memcmp(&session,&offlineSessions[0],sizeof(session)));
  // A cache refresh/rename cannot rewrite journal identity or retry identifiers.
  learn(83001,"WF|OP|RENAMED","OP-RENAMED");
  assert(appendOfflineEventWithIdentity(OfflineEventType::START,event.eventId,event.sequence,
      event.localSessionId,event.workerQr,event.workerName,event.operationQr,event.operationName,0,0,event.eventEpoch));
  assert(events.size()==1 && !memcmp(&event,&events[0],sizeof(event)));

  // Reverse direction: OPID lookup retains the server legacy QR and code.
  reset(); learn(); assert(offlineLookupOperationAndStart("WF|OP|OP01"));
  assert(!strcmp(events[0].operationQr,"WF|OPID|83001"));
  assert(offlineLookupOperationAndStart("WF|OPID|83001")); assert(events.size()==1);

  // Lookup AFTER the initial open-session check learns a missing alias.
  reset(); openOpCount=1; openOps[0]=OpenOp{}; openOps[0].sessionId=17;
  openOps[0].operationId=83001; std::strcpy(openOps[0].opQr,"WF|OPID|83001");
  assert(findOpenOp("WF|OP|OLD")<0); learn();
  assert(offlineLookupOperationAndStart("WF|OP|OLD"));
  assert(rt.activeSessionId==17 && events.empty() && sequence==0);

  // Old legacy sessions match OPID after learning without being rewritten.
  reset(); learn(); offlineSessionCount=1; offlineSessions[0]=OfflineSession{};
  std::strcpy(offlineSessions[0].workerQr,rt.workerQr);
  std::strcpy(offlineSessions[0].operationQr,"WF|OP|OLD");
  std::strcpy(offlineSessions[0].localSessionId,"LS-OLD");
  assert(findOfflineSessionForOp(rt.workerQr,"WF|OPID|83001",83001)==0);
  assert(offlineLookupOperationAndStart("WF|OPID|83001")); assert(events.empty());
  assert(!strcmp(offlineSessions[0].operationQr,"WF|OP|OLD"));

  // An unsynced FINISH suppresses the server session across either QR form.
  OfflineLogRecord finish{}; finish.recordType=static_cast<uint8_t>(LogRecordType::EVENT);
  finish.eventType=static_cast<uint8_t>(OfflineEventType::FINISH);
  std::strcpy(finish.workerQr,rt.workerQr); std::strcpy(finish.operationQr,"WF|OP|OLD");
  std::strcpy(finish.eventId,"FINISH-1"); sealObject(finish); put(EVENT_LOG_FILE,finish);
  events.push_back(finish);
  assert(finishPendingFor(rt.workerQr,"WF|OPID|83001",83001));
  assert(!finishPendingFor(rt.workerQr,"WF|OPID|83002",83002));

  reset(); learn(); learn(83002,"WF|OP|OTHER","OP01");
  assert(!offlineLookupOperationAndStart("WF|OP|OP01"));
  assert(!offlineLookupOperationAndStart("WF|OPID|83001suffix"));
  assert(!offlineLookupOperationAndStart("WF|OPID|99999"));
  assert(events.empty() && sequence==0 && offlineSessionCount==0);

  // A full online cache must remember ambiguity against its eviction victim.
  reset(); learn(83001,"WF|OP|OLD","OP01");
  learn(83003,"WF|OP|THREE","OP03"); learn(83004,"WF|OP|FOUR","OP04");
  learn(83005,"WF|OP|FIVE","OP05"); learn(83002,"WF|OP|OLD","OP01");
  assert(resolveCachedOperation("WF|OP|OLD")==mfoc::AMBIGUOUS);
  assert(resolveCachedOperation("WF|OP|OP01")==mfoc::AMBIGUOUS);
  assert(findCachedOperation("WF|OPID|83002"));

  // A renamed/evicted legacy-only session cannot be guessed to be different
  // work. Reconcile it before another START, without modifying its old bytes.
  reset(); learn(); offlineSessionCount=1; offlineSessions[0]=OfflineSession{};
  std::strcpy(offlineSessions[0].workerQr,rt.workerQr);
  std::strcpy(offlineSessions[0].operationQr,"WF|OP|OLD");
  std::strcpy(offlineSessions[0].localSessionId,"LS-OLD");
  const auto oldSession=offlineSessions[0];
  learn(83001,"WF|OP|RENAMED","NEW");
  assert(!offlineLookupOperationAndStart("WF|OPID|83001"));
  assert(events.empty() && sequence==0);
  assert(!memcmp(&oldSession,&offlineSessions[0],sizeof(oldSession)));

  // The same rule covers a legacy FINISH whose alias was lost after queuing.
  reset(); learn(); learn(83002,"WF|OP|OTHER","OP02");
  sealObject(finish); put(EVENT_LOG_FILE,finish); events.push_back(finish);
  assert(!finishPendingFor(rt.workerQr,nullptr,0)); // Known IDs still allow new work.
  learn(83001,"WF|OP|RENAMED","NEW");
  assert(finishPendingFor(rt.workerQr,"WF|OPID|83001",83001));
  assert(!finishPendingFor("WF|EMP|OTHER","WF|OPID|83001",83001));
  assert(!offlineLookupOperationAndStart("WF|OPID|83002"));
  assert(sequence==0 && events.size()==1 && !memcmp(&finish,&events[0],sizeof(finish)));

  // The display's 48-byte operationCode must never become a cache alias.
  reset(); const char* longCode="123456789012345678901234567890123456789012345678901234567890";
  learn(83001,"WF|OPID|83001",longCode);
  char displayCode[48]; safeCopy(displayCode,sizeof(displayCode),longCode);
  const auto shortQr=std::string("WF|OP|")+displayCode;
  const auto fullQr=std::string("WF|OP|")+longCode;
  assert(!findCachedOperation(shortQr.c_str()));
  assert(findCachedOperation(fullQr.c_str())->operationId==83001);

  // Incident 2026-12-05: online /api/lookup answered 200 for an ASCII-projected
  // legacy frame and taught the cache the server's stored UTF-8 QR. The
  // local-first START must resolve the very same scan to that row instead of
  // -44 "MA CHUA CO CACHE", and journal the canonical immutable identity.
  reset(); learn(83020,"WF|OP|9001 - DEMO CHAIR ( GHẾ CÓ TAY ) OP01","9001-CHAIR-OP01");
  assert(offlineLookupOperationAndStart("WF|OP|9001 - DEMO CHAIR ( GH C TAY ) OP01"));
  assert(events.size()==1 && !strcmp(events[0].operationQr,"WF|OPID|83020"));
  assert(offlineLookupOperationAndStart("WF|OP|9001 - DEMO CHAIR ( GH C TAY ) OP01"));
  assert(events.size()==1);  // second scan selects the open work, no second START
  reset(); learn(83020,"WF|OP|9001 - DEMO CHAIR ( GHẾ CÓ TAY ) OP01","9001-CHAIR-OP01");
  learn(83021,"WF|OP|9001 - DEMO CHAIR ( GHÉ CỎ TAY ) OP01","9001-CHAIR-OP01B");
  assert(!offlineLookupOperationAndStart("WF|OP|9001 - DEMO CHAIR ( GH C TAY ) OP01"));
  assert(events.empty() && sequence==0);

  // Online learn keeps the SERVER's global ambiguity evidence (#75 review):
  // the lookup said the code alias is ambiguous somewhere we cannot see.
  reset(); cacheOperationNow("WF|OPID|83030",83030,"SHARED","Cut","PO1","PART1",2);
  assert(resolveCachedOperation("WF|OP|SHARED")==mfoc::AMBIGUOUS);
  assert(resolveCachedOperation("WF|OPID|83030")>=0);
  // A terminal op reported online is forgotten; journal bytes untouched.
  reset(); learn(); assert(offlineLookupOperationAndStart("WF|OPID|83001"));
  const auto journal=disk[EVENT_LOG_FILE]; const auto sessions=offlineSessionCount;
  forgetCachedOperation(83001);
  assert(!findCachedOperation("WF|OPID|83001") && operationCacheCount==0);
  assert(disk[EVENT_LOG_FILE]==journal && offlineSessionCount==sessions);
  forgetCachedOperation(99999); forgetCachedOperation(0);   // unknown/invalid: no-op

  // Multiple v1 records are all migrated; corrupt entries and incomplete tails
  // are skipped without altering the source file or unrelated stored data.
  reset(); old.cachedEpoch=123; sealObject(old); put(OP_CACHE_FILE,old);
  auto bad=old; bad.checksum^=1; put(OP_CACHE_FILE,bad);
  auto oldId=old; std::strcpy(oldId.qr,"WF|OPID|83002"); sealObject(oldId); put(OP_CACHE_FILE,oldId);
  disk[OP_CACHE_FILE].push_back(0x42); const auto legacyBytes=disk[OP_CACHE_FILE];
  operationCacheCount=loadOperationCache();
  assert(operationCacheCount==2 && operationCache[1].operationId==83002);
  assert(disk[OP_CACHE_FILE]==legacyBytes);
  disk[OP_CACHE_FILE]={0xAA,0xBB,0xCC,0xDD}; const auto unknown=disk[OP_CACHE_FILE];
  assert(loadOperationCache()==0 && disk[OP_CACHE_FILE]==unknown);
  std::puts("firmware cache migration, online/offline aliases, journal identity: PASS");
}
