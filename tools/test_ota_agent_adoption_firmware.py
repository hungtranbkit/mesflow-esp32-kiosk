"""Execute the real adoptAdvertisedOtaAgent() from esp/mesflow_app.cpp.

An OTA Agent advertised in the heartbeat response decides the image URL, its
expected SHA-256 and allow_downgrade. Images are not signed, so the kiosk may
adopt an advertised Agent only when the heartbeat itself used verified TLS.
The function body is extracted verbatim and compiled against small stubs.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

from tools.test_scanner_uart_firmware import function

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <string>
#include "mesflow_ota_policy.h"

struct SerialStub { void println(const char*) {} void printf(const char*, ...) {} } Serial;
#include <map>
// NVS model shared by every Preferences instance: the real function opens its
// own object. failWrites injects an NVS write failure.
static std::map<std::string, std::string> nvs;
static int nvsWrites = 0;
static bool failWrites = false;
static int cutAfterWrites = -1;   // power is lost right after this many writes land
struct PowerCut {};
struct Preferences {
  bool begin(const char*, bool) { return true; }
  size_t putString(const char* k, const char* v) {
    if (failWrites) return 0;
    nvsWrites++; nvs[k] = v;
    if (nvsWrites == cutAfterWrites) throw PowerCut{};
    return std::strlen(v);
  }
  bool isKey(const char* k) { return nvs.count(k) > 0; }
  std::string getString(const char* k, const char* d) { return nvs.count(k) ? nvs[k] : std::string(d); }
  void end() {}
};
static bool putVerifiedString(Preferences& p, const char* key, const char* value) {
  p.putString(key, value);
  return p.isKey(key) && p.getString(key, "\x01") == value;
}
struct { int writes = 0; } prefs;  // legacy counter name used by the checks below
char SERVER_BASE[192] = "";
char OTA_AGENT_BASE[192] = "";
char OTA_AGENT_ORIGIN[192] = "";
static mfota::AgentSource otaAgentSource = mfota::AgentSource::NONE;
bool otaCheckTaskRunning = false, otaInstallInProgress = false, otaCheckSucceeded = true;
uint32_t lastOtaCheckAt = 1;
static int savedSource = 0;
static void saveOtaAgentSource() { savedSource++; }
void safeCopy(char* dst, size_t size, const char* src) {
  std::snprintf(dst, size, "%s", src ? src : "");
}

#include "adopt_function.h"

static void reset(const char* server, const char* agent, mfota::AgentSource src, const char* origin = "") {
  std::snprintf(SERVER_BASE, sizeof(SERVER_BASE), "%s", server);
  std::snprintf(OTA_AGENT_BASE, sizeof(OTA_AGENT_BASE), "%s", agent);
  std::snprintf(OTA_AGENT_ORIGIN, sizeof(OTA_AGENT_ORIGIN), "%s", origin);
  otaAgentSource = src; nvs.clear(); nvsWrites = 0; failWrites = false; savedSource = 0; cutAfterWrites = -1;
  if (agent[0]) nvs["ota_agent"] = agent;
  if (origin[0]) nvs["agent_origin"] = origin;
}

int main(int argc, char** argv) {
  const char* evil = "https://attacker.example/agent";
  const char* good = "https://dev.mesflow.net/agent";
  int fails = 0;
  // 1. plain-HTTP heartbeat must not change, persist or re-arm anything
  reset("http://mesflow.net", good, mfota::AgentSource::MESFLOW);
  adoptAdvertisedOtaAgent(evil);
  if (std::strcmp(OTA_AGENT_BASE, good) != 0 || nvsWrites || savedSource) { std::puts("FAIL http adopted"); fails++; }
  // 2. plain-HTTP heartbeat with no Agent yet: still nothing adopted
  reset("http://192.168.1.10:8000", "", mfota::AgentSource::NONE);
  adoptAdvertisedOtaAgent(evil);
  if (OTA_AGENT_BASE[0] || otaAgentSource != mfota::AgentSource::NONE) { std::puts("FAIL http adopted from empty"); fails++; }
  // 3. HTTPS heartbeat: adopted and persisted (positive control)
  reset("https://mesflow.net:443", "", mfota::AgentSource::NONE);
  adoptAdvertisedOtaAgent(good);
  if (std::strcmp(OTA_AGENT_BASE, good) != 0 || otaAgentSource != mfota::AgentSource::MESFLOW ||
      savedSource != 1 || nvs["ota_agent"] != good) { std::puts("FAIL https not adopted"); fails++; }
  // 3b. #60: the advertising server is persisted with the Agent (and RAM)
  if (nvs["agent_origin"] != "https://mesflow.net:443" || std::strcmp(OTA_AGENT_ORIGIN, "https://mesflow.net:443") != 0) {
    std::puts("FAIL origin not persisted"); fails++;
  }
  if (std::string(mfota::effectiveAgentBase(OTA_AGENT_BASE, otaAgentSource, SERVER_BASE, OTA_AGENT_ORIGIN)) != good) {
    std::puts("FAIL adopted agent not effective"); fails++;
  }
  // 3c. ...and is never effective for another server (after a switch)
  if (std::string(mfota::effectiveAgentBase(OTA_AGENT_BASE, otaAgentSource, "https://dev.mesflow.net", OTA_AGENT_ORIGIN)) != "") {
    std::puts("FAIL agent effective for another server"); fails++;
  }
  // 3d. same Agent already stored but origin unknown (older firmware): re-stamped
  reset("https://mesflow.net", good, mfota::AgentSource::MESFLOW, "");
  adoptAdvertisedOtaAgent(good);
  if (nvs["agent_origin"] != "https://mesflow.net" || std::strcmp(OTA_AGENT_ORIGIN, "https://mesflow.net") != 0) {
    std::puts("FAIL unknown origin not re-stamped"); fails++;
  }
  // 3e. same Agent advertised by a different server than the stored origin: re-stamped to it
  reset("https://mesflow.net", good, mfota::AgentSource::MESFLOW, "https://dev.mesflow.net");
  adoptAdvertisedOtaAgent(good);
  if (std::strcmp(OTA_AGENT_ORIGIN, "https://mesflow.net") != 0) { std::puts("FAIL stale origin kept"); fails++; }
  // 3f. NVS write failure: nothing adopted in RAM (RAM never runs ahead of NVS)
  reset("https://mesflow.net", "", mfota::AgentSource::NONE);
  failWrites = true;
  adoptAdvertisedOtaAgent(good);
  if (OTA_AGENT_BASE[0] || OTA_AGENT_ORIGIN[0] || otaAgentSource != mfota::AgentSource::NONE || savedSource) {
    std::puts("FAIL adopted despite NVS failure"); fails++;
  }
  // 4. HTTPS heartbeat cannot override a VALID explicit maintenance choice
  //    (manual Agent paired with this server's own host and port)
  reset("https://dev.mesflow.net", good, mfota::AgentSource::MANUAL);
  adoptAdvertisedOtaAgent(evil);
  if (std::strcmp(OTA_AGENT_BASE, good) != 0) { std::puts("FAIL manual overridden"); fails++; }
  // 5. #63 review blocker 2: a STALE manual Agent (another host, or another
  //    port) no longer blocks the server's own advertisement over HTTPS.
  const char* prodAgent = "https://mesflow.net/agent";
  reset("https://mesflow.net", good, mfota::AgentSource::MANUAL);      // manual pairing of the DEV host
  adoptAdvertisedOtaAgent(prodAgent);
  if (std::strcmp(OTA_AGENT_BASE, prodAgent) != 0 || otaAgentSource != mfota::AgentSource::MESFLOW ||
      std::strcmp(OTA_AGENT_ORIGIN, "https://mesflow.net") != 0 || nvs["ota_agent"] != prodAgent) {
    std::puts("FAIL stale manual agent blocks re-adoption"); fails++;
  }
  if (std::string(mfota::effectiveAgentBase(OTA_AGENT_BASE, otaAgentSource, SERVER_BASE, OTA_AGENT_ORIGIN)) != prodAgent) {
    std::puts("FAIL re-adopted agent not effective"); fails++;
  }
  reset("https://mesflow.net", "https://mesflow.net:8443/agent", mfota::AgentSource::MANUAL);   // other port
  adoptAdvertisedOtaAgent(prodAgent);
  if (std::strcmp(OTA_AGENT_BASE, prodAgent) != 0) { std::puts("FAIL stale manual agent blocks re-adoption"); fails++; }
  // a VALID manual pairing still wins
  reset("https://mesflow.net", "https://mesflow.net/manual-agent", mfota::AgentSource::MANUAL);
  adoptAdvertisedOtaAgent(prodAgent);
  if (std::strcmp(OTA_AGENT_BASE, "https://mesflow.net/manual-agent") != 0 || nvsWrites) {
    std::puts("FAIL manual overridden"); fails++;
  }
  // 6. power cut after every write: a stored Agent is never labelled with a
  //    server that did not advertise it (origin is written BEFORE the Agent).
  for (int cut = 1; cut <= 2; ++cut) {
    reset("https://mesflow.net", good, mfota::AgentSource::MESFLOW, "https://dev.mesflow.net");
    cutAfterWrites = cut;
    try { adoptAdvertisedOtaAgent(prodAgent); } catch (const PowerCut&) {}
    const bool pairedWrong = nvs["ota_agent"] == prodAgent && nvs["agent_origin"] != "https://mesflow.net";
    if (pairedWrong) { std::puts("FAIL agent persisted under a foreign origin"); fails++; }
  }
  (void)argc; (void)argv;
  std::printf("%d failures\n", fails);
  return fails ? 1 : 0;
}
'''


class OtaAgentAdoptionFirmware(unittest.TestCase):
    def run_harness(self, source):
        with tempfile.TemporaryDirectory(prefix="ota-agent-adopt-") as directory:
            directory = Path(directory)
            (directory / "adopt_function.h").write_text(
                function(source, "static void adoptAdvertisedOtaAgent(const char* advertised) {"))
            (directory / "harness.cpp").write_text(HARNESS)
            binary = directory / "test"
            subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "esp"),
                            "-I", str(directory), str(directory / "harness.cpp"), "-o", str(binary)],
                           check=True, capture_output=True, text=True)
            return subprocess.run([str(binary)], capture_output=True, text=True)

    def test_http_heartbeat_never_changes_the_agent(self):
        result = self.run_harness((ROOT / "esp/mesflow_app.cpp").read_text())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("0 failures", result.stdout)

    def test_harness_detects_a_missing_transport_check(self):
        source = (ROOT / "esp/mesflow_app.cpp").read_text()
        guard = "if (!mfota::mayAdoptAdvertisedAgent(SERVER_BASE, advertised, sizeof(OTA_AGENT_BASE))) {"
        self.assertEqual(source.count(guard), 1)
        mutated = source.replace(guard, "if (strncmp(advertised, \"https://\", 8) != 0) {")
        result = self.run_harness(mutated)
        self.assertNotEqual(result.returncode, 0, "harness must fail when the HTTPS-heartbeat check is gone")
        self.assertIn("FAIL http adopted", result.stdout)


    def test_harness_detects_a_missing_origin_stamp(self):
        source = (ROOT / "esp/mesflow_app.cpp").read_text()
        stamp = "safeCopy(OTA_AGENT_ORIGIN, sizeof(OTA_AGENT_ORIGIN), SERVER_BASE);"
        self.assertEqual(source.count(stamp), 1)
        result = self.run_harness(source.replace(stamp, ""))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("FAIL origin not persisted", result.stdout)

    def test_harness_detects_stale_manual_guard(self):
        source = (ROOT / "esp/mesflow_app.cpp").read_text()
        guard = ("  if (otaAgentSource == mfota::AgentSource::MANUAL && OTA_AGENT_BASE[0] &&\n"
                 "      mfota::manualAgentAllowedForServer(OTA_AGENT_BASE, SERVER_BASE)) return;")
        self.assertEqual(source.count(guard), 1)
        result = self.run_harness(source.replace(
            guard, "  if (otaAgentSource == mfota::AgentSource::MANUAL && OTA_AGENT_BASE[0]) return;"))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("FAIL stale manual agent blocks re-adoption", result.stdout)

    def test_harness_detects_origin_written_after_agent(self):
        source = (ROOT / "esp/mesflow_app.cpp").read_text()
        order = ('  const bool saved = putVerifiedString(cfg, "agent_origin", SERVER_BASE) &&\n'
                 '                     putVerifiedString(cfg, "ota_agent", advertised);')
        self.assertEqual(source.count(order), 1)
        result = self.run_harness(source.replace(order,
            '  const bool saved = putVerifiedString(cfg, "ota_agent", advertised) &&\n'
            '                     putVerifiedString(cfg, "agent_origin", SERVER_BASE);'))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("FAIL agent persisted under a foreign origin", result.stdout)

    def test_harness_detects_ram_ahead_of_nvs(self):
        source = (ROOT / "esp/mesflow_app.cpp").read_text()
        guard = 'if (!saved) { Serial.println("[OTA] Advertised Agent not adopted: NVS write failed"); return; }'
        self.assertEqual(source.count(guard), 1)
        result = self.run_harness(source.replace(guard, "(void)saved;"))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("FAIL adopted despite NVS failure", result.stdout)


if __name__ == "__main__":
    unittest.main()
