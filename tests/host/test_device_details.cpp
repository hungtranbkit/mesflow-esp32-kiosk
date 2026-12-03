// Host tests for esp/mesflow_device_details.h (heartbeat device details v1).
#include <cstdio>
#include <cstring>
#include <string>
#include "../../esp/mesflow_device_details.h"

using namespace mfdetails;
static int failures = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++failures; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static std::string ssid(const std::string& raw, size_t cap = kSsidCap) {
  char out[64];
  sanitizeSsid(raw.data(), raw.size(), out, cap);
  return out;
}

static bool validUtf8Printable(const std::string& s) {
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = s[i];
    if (c < 0x20 || c == 0x7F) return false;
    size_t n = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3 : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
    if (!n || i + n > s.size()) return false;
    for (size_t k = 1; k < n; ++k) if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
    i += n;
  }
  return true;
}

static void ssids() {
  CHECK(ssid("PLANT-WIFI-1") == "PLANT-WIFI-1");
  CHECK(ssid("Plant WiFi 5G") == "Plant WiFi 5G");
  CHECK(ssid("") == "");
  CHECK(ssid("a\nb\tc\x7f" "d") == "a?b?c?d");                  // control bytes
  CHECK(ssid("Xưởng 1") == "Xưởng 1");                           // valid Vietnamese UTF-8 kept
  CHECK(ssid(std::string(40, 'A')) == std::string(32, 'A'));     // 802.11 limit
  CHECK(ssid("ab\xff\xfe" "cd") == "ab??cd");                    // invalid bytes
  CHECK(ssid("\xc0\xaf") == "??");                               // overlong '/'
  CHECK(ssid("\xed\xa0\x80") == "???");                          // UTF-16 surrogate
  CHECK(ssid("\xc2\x85x") == "??x");                             // C1 control (NEL)
  CHECK(ssid("ok\xe1\xbb") == "ok??");                           // truncated sequence
  CHECK(ssid(std::string("a\0b", 3)) == "a");                    // embedded NUL ends it
  // a multi-byte char that would cross the output cap is dropped whole
  const std::string thirty = std::string(30, 'A');
  CHECK(ssid(thirty + "ư", 32) == thirty);                        // 30 + 2 bytes > 31 usable
  CHECK(ssid(thirty + "ư", 33) == thirty + "ư");
  // 32 input bytes ending mid-character: the partial char becomes '?'
  CHECK(ssid(std::string(31, 'B') + "ư") == std::string(31, 'B') + "?");
  CHECK(sanitizeSsid(nullptr, 5, nullptr, 0) == 0);
  char one[1]; CHECK(sanitizeSsid("abc", 3, one, sizeof(one)) == 0 && one[0] == '\0');
  // exhaustive-ish: every single byte and byte pair stays printable valid UTF-8
  for (int a = 0; a < 256; ++a)
    for (int b = 0; b < 256; b += 7) {
      const char raw[3] = {static_cast<char>(a), static_cast<char>(b), 'z'};
      char out[kSsidCap];
      const size_t n = sanitizeSsid(raw, 3, out, sizeof(out));
      if (!validUtf8Printable(std::string(out, n)) || n > kSsidMaxBytes || std::strlen(out) != n) {
        CHECK(false); a = 256; break;
      }
    }
}

static void origins() {
  char o[kOriginCap];
  CHECK(serverOrigin("https://mesflow.net", o, sizeof o) && std::string(o) == "https://mesflow.net");
  CHECK(serverOrigin("https://MesFlow.NET:443/api/x?y=1", o, sizeof o) && std::string(o) == "https://mesflow.net");   // canonical
  CHECK(serverOrigin("https://dev.mesflow.net:8443/", o, sizeof o) && std::string(o) == "https://dev.mesflow.net:8443");
  CHECK(!serverOrigin("https://mesflow.net?@evil.example/", o, sizeof o));                                 // strict authority (#63)
  CHECK(serverOrigin("http://192.168.1.10:8000/", o, sizeof o) && std::string(o) == "http://192.168.1.10:8000");
  CHECK(!serverOrigin("https://user:pass@mesflow.net", o, sizeof o) && o[0] == '\0');   // never leak userinfo
  CHECK(!serverOrigin("", o, sizeof o) && o[0] == '\0');
  CHECK(!serverOrigin("mesflow.net", o, sizeof o));
  CHECK(!serverOrigin("ftp://mesflow.net", o, sizeof o));
  CHECK(!serverOrigin(nullptr, o, sizeof o));
  char tiny[8]; CHECK(!serverOrigin("https://mesflow.net", tiny, sizeof tiny));
}

static void contract() {
  CHECK(kVersion == 1);
  CHECK(kAddedKeyCount == 8);
  for (size_t i = 0; i < kAddedKeyCount; ++i) {
    const std::string k = kAddedKeys[i];
    for (const char* bad : {"pass", "token", "secret", "scan", "worker", "employee"})
      CHECK(k.find(bad) == std::string::npos);
    for (const char* reused : {"wifi_rssi", "ip", "device_id", "device_name", "firmware_version",
                               "firmware_build", "uptime_seconds", "boot_id", "boot_reason"})
      CHECK(k != reused);                                          // reuse, never duplicate
  }
}

int main() {
  ssids(); origins(); contract();
  std::printf("%d/%d device details checks passed\n", checks - failures, checks);
  return failures ? 1 : 0;
}
