#pragma once
// Pure, host-tested policy for changing the MESFlow server a kiosk talks to
// (#60, #57). No Arduino dependency: tests/host/test_server_switch.cpp drives
// it with a fault-injecting key/value store that can lose power after any
// single write.
//
// 2026-12-03 incident: a DEV -> production switch kept the DEV OTA Agent, kept
// the DEV catalog/session cache live under production, and wrote the credential
// keys one by one (a power cut between `token` and `token_srv` could leave a
// production token labelled as DEV, or the reverse). This header provides:
//
//  * plan()      -- the credential slots after a switch (stash / restore /
//                   unbound), computed without touching storage;
//  * Journal     -- a redo log: every key the switch changes, written as ONE
//                   NVS blob (atomic) BEFORE any key changes. commit() then
//                   purges origin-bound local data, applies every key with
//                   read-back, and removes the journal. recover() repeats the
//                   same steps at boot, so a power cut at any point leaves
//                   either the old state (journal not written) or, after the
//                   next boot, the complete new state. Never a mix;
//  * dataOriginAction() -- what to do at boot when local data (catalog, sessions,
//                   queues) was written for a server other than the current one;
//  * serverUrlAcceptable() -- public servers must use HTTPS (no plain-HTTP
//                   fallback that would carry the kiosk token in clear text).
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "mesflow_server_credential_policy.h"

namespace mfswitch {

constexpr size_t kServerCap = 192;   // SERVER_BASE / OTA_AGENT_BASE
constexpr size_t kTokenCap = 128;    // rt.kioskToken
constexpr size_t kStationCap = 40;   // STATION_CODE

inline void copyText(char* dst, size_t cap, const char* src) {
  if (!dst || cap == 0) return;
  size_t i = 0;
  if (src) for (; src[i] && i + 1 < cap; ++i) dst[i] = src[i];
  dst[i] = '\0';
}
inline bool fitsIn(const char* s, size_t cap) { return s && strlen(s) < cap; }

// ---------------------------------------------------------------- URL policy
// Plain http:// is accepted only for hosts that cannot be public: loopback,
// RFC1918 IPv4, link-local and *.local names (bench servers on the LAN).
// Trust assumption: a *.local name may be answered by the LAN's unicast DNS
// as well as mDNS, so plain http to it is only as trustworthy as that LAN.
// Every public server must be https://, verified against the compiled CA.
inline bool hostIsPrivate(const char* host) {
  if (!host || !*host) return false;
  if (strcmp(host, "localhost") == 0) return true;
  const size_t n = strlen(host);
  if (n > 6 && strcmp(host + n - 6, ".local") == 0) return true;
  unsigned a = 0, b = 0, c = 0, d = 0; int parts = 0; unsigned cur = 0; bool digit = false;
  unsigned v[4] = {0, 0, 0, 0};
  for (size_t i = 0; i <= n; ++i) {
    const char ch = host[i];
    if (ch >= '0' && ch <= '9') { cur = cur * 10 + static_cast<unsigned>(ch - '0'); digit = true; if (cur > 255) return false; continue; }
    if ((ch == '.' || ch == '\0') && digit && parts < 4) { v[parts++] = cur; cur = 0; digit = false; continue; }
    return false;
  }
  if (parts != 4) return false;
  a = v[0]; b = v[1]; c = v[2]; d = v[3]; (void)c; (void)d;
  return a == 10 || a == 127 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) ||
         (a == 169 && b == 254);
}

// Lower-case host of an http(s) URL (strict authority, see mfurl::parse).
inline bool urlHost(const char* url, char* out, size_t cap) {
  mfurl::Authority a;
  if (!out || cap < 2 || !mfurl::parse(url, a) || strlen(a.host) + 1 > cap) return false;
  copyText(out, cap, a.host);
  return true;
}

inline bool serverUrlAcceptable(const char* url, size_t cap = kServerCap) {
  if (!url || strlen(url) < 10 || strlen(url) >= cap) return false;
  mfurl::Authority a;
  if (!mfurl::parse(url, a)) return false;
  return a.https || hostIsPrivate(a.host);
}

