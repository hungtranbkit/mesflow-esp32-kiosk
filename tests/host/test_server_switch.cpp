// Host tests for esp/mesflow_server_switch.h (#60, #57).
// Fault injection: every mutating store call can fail, or the power can be cut
// right after it; recovery then runs as the next boot would. After every such
// schedule the durable state must be EXACTLY the old state or EXACTLY the new
// state, never a mix (a token labelled with the wrong server, a server without
// its credential, a cache of the old server under the new one).
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include "../../esp/mesflow_server_switch.h"

using namespace mfswitch;
static int failures = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++failures; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

struct PowerCut {};

struct FaultStore {
  std::map<std::string, std::string> kv;   // "ns/key" -> value ("\x01" + byte for U8)
  bool journalPresent = false;
  Journal journal{};
  std::string localData = "old-cache";     // stands for LittleFS cache/sessions/telemetry
  int ops = 0;                             // mutating calls so far
  int failAt = -1;                         // this call fails (no effect)
  int failFrom = -1;                       // this and every later call fails
  int cutAfter = -1;                       // this call takes effect, then power is lost
  bool corruptJournalWrite = false;        // flash bit error in the journal blob

  static std::string k(uint8_t ns, const char* key) { return std::to_string(ns) + "/" + key; }
  bool step() {                            // true = this call fails
    const int n = ops++;
    return n == failAt || (failFrom >= 0 && n >= failFrom);
  }
  void after() { if (ops - 1 == cutAfter) throw PowerCut{}; }

  bool writeJournal(const Journal& j) {
    if (step()) return false;
    journal = j; journalPresent = true;
    if (corruptJournalWrite) journal.server[0] ^= 0x20;
    after();
    return !corruptJournalWrite;
  }
  bool readJournal(Journal& j, bool& present) { present = journalPresent; if (present) j = journal; return true; }
  bool removeJournal() { if (step()) return false; journalPresent = false; after(); return true; }
  bool apply(const Entry& e) {
    if (step()) return false;
    const std::string key = k(e.ns, e.key);
    if (e.op == static_cast<uint8_t>(Op::REMOVE)) kv.erase(key);
    else if (e.op == static_cast<uint8_t>(Op::PUT_U8)) kv[key] = std::string("\x01") + e.value;
    else kv[key] = e.value;
    after();
    return true;
  }
  bool purgeLocalData() { if (step()) return false; localData = ""; after(); return true; }
};

static CredentialSlots slots(const char* tok, const char* srv, const char* st,
                             const char* asrv, const char* atok, const char* ast) {
  CredentialSlots s{};
  copyText(s.token, sizeof(s.token), tok); copyText(s.tokenServer, sizeof(s.tokenServer), srv);
  copyText(s.station, sizeof(s.station), st); copyText(s.altServer, sizeof(s.altServer), asrv);
  copyText(s.altToken, sizeof(s.altToken), atok); copyText(s.altStation, sizeof(s.altStation), ast);
  return s;
}

static void seed(FaultStore& s, const CredentialSlots& c, const char* server, const char* agent) {
  s.kv.clear();
  auto put = [&](uint8_t ns, const char* key, const char* v) { if (v && v[0]) s.kv[FaultStore::k(ns, key)] = v; };
  put(0, "token", c.token); put(0, "token_srv", c.tokenServer); put(0, "station", c.station);
  put(0, "alt_srv", c.altServer); put(0, "alt_token", c.altToken); put(0, "alt_station", c.altStation);
  put(1, "server", server); put(1, "ota_agent", agent); put(1, "data_origin", server);
  s.kv[FaultStore::k(2, "agent_src")] = std::string("\x01") + "3";
}

