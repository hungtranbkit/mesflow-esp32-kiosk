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
struct PrefsStub {
  int writes = 0;
  void begin(const char*, bool) {}
  void putString(const char*, const char*) { writes++; }
  void end() {}
} prefs;
char SERVER_BASE[192] = "";
char OTA_AGENT_BASE[192] = "";
static mfota::AgentSource otaAgentSource = mfota::AgentSource::NONE;
bool otaCheckTaskRunning = false, otaInstallInProgress = false, otaCheckSucceeded = true;
uint32_t lastOtaCheckAt = 1;
static int savedSource = 0;
static void saveOtaAgentSource() { savedSource++; }
void safeCopy(char* dst, size_t size, const char* src) {
  std::snprintf(dst, size, "%s", src ? src : "");
}

#include "adopt_function.h"

static void reset(const char* server, const char* agent, mfota::AgentSource src) {
  std::snprintf(SERVER_BASE, sizeof(SERVER_BASE), "%s", server);
  std::snprintf(OTA_AGENT_BASE, sizeof(OTA_AGENT_BASE), "%s", agent);
  otaAgentSource = src; prefs.writes = 0; savedSource = 0;
}

int main(int argc, char** argv) {
  const char* evil = "https://attacker.example/agent";
  const char* good = "https://dev.mesflow.net/agent";
  int fails = 0;
  // 1. plain-HTTP heartbeat must not change, persist or re-arm anything
  reset("http://mesflow.net", good, mfota::AgentSource::MESFLOW);
  adoptAdvertisedOtaAgent(evil);
  if (std::strcmp(OTA_AGENT_BASE, good) != 0 || prefs.writes || savedSource) { std::puts("FAIL http adopted"); fails++; }
  // 2. plain-HTTP heartbeat with no Agent yet: still nothing adopted
  reset("http://192.168.1.10:8000", "", mfota::AgentSource::NONE);
  adoptAdvertisedOtaAgent(evil);
  if (OTA_AGENT_BASE[0] || otaAgentSource != mfota::AgentSource::NONE) { std::puts("FAIL http adopted from empty"); fails++; }
  // 3. HTTPS heartbeat: adopted and persisted (positive control)
  reset("https://mesflow.net:443", "", mfota::AgentSource::NONE);
  adoptAdvertisedOtaAgent(good);
  if (std::strcmp(OTA_AGENT_BASE, good) != 0 || otaAgentSource != mfota::AgentSource::MESFLOW ||
      prefs.writes != 1 || savedSource != 1) { std::puts("FAIL https not adopted"); fails++; }
  // 4. HTTPS heartbeat cannot override an explicit maintenance choice
  reset("https://mesflow.net", good, mfota::AgentSource::MANUAL);
  adoptAdvertisedOtaAgent(evil);
  if (std::strcmp(OTA_AGENT_BASE, good) != 0) { std::puts("FAIL manual overridden"); fails++; }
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


if __name__ == "__main__":
    unittest.main()
