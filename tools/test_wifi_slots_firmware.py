"""Executable harness: the REAL firmware Wi-Fi slot code (globals, NVS writers,
legacy migration, per-slot local provisioning, factory reset) against an
in-memory NVS fake. Proves: only Wi-Fi keys change, legacy slots stay
byte-identical, version is written last, write failures roll back, and no
password ever reaches Serial output."""
import subprocess
from pathlib import Path

from test_enrollment_display import function

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp" / "mesflow_app.cpp").read_text()

PREFIX = r'''
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include "mesflow_wifi_failover_policy.h"
struct String : std::string {
  using std::string::string;
  String(const std::string& s) : std::string(s) {}
  String(int v) : std::string(std::to_string(v)) {}
  void trim() { auto a = find_first_not_of(' '); auto b = find_last_not_of(' ');
                *this = a == npos ? String("") : String(substr(a, b - a + 1)); }
};
size_t strlcpy(char* d, const char* s, size_t n) { std::snprintf(d, n, "%s", s); return std::strlen(s); }
std::string serialOut;
struct { void printf(const char* f, ...) { char b[512]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); serialOut += b; } } Serial;
std::map<std::string, std::string> nvs;
std::map<std::string, int> u8;
std::string failKey;  // a put to this key silently does not stick
std::vector<std::string> writes;
struct Preferences {
  bool begin(const char* ns, bool ro) { assert(std::string(ns) == "mesflow_cfg" && !ro); return true; }
  void end() {}
  size_t putString(const char* k, const char* v) { writes.push_back(k); if (failKey != k) nvs[k] = v; return std::strlen(v); }
  bool isKey(const char* k) { return nvs.count(k) || u8.count(k); }
  String getString(const char* k, const char* d) { return nvs.count(k) ? String(nvs[k]) : String(d); }
  void putUChar(const char* k, uint8_t v) { writes.push_back(k); if (failKey != k) u8[k] = v; }
  uint8_t getUChar(const char* k, uint8_t d) { return u8.count(k) ? u8[k] : d; }
};
'''