// The switch the 2026-12-03 incident needed: DEV -> production, restoring the
// production credential from the spare slot, dropping the DEV Agent.
static Journal incidentJournal(Plan& p) {
  const CredentialSlots stored = slots("DEVTOKEN", "https://dev.mesflow.net", "LASER-01",
                                       "https://mesflow.net:443", "PRODTOKEN", "LASER-01");
  CHECK(plan("https://dev.mesflow.net", "https://mesflow.net:443", "DEVTOKEN", "LASER-01", stored, false, p) ==
        mfcred::Switch::RESTORE_FROM_SPARE);
  Journal j; beginJournal(j, "https://mesflow.net:443", 7, true);
  CHECK(addCredentialEntries(j, p.target));
  CHECK(putOrRemove(j, Ns::CFG, "server", "https://mesflow.net:443"));
  CHECK(putOrRemove(j, Ns::CFG, "ota_agent", ""));
  CHECK(putOrRemove(j, Ns::CFG, "agent_origin", ""));
  CHECK(putOrRemove(j, Ns::CFG, "station", p.station));
  CHECK(putOrRemove(j, Ns::CFG, "data_origin", "https://mesflow.net:443"));
  CHECK(addEntry(j, Ns::OTA, Op::PUT_U8, "agent_src", "0"));
  sealJournal(j);
  return j;
}

static std::map<std::string, std::string> expectedNew() {
  FaultStore s;
  Plan p; const Journal j = incidentJournal(p);
  seed(s, slots("DEVTOKEN", "https://dev.mesflow.net", "LASER-01", "https://mesflow.net:443", "PRODTOKEN", "LASER-01"),
       "https://dev.mesflow.net", "https://dev.mesflow.net/agent");
  CHECK(commit(s, j) == Outcome::APPLIED);
  return s.kv;
}

static void planCases() {
  Plan p;
  const CredentialSlots none{};
  // NO_CHANGE keeps everything (trailing slash / case)
  CHECK(plan("https://dev.mesflow.net", "https://DEV.mesflow.net/", "T", "S", none, false, p) == mfcred::Switch::NO_CHANGE);
  CHECK(p.bound && std::string(p.token) == "T");
  // busy queue refuses before anything else
  CHECK(plan("https://a.example", "https://b.example", "T", "S", none, true, p) == mfcred::Switch::REFUSE_QUEUE_BUSY);
  // STASH: current credential -> spare, unbound on the new server
  CHECK(plan("https://a.example", "https://b.example", "TA", "SA", slots("TA", "https://a.example", "SA", "", "", ""), false, p) ==
        mfcred::Switch::STASH_AND_UNBIND);
  CHECK(!p.bound && !p.token[0] && !p.target.token[0] && !p.target.tokenServer[0]);
  CHECK(std::string(p.target.altServer) == "https://a.example" && std::string(p.target.altToken) == "TA");
  // RESTORE: the incident pairing
  incidentJournal(p);
  CHECK(p.bound && std::string(p.token) == "PRODTOKEN" && std::string(p.target.tokenServer) == "https://mesflow.net:443");
  CHECK(std::string(p.target.altToken) == "DEVTOKEN" && std::string(p.target.altServer) == "https://dev.mesflow.net");
  // RESTORE while unbound with no current token: spare emptied
  CHECK(plan("https://a.example", "https://b.example", "", "S", slots("", "", "", "https://b.example", "TB", "SB"), false, p) ==
        mfcred::Switch::RESTORE_FROM_SPARE);
  CHECK(p.bound && !p.target.altToken[0] && !p.target.altServer[0] && std::string(p.station) == "SB");
  // CHANGE_UNBOUND, stored token of the old server moves to the spare
  CHECK(plan("https://a.example", "https://b.example", "", "S", slots("TA", "https://a.example", "SA", "", "", ""), false, p) ==
        mfcred::Switch::CHANGE_UNBOUND);
  CHECK(!p.bound && std::string(p.target.altToken) == "TA" && !p.target.token[0]);
  // CHANGE_UNBOUND, stored token already belongs to the new server: bound again
  CHECK(plan("https://a.example", "https://b.example", "", "S", slots("TB", "https://b.example", "SB", "", "", ""), false, p) ==
        mfcred::Switch::CHANGE_UNBOUND);
  CHECK(p.bound && std::string(p.token) == "TB" && slotsEqual(p.target, slots("TB", "https://b.example", "SB", "", "", "")));
  // CHANGE_UNBOUND used to OVERWRITE a third server's spare credential: refused now
  CHECK(plan("https://a.example", "https://b.example", "", "S",
             slots("TA", "https://a.example", "SA", "https://c.example", "TC", "SC"), false, p) ==
        mfcred::Switch::REFUSE_SPARE_OCCUPIED);
  CHECK(std::string(p.target.altToken) == "TC");
  // third server while the spare is occupied (bound)
  CHECK(plan("https://a.example", "https://c.example", "TA", "SA",
             slots("TA", "https://a.example", "SA", "https://b.example", "TB", "SB"), false, p) ==
        mfcred::Switch::REFUSE_SPARE_OCCUPIED);
}

