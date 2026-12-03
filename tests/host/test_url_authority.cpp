// Strict URL authority parser (#63 review blocker 3) and every helper built on it.
// The host a policy checks must be the host Arduino's HTTPClient connects to:
// a model of HTTPClient::beginInternal (authority = up to the first '/', userinfo
// stripped at the first '@', port after ':') is compared with mfurl::parse.
#include <cstdio>
#include <cstring>
#include <string>
#include "../../esp/mesflow_ota_policy.h"
#include "../../esp/mesflow_server_switch.h"

static int failures = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++failures; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

// Arduino-esp32 3.x HTTPClient::beginInternal host derivation (simplified, faithful for these cases).
static std::string httpClientHost(const std::string& url) {
  size_t i = url.find("://");
  if (i == std::string::npos) return "";
  std::string rest = url.substr(i + 3);
  size_t slash = rest.find('/');
  std::string host = slash == std::string::npos ? rest : rest.substr(0, slash);
  size_t at = host.find('@');
  if (at != std::string::npos) host = host.substr(at + 1);
  size_t colon = host.find(':');
  if (colon != std::string::npos) host = host.substr(0, colon);
  for (auto& c : host) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return host;
}

static void parserAgreesWithHttpClient() {
  const char* accepted[] = {
    "https://mesflow.net", "https://MesFlow.NET:443/api", "http://192.168.1.10:8000/", "https://dev.mesflow.net/x?y=1#z",
    "http://mesflow-dev.local:8000", "https://a-b.c-d.example:65535",
  };
  for (const char* u : accepted) {
    mfurl::Authority a;
    CHECK(mfurl::parse(u, a));
    CHECK(std::string(a.host) == httpClientHost(u));
  }
  // Every authority on which a looser reading and HTTPClient disagree is refused.
  const char* refused[] = {
    "https://good.example?@evil.example/", "https://good.example#@evil.example/", "https://good.example\\@evil.example/",
    "https://user@good.example", "https://user:pw@good.example", "https://[::1]:443/", "https://good.example%2f@evil.example",
    "https://good .example", "https://good.example:443:80", "https://good.example:", "https://good.example:0",
    "https://good.example:65536", "https://good.example:0443", "https://good.example:44a", "https://",
    "https:///path", "ftp://good.example", "https:/good.example", "good.example", "https://.good.example",
    "https://good.example-", "https://good.example/pa th", "https://good.example/\x01", "httpss://good.example",
    "https://g\xc3\xb6od.example",
  };
  for (const char* u : refused) { mfurl::Authority a; CHECK(!mfurl::parse(u, a)); }
  mfurl::Authority a;
  CHECK(mfurl::parse("http://h.example", a) && !a.https && a.port == 80 && !a.explicitPort && std::string(a.rest) == "");
  CHECK(mfurl::parse("HTTPS://H.example:8443/p?q", a) && a.https && a.port == 8443 && a.explicitPort &&
        std::string(a.rest) == "/p?q");
  std::string longHost = "https://" + std::string(130, 'a') + ".net";
  CHECK(!mfurl::parse(longHost.c_str(), a));
}

static void helpersUseTheParser() {
  char o[200];
  // originOf / urlHost / serverUrlAcceptable / request gate refuse the same confusions
  for (const char* u : {"https://mesflow.net?@evil.example/", "https://mesflow.net#@evil.example", "https://u@mesflow.net"}) {
    CHECK(!mfota::originOf(u, o, sizeof o));
    CHECK(!mfswitch::urlHost(u, o, sizeof o));
    CHECK(!mfswitch::serverUrlAcceptable(u));
    CHECK(!mfswitch::requestUrlAllowed(u));
    CHECK(!mfota::manualAgentAllowedForServer(u, "https://mesflow.net"));
    CHECK(!mfota::manualAgentAllowedForServer("https://mesflow.net/agent", u));
  }
  CHECK(mfota::originOf("https://MesFlow.net:443/api?x", o, sizeof o) && std::string(o) == "https://mesflow.net");
  CHECK(mfota::originOf("http://h.local:80/", o, sizeof o) && std::string(o) == "http://h.local");
  CHECK(mfota::originOf("https://h.example:8443", o, sizeof o) && std::string(o) == "https://h.example:8443");
  CHECK(mfota::originOf("https://mesflow.net/api", o, sizeof o) && std::string(o) == "https://mesflow.net");
  // transport gate: https anywhere, http only on LAN hosts
  CHECK(mfswitch::requestUrlAllowed("https://mesflow.net/api/station/heartbeat"));
  CHECK(mfswitch::requestUrlAllowed("http://192.168.1.10:8000/api/station/heartbeat"));
  CHECK(!mfswitch::requestUrlAllowed("http://dev.mesflow.net/api/station/heartbeat"));
  CHECK(!mfswitch::requestUrlAllowed("http://mesflow.net/api/kiosk/bind"));
  std::string longPath = "https://mesflow.net/" + std::string(1000, 'p');
  CHECK(mfswitch::requestUrlAllowed(longPath.c_str()));     // long request paths are fine
}

