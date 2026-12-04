"""Heartbeat device details v1: the REAL addHeartbeatDeviceDetails() /
removeHeartbeatDeviceDetails() from esp/mesflow_app.cpp, compiled against host
stubs, plus source contracts for where and how sendHeartbeat() uses them.

Payload rules checked: exactly the contract keys are added; no Wi-Fi password,
kiosk token, scan list or employee data can appear; SSID/origin are sanitised
and bounded; nothing is sent when disconnected; the optional set can be
removed so a full buffer never costs the base heartbeat.
"""
from pathlib import Path
import json
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text(encoding="utf-8")


def body(source: str, signature: str) -> str:
    start = source.index(signature)
    i = source.index("{", start)
    depth = 0
    for j in range(i, len(source)):
        depth += {"{": 1, "}": -1}.get(source[j], 0)
        if depth == 0:
            return source[start:j + 1] + "\n"
    raise AssertionError(signature)


HARNESS = r'''
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include "mesflow_usb_provision_policy.h"
#include "mesflow_device_details.h"

struct String {
  std::string s;
  String(const char* c = "") : s(c) {}
  String(const std::string& x) : s(x) {}
  const char* c_str() const { return s.c_str(); }
  size_t length() const { return s.size(); }
};
enum { WL_CONNECTED = 3, WL_DISCONNECTED = 6 };
struct WiFiStub {
  int st = WL_CONNECTED; std::string ssid = "PLANT-WIFI-1", mac = "02:00:00:aa:bb:01";
  int status() { return st; }
  String SSID() { return String(ssid); }
  String macAddress() { return String(mac); }
} WiFi;

// Minimal JsonDocument: ordered key -> serialized JSON value.
struct JsonDocument {
  std::map<std::string, std::string> v; bool full = false;
  struct Ref {
    JsonDocument& d; std::string k;
    static std::string esc(const char* s) {
      std::string o = "\"";
      for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
        if (*p == '"' || *p == '\\') { o += '\\'; o += static_cast<char>(*p); }
        else if (*p < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", *p); o += b; }
        else o += static_cast<char>(*p);
      }
      return o + "\"";
    }
    void set(const std::string& x) { if (!d.full) d.v[k] = x; }
    Ref& operator=(const char* s) { set(esc(s)); return *this; }
    Ref& operator=(char* s) { set(esc(s)); return *this; }
    Ref& operator=(int x) { set(std::to_string(x)); return *this; }
    Ref& operator=(unsigned x) { set(std::to_string(x)); return *this; }
    Ref& operator=(unsigned long x) { set(std::to_string(x)); return *this; }
    Ref& operator=(unsigned char x) { set(std::to_string(static_cast<unsigned>(x))); return *this; }
  };
  Ref operator[](const char* k) { return Ref{*this, k}; }
  void remove(const char* k) { v.erase(k); }
  std::string json() const {
    std::string o = "{"; bool first = true;
    for (auto& kv : v) { if (!first) o += ","; first = false; o += Ref::esc(kv.first.c_str()) + ":" + kv.second; }
    return o + "}";
  }
};

enum esp_reset_reason_t { ESP_RST_POWERON = 1, ESP_RST_SW = 3, ESP_RST_PANIC = 4 };
static const char* resetReasonName(esp_reset_reason_t r) { return r == ESP_RST_SW ? "SW" : r == ESP_RST_PANIC ? "PANIC" : "POWERON"; }
esp_reset_reason_t bootResetReason = ESP_RST_SW;
uint32_t kioskBootCount = 1234;
uint8_t abnormalBootStreak = 2;
char DEVICE_UUID[64] = "00000000-0000-4000-8000-000000000001";
char SERVER_BASE[192] = "https://mesflow.net:443";
// Secrets that must never appear in the payload:
char WIFI_PASSWORD[64] = "SENTINEL-WIFI-PASSWORD";
struct { char kioskToken[128] = "SENTINEL-KIOSK-TOKEN"; char workerName[64] = "SENTINEL-EMPLOYEE"; } rt;

#include "details_functions.h"

int main(int argc, char** argv) {
  const std::string scenario = argc > 1 ? argv[1] : "base";
  if (scenario == "hostile") {
    WiFi.ssid = std::string("Evil\"\n\\SSID\xff") + std::string(40, 'x');
    std::snprintf(SERVER_BASE, sizeof SERVER_BASE, "%s", "https://user:pw@mesflow.net/path?token=SENTINEL-KIOSK-TOKEN");
  } else if (scenario == "disconnected") {
    WiFi.st = WL_DISCONNECTED;
  } else if (scenario == "badmac") {
    WiFi.mac = "not-a-mac";
    DEVICE_UUID[0] = 0;
  }
  JsonDocument doc;
  doc["wifi_rssi"] = -61;          // base heartbeat fields stand in
  doc["device_id"] = "ESP32-KIOSK-001";
  addHeartbeatDeviceDetails(doc);
  std::printf("%s\n", doc.json().c_str());
  removeHeartbeatDeviceDetails(doc);
  std::printf("%s\n", doc.json().c_str());
  return 0;
}
'''