static void journalBasics() {
  Plan p; Journal j = incidentJournal(p);
  CHECK(journalValid(j));
  Journal bad = j; bad.entries[0].value[0] ^= 1; CHECK(!journalValid(bad));
  bad = j; bad.magic = 0; CHECK(!journalValid(bad));
  bad = j; bad.count = kMaxEntries + 1; CHECK(!journalValid(bad));
  Journal full; beginJournal(full, "https://x.example", 1, false);
  for (int i = 0; i < kMaxEntries; ++i) CHECK(addEntry(full, Ns::CFG, Op::REMOVE, "k", ""));
  CHECK(!addEntry(full, Ns::CFG, Op::REMOVE, "k", ""));
  CHECK(!addEntry(full, Ns::CFG, Op::REMOVE, "a_key_that_is_too_long", ""));
  // A token for the same server is never written without its server label
  bool hasTok = false, hasSrv = false;
  for (uint8_t i = 0; i < j.count; ++i) {
    if (!strcmp(j.entries[i].key, "token") && j.entries[i].op == 1) hasTok = true;
    if (!strcmp(j.entries[i].key, "token_srv") && j.entries[i].op == 1) hasSrv = true;
  }
  CHECK(hasTok && hasSrv);
  // Commit of an invalid journal changes nothing
  FaultStore s; seed(s, slots("T", "https://a.example", "S", "", "", ""), "https://a.example", "");
  const auto before = s.kv;
  CHECK(commit(s, bad) == Outcome::NOT_COMMITTED && s.kv == before && !s.journalPresent && s.ops == 0);
}