// Transport gate for EVERY kiosk request (MesHttpSession::begin): the same
// rule as a stored server URL, without the NVS length cap.
inline bool requestUrlAllowed(const char* url) { return serverUrlAcceptable(url, 2048); }

// #63 review blocker 1: builds before ea192e2 stored public servers as
// http://H. The only acceptable correction of such a URL is the same host,
// same path, on https with default ports. out = that https URL.
inline bool httpsUpgradeOf(const char* insecure, char* out, size_t cap) {
  mfurl::Authority a;
  if (!out || cap == 0) return false;
  out[0] = '\0';
  if (!mfurl::parse(insecure, a) || a.https || a.port != 80 || hostIsPrivate(a.host)) return false;
  const size_t need = 8 + strlen(a.host) + strlen(a.rest);
  if (need + 1 > cap) return false;
  copyText(out, cap, "https://");
  strcat(out, a.host); strcat(out, a.rest);
  return serverUrlAcceptable(out, cap);
}

// newServer is the https migration of oldServer (same host and path).
inline bool isHttpsMigration(const char* oldServer, const char* newServer) {
  char up[kServerCap];
  return httpsUpgradeOf(oldServer, up, sizeof(up)) && mfcred::sameServer(up, newServer);
}

// ---------------------------------------------------------------- credentials
struct CredentialSlots {
  char token[kTokenCap];
  char tokenServer[kServerCap];
  char station[kStationCap];
  char altServer[kServerCap];
  char altToken[kTokenCap];
  char altStation[kStationCap];
};

struct Plan {
  mfcred::Switch decision = mfcred::Switch::NO_CHANGE;
  CredentialSlots target{};          // durable slots after the switch
  bool bound = false;                // runtime: bound on the new server
  char token[kTokenCap] = "";        // runtime token on the new server
  char station[kStationCap] = "";    // runtime station on the new server
};

inline bool slotsEqual(const CredentialSlots& a, const CredentialSlots& b) {
  return strcmp(a.token, b.token) == 0 && strcmp(a.tokenServer, b.tokenServer) == 0 &&
         strcmp(a.station, b.station) == 0 && strcmp(a.altServer, b.altServer) == 0 &&
         strcmp(a.altToken, b.altToken) == 0 && strcmp(a.altStation, b.altStation) == 0;
}