static void pairingPort() {   // #61 g
  CHECK(mfota::manualAgentAllowedForServer("https://dev.mesflow.net/agent", "https://dev.mesflow.net"));
  CHECK(mfota::manualAgentAllowedForServer("https://dev.mesflow.net:443/agent", "https://dev.mesflow.net"));
  CHECK(!mfota::manualAgentAllowedForServer("https://dev.mesflow.net:8443/agent", "https://dev.mesflow.net"));
  CHECK(mfota::manualAgentAllowedForServer("https://dev.mesflow.net:8443/a", "https://dev.mesflow.net:8443"));
  CHECK(!mfota::manualAgentAllowedForServer("https://dev.mesflow.net/a", "https://dev.mesflow.net:8443"));
  CHECK(mfota::manualAgentAllowedForServer("https://h.local/a", "http://h.local"));       // LAN server, https Agent
  CHECK(!mfota::manualAgentAllowedForServer("https://h.local:8443/a", "http://h.local"));
  CHECK(!mfota::manualAgentAllowedForServer("http://dev.mesflow.net/agent", "https://dev.mesflow.net"));
  CHECK(!mfota::manualAgentAllowedForServer("https://evil.example/agent", "https://dev.mesflow.net"));
  CHECK(mfota::manualAgentAllowedForServer("", "https://dev.mesflow.net"));
  // effective Agent: a stale MANUAL on another port never receives the token
  CHECK(std::string(mfota::effectiveAgentBase("https://dev.mesflow.net:8443/agent", mfota::AgentSource::MANUAL,
                                              "https://dev.mesflow.net", "")) == "");
}

static void sameServerCanonical() {   // #63 QA finding
  CHECK(mfcred::sameServer("https://mesflow.net", "https://mesflow.net:443"));
  CHECK(mfcred::sameServer("https://MesFlow.net:443/", "https://mesflow.net"));
  CHECK(mfcred::sameServer("http://192.168.1.10:80", "http://192.168.1.10/"));
  CHECK(!mfcred::sameServer("https://mesflow.net", "https://mesflow.net:8443"));
  CHECK(!mfcred::sameServer("https://mesflow.net", "http://mesflow.net"));
  CHECK(!mfcred::sameServer("https://mesflow.net", "https://dev.mesflow.net"));
  CHECK(!mfcred::sameServer("https://mesflow.net/a", "https://mesflow.net/b"));
  CHECK(!mfcred::sameServer("https://mesflow.net/A", "https://mesflow.net/a"));   // paths are case-sensitive
  CHECK(!mfcred::sameServer("https://mesflow.net", ""));
  CHECK(!mfcred::sameServer("https://mesflow.net?@evil.example", "https://mesflow.net"));
  // the planner treats the two spellings as the same server: no stash, no third-server refusal
  mfswitch::Plan p;
  mfswitch::CredentialSlots st{};
  std::snprintf(st.token, sizeof st.token, "DEVTOKEN"); std::snprintf(st.tokenServer, sizeof st.tokenServer, "https://dev.mesflow.net");
  std::snprintf(st.altToken, sizeof st.altToken, "PRODTOKEN"); std::snprintf(st.altServer, sizeof st.altServer, "https://mesflow.net:443");
  CHECK(mfswitch::plan("https://dev.mesflow.net", "https://mesflow.net", "DEVTOKEN", "S", st, false, p) ==
        mfcred::Switch::RESTORE_FROM_SPARE);
  CHECK(std::string(p.token) == "PRODTOKEN" && p.bound);
  CHECK(mfswitch::dataOriginAction("https://mesflow.net:443", "https://mesflow.net", true) == mfswitch::OriginAction::KEEP);
}

int main() {
  sameServerCanonical();
  parserAgreesWithHttpClient(); helpersUseTheParser(); pairingPort();
  std::printf("%d/%d url authority checks passed\n", checks - failures, checks);
  return failures ? 1 : 0;
}
