"""Execute real scanner firmware paths with deterministic Arduino boundaries."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    # Preserve offsets while ignoring braces inside comments/string literals.
    masked = re.sub(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
                    lambda match: " " * len(match.group()), source, flags=re.S)
    depth = 1
    end = brace + 1
    while depth:
        depth += (masked[end] == "{") - (masked[end] == "}")
        end += 1
    return source[start:end] + "\n"


def extracted(source):
    signatures = [
        "static bool validScannerBaud(uint32_t b)",
        "static void onScannerReceiveError(hardwareSerial_error_t error)",
        "static void reattachScanner(uint32_t baud)",
        "void noteScannerFrameValid()",
        "String applyScannerBaudCommand(const String& arg)",
        "static mfuart::Conditions scannerRecoveryConditions()",
        "static bool scannerBaudChangeAllowed() {",
        "static void observeScannerUartErrors() {",
        "static void recoverScannerUartIfNeeded()",
        "static void clearScannerFrame() {",
        "static void finishSuppressedScannerFrame(const char* reason)",
        "static inline bool scannerAbTelemetryIdle()",
        "static bool scannerAbEligible(bool requireEmpty)",
        "static void printScannerAbReport()",
        "static void quarantineScannerAbTail()",
        "static bool serviceScannerAbCapture() {",
        "struct QrDiagFinish {",
        "static void drainScannerBacklog() {",
        "struct ScanAdmissionRelease {",
        "void dispatchScannerFrame(const char* reason)",
        "void readScannerCommands() {",
    ]
    result = "\n".join(function(source, signature) + (";" if signature.startswith("struct ") else "")
                       for signature in signatures)
    begin = source.index('  {\n    Preferences p; p.begin("mesflow_cfg", true);\n    const uint32_t stored')
    end = source.index("  delay(100);", begin)
    return result + "\nvoid loadSavedScannerForTest() {\n" + source[begin:end] + "}\n"


class ScannerUartFirmware(unittest.TestCase):
    def run_firmware(self, source, profiles=(0, 1), expect_success=True):
        with tempfile.TemporaryDirectory(prefix="scanner-uart-firmware-") as directory:
            directory = Path(directory)
            (directory / "scanner_uart_functions.h").write_text(extracted(source))
            for enabled in profiles:
                with self.subTest(peripherals=enabled):
                    binary = directory / f"test-{enabled}"
                    subprocess.run([
                        "g++", "-static", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        f"-DMESFLOW_ENABLE_UNVERIFIED_PERIPHERALS={enabled}",
                        "-I", str(ROOT / "esp"), "-I", str(directory),
                        str(ROOT / "tests/host/test_scanner_uart_firmware.cpp"),
                        "-o", str(binary),
                    ], check=True)
                    command = [str(binary)]
                    if os.environ.get("MESFLOW_HOST_TEST_CONTAINER") == "1":
                        command = ["docker", "run", "--rm", "--network", "none",
                                   "--memory", "64m", "--cpus", "1", "--read-only",
                                   "--mount", f"type=bind,src={binary},dst=/test,readonly",
                                   "alpine:3.22", "/test"]
                    result = subprocess.run(command, capture_output=not expect_success)
                    if expect_success:
                        self.assertEqual(result.returncode, 0)
                    else:
                        self.assertEqual(result.returncode, 77,
                                      "Expected a behavioral assertion failure, not an infrastructure error")
                        self.assertIn(b"BEHAVIOR ASSERTION:", result.stderr)

    def test_actual_receiver_paths(self):
        self.run_firmware((ROOT / "esp/mesflow_app.cpp").read_text())

    def test_behavioral_mutation_negatives(self):
        source = (ROOT / "esp/mesflow_app.cpp").read_text()
        mutations = {
            "callback performs UART work": (
                "  const uint32_t now = millis();\n  portENTER_CRITICAL(&scannerUartMux);",
                "  ScannerSerial.available();\n  const uint32_t now = millis();\n  portENTER_CRITICAL(&scannerUartMux);"),
            "reattach loses callback": (
                "  ScannerSerial.onReceiveError(onScannerReceiveError);\n  // Bound discard",
                "  // Bound discard"),
            "pending business transaction ignored": (
                "uiState != UiState::READY || hasPendingTransaction() || rt.hasWorker",
                "uiState != UiState::READY || rt.hasWorker"),
            "valid frame does not reset evidence": (
                "if (mesflowQr) noteScannerFrameValid();",
                "if (false) noteScannerFrameValid();"),
            "manual override is not pinned": (
                "scannerUartPolicy.configure(!automatic, !automatic);",
                "scannerUartPolicy.configure(false, !automatic);"),
            "duplicate business event dispatched": (
                "nowMs - lastDispatchedScanAt <= 3000UL) {",
                "nowMs - lastDispatchedScanAt <= 3000UL && false) {"),
            "scanner test blocked by the rest window": (
                '    qrDiagRing.finish(seq, "DIAG_ONLY", 0, 0, true);\n    qrDiagScreen.age = 0;\n    qrDiagScreen.lastActivity = millis();\n    drawQrDiagScreen();\n    clearScannerFrame();\n    return;\n  }\n  const mfls::Result result',
                '    clearScannerFrame();\n    return;\n  }\n  const mfls::Result result'),
            "single-flight gate bypassed": (
                "    if (scannerFrameGated || scanAdmission.blocked(millis())) {",
                "    if (false) {"),
            "admission never released": (
                "    drainScannerBacklog();\n    scanAdmission.release(millis());",
                "    drainScannerBacklog();"),
            "no cooldown after the result": (
                "    drainScannerBacklog();\n    scanAdmission.release(millis());",
                "    drainScannerBacklog();\n    scanAdmission.busy = false;"),
            "backlog and partial frame not drained": (
                "  while (drained < mfadmit::DRAIN_MAX_BYTES && ScannerSerial.available() > 0) {",
                "  while (false && ScannerSerial.available() > 0) {"),
            "cooldown not expired every loop (millis wrap)": (
                "  scanAdmission.expire(millis());\n  updateScannerRest();",
                "  updateScannerRest();"),
            "frame gate not latched at the first byte (Codex P1)": (
                "    if (scannerFrameObservedBytes == 0) scannerFrameGated = scanAdmission.blocked(scannerLastByteAt);",
                "    if (false) scannerFrameGated = scanAdmission.blocked(scannerLastByteAt);"),
            "latched frame gate ignored at dispatch (Codex P1)": (
                "    if (scannerFrameGated || scanAdmission.blocked(millis())) {",
                "    if (scanAdmission.blocked(millis())) {"),
            "raw QR payload logged": (
                "  scannerText.trim();\n  const uint32_t nowMs",
                '  scannerText.trim();\n  Serial.printf("%s", scannerText.c_str());\n  const uint32_t nowMs'),
        }
        for name, (before, after) in mutations.items():
            with self.subTest(mutation=name):
                self.assertEqual(source.count(before), 1, "Mutation anchor must stay exact")
                self.run_firmware(source.replace(before, after), profiles=(1,), expect_success=False)


if __name__ == "__main__":
    unittest.main()
