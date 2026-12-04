// Host unit tests for esp/mesflow_ota_policy.h (pure logic, not a hardware test).
// Build+run: g++ -std=c++17 -Wall -Wextra -I esp tests/host/test_ota_policy.cpp -o /tmp/t && /tmp/t
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "mesflow_ota_policy.h"

using namespace mfota;
static int fails = 0, total = 0;
#define CHECK(c) do { total++; if (!(c)) { fails++; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static void versions() {
  CHECK(compareVersions("5.6.3", "5.6.2") == 1);
  CHECK(compareVersions("5.6.2", "5.6.2") == 0);
  CHECK(compareVersions("5.6.2-KIMEX-QR-HOLD", "5.6.2") == 0);
  CHECK(compareVersions("5.6.10", "5.6.9") == 1);
  CHECK(compareVersions("5.5.12", "5.6.0") == -1);
}

static void origins() {
  const char* agent = "https://deploy.mesflow.net/agent";
  CHECK(sameHttpsOrigin(agent, "https://deploy.mesflow.net/agent/api/esp-ota/file/x?kiosk_id=k"));
  CHECK(sameHttpsOrigin(agent, "https://DEPLOY.mesflow.net/agent/api/x"));
  CHECK(!sameHttpsOrigin(agent, "https://evil.example/agent/api/x"));
  CHECK(!sameHttpsOrigin(agent, "http://deploy.mesflow.net/agent/api/x"));
  CHECK(!sameHttpsOrigin(agent, "https://deploy.mesflow.net:8443/agent/api/x"));
  CHECK(!sameHttpsOrigin(agent, "https://deploy.mesflow.net@evil.example/x"));
  CHECK(!sameHttpsOrigin(agent, "https://deploy.mesflow.net.evil.example/x"));
  CHECK(!sameHttpsOrigin(agent, "/relative"));
}

static void agentBase() {
  CHECK(std::string(effectiveAgentBase("", AgentSource::NONE, "http://mesflow.net", nullptr)) == "");
  CHECK(std::string(effectiveAgentBase(LEGACY_DEFAULT_AGENT, AgentSource::LEGACY, "http://mesflow.net", nullptr)) == LEGACY_DEFAULT_AGENT);
  CHECK(std::string(effectiveAgentBase(LEGACY_DEFAULT_AGENT, AgentSource::LEGACY, "https://app.mesflow.net", nullptr)) == LEGACY_DEFAULT_AGENT);
  // another customer's kiosk carrying the old compiled default never polls it
  CHECK(std::string(effectiveAgentBase(LEGACY_DEFAULT_AGENT, AgentSource::LEGACY, "https://mes.customer.example", nullptr)) == "");
  CHECK(std::string(effectiveAgentBase(LEGACY_DEFAULT_AGENT, AgentSource::LEGACY, "https://notmesflow.net", nullptr)) == "");
  // advertised by the kiosk's own MESFlow over its authenticated channel
  CHECK(std::string(effectiveAgentBase("https://ota.customer.example/agent", AgentSource::MESFLOW, "https://mes.customer.example", "https://mes.customer.example")) == "https://ota.customer.example/agent");
  CHECK(std::string(effectiveAgentBase("http://ota.customer.example/agent", AgentSource::MANUAL, "x", nullptr)) == "");
}

static void advertisedAgent() {
  const char* agent = "https://ota.customer.example/agent";
  CHECK(mayAdoptAdvertisedAgent("https://mes.customer.example", agent, 192));
  CHECK(mayAdoptAdvertisedAgent("https://mesflow.net:443", agent, 192));
  // plain-HTTP heartbeat: anyone on the path could have written this field
  CHECK(!mayAdoptAdvertisedAgent("http://mesflow.net", agent, 192));
  CHECK(!mayAdoptAdvertisedAgent("http://192.168.1.10:8000", agent, 192));
  CHECK(!mayAdoptAdvertisedAgent("HTTP://mes.customer.example", agent, 192));
  CHECK(!mayAdoptAdvertisedAgent("", agent, 192));
  CHECK(!mayAdoptAdvertisedAgent(nullptr, agent, 192));
  // the advertised value itself must be HTTPS and fit the buffer
  CHECK(!mayAdoptAdvertisedAgent("https://mes.customer.example", "http://ota.customer.example/agent", 192));
  CHECK(!mayAdoptAdvertisedAgent("https://mes.customer.example", "", 192));
  CHECK(!mayAdoptAdvertisedAgent("https://mes.customer.example", nullptr, 192));
  CHECK(!mayAdoptAdvertisedAgent("https://mes.customer.example", agent, strlen(agent)));
  CHECK(mayAdoptAdvertisedAgent("https://mes.customer.example", agent, strlen(agent) + 1));
}