MAIN = r'''
static void legacyDevice() {
  nvs.clear(); u8.clear(); writes.clear(); failKey.clear(); serialOut.clear();
  nvs = {{"wifi_ssid", "fixture-primary"}, {"wifi_pass", "SECRET-PRIMARY"},
         {"wifi_ssid2", "fixture-test"}, {"wifi_pass2", "SECRET-FALLBACK"},
         {"wifi_ssid3", ""}, {"wifi_pass3", ""},
         {"server", "https://fixture.example"}, {"device_id", "FIXTURE-1"}, {"station", "ST-1"}};
  // RAM view after loadDeviceConfig's in-RAM migration step.
  char ss[mfwifi::SLOT_COUNT][mfwifi::SSID_CAP] = {{"fixture-primary"}, {"fixture-test"}, {""}};
  char pp[mfwifi::SLOT_COUNT][mfwifi::PASS_CAP] = {{"SECRET-PRIMARY"}, {"SECRET-FALLBACK"}, {""}};
  uint8_t prov = 0;
  mfwifi::migrateLegacy(ss, pp, prov);
  for (int k = 0; k < mfwifi::SLOT_COUNT; ++k) { strlcpy(wifiSsidBuf(k), ss[k], 33); strlcpy(wifiPassBuf(k), pp[k], 65); }
  wifiProvisioned = prov;
}

int main() {
  // 1. Migration writes ONLY new slot keys + meta; legacy/other keys untouched.
  legacyDevice();
  const auto before = nvs;
  migrateWifiSlotsInNvs();
  for (const auto& kv : before) assert(nvs[kv.first] == kv.second);
  for (const auto& w : writes)
    assert(w == "wifi_prov" || w == "wifi_ver" ||
           w.rfind("wifi_ssid", 0) == 0 && w.size() == 10 && w[9] >= '4' && w[9] <= '8' ||
           w.rfind("wifi_pass", 0) == 0 && w.size() == 10 && w[9] >= '4' && w[9] <= '8');
  assert(writes.back() == "wifi_ver" && u8["wifi_ver"] == mfwifi::SLOT_SCHEMA_VERSION);
  assert(nvs["wifi_ssid4"] == "KIMEXVN-OFFICE" && nvs["wifi_ssid7"] == "KIMEX-FACTORY" && nvs["wifi_ssid8"] == "");
  for (int k = 4; k <= 8; ++k) assert(nvs["wifi_pass" + std::to_string(k)].empty());
  assert(serialOut.find("OK") != std::string::npos);

  // 2. A failed slot write leaves NO version stamp -> next boot retries.
  legacyDevice(); failKey = "wifi_ssid6";
  migrateWifiSlotsInNvs();
  assert(!u8.count("wifi_ver") && serialOut.find("retry next boot") != std::string::npos);

  // 3. Local password entry for a factory label (SSID kept), then usable.
  legacyDevice(); migrateWifiSlotsInNvs(); writes.clear();
  String err;
  assert(!wifiSlotUsable(3));
  assert(setWifiSlotFromRequest(3, false, "", "SECRET-OFFICE-PW", false, false, err));
  assert(wifiSlotUsable(3) && !strcmp(wifiSsidBuf(3), "KIMEXVN-OFFICE"));
  assert(nvs["wifi_ssid4"] == "KIMEXVN-OFFICE" && nvs["wifi_pass4"] == "SECRET-OFFICE-PW");
  assert(u8["wifi_prov"] == (1 << 3));
  for (const auto& w : writes) assert(w == "wifi_ssid4" || w == "wifi_pass4" || w == "wifi_prov" || w == "wifi_ver");
  assert(nvs["wifi_pass"] == "SECRET-PRIMARY" && nvs["wifi_pass2"] == "SECRET-FALLBACK" && nvs["server"] == "https://fixture.example");

  // 4. Four+ provisioned profiles; open network is an explicit choice.
  assert(setWifiSlotFromRequest(4, false, "", "SECRET-VN-PW-12", false, false, err));
  assert(setWifiSlotFromRequest(6, true, "KIMEX-FACTORY", "", true, false, err));
  int usable = 0; for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) usable += wifiSlotUsable(k);
  assert(usable == 5);  // primary, fallback, 3 labels provisioned
  assert(!wifiSlotUsable(5));  // "Kimex - Viet Nam" still has no password

  // 5. Validation: refusals write nothing and keep RAM.
  writes.clear();
  assert(!setWifiSlotFromRequest(5, false, "", "", false, false, err));          // no password, not open
  assert(!setWifiSlotFromRequest(5, false, "", "short", false, false, err));     // < 8 chars
  assert(!setWifiSlotFromRequest(5, false, "", "x", true, false, err));          // open with password
  assert(!setWifiSlotFromRequest(5, true, "fixture-primary", "SECRET-DUP-PW", false, false, err));  // duplicate
  assert(!setWifiSlotFromRequest(0, false, "", "", false, true, err));           // cannot clear primary
  assert(!setWifiSlotFromRequest(8, false, "", "SECRET-OOR-PW", false, false, err));
  assert(writes.empty() && !wifiSlotUsable(5));

  // 6. Write failure rolls RAM back and keeps the previous NVS value.
  failKey = "wifi_pass5";
  assert(!setWifiSlotFromRequest(4, false, "", "SECRET-NEW-PW-99", false, false, err));
  assert(!strcmp(wifiPassBuf(4), "SECRET-VN-PW-12") && nvs["wifi_pass5"] == "SECRET-VN-PW-12" && wifiSlotUsable(4));
  failKey.clear();

  // 7. Clearing a slot removes its password and makes it unusable.
  assert(setWifiSlotFromRequest(4, false, "", "", false, true, err));
  assert(!wifiSlotUsable(4) && nvs["wifi_ssid5"].empty() && nvs["wifi_pass5"].empty());

  // 8. Factory reset of Wi-Fi: every password gone, labels back, other keys kept.
  resetWifiSlotsToFactoryLabels();
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) assert(!wifiSlotUsable(k) && !wifiPassBuf(k)[0]);
  assert(nvs["wifi_pass"].empty() && nvs["wifi_pass2"].empty() && nvs["wifi_ssid4"] == "KIMEXVN-OFFICE");
  assert(nvs["server"] == "https://fixture.example" && nvs["device_id"] == "FIXTURE-1");

  // 9. No password ever reached Serial.
  assert(serialOut.find("SECRET") == std::string::npos);
  puts("wifi slots firmware: migration, persistence, local provisioning, rollback, no leak PASS");
}
'''


def test_wifi_slot_firmware_paths(tmp_path):
    globals_ = SOURCE[SOURCE.index("char WIFI_SSID[33]"):SOURCE.index("char SERVER_BASE[192]")]
    keys = function(SOURCE, "static void wifiSlotKeys(int8_t k, char* ssidKey, char* passKey) {")
    globals_ = globals_[:globals_.index("// NVS keys:")]
    parts = [function(SOURCE, sig) for sig in (
        "static bool putVerifiedString(Preferences& p, const char* key, const char* value) {",
        "static bool persistWifiSlot(Preferences& p, int8_t k) {",
        "static bool persistWifiMeta(Preferences& p) {",
        "static void migrateWifiSlotsInNvs() {",
        "static bool setWifiSlotFromRequest(",
        "static void resetWifiSlotsToFactoryLabels() {")]
    cpp = tmp_path / "slots.cpp"
    cpp.write_text(PREFIX.replace("#include <map>", "#include <map>\n#include <vector>") + globals_ + keys + "\n" + "\n".join(parts) + MAIN)
    binary = tmp_path / "slots"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-parentheses",
                    "-I", str(ROOT / "esp"), str(cpp), "-o", str(binary)], check=True)
    result = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
    assert "PASS" in result.stdout