// Every single-call failure and every power cut, followed by boot recovery.
static void faultSchedules() {
  const auto NEW = expectedNew();
  const CredentialSlots OLD_SLOTS = slots("DEVTOKEN", "https://dev.mesflow.net", "LASER-01",
                                          "https://mesflow.net:443", "PRODTOKEN", "LASER-01");
  FaultStore ref; seed(ref, OLD_SLOTS, "https://dev.mesflow.net", "https://dev.mesflow.net/agent");
  const auto OLD = ref.kv;
  Plan p; const Journal j = incidentJournal(p);
  const int totalOps = 1 + 1 + j.count + 1;   // journal, purge, entries, remove

  int schedules = 0;
  for (int n = 0; n < totalOps; ++n) {
    // (a) power cut right after call n, then boot
    {
      FaultStore s; seed(s, OLD_SLOTS, "https://dev.mesflow.net", "https://dev.mesflow.net/agent");
      s.cutAfter = n;
      bool cut = false;
      try { commit(s, j); } catch (const PowerCut&) { cut = true; }
      CHECK(cut);
      s.cutAfter = -1;
      Journal r; const Recovery rec = recover(s, r);
      CHECK(rec == Recovery::COMPLETED || rec == Recovery::NONE);
      CHECK(!s.journalPresent);
      if (rec == Recovery::NONE) { CHECK(n == totalOps - 1 ? s.kv == NEW : s.kv == OLD); }
      else CHECK(s.kv == NEW);
      if (s.kv == NEW) CHECK(s.localData.empty());   // never the old cache under the new server
      ++schedules;
    }
    // (b) call n fails; the outcome must be truthful
    {
      FaultStore s; seed(s, OLD_SLOTS, "https://dev.mesflow.net", "https://dev.mesflow.net/agent");
      s.failAt = n;
      const Outcome o = commit(s, j);
      if (n == 0) { CHECK(o == Outcome::NOT_COMMITTED); CHECK(s.kv == OLD && !s.journalPresent && s.localData == "old-cache"); }
      else CHECK(o == Outcome::PENDING_REBOOT && s.journalPresent);
      s.failAt = -1;
      Journal r; const Recovery rec = recover(s, r);
      if (o == Outcome::NOT_COMMITTED) CHECK(rec == Recovery::NONE && s.kv == OLD);
      else CHECK(rec == Recovery::COMPLETED && s.kv == NEW && s.localData.empty());
      ++schedules;
    }
    // (c) storage dead from call n on: boot recovery keeps failing -> FAILED (fail closed)
    if (n > 0) {
      FaultStore s; seed(s, OLD_SLOTS, "https://dev.mesflow.net", "https://dev.mesflow.net/agent");
      s.failFrom = n;
      CHECK(commit(s, j) == Outcome::PENDING_REBOOT);
      Journal r; CHECK(recover(s, r) == Recovery::FAILED);
      CHECK(s.journalPresent);                 // the redo log is never lost
      s.failFrom = -1;
      CHECK(recover(s, r) == Recovery::COMPLETED && s.kv == NEW);
      ++schedules;
    }
  }
  // (d) power cut DURING recovery itself, at every point, then another boot
  for (int n = 0; n < totalOps; ++n) {
    FaultStore s; seed(s, OLD_SLOTS, "https://dev.mesflow.net", "https://dev.mesflow.net/agent");
    s.failFrom = 1;                            // journal written, nothing else
    CHECK(commit(s, j) == Outcome::PENDING_REBOOT);
    s.failFrom = -1; s.ops = 0; s.cutAfter = n;
    Journal r;
    try { recover(s, r); } catch (const PowerCut&) {}
    s.cutAfter = -1;
    const Recovery rec = recover(s, r);
    CHECK(rec == Recovery::COMPLETED || (rec == Recovery::NONE && s.kv == NEW));
    CHECK(s.kv == NEW);
    ++schedules;
  }
  // (e) a corrupt journal blob is never applied and never ignored
  {
    FaultStore s; seed(s, OLD_SLOTS, "https://dev.mesflow.net", "https://dev.mesflow.net/agent");
    s.corruptJournalWrite = true;
    // read-back catches it, the bad blob is removed: truthfully "nothing changed"
    CHECK(commit(s, j) == Outcome::NOT_COMMITTED && !s.journalPresent && s.kv == OLD);
    // a blob that rots at rest is refused at boot (fail closed), not applied
    s.journal = j; s.journal.entries[2].value[0] ^= 0x01; s.journalPresent = true;
    Journal r; CHECK(recover(s, r) == Recovery::CORRUPT);
    CHECK(s.kv == OLD && s.journalPresent);
  }
  std::printf("fault schedules: %d\n", schedules);
  CHECK(schedules >= 3 * totalOps - 1 + totalOps);
}