static void image() {
  uint8_t img[64] = {0};
  img[0] = 0xE9; img[12] = 9; img[13] = 0;
  img[32] = 0x32; img[33] = 0x54; img[34] = 0xCD; img[35] = 0xAB;
  CHECK(validateAppImageHead(img, sizeof img, 9) == nullptr);
  CHECK(std::string(validateAppImageHead(img, sizeof img, 5)) == "OTA_IMAGE_CHIP_MISMATCH");
  img[32] = 0x50;
  CHECK(std::string(validateAppImageHead(img, sizeof img, 9)) == "OTA_IMAGE_NOT_APP");
  img[0] = 0x00;
  CHECK(std::string(validateAppImageHead(img, sizeof img, 9)) == "OTA_IMAGE_INVALID");
  CHECK(std::string(validateAppImageHead(img, 10, 9)) == "OTA_IMAGE_INVALID");
}

static SafePointInputs base() { SafePointInputs s{}; s.linkReady = true; s.uiReady = true; s.force = true; return s; }

static void safePoint() {
  auto s = base();
  CHECK(evaluateSafePoint(s) == SafePoint::SAFE);
  s.longTermSession = true;                       // open work session saved on server
  CHECK(evaluateSafePoint(s) == SafePoint::SAFE);  // forced: does not wait forever
  s.force = false;
  CHECK(evaluateSafePoint(s) == SafePoint::WAIT_SESSION);
  { SafePointInputs c = s; c.longTermSession = false; c.force = true;
    c.catalogRefreshBusy = true;                        // #50: even forced installs wait
    CHECK(evaluateSafePoint(c) == SafePoint::WAIT_CATALOG);
    CHECK(std::string(safePointReason(SafePoint::WAIT_CATALOG)) == "WAITING_CATALOG_REFRESH");
    c.catalogRefreshBusy = false; CHECK(evaluateSafePoint(c) == SafePoint::SAFE);
    c.pendingTransaction = true; c.catalogRefreshBusy = true;   // transactions still report first
    CHECK(evaluateSafePoint(c) == SafePoint::WAIT_TRANSACTION); }
  s = base(); s.pendingTransaction = true;         // START/FINISH not ACKed: never interrupt
  CHECK(evaluateSafePoint(s) == SafePoint::WAIT_TRANSACTION);
  s.waitingMs = BLOCKED_TRANSACTION_AFTER_MS;
  CHECK(evaluateSafePoint(s) == SafePoint::BLOCKED_TRANSACTION);
  s = base(); s.offlineEvents = 2;
  CHECK(evaluateSafePoint(s) == SafePoint::WAIT_TRANSACTION);
  s = base(); s.actionQueue = 1;
  CHECK(evaluateSafePoint(s) == SafePoint::WAIT_TRANSACTION);
  s = base(); s.uiReady = false;                   // QR hold / scan flow on screen
  CHECK(evaluateSafePoint(s) == SafePoint::WAIT_BUSY);
  s = base(); s.maintenanceOrCalibration = true;
  CHECK(evaluateSafePoint(s) == SafePoint::WAIT_BUSY);
  CHECK(std::string(safePointReason(SafePoint::BLOCKED_TRANSACTION)) == "BLOCKED_TRANSACTION");
}