BASE_KEYS = {"wifi_rssi", "device_id"}


def run(source: str, scenario: str):
    functions = body(source, "static void addHeartbeatDeviceDetails(JsonDocument& request) {") + \
        body(source, "static void removeHeartbeatDeviceDetails(JsonDocument& request) {")
    with tempfile.TemporaryDirectory(prefix="hb-details-") as d:
        d = Path(d)
        (d / "details_functions.h").write_text(functions, encoding="utf-8")
        (d / "h.cpp").write_text(HARNESS, encoding="utf-8")
        c = subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                            "-I", str(ROOT / "esp"), "-I", str(d), str(d / "h.cpp"), "-o", str(d / "t")],
                           capture_output=True, text=True)
        if c.returncode:
            raise AssertionError(c.stderr[-3000:])
        r = subprocess.run([str(d / "t"), scenario], capture_output=True, text=True, errors="replace",
                           check=True, timeout=30)
    added, removed = r.stdout.splitlines()
    return json.loads(added), json.loads(removed), added


class HeartbeatDeviceDetails(unittest.TestCase):
    def test_contract_payload(self):
        added, removed, raw = run(SOURCE, "base")
        self.assertEqual(added["device_details_version"], 1)
        self.assertEqual(added["wifi_ssid"], "PLANT-WIFI-1")
        self.assertEqual(added["mac_address"], "02:00:00:AA:BB:01")       # canonical upper case
        self.assertEqual(added["device_uuid"], "00000000-0000-4000-8000-000000000001")
        self.assertEqual(added["server_origin"], "https://mesflow.net")   # canonical: default port dropped (#63)
        self.assertEqual((added["boot_count"], added["reset_reason"], added["abnormal_boot_streak"]), (1234, "SW", 2))
        self.assertEqual(set(added) - BASE_KEYS, {
            "device_details_version", "wifi_ssid", "mac_address", "device_uuid", "server_origin",
            "boot_count", "reset_reason", "abnormal_boot_streak"})
        for secret in ("SENTINEL-WIFI-PASSWORD", "SENTINEL-KIOSK-TOKEN", "SENTINEL-EMPLOYEE"):
            self.assertNotIn(secret, raw)
        self.assertEqual(set(removed), BASE_KEYS, "removal must leave exactly the base heartbeat")

    def test_hostile_values_are_sanitised_and_bounded(self):
        added, _, raw = run(SOURCE, "hostile")
        self.assertLessEqual(len(added["wifi_ssid"].encode()), 32)
        self.assertTrue(added["wifi_ssid"].startswith('Evil"?\\SSID?'))
        self.assertNotIn("server_origin", added)     # userinfo: never sent
        self.assertNotIn("SENTINEL-KIOSK-TOKEN", raw)
        self.assertNotIn("pw@", raw)

    def test_disconnected_and_unknown_identity_omit_fields(self):
        added, _, _ = run(SOURCE, "disconnected")
        self.assertNotIn("wifi_ssid", added)
        added, _, _ = run(SOURCE, "badmac")
        self.assertNotIn("mac_address", added)
        self.assertNotIn("device_uuid", added)

    def test_worst_case_details_fit_a_bounded_budget(self):
        # 32-byte SSID, 199-byte origin, max integers: the optional block stays small
        # relative to the 1536-byte heartbeat buffer (and is dropped if it does not fit).
        worst = {"device_details_version": 1, "wifi_ssid": "x" * 32, "mac_address": "AA:BB:CC:DD:EE:FF",
                 "device_uuid": "f" * 63, "server_origin": "h" * 199, "boot_count": 4294967295,
                 "reset_reason": "TASK-WDT", "abnormal_boot_streak": 255}
        self.assertLessEqual(len(json.dumps(worst, separators=(",", ":"))), 512)

    def test_worst_case_heartbeat_fits_the_buffer(self):
        """Every string field at its firmware buffer cap (ASCII), integers at max:
        base heartbeat + device details must fit kHeartbeatBodyCapacity, so the
        optional details are only dropped on pathological escaping, never in use."""
        import re
        cap = int(re.search(r"kHeartbeatBodyCapacity = (\d+);",
                            (ROOT / "esp/mesflow_http_buffer.h").read_text()).group(1))
        size = lambda name: int(re.search(r"char " + name + r"\[(\d+)\]", SOURCE).group(1)) - 1
        x = lambda n: "x" * n
        big = 4294967295
        base = {"station_code": x(size("STATION_CODE")), "device_id": x(size("DEVICE_ID")),
                "device_name": x(size("DEVICE_NAME")), "hostname": x(size("DEVICE_ID")), "os": "ESP32-S3",
                "browser": "Embedded", "app_version": x(16), "firmware_version": x(16), "firmware_build": x(48),
                "hardware_model": x(32), "hardware_profile": x(48), "firmware_artifact_id": x(39),
                "ota_capable": False, "boot_id": "ffffffff", "boot_reason": "15",
                "session_trace_id": x(size("sessionTraceId")), "worker_code": x(size("workerCode")),
                "worker_id": 2147483647, "worker_name": x(size("workerName")),
                "operation_code": x(size("operationCode")), "operation_id": 2147483647,
                "operation_name": x(size("operationName")), "po_code": x(39), "ui_state": x(24),
                "last_recovery_reason": x(size("lastRecoveryReason")), "ip": "255.255.255.255",
                "background_memory_deferred": False, "pending_transaction": False, "wifi_rssi": -127}
        for k in ("open_operations", "session_elapsed_seconds", "uptime_seconds", "free_heap", "min_free_heap",
                  "heartbeat_fail_count", "state_age_seconds", "last_user_action_seconds", "loop_alive_age_ms",
                  "queue_size", "offline_queue_count", "telemetry_queue_count", "telemetry_dropped_count",
                  "low_memory_deferrals", "largest_free_block", "free_psram", "littlefs_used_bytes",
                  "littlefs_free_bytes", "recovery_count", "last_recovery_seconds"):
            base[k] = big
        hb = body(SOURCE, "bool sendHeartbeat() {")
        self.assertEqual(set(base), set(re.findall(r'request\["([a-z_]+)"\]', hb)),
                         "worst-case model must list exactly the heartbeat's base keys")
        details = {"device_details_version": 1, "wifi_ssid": x(32), "mac_address": "AA:BB:CC:DD:EE:FF",
                   "device_uuid": x(size("DEVICE_UUID")), "server_origin": x(199), "boot_count": big,
                   "reset_reason": "CPU_LOCKUP", "abnormal_boot_streak": 255}
        total = len(json.dumps({**base, **details}, separators=(",", ":")))
        self.assertLess(total, cap, f"worst-case heartbeat {total} B >= buffer {cap} B")

    def test_mutations_are_caught(self):
        for name, old, new in (
            ("no-ssid-sanitize", "if (mfdetails::sanitizeSsid(ssid.c_str(), ssid.length(), clean, sizeof(clean)) > 0) request[\"wifi_ssid\"] = clean;",
             "(void)clean; request[\"wifi_ssid\"] = ssid.c_str();"),
            ("ssid-when-disconnected", "if (WiFi.status() == WL_CONNECTED) {", "if (true) {"),
            ("raw-server-base", "if (mfdetails::serverOrigin(SERVER_BASE, origin, sizeof(origin))) request[\"server_origin\"] = origin;",
             "(void)origin; request[\"server_origin\"] = SERVER_BASE;"),
            ("incomplete-removal", "for (size_t i = 0; i < mfdetails::kAddedKeyCount; ++i)",
             "for (size_t i = 1; i < mfdetails::kAddedKeyCount; ++i)"),
        ):
            with self.subTest(mutation=name):
                mutated, hits = SOURCE, 0
                for sig in ("static void addHeartbeatDeviceDetails(JsonDocument& request) {",
                            "static void removeHeartbeatDeviceDetails(JsonDocument& request) {"):
                    fn = body(SOURCE, sig).rstrip("\n")
                    hits += fn.count(old)
                    mutated = mutated.replace(fn, fn.replace(old, new))
                self.assertEqual(hits, 1, name)
                self.assertNotEqual(mutated, SOURCE, name)
                caught = False
                for t in (self.test_contract_payload, self.test_hostile_values_are_sanitised_and_bounded,
                          self.test_disconnected_and_unknown_identity_omit_fields):
                    try:
                        _run_with(t, mutated)
                    except (AssertionError, json.JSONDecodeError, subprocess.CalledProcessError):
                        caught = True
                self.assertTrue(caught, f"{name} survived")