// Pure decision + target state. `runtimeToken` is the token the kiosk is
// bound with (empty when unbound); `stored` is what NVS holds now.
inline mfcred::Switch plan(const char* oldServer, const char* newServer,
                           const char* runtimeToken, const char* runtimeStation,
                           const CredentialSlots& stored, bool busy, Plan& out) {
  out = Plan{};
  out.target = stored;
  copyText(out.token, sizeof(out.token), runtimeToken);
  copyText(out.station, sizeof(out.station), runtimeStation);
  out.bound = runtimeToken && runtimeToken[0];
  const bool curRuntime = runtimeToken && runtimeToken[0];
  // #63 review blocker 1: the same server reached over https. Not a server
  // change: every credential labelled for the old URL (or legacy-unlabelled)
  // is relabelled, nothing is stashed, the queue stays (it belongs to this
  // server) and busy never blocks it.
  if (isHttpsMigration(oldServer, newServer)) {
    out.decision = mfcred::Switch::MIGRATE_TO_HTTPS;
    CredentialSlots& t = out.target;
    if (t.token[0] && (!t.tokenServer[0] || mfcred::sameServer(t.tokenServer, oldServer)))
      copyText(t.tokenServer, sizeof(t.tokenServer), newServer);
    if (t.altToken[0] && mfcred::sameServer(t.altServer, oldServer))
      copyText(t.altServer, sizeof(t.altServer), newServer);
    out.bound = t.token[0] && mfcred::sameServer(t.tokenServer, newServer);
    copyText(out.token, sizeof(out.token), out.bound ? t.token : "");
    if (out.bound && t.station[0]) copyText(out.station, sizeof(out.station), t.station);
    return out.decision;
  }
  mfcred::Switch d = mfcred::decideSwitch(oldServer, newServer, curRuntime, stored.altServer,
                                          stored.altToken[0] != '\0', busy);
  // Unbound at runtime but NVS still holds another server's token: it must go
  // to the spare slot, which must not hold a third server's credential.
  if (d == mfcred::Switch::CHANGE_UNBOUND && stored.token[0] &&
      !mfcred::sameServer(stored.tokenServer, newServer) && stored.altToken[0] &&
      !mfcred::sameServer(stored.altServer, stored.tokenServer[0] ? stored.tokenServer : oldServer))
    d = mfcred::Switch::REFUSE_SPARE_OCCUPIED;
  out.decision = d;
  CredentialSlots& t = out.target;
  switch (d) {
    case mfcred::Switch::NO_CHANGE:
    case mfcred::Switch::MIGRATE_TO_HTTPS:  // handled above
    case mfcred::Switch::REFUSE_QUEUE_BUSY:
    case mfcred::Switch::REFUSE_SPARE_OCCUPIED:
      return d;
    case mfcred::Switch::STASH_AND_UNBIND:
      copyText(t.altServer, sizeof(t.altServer), oldServer);
      copyText(t.altToken, sizeof(t.altToken), runtimeToken);
      copyText(t.altStation, sizeof(t.altStation), runtimeStation);
      t.token[0] = t.tokenServer[0] = '\0';
      copyText(t.station, sizeof(t.station), runtimeStation);
      out.bound = false; out.token[0] = '\0';
      return d;
    case mfcred::Switch::RESTORE_FROM_SPARE: {
      char curSrv[kServerCap], curTok[kTokenCap], curSt[kStationCap];
      copyText(curSrv, sizeof(curSrv), stored.tokenServer[0] ? stored.tokenServer : oldServer);
      copyText(curTok, sizeof(curTok), curRuntime ? runtimeToken : stored.token);
      copyText(curSt, sizeof(curSt), stored.station[0] ? stored.station : runtimeStation);
      char targetSt[kStationCap];
      copyText(targetSt, sizeof(targetSt), stored.altStation[0] ? stored.altStation : curSt);
      char restoredTok[kTokenCap];
      copyText(restoredTok, sizeof(restoredTok), stored.altToken);
      copyText(t.token, sizeof(t.token), restoredTok);
      copyText(t.tokenServer, sizeof(t.tokenServer), newServer);
      copyText(t.station, sizeof(t.station), targetSt);
      if (curTok[0]) {
        copyText(t.altServer, sizeof(t.altServer), curSrv);
        copyText(t.altToken, sizeof(t.altToken), curTok);
        copyText(t.altStation, sizeof(t.altStation), curSt);
      } else {
        t.altServer[0] = t.altToken[0] = t.altStation[0] = '\0';
      }
      out.bound = true;
      copyText(out.token, sizeof(out.token), restoredTok);
      copyText(out.station, sizeof(out.station), targetSt);
      return d;
    }
    case mfcred::Switch::CHANGE_UNBOUND:
      out.bound = false; out.token[0] = '\0';
      if (stored.token[0]) {
        if (mfcred::sameServer(stored.tokenServer, newServer)) {
          out.bound = true;
          copyText(out.token, sizeof(out.token), stored.token);
          if (stored.station[0]) copyText(out.station, sizeof(out.station), stored.station);
        } else {
          copyText(t.altServer, sizeof(t.altServer), stored.tokenServer[0] ? stored.tokenServer : oldServer);
          copyText(t.altToken, sizeof(t.altToken), stored.token);
          copyText(t.altStation, sizeof(t.altStation), stored.station[0] ? stored.station : runtimeStation);
          t.token[0] = t.tokenServer[0] = '\0';
        }
      }
      return d;
  }
  return d;
}

// ---------------------------------------------------------------- journal
enum class Ns : uint8_t { CRED = 0, CFG = 1, OTA = 2 };  // "mesflow", "mesflow_cfg", "mf_ota"
enum class Op : uint8_t { PUT_STR = 1, REMOVE = 2, PUT_U8 = 3 };