// 2026-12-03 incident: server switched DEV -> production while the request
// carried the DEV Agent; the production token was then sent to the DEV Agent.
static void manualAgentPairing() {
  CHECK(manualAgentAllowedForServer("", "https://mesflow.net:443"));
  CHECK(manualAgentAllowedForServer(nullptr, "https://mesflow.net"));
  CHECK(manualAgentAllowedForServer("https://dev.mesflow.net/agent", "https://dev.mesflow.net"));
  CHECK(manualAgentAllowedForServer("https://Dev.Mesflow.net:443/agent", "https://dev.mesflow.net"));
  CHECK(manualAgentAllowedForServer("https://mesflow.net/agent", "https://mesflow.net:443"));
  CHECK(!manualAgentAllowedForServer("https://dev.mesflow.net/agent", "https://mesflow.net:443"));  // the incident
  CHECK(!manualAgentAllowedForServer("https://mesflow.net/agent", "https://dev.mesflow.net"));      // the reverse
  CHECK(!manualAgentAllowedForServer("https://deploy.mesflow.net/agent", "https://mesflow.net"));   // other host: advertise it
  CHECK(!manualAgentAllowedForServer("http://dev.mesflow.net/agent", "http://dev.mesflow.net"));    // token over plain HTTP
  CHECK(!manualAgentAllowedForServer("https://evil@dev.mesflow.net/agent", "https://dev.mesflow.net"));
  CHECK(!manualAgentAllowedForServer("https://dev.mesflow.net.evil.com/agent", "https://dev.mesflow.net"));
  CHECK(!manualAgentAllowedForServer("https:///agent", "https://dev.mesflow.net"));
  CHECK(!manualAgentAllowedForServer("https://dev.mesflow.net/agent", "not a url"));
  // Already-mismatched stored state (older firmware kept it across a switch):
  CHECK(std::string(effectiveAgentBase("https://dev.mesflow.net/agent", AgentSource::MANUAL, "https://mesflow.net:443", nullptr)) == "");
  CHECK(std::string(effectiveAgentBase("https://dev.mesflow.net/agent", AgentSource::MANUAL, "https://dev.mesflow.net", nullptr)) == "https://dev.mesflow.net/agent");
  // Advertised Agents may live on another host: the server vouched for them.
  CHECK(std::string(effectiveAgentBase("https://deploy.mesflow.net/agent", AgentSource::MESFLOW, "https://mesflow.net", "https://mesflow.net")) == "https://deploy.mesflow.net/agent");
  // ...but only for the server that advertised it (persisted origin), never
  // after a switch, and never with an unknown origin (pre-origin NVS).
  CHECK(std::string(effectiveAgentBase("https://deploy.mesflow.net/agent", AgentSource::MESFLOW, "https://mesflow.net", "https://dev.mesflow.net")) == "");
  CHECK(std::string(effectiveAgentBase("https://deploy.mesflow.net/agent", AgentSource::MESFLOW, "https://mesflow.net", "")) == "");
  CHECK(std::string(effectiveAgentBase("https://deploy.mesflow.net/agent", AgentSource::MESFLOW, "https://mesflow.net", nullptr)) == "");
  CHECK(std::string(effectiveAgentBase("https://deploy.mesflow.net/agent", AgentSource::MESFLOW, "https://MESFLOW.net/", "https://mesflow.net")) == "https://deploy.mesflow.net/agent");
}

int main() {
  versions(); origins(); agentBase(); advertisedAgent(); image(); safePoint(); manualAgentPairing();
  CHECK(!eventAcknowledged(false, true, true, true, true));
  CHECK(!eventAcknowledged(true, true, false, true, true));
  CHECK(!eventAcknowledged(true, true, true, true, false));
  CHECK(eventAcknowledged(true, true, true, true, true));
  CHECK(eventAcknowledged(true, true, true, false, false)); // v1 Agent: ok, no applied
  CHECK(eventAcknowledged(true, false, false, false, false)); // legacy fixture: 2xx, duplicate only
  CHECK(!eventAcknowledged(true, false, false, true, true)); // malformed v2 response
  std::printf("%d/%d checks passed\n", total - fails, total);
  return fails ? 1 : 0;
}
