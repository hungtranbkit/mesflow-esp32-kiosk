// Production POST, OTA event, auth headers and link classifier are extracted.
// HTTP, JSON parsing, crypto and device APIs are deterministic test boundaries.
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <variant>
#include <vector>
#include "mesflow_link_state_policy.h"
#include "mesflow_ota_policy.h"
#define assert(c) do { if (!(c)) { std::fprintf(stderr, "BEHAVIOR ASSERTION: %s line %d\n", #c, __LINE__); std::_Exit(77); } } while (false)
struct String : std::string {
  using std::string::string;
  String(const std::string& s) : std::string(s) {}
  explicit String(long n) : std::string(std::to_string(n)) {}
};
using Value = std::variant<bool, long, std::string>;
struct JsonDocument {
  std::map<std::string, Value> values;
  struct Slot {
    std::map<std::string, Value>& values;
    std::string key;
    Slot& operator=(const char* s) { values[key] = std::string(s); return *this; }
    Slot& operator=(char* s) { return *this = static_cast<const char*>(s); }
    Slot& operator=(const String& s) { values[key] = std::string(s); return *this; }
    Slot& operator=(bool b) { values[key] = b; return *this; }
    template<class T> Slot& operator=(T n) { values[key] = static_cast<long>(n); return *this; }
    bool operator|(bool fallback) const { auto it = values.find(key);
      if (it == values.end()) return fallback;
      auto p = std::get_if<bool>(&it->second); return p ? *p : fallback; }
  };
  Slot operator[](const char* key) { return {values,key}; }
  bool containsKey(const char* key) const { return values.count(key); }
  void clear() { values.clear(); }
  size_t memoryUsage() const { return 0; }
};
struct DynamicJsonDocument : JsonDocument { explicit DynamicJsonDocument(size_t) {} };
JsonDocument capturedRequest, reply;
size_t serializeSize = 2;
size_t serializeJson(JsonDocument& doc, char* out, size_t capacity) {
  capturedRequest = doc; if (capacity > 2) std::strcpy(out, "{}"); return serializeSize;
}
bool bufferAvailable = true;
namespace mfhttp {
constexpr size_t kPostUrlCapacity=384, kPostBodyCapacity=2048;
struct InternalBuffer {
  std::vector<char> bytes;
  explicit InternalBuffer(size_t n) : bytes(n) {}
  explicit operator bool() const { return bufferAvailable; }
  char* data() { return bytes.data(); }
};
}
struct { bool bound=true, online=true; int lastHttpStatus=200; char kioskToken[32]="test-token"; } rt;
bool serverSwitchFailClosed=false;  // #60: no token while a server switch is unfinished
using ServerLinkState = mflink::ServerLinkState;
ServerLinkState serverLinkState = ServerLinkState::AVAILABLE;
uint8_t serverSuccessStreak=2, serverFailureStreak=0, heartbeatFailCount=0;
uint32_t lastHeartbeatAt=123, lastHeartbeatSuccessAt=120;
int lastHeartbeatHttpStatus=200, lastLinkFailureStatus=0;
bool lastHeartbeatTransportOk=true, readyNetworkRedrawNeeded=false, otaLinkReady=true;
char lastLinkFailureSource[16]="";
void safeCopy(char* dest, size_t size, const char* value) { std::snprintf(dest,size,"%s",value); }
struct MesState {
  ServerLinkState link=serverLinkState;
  bool online=rt.online, bound=rt.bound, redraw=readyNetworkRedrawNeeded, ready=otaLinkReady;
  uint8_t successes=serverSuccessStreak, failures=serverFailureStreak, hbFailures=heartbeatFailCount;
  uint32_t hbAt=lastHeartbeatAt, hbSuccess=lastHeartbeatSuccessAt;
  int hbStatus=lastHeartbeatHttpStatus, failureStatus=lastLinkFailureStatus;
  bool hbOk=lastHeartbeatTransportOk;
  std::string failureSource=lastLinkFailureSource;
  void unchanged() const {
    assert(link==serverLinkState && online==rt.online && bound==rt.bound);
    assert(redraw==readyNetworkRedrawNeeded && ready==otaLinkReady);
    assert(successes==serverSuccessStreak && failures==serverFailureStreak);
    assert(hbFailures==heartbeatFailCount && hbAt==lastHeartbeatAt && hbSuccess==lastHeartbeatSuccessAt);
    assert(hbStatus==lastHeartbeatHttpStatus && hbOk==lastHeartbeatTransportOk);
    assert(failureStatus==lastLinkFailureStatus && failureSource==lastLinkFailureSource);
  }
};
constexpr int WL_CONNECTED=3;
struct { bool connected=true; int status() { return connected ? WL_CONNECTED : 0; } } WiFi;
unsigned wifiWaits=0, posts=0, begins=0, ends=0;
bool beginOk=true, decodeOk=true;
int responseStatus=200;
bool suppressNetworkUiErrors=false;
struct { template<class... T> void printf(const char*,T...) {} } Serial;
struct { unsigned getFreeHeap() { return 100000; } } ESP;
void setError(int status,const char*) { rt.lastHttpStatus=status; }
void setApiError(int status,JsonDocument&) { setError(status,"api"); }
bool waitForWifiBriefly() { ++wifiWaits; return WiFi.connected; }
void noteScannerHttpRequest(const char*) {}
void logHttpEndpoint(const char*,const char*) {}
void delay(unsigned) {}
enum class NetworkRequestKind { JSON_POST };
uint32_t beginHttpPhase(NetworkRequestKind) { return 0; }
void finishHttpPhase(uint32_t,NetworkRequestKind) {}
std::map<std::string,std::string> headers;
std::string requestedUrl;
struct HTTPClient {
  void addHeader(const char* key,const char* value) { headers[key]=value; }
  int POST(uint8_t*,size_t) { ++posts; return responseStatus; }
  static String errorToString(int) { return "transport error"; }
};
struct MesHttpSession {
  HTTPClient client;
  bool begin(const char* url,int connect,int request,int timeout,bool json,bool stream,NetworkRequestKind) {
    ++begins; requestedUrl=url;
    assert(connect==4000 && request==6000 && timeout==15 && json && !stream);
    return beginOk;
  }
  HTTPClient& http() { return client; }
  void end() { ++ends; }
};
void addJsonHeaders(HTTPClient& http) { http.addHeader("Content-Type","application/json"); }
bool decodeResponse(HTTPClient&,int status,DynamicJsonDocument& response) {
  if (!decodeOk) { setError(status,"decode"); return false; }
  response.values=reply.values; return true;
}
const char SERVER_BASE[]="https://mes.example";
const char STATION_CODE[]="station-test", DEVICE_ID[]="kiosk-test", DEVICE_UUID[]="uuid-test";
const char FW_VERSION[]="5.6.17", FW_BUILD_ID[]="build-test", HW_PROFILE[]="profile-test";
std::string agent="https://agent.example";
const char* otaAgentBase() { return agent.c_str(); }
char otaTargetVersion[40]="target-version", otaFirmwareId[40]="artifact-test";
char otaClaimId[40]="claim-test", otaTargetProfile[80]="target-profile";
long otaTargetId=42;
bool otaBootReportPending=false;
uint32_t currentEpoch() { return 1800000000; }
uint32_t esp_random() { return 123; }
struct mbedtls_sha256_context {};
void mbedtls_sha256_init(mbedtls_sha256_context*) {}
void mbedtls_sha256_starts(mbedtls_sha256_context*,int) {}
void mbedtls_sha256_update(mbedtls_sha256_context*,const unsigned char*,size_t) {}
void mbedtls_sha256_finish(mbedtls_sha256_context*,uint8_t* digest) { std::memset(digest,1,32); }
void mbedtls_sha256_free(mbedtls_sha256_context*) {}
#include "ota_functions.h"
void resetTransport() {
  bufferAvailable=beginOk=decodeOk=WiFi.connected=true; serializeSize=2;
  responseStatus=200; posts=begins=ends=wifiWaits=0; headers.clear(); reply.clear();
  agent="https://agent.example";
}
int main() {
  // Both promotion and demotion must remain exclusively MES-owned.
  for (bool online : {false,true}) {
    serverLinkState=online ? ServerLinkState::AVAILABLE : ServerLinkState::UNREACHABLE;
    rt.online=online; serverSuccessStreak=online ? 2 : 1; serverFailureStreak=online ? 1 : 2;
    for (int scenario=0; scenario<11; ++scenario) {
      resetTransport();
      switch (scenario) {
        case 0: WiFi.connected=false; break;
        case 1: bufferAvailable=false; break;
        case 2: agent=std::string(400,'x'); break;
        case 3: serializeSize=0; break;
        case 4: serializeSize=2048; break;
        case 5: beginOk=false; break;
        case 6: responseStatus=-1; break;
        case 7: decodeOk=false; break;
        case 8: responseStatus=401; break;
        case 9: responseStatus=503; break;
        default: break;
      }
      const MesState before;
      assert(otaEvent("OTA_HEALTHCHECK_OK")== (scenario==10));
      before.unchanged(); assert(!suppressNetworkUiErrors && wifiWaits==0);
    }
  }
  resetTransport();
  for (int combination=0; combination<9; ++combination) {
    reply.clear();
    const int ok=combination/3, applied=combination%3;
    if (ok) reply["ok"]=(ok==2);
    if (applied) reply["applied"]=(applied==2);
    const MesState before;
    constexpr bool acknowledgements[] = {true, false, false, false, false, false, true, false, true};
    const bool expected=acknowledgements[combination];
    assert(otaEvent("OTA_HEALTHCHECK_OK")==expected);
    before.unchanged();
  }
  assert(requestedUrl=="https://agent.example/api/esp-ota/event");
  assert(headers["X-Station-ID"]==STATION_CODE && headers["X-Device-ID"]==DEVICE_ID);
  assert(headers["X-Device-UUID"]==DEVICE_UUID && headers["X-Kiosk-Token"]==rt.kioskToken);
  {  // #60: while a server switch is unfinished the token never leaves the kiosk
    HTTPClient h; headers.clear(); serverSwitchFailClosed=true; addAuthHeaders(h);
    assert(!headers.count("X-Kiosk-Token") && headers["X-Device-ID"]==DEVICE_ID);
    headers.clear(); serverSwitchFailClosed=false; addAuthHeaders(h);
    assert(headers["X-Kiosk-Token"]==rt.kioskToken);
  }
  assert(std::get<std::string>(capturedRequest.values["build_id"])==FW_BUILD_ID);
  assert(std::get<std::string>(capturedRequest.values["hardware_profile"])==HW_PROFILE);
  assert(std::get<std::string>(capturedRequest.values["claim_id"])==otaClaimId);
  assert(std::get<long>(capturedRequest.values["target_id"])==42);
  assert(std::get<std::string>(capturedRequest.values["status"])=="OTA_HEALTHCHECK_OK");
  // The event preflight can race a Wi-Fi loss before the transport starts.
  resetTransport(); WiFi.connected=false;
  { DynamicJsonDocument request(16), response(16); const MesState before;
    assert(!httpPostJson("/api/esp-ota/event",request,response,true,false,agent.c_str(),false));
    before.unchanged(); assert(wifiWaits==0 && posts==0);
  }
  // MES default callers must still classify failures and recover on successes.
  resetTransport(); DynamicJsonDocument req(16), resp(16);
  serverLinkState=ServerLinkState::AVAILABLE; rt.online=true; serverFailureStreak=1;
  responseStatus=503;
  assert(!httpPostJson("/business",req,resp,true,false,nullptr));
  assert(serverLinkState==ServerLinkState::UNREACHABLE && !rt.online);
  responseStatus=200;
  assert(httpPostJson("/business",req,resp,true,false,nullptr));
  assert(httpPostJson("/business",req,resp,true,false,nullptr));
  assert(serverLinkState==ServerLinkState::AVAILABLE && rt.online && wifiWaits==3);
  std::puts("OTA POST isolation, ACK and MES compatibility: PASS");
}