struct Entry {
  uint8_t ns;
  uint8_t op;
  char key[14];
  char value[kServerCap];
};

constexpr uint32_t kJournalMagic = 0x4A575346u;  // "FSWJ"
constexpr uint16_t kJournalVersion = 1;
constexpr uint8_t kMaxEntries = 14;

struct Journal {
  uint32_t magic;
  uint16_t version;
  uint8_t count;
  uint8_t purgeLocalData;   // 1: catalog/session cache + telemetry belong to the old server
  uint32_t generation;
  char server[kServerCap];  // SERVER_BASE after the switch
  Entry entries[kMaxEntries];
  uint32_t crc;
};

inline uint32_t crc32(const void* data, size_t len) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    c ^= p[i];
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
  }
  return ~c;
}
inline uint32_t journalCrc(const Journal& j) { return crc32(&j, offsetof(Journal, crc)); }

inline void beginJournal(Journal& j, const char* server, uint32_t generation, bool purge) {
  memset(&j, 0, sizeof(j));
  j.magic = kJournalMagic; j.version = kJournalVersion; j.generation = generation;
  j.purgeLocalData = purge ? 1 : 0;
  copyText(j.server, sizeof(j.server), server);
}
inline bool addEntry(Journal& j, Ns ns, Op op, const char* key, const char* value) {
  if (j.count >= kMaxEntries || !key || strlen(key) >= sizeof(j.entries[0].key)) return false;
  if (op == Op::PUT_STR && !fitsIn(value, sizeof(j.entries[0].value))) return false;
  Entry& e = j.entries[j.count++];
  e.ns = static_cast<uint8_t>(ns); e.op = static_cast<uint8_t>(op);
  copyText(e.key, sizeof(e.key), key);
  copyText(e.value, sizeof(e.value), op == Op::REMOVE ? "" : value);
  return true;
}
// Empty value means "remove the key" (an empty NVS string is never stored).
inline bool putOrRemove(Journal& j, Ns ns, const char* key, const char* value) {
  return addEntry(j, ns, value && value[0] ? Op::PUT_STR : Op::REMOVE, key, value);
}
inline void sealJournal(Journal& j) { j.crc = journalCrc(j); }
inline bool journalValid(const Journal& j) {
  if (j.magic != kJournalMagic || j.version != kJournalVersion || j.count > kMaxEntries) return false;
  if (j.crc != journalCrc(j)) return false;
  for (uint8_t i = 0; i < j.count; ++i) {
    const Entry& e = j.entries[i];
    if (e.ns > 2 || e.op < 1 || e.op > 3 || !memchr(e.key, '\0', sizeof(e.key)) ||
        !memchr(e.value, '\0', sizeof(e.value)) || !e.key[0]) return false;
  }
  return memchr(j.server, '\0', sizeof(j.server)) != nullptr;
}

// Adds every credential key of `t`, explicitly (PUT or REMOVE): replay never
// depends on what happened to be stored before.
inline bool addCredentialEntries(Journal& j, const CredentialSlots& t) {
  return putOrRemove(j, Ns::CRED, "token", t.token) &&
         putOrRemove(j, Ns::CRED, "token_srv", t.token[0] ? t.tokenServer : "") &&
         putOrRemove(j, Ns::CRED, "station", t.station) &&
         putOrRemove(j, Ns::CRED, "alt_srv", t.altToken[0] ? t.altServer : "") &&
         putOrRemove(j, Ns::CRED, "alt_token", t.altToken) &&
         putOrRemove(j, Ns::CRED, "alt_station", t.altToken[0] ? t.altStation : "");
}