static void urls() {
  CHECK(serverUrlAcceptable("https://mesflow.net"));
  CHECK(serverUrlAcceptable("https://mesflow.net:443"));
  CHECK(serverUrlAcceptable("https://dev.mesflow.net/"));
  CHECK(!serverUrlAcceptable("http://mesflow.net"));              // the removed fallback
  CHECK(!serverUrlAcceptable("http://dev.mesflow.net"));
  CHECK(!serverUrlAcceptable("http://8.8.8.8:8000"));
  CHECK(!serverUrlAcceptable("http://192.169.1.10"));
  CHECK(!serverUrlAcceptable("http://172.32.0.1"));
  CHECK(serverUrlAcceptable("http://192.168.1.10:8000"));
  CHECK(serverUrlAcceptable("http://10.0.0.5"));
  CHECK(serverUrlAcceptable("http://172.16.4.2:5000"));
  CHECK(serverUrlAcceptable("http://127.0.0.1:8000"));
  CHECK(serverUrlAcceptable("http://mesflow-dev.local:8000"));
  CHECK(!serverUrlAcceptable("http://user@192.168.1.10"));
  CHECK(!serverUrlAcceptable("http://192.168.1.10.evil.com"));
  CHECK(!serverUrlAcceptable("http://10.0.0.256"));
  CHECK(!serverUrlAcceptable("ftp://mesflow.net"));
  CHECK(!serverUrlAcceptable("https://"));
  CHECK(!serverUrlAcceptable("https://evil@mesflow.net"));
  CHECK(!serverUrlAcceptable(nullptr));
  std::string longUrl = "https://" + std::string(200, 'a') + ".net";
  CHECK(!serverUrlAcceptable(longUrl.c_str()));
}

static void origins() {
  CHECK(dataOriginAction("", "https://mesflow.net", false) == OriginAction::STAMP_PURGE_CATALOG);
  CHECK(dataOriginAction(nullptr, "https://mesflow.net", true) == OriginAction::STAMP_PURGE_CATALOG);
  CHECK(dataOriginAction("https://mesflow.net/", "https://MESFLOW.net", true) == OriginAction::KEEP);
  CHECK(dataOriginAction("https://dev.mesflow.net", "https://mesflow.net", false) == OriginAction::PURGE_ALL);
  CHECK(dataOriginAction("https://dev.mesflow.net", "https://mesflow.net", true) == OriginAction::QUARANTINE);
  CHECK(!kFollowRedirects);
}

