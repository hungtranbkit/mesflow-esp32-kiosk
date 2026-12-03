#pragma once
// Pure OTA policy helpers (no Arduino/IDF dependency) so they can be unit
// tested on the host: tests/host/test_ota_policy.cpp.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <ctype.h>
#include "mesflow_server_credential_policy.h"

namespace mfota {

// v2 separates transport acceptance from event application. Keep legacy Agents
// compatible when they omit `applied`, but do not drop a pending ACK otherwise.
inline bool eventAcknowledged(bool transported, bool hasOk, bool ok,
                              bool hasApplied, bool applied) {
  if (!transported) return false;
  // The legacy Agent returns only `duplicate` (or an empty success object).
  // HTTP 2xx is its acknowledgement; v2 responses carry `ok` and `applied`.
  if (!hasOk && !hasApplied) return true;
  return hasOk && ok && (!hasApplied || applied);
}

// The compiled default of firmware <= 5.6.2. Kept ONLY to recognise legacy
// NVS values; it is never a default for a new install any more.
static const char LEGACY_DEFAULT_AGENT[] = "https://deploy.mesflow.net/agent";

// Numeric tuple compare of "5.6.10-X" style versions: -1 / 0 / 1.
inline int compareVersions(const char* a, const char* b) {
  if (!a) a = "";
  if (!b) b = "";
  while (*a || *b) {
    while (*a && !isdigit((unsigned char)*a)) a++;
    while (*b && !isdigit((unsigned char)*b)) b++;
    if (!*a && !*b) return 0;
    unsigned long x = 0, y = 0;
    while (isdigit((unsigned char)*a)) x = x * 10 + (unsigned long)(*a++ - '0');
    while (isdigit((unsigned char)*b)) y = y * 10 + (unsigned long)(*b++ - '0');
    if (x != y) return x < y ? -1 : 1;
  }
  return 0;
}

// Copies "scheme://host[:port]" of url into out (lower-case). False unless the
// authority passes the strict parser (mfurl::parse), i.e. the host checked here
// is exactly the host HTTPClient connects to.
inline bool originOf(const char* url, char* out, size_t cap) {
  if (!url || !out || cap < 2) return false;
  mfurl::Authority a;
  if (!mfurl::parse(url, a)) return false;
  return mfurl::formatOrigin(a, out, cap);
}

// Download URL must be HTTPS and on the exact origin of the Agent we polled,
// otherwise the device would attach its X-Kiosk-Token to a foreign host.
inline bool sameHttpsOrigin(const char* agentBase, const char* url) {
  char a[200], b[200];
  if (!originOf(agentBase, a, sizeof(a)) || !originOf(url, b, sizeof(b))) return false;
  return strncmp(b, "https://", 8) == 0 && strcmp(a, b) == 0;
}

inline bool hostEndsWith(const char* url, const char* suffix) {
  char o[200];
  if (!originOf(url, o, sizeof(o))) return false;
  const char* host = strstr(o, "://") + 3;
  char h[200]; size_t i = 0;
  while (host[i] && host[i] != ':' && i + 1 < sizeof(h)) { h[i] = host[i]; i++; }
  h[i] = '\0';
  size_t hl = strlen(h), sl = strlen(suffix);
  if (hl < sl) return false;
  if (strcmp(h + hl - sl, suffix) != 0) return false;
  return hl == sl || h[hl - sl - 1] == '.';
}

// Lower-case host of url (no scheme, userinfo, port or path). False if malformed.
inline bool hostOf(const char* url, char* out, size_t cap) {
  char o[200];
  if (!originOf(url, o, sizeof(o))) return false;
  const char* host = strstr(o, "://") + 3;
  size_t i = 0;
  while (host[i] && host[i] != ':' && i + 1 < cap) { out[i] = host[i]; i++; }
  if (i == 0 || (host[i] && host[i] != ':')) return false;  // empty or over-long host
  out[i] = '\0';
  return true;
}
// A MANUALLY configured Agent is paired with one server in the same request,
// and the kiosk sends that server's X-Kiosk-Token to it. It must be HTTPS on
// the server's own host; an Agent on any other host is accepted only when the
// server itself advertises it (adoptAdvertisedOtaAgent). Empty = no Agent.
// Host AND effective port must match (#61 g: "https://h:8443/agent" is a
// different service than the server on https://h).
inline bool manualAgentAllowedForServer(const char* agent, const char* server) {
  if (!agent || !agent[0]) return true;
  mfurl::Authority a, s;
  if (!mfurl::parse(agent, a) || !a.https || !mfurl::parse(server, s)) return false;
  if (strcmp(a.host, s.host) != 0) return false;
  return a.port == (s.https ? s.port : 443);
}
enum class AgentSource : uint8_t { NONE = 0, LEGACY = 1, MESFLOW = 2, MANUAL = 3 };

// Effective OTA Agent: there is no compiled fallback, and SERVER_BASE is never
// assumed to host Agent routes. A legacy NVS value equal to the old shared
// default is only used while the kiosk's own MESFlow is a mesflow.net host
// (the original owner); for any other customer it waits until its MESFlow
// advertises its own Agent, so its device token never leaves its instance.
// agentOrigin: the server whose authenticated (HTTPS) heartbeat advertised a
// MESFLOW-sourced Agent. An advertised Agent is only ever used for that same
// server; an unknown origin (older firmware never stored it) waits for the
// current server to advertise again.
inline const char* effectiveAgentBase(const char* agent, AgentSource src, const char* serverBase,
                                      const char* agentOrigin) {
  if (!agent || strncmp(agent, "https://", 8) != 0 || strlen(agent) < 12) return "";
  if (src == AgentSource::MESFLOW && !mfcred::sameServer(agentOrigin, serverBase)) return "";
  if (src == AgentSource::LEGACY && strcmp(agent, LEGACY_DEFAULT_AGENT) == 0 && !hostEndsWith(serverBase, "mesflow.net")) return "";
  // A stored manual Agent from another server's host (e.g. kept across a
  // server switch by older firmware) never receives this server's token.
  if (src == AgentSource::MANUAL && !manualAgentAllowedForServer(agent, serverBase)) return "";
  return agent;
}

// An Agent URL advertised in the heartbeat response is trusted only when that
// response itself arrived over verified TLS (SERVER_BASE is https://). The
// Agent supplies the image URL, its expected SHA-256 and allow_downgrade, and
// images are not signed, so adopting an Agent from a plain-HTTP heartbeat
// would let anyone on the network path choose the firmware this kiosk boots.
// Over HTTP the advertised value is ignored and the current Agent is kept.
inline bool mayAdoptAdvertisedAgent(const char* serverBase, const char* advertised, size_t cap) {
  if (!serverBase || strncmp(serverBase, "https://", 8) != 0 || strlen(serverBase) < 12) return false;
  if (!advertised || strncmp(advertised, "https://", 8) != 0 || strlen(advertised) < 12) return false;
  return strlen(advertised) < cap;
}

// esp_image_header_t (24 B) + first segment header (8 B) + esp_app_desc_t.
// Returns nullptr when acceptable, else an error code for the OTA event.
inline const char* validateAppImageHead(const uint8_t* buf, size_t len, uint16_t expectedChipId) {
  if (!buf || len < 36) return "OTA_IMAGE_INVALID";
  if (buf[0] != 0xE9) return "OTA_IMAGE_INVALID";
  uint16_t chip = (uint16_t)(buf[12] | (buf[13] << 8));
  if (chip != expectedChipId) return "OTA_IMAGE_CHIP_MISMATCH";
  uint32_t magic = (uint32_t)buf[32] | ((uint32_t)buf[33] << 8) | ((uint32_t)buf[34] << 16) | ((uint32_t)buf[35] << 24);
  if (magic != 0xABCD5432UL) return "OTA_IMAGE_NOT_APP";
  return nullptr;
}

struct SafePointInputs {
  bool linkReady;            // Wi-Fi + bound + MESFlow online
  bool uiReady;              // uiState == READY (no scan/confirmation flow on screen)
  bool pendingTransaction;   // durable START/FINISH journal not yet ACKed
  uint16_t offlineEvents;    // queued offline events not yet ACKed
  uint16_t actionQueue;      // queued action events
  bool maintenanceOrCalibration;
  bool offlineMode;
  bool longTermSession;      // worker/operation selected or server-confirmed open session
  bool force;                // offer comes from a forced batch
  uint32_t waitingMs;        // how long this offer has been waiting for a safe point
  bool catalogRefreshBusy = false;  // background catalog job (#50) owns a TLS client + flash writes
};

enum class SafePoint : uint8_t { SAFE, WAIT_TRANSACTION, WAIT_BUSY, WAIT_SESSION, BLOCKED_TRANSACTION, WAIT_CATALOG };

static const uint32_t BLOCKED_TRANSACTION_AFTER_MS = 30UL * 60UL * 1000UL;

// Work sessions are durable on the server and restored after reboot, so a
// FORCED update does not wait for them. In-flight data on the ESP (journal,
// queues, a scan flow on screen) always must finish/ACK first; if it cannot
// for 30 min the reason becomes BLOCKED_TRANSACTION (never skipped/success).
inline SafePoint evaluateSafePoint(const SafePointInputs& in) {
  const bool txOpen = in.pendingTransaction || in.offlineEvents || in.actionQueue || in.offlineMode;
  if (!in.linkReady || txOpen) return in.waitingMs >= BLOCKED_TRANSACTION_AFTER_MS ? SafePoint::BLOCKED_TRANSACTION : SafePoint::WAIT_TRANSACTION;
  // Never install while the background catalog job may hold a TLS client or
  // write LittleFS; its cancel is cooperative, so wait for it to finish.
  if (in.catalogRefreshBusy) return SafePoint::WAIT_CATALOG;
  if (!in.uiReady || in.maintenanceOrCalibration) return SafePoint::WAIT_BUSY;
  if (in.longTermSession && !in.force) return SafePoint::WAIT_SESSION;
  return SafePoint::SAFE;
}

inline const char* safePointReason(SafePoint s) {
  switch (s) {
    case SafePoint::SAFE: return "";
    case SafePoint::WAIT_TRANSACTION: return "WAITING_TRANSACTION_SYNC";
    case SafePoint::WAIT_BUSY: return "DEVICE_BUSY";
    case SafePoint::WAIT_SESSION: return "WAITING_SESSION";
    case SafePoint::BLOCKED_TRANSACTION: return "BLOCKED_TRANSACTION";
    case SafePoint::WAIT_CATALOG: return "WAITING_CATALOG_REFRESH";
  }
  return "DEVICE_BUSY";
}

}  // namespace mfota
