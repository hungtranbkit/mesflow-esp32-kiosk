from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text(encoding="utf-8")


class ScannerCompareCaptureContractTests(unittest.TestCase):
    def test_capture_is_exact_dev_m910_only_and_requires_idle_gates(self):
        self.assertIn('strcmp(HW_PROFILE, "es3c28p-n16r8-m910-gm65uart1") == 0', SOURCE)
        self.assertIn('strcmp(DEVICE_UUID, "fc0c33a9-2f76-424f-a256-217699b57712") == 0', SOURCE)
        self.assertIn('mac == "84:C7:BB:79:39:6C"', SOURCE)
        self.assertIn('server == "https://dev.mesflow.net"', SOURCE)
        self.assertIn('uiState != UiState::READY', SOURCE)
        self.assertIn('offlineSessionCount != 0', SOURCE)
        self.assertIn('countPendingOfflineEvents() != 0', SOURCE)
        self.assertIn('openOpCount != 0', SOURCE)

    def test_armed_reader_is_capture_only_and_precedes_business_dispatch(self):
        reader = SOURCE.split("void readScannerCommands() {", 1)[1].split(
            "static bool keypadWriteRead", 1
        )[0]
        capture_read = reader.split(
            "if (scannerCompareCapture.state() == mfscancap::State::ARMED)", 1
        )[1].split("  return;  // The armed frame is never sent to scanner/business dispatch.", 1)[0]
        self.assertIn("scannerCompareCapture.push", capture_read)
        self.assertIn("raw capture discarded", capture_read)
        self.assertIn("return;  // The armed frame is never sent to scanner/business dispatch.", reader)
        self.assertNotIn("dispatchScannerFrame(", capture_read)
        self.assertNotIn("handleSerialLine(", capture_read)
        self.assertNotIn("scannerFrame[scannerFrameLength++]", capture_read)
        self.assertNotIn("payload", capture_read.lower())

    def test_diagnostic_command_is_not_a_scanner_or_business_command(self):
        command = SOURCE.split("static String scannerCompareCommand", 1)[1].split(
            "static String executeRemoteCommand", 1
        )[0]
        self.assertIn('"scanner-compare arm"', SOURCE)
        self.assertIn('"scanner-compare status"', SOURCE)
        self.assertIn('"scanner-compare cancel"', SOURCE)
        self.assertIn("scannerCompareCapture.arm", command)
        self.assertIn("scannerCompareCapture.cancel", command)
        self.assertNotIn("handleSerialLine", command)
        self.assertNotIn("HTTP", command)

    def test_capture_rechecks_queue_without_requiring_uart_empty(self):
        self.assertIn("scannerCompareEligibility(false, inspectActionQueue)", SOURCE)
        self.assertIn("(inspectActionQueue && actionQueueCount() != 0)", SOURCE)
        self.assertIn("scannerCompareLastQueueCheckAt", SOURCE)


if __name__ == "__main__":
    unittest.main()