// #63 review blocker 1: public http://H stored by older firmware.
static void httpsMigration() {
  char up[kServerCap];
  CHECK(httpsUpgradeOf("http://dev.mesflow.net", up, sizeof up) && std::string(up) == "https://dev.mesflow.net");
  CHECK(httpsUpgradeOf("http://Dev.MesFlow.net/", up, sizeof up) && std::string(up) == "https://dev.mesflow.net/");
  CHECK(httpsUpgradeOf("http://mesflow.net/mes", up, sizeof up) && std::string(up) == "https://mesflow.net/mes");
  CHECK(!httpsUpgradeOf("https://mesflow.net", up, sizeof up));            // already https
  CHECK(!httpsUpgradeOf("http://192.168.1.10:8000", up, sizeof up));       // LAN http stays acceptable
  CHECK(!httpsUpgradeOf("http://mesflow.net:8000", up, sizeof up));        // non-default port: other service
  CHECK(!httpsUpgradeOf("http://a@mesflow.net", up, sizeof up));
  CHECK(!httpsUpgradeOf("http://mesflow.net?@evil.net", up, sizeof up));
  CHECK(isHttpsMigration("http://dev.mesflow.net", "https://dev.mesflow.net/"));
  CHECK(!isHttpsMigration("http://dev.mesflow.net", "https://mesflow.net"));
  CHECK(!isHttpsMigration("http://dev.mesflow.net", "https://dev.mesflow.net:8443"));
  CHECK(!isHttpsMigration("https://dev.mesflow.net", "https://dev.mesflow.net"));

  Plan p;
  // (a) unsent events: busy=true must not refuse; token kept and relabelled
  CHECK(plan("http://dev.mesflow.net", "https://dev.mesflow.net", "", "LASER-01",
             slots("DEVTOKEN", "http://dev.mesflow.net", "LASER-01", "", "", ""), true, p) == mfcred::Switch::MIGRATE_TO_HTTPS);
  CHECK(p.bound && std::string(p.token) == "DEVTOKEN" && std::string(p.station) == "LASER-01");
  CHECK(slotsEqual(p.target, slots("DEVTOKEN", "https://dev.mesflow.net", "LASER-01", "", "", "")));
  // (b) production credential in the spare slot: untouched, no refusal
  CHECK(plan("http://dev.mesflow.net", "https://dev.mesflow.net", "", "LASER-01",
             slots("DEVTOKEN", "http://dev.mesflow.net", "LASER-01", "https://mesflow.net:443", "PRODTOKEN", "LASER-01"),
             false, p) == mfcred::Switch::MIGRATE_TO_HTTPS);
  CHECK(p.bound && std::string(p.token) == "DEVTOKEN");
  CHECK(slotsEqual(p.target, slots("DEVTOKEN", "https://dev.mesflow.net", "LASER-01",
                                   "https://mesflow.net:443", "PRODTOKEN", "LASER-01")));
  // (c) no events, no spare, legacy unlabelled token: kept, labelled, bound
  CHECK(plan("http://dev.mesflow.net", "https://dev.mesflow.net", "", "S", slots("T", "", "S", "", "", ""), false, p) ==
        mfcred::Switch::MIGRATE_TO_HTTPS);
  CHECK(p.bound && slotsEqual(p.target, slots("T", "https://dev.mesflow.net", "S", "", "", "")));
  // the spare labelled for the http URL is relabelled too; a third server's token never becomes usable
  CHECK(plan("http://dev.mesflow.net", "https://dev.mesflow.net", "", "S",
             slots("TX", "https://x.example", "SX", "http://dev.mesflow.net", "TD", "SD"), false, p) ==
        mfcred::Switch::MIGRATE_TO_HTTPS);
  CHECK(!p.bound && p.token[0] == '\0');
  CHECK(slotsEqual(p.target, slots("TX", "https://x.example", "SX", "https://dev.mesflow.net", "TD", "SD")));
  // never a migration to another host
  CHECK(plan("http://dev.mesflow.net", "https://mesflow.net", "", "S",
             slots("T", "http://dev.mesflow.net", "S", "", "", ""), true, p) == mfcred::Switch::REFUSE_QUEUE_BUSY);

  // power cut / NVS failure at every write of a migration journal: old or new only
  const CredentialSlots before = slots("DEVTOKEN", "http://dev.mesflow.net", "LASER-01",
                                       "https://mesflow.net:443", "PRODTOKEN", "LASER-01");
  CHECK(plan("http://dev.mesflow.net", "https://dev.mesflow.net", "", "LASER-01", before, true, p) ==
        mfcred::Switch::MIGRATE_TO_HTTPS);
  Journal j; beginJournal(j, "https://dev.mesflow.net", 7, false);
  CHECK(addCredentialEntries(j, p.target));
  CHECK(putOrRemove(j, Ns::CFG, "server", "https://dev.mesflow.net"));
  CHECK(putOrRemove(j, Ns::CFG, "data_origin", "https://dev.mesflow.net"));
  sealJournal(j);
  FaultStore ref; seed(ref, before, "http://dev.mesflow.net", "");
  const auto oldState = ref.kv;
  { FaultStore n; seed(n, before, "http://dev.mesflow.net", ""); CHECK(commit(n, j) == Outcome::APPLIED); }
  FaultStore done; seed(done, before, "http://dev.mesflow.net", ""); commit(done, j);
  const auto newState = done.kv;
  CHECK(newState.at("0/token") == "DEVTOKEN" && newState.at("0/alt_token") == "PRODTOKEN");
  CHECK(newState.at("0/token_srv") == "https://dev.mesflow.net" && newState.at("1/server") == "https://dev.mesflow.net");
  for (int cut = 0; cut < 12; ++cut) {
    FaultStore s; seed(s, before, "http://dev.mesflow.net", ""); s.cutAfter = cut;
    try { commit(s, j); } catch (const PowerCut&) {}
    s.cutAfter = -1; Journal r; recover(s, r);
    CHECK(s.kv == oldState || s.kv == newState);
    CHECK(s.localData == "old-cache");   // a migration never purges caches or queues
  }
}

int main() {
  planCases(); journalBasics(); faultSchedules(); urls(); origins(); httpsMigration();
  std::printf("%d/%d checks passed\n", checks - failures, checks);
  return failures ? 1 : 0;
}
