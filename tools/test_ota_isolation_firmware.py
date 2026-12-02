"""Execute actual OTA HTTP and poll ownership paths with deterministic boundaries."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.test_scanner_uart_firmware import function

ROOT = Path(__file__).resolve().parents[1]


def extracted(source, kind):
    if kind == "post":
        signatures = ["void recordServerResult(bool success", "void addAuthHeaders(HTTPClient& http) {",
                      "bool httpPostJson(const char* path,\n", "static bool otaEvent("]
        declaration = source[source.index("bool httpPostJson("):].split(";", 1)[0] + ";\n"
        return declaration + "\n".join(function(source, signature) for signature in signatures)
    signatures = ["static uint32_t otaRetryIntervalMs()", "static void checkForOta()",
                  "static void noteOtaLinkReady()", "static bool reserveOtaCheck()",
                  "static void releaseOtaCheck()", "static void otaCheckTask(void*)",
                  "static void scheduleOtaCheck()"]
    result = "\n".join(function(source, signature) for signature in signatures)
    # Execute the exact reconnect branch inside maintainConnection(), not a copy
    # of its condition that could miss a production wiring regression.
    start = source.index("  // A newly restored MES link")
    end = source.index("  // Do not start background", start)
    return result + "\nvoid reconnectForTest() {\n" + source[start:end] + "}\n"


class OtaIsolationFirmware(unittest.TestCase):
    def run_harness(self, kind, source=None, negative=False):
        source = source or (ROOT / "esp/mesflow_app.cpp").read_text()
        with tempfile.TemporaryDirectory(prefix="esp08-ota-") as directory:
            directory = Path(directory)
            (directory / "ota_functions.h").write_text(extracted(source, kind))
            cadence = "\n".join(line for line in source.splitlines()
                                if line.startswith("constexpr uint32_t OTA_CHECK_INTERVAL_MS") or
                                   line.startswith("constexpr uint32_t OTA_RETRY_INTERVAL_MS"))
            (directory / "ota_cadence.h").write_text(cadence)
            binary = directory / "test"
            subprocess.run(["g++", "-static", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "esp"), "-I", str(directory),
                            str(ROOT / f"tests/host/test_ota_{kind}_firmware.cpp"),
                            "-o", str(binary)], check=True)
            command = [str(binary)]
            if os.environ.get("MESFLOW_HOST_TEST_CONTAINER") == "1":
                command = ["docker", "run", "--rm", "--network", "none", "--memory", "64m",
                           "--cpus", "1", "--read-only", "--mount",
                           f"type=bind,src={binary},dst=/test,readonly", "alpine:3.22", "/test"]
            result = subprocess.run(command, capture_output=True)
            self.assertEqual(result.returncode, 77 if negative else 0,
                             (result.stdout + result.stderr).decode())
            if negative:
                self.assertIn(b"BEHAVIOR ASSERTION:", result.stderr)

    def test_actual_ota_post_and_ack(self):
        self.run_harness("post")

    def test_actual_poll_ownership_and_reconnect(self):
        self.run_harness("poll")


    def test_behavioral_mutation_negatives(self):
        source = (ROOT / "esp/mesflow_app.cpp").read_text()
        mutations = [
            ("post", 'if (trackLinkState) recordServerResult(false,true,-1,"POST-wifi");',
             'recordServerResult(false,true,-1,"POST-wifi");'),
            ("post", 'if (trackLinkState) recordServerResult(false,false,status,"POST-decode");',
             'recordServerResult(false,false,status,"POST-decode");'),
            ("post", 'if (trackLinkState) recordServerResult(status < 500,false,status,"POST");',
             'recordServerResult(status < 500,false,status,"POST");'),
            ("post", 'if (trackLinkState) recordServerResult(false,false,lastStatus,"POST");',
             'recordServerResult(false,false,lastStatus,"POST");'),
            ("post", 'req, resp, true, false, base, false);', 'req, resp, true, false, base, true);'),
            ("poll", '    if (!otaSleepGate.ota) {', '    if (true) {'),
            ("poll", '    otaLinkReady = true;\n    if (!otaSleepGate.ota)',
             '    otaLinkReady = false;\n    if (!otaSleepGate.ota)'),
            ("poll", '  otaSleepGate.endOta();', '  // lost ownership release'),
            ("poll", '    releaseOtaCheck();\n    Serial.println("[OTA] Cannot allocate',
             '    // lost failed-launch cleanup\n    Serial.println("[OTA] Cannot allocate'),
        ]
        for kind, before, after in mutations:
            with self.subTest(mutation=before):
                self.assertEqual(source.count(before), 1)
                self.run_harness(kind, source.replace(before, after), negative=True)


if __name__ == "__main__":
    unittest.main()