/* Store requirements (firmware: Preferences adapter; host: fault injector):
     bool writeJournal(const Journal&)      -- atomic blob write + read-back
     bool readJournal(Journal&, bool& present)
     bool removeJournal()
     bool apply(const Entry&)               -- put/remove + read-back verify
     bool purgeLocalData()                  -- caches, sessions, telemetry quarantine
*/
enum class Outcome : uint8_t {
  APPLIED = 0,         // every key durable and verified; journal removed
  NOT_COMMITTED,       // journal could not be written: NOTHING changed
  PENDING_REBOOT,      // journal durable, apply incomplete: next boot finishes it
};
inline const char* outcomeName(Outcome o) {
  switch (o) {
    case Outcome::APPLIED: return "APPLIED";
    case Outcome::NOT_COMMITTED: return "NOT_COMMITTED";
    case Outcome::PENDING_REBOOT: return "PENDING_REBOOT";
  }
  return "UNKNOWN";
}

template <typename Store>
bool applyJournal(Store& s, const Journal& j) {
  if (j.purgeLocalData && !s.purgeLocalData()) return false;
  for (uint8_t i = 0; i < j.count; ++i)
    if (!s.apply(j.entries[i])) return false;
  return s.removeJournal();
}

template <typename Store>
Outcome commit(Store& s, const Journal& j) {
  if (!journalValid(j)) return Outcome::NOT_COMMITTED;
  if (!s.writeJournal(j)) {
    // The write may have reached flash before the read-back failed. Only a
    // verified removal lets us say "nothing changed".
    Journal probe; bool present = false;
    if (s.readJournal(probe, present) && !present) return Outcome::NOT_COMMITTED;
    if (s.removeJournal()) {
      if (s.readJournal(probe, present) && !present) return Outcome::NOT_COMMITTED;
    }
    return Outcome::PENDING_REBOOT;  // a valid journal may exist: boot decides
  }
  return applyJournal(s, j) ? Outcome::APPLIED : Outcome::PENDING_REBOOT;
}

enum class Recovery : uint8_t {
  NONE = 0,        // no journal: normal boot
  COMPLETED,       // an interrupted switch was finished
  FAILED,          // journal present but could not be applied: fail closed
  CORRUPT,         // unreadable journal: fail closed (no token use) until maintenance
};
inline const char* recoveryName(Recovery r) {
  switch (r) {
    case Recovery::NONE: return "NONE";
    case Recovery::COMPLETED: return "COMPLETED";
    case Recovery::FAILED: return "FAILED";
    case Recovery::CORRUPT: return "CORRUPT";
  }
  return "UNKNOWN";
}

template <typename Store>
Recovery recover(Store& s, Journal& j) {
  bool present = false;
  if (!s.readJournal(j, present)) return Recovery::FAILED;
  if (!present) return Recovery::NONE;
  if (!journalValid(j)) return Recovery::CORRUPT;
  return applyJournal(s, j) ? Recovery::COMPLETED : Recovery::FAILED;
}

// ---------------------------------------------------------------- data origin
// "data_origin" (NVS mesflow_cfg) names the server that owns the LittleFS
// catalog/session cache, the business journal and the telemetry queue.
enum class OriginAction : uint8_t {
  KEEP = 0,            // same server: nothing to do
  STAMP_PURGE_CATALOG, // first boot of this firmware: origin unknown, so the
                       // catalog cache is refetched (sessions/journal kept)
  PURGE_ALL,           // another server's data and nothing unsent: purge it
  QUARANTINE,          // another server's data WITH unsent business records:
                       // never send them to this server, never use them offline
};
inline OriginAction dataOriginAction(const char* dataOrigin, const char* server, bool unsentBusiness) {
  if (!dataOrigin || !dataOrigin[0]) return OriginAction::STAMP_PURGE_CATALOG;
  if (mfcred::sameServer(dataOrigin, server)) return OriginAction::KEEP;
  return unsentBusiness ? OriginAction::QUARANTINE : OriginAction::PURGE_ALL;
}

// ---------------------------------------------------------------- redirects
// No kiosk request follows an HTTP redirect: the HTTP client keeps the
// X-Kiosk-Token header on the next hop, so a 3xx to another host (or to
// http://) would hand the token over. A 3xx is a failed request instead.
constexpr bool kFollowRedirects = false;

}  // namespace mfswitch