def _run_with(test, source):
    global SOURCE
    saved = SOURCE
    SOURCE = source
    try:
        test()
    finally:
        SOURCE = saved


class SharedContractFixture(unittest.TestCase):
    """tests/fixtures/heartbeat_device_details_v1.json is what the backend lane
    tests against: it must stay byte-for-byte what the firmware emits."""
    FIXTURE = json.loads((ROOT / "tests/fixtures/heartbeat_device_details_v1.json").read_text(encoding="utf-8"))

    def test_fixture_equals_the_real_function_output(self):
        added, _, _ = run(SOURCE, "base")
        emitted = {k: v for k, v in added.items() if k not in BASE_KEYS}
        self.assertEqual(emitted, self.FIXTURE["device_details_version_1"])

    def test_fixture_reset_reasons_equal_the_firmware_names(self):
        import re
        fn = body(SOURCE, "static const char* resetReasonName(esp_reset_reason_t reason) {")
        self.assertEqual(sorted(set(re.findall(r'return "([A-Z-]+)";', fn))), sorted(self.FIXTURE["reset_reason_values"]))


class SendHeartbeatContract(unittest.TestCase):
    HB = body(SOURCE, "bool sendHeartbeat() {")

    def test_details_go_only_into_the_authenticated_heartbeat(self):
        self.assertEqual(SOURCE.count("addHeartbeatDeviceDetails(request);"), 1)
        hb = self.HB
        self.assertIn("addHeartbeatDeviceDetails(request);", hb)
        self.assertIn('"%s/api/station/heartbeat", SERVER_BASE', hb)        # validated origin only
        self.assertIn("addAuthHeaders(http);", hb)                           # X-Kiosk-Token request
        self.assertIn("NetworkRequestKind::HEARTBEAT", hb)
        # added after every base field, so dropping it can never lose a base field
        self.assertGreater(hb.index("addHeartbeatDeviceDetails(request);"),
                           hb.index('request["last_recovery_reason"] = lastRecoveryReason;'))

    def test_optional_fields_never_cost_the_heartbeat(self):
        hb = self.HB
        self.assertIn("if (request.overflowed()) removeHeartbeatDeviceDetails(request);", hb)
        first = hb.index("size_t len = serializeJson(request, body, mfhttp::kHeartbeatBodyCapacity);")
        retry = hb.index("removeHeartbeatDeviceDetails(request);\n    len = serializeJson(request, body, mfhttp::kHeartbeatBodyCapacity);")
        fail = hb.index('Serial.println("[heartbeat] JSON qua lon");')
        self.assertLess(first, retry)
        self.assertLess(retry, fail)

    def test_no_new_network_call_or_scan(self):
        fn = body(SOURCE, "static void addHeartbeatDeviceDetails(JsonDocument& request) {")
        for forbidden in ("scanNetworks", "net.begin", "http", "delay(", "WIFI_PASSWORD", "kioskToken", "worker"):
            self.assertNotIn(forbidden, fn)


if __name__ == "__main__":
    unittest.main()
