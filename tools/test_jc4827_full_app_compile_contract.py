#!/usr/bin/env python3
"""Guard the full-app JC build as compile-only, inactive and fail-closed."""
from pathlib import Path
import json
import unittest

ROOT = Path(__file__).resolve().parents[1]


class Jc4827FullAppContractTests(unittest.TestCase):
    def test_profile_is_test_only_single_slot_and_layout_unaccepted(self):
        profile = json.loads((ROOT / "profiles/jc4827w543-n4r8-nv3041a-qspi-test.json").read_text())
        self.assertEqual(profile["status"], "TEST_ONLY_UNVERIFIED_PRODUCT")
        self.assertFalse(profile["release_eligible"])
        self.assertFalse(profile["ota_capable"])
        self.assertEqual(profile["partition_scheme"], "huge_app")
        self.assertEqual(profile["app_slot_size"], 3_145_728)
        self.assertEqual(profile["display"], "NV3041A-QSPI-480x272")
        self.assertEqual(profile["layout_status"], "UNACCEPTED_COMPILE_ONLY")

    def test_compile_script_cannot_package_or_flash(self):
        script = (ROOT / "scripts/compile-jc4827-fullapp-test.sh").read_text()
        self.assertIn("PartitionScheme=huge_app", script)
        self.assertIn("FlashSize=4M", script)
        self.assertIn("MESFLOW_PROFILE_JC4827_COMPILE_ONLY", script)
        self.assertIn("MESFLOW_COMPILE_ONLY_UNVERIFIED_PRODUCT", script)
        self.assertIn("--build-path", script)
        self.assertNotRegex(script, r"(?im)^\s*(?:exec\s+)?(?:bash\s+)?(?:scripts/)?(?:build-ota-release|build-serial-release|flash\.sh|arduino-cli\s+upload)\b")

    def test_ci_compiles_full_app_separately_from_release_artifacts(self):
        workflow = (ROOT / ".github/workflows/esp-ota-ci.yml").read_text()
        job = workflow.split("  jc4827-full-app-compile:", 1)[1]
        self.assertIn("needs: [host-tests, build-release]", job)
        self.assertIn("compile-jc4827-fullapp-test.sh", job)
        self.assertNotIn("upload-artifact", job)

    def test_compile_only_profile_excludes_known_unwired_interfaces(self):
        source = (ROOT / "esp/mesflow_app.cpp").read_text()
        for token in (
            "MESFLOW_COMPILE_ONLY_UNVERIFIED_PRODUCT",
            "MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS",
            "MESFLOW_JC_DISPLAY_CS 45",
            "MESFLOW_JC_DISPLAY_BL 1",
            "MESFLOW_JC_LAYOUT_ACCEPTED 0",
        ):
            self.assertIn(token, source)
        self.assertRegex(source, r"#if MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS[\s\S]*?ScannerSerial\.begin")
        self.assertRegex(source, r"#if !MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS[\s\S]*?touchWire\.begin\(TOUCH_SDA")
        setup = source.split("void setup() {", 1)[1].split("void loop() {", 1)[0]
        self.assertIn("#if defined(MESFLOW_PROFILE_JC4827_COMPILE_ONLY)", setup)
        self.assertIn("pinMode(SCANNER_RX_PIN", setup.split("#else", 1)[1])
        self.assertIn("digitalWrite(TFT_BL, LOW)", source)
        self.assertIn("#if !MESFLOW_ENABLE_UNVERIFIED_PERIPHERALS", source.split("startKioskSleep(", 1)[1])
        self.assertIn("while (true) delay(1000);", setup.split("#else", 1)[0])

    def test_display_selection_uses_documented_qspi_pins_and_geometry(self):
        source = (ROOT / "esp/mesflow_app.cpp").read_text()
        profile = json.loads((ROOT / "profiles/jc4827w543-n4r8-nv3041a-qspi-test.json").read_text())
        pins = profile["display_pins"]
        self.assertEqual(pins, {"cs": 45, "sck": 47, "d0": 21, "d1": 48, "d2": 40, "d3": 39, "backlight": 1})
        self.assertRegex(source, r"Arduino_ESP32QSPI\s+\w+\(MESFLOW_JC_DISPLAY_CS,\s*MESFLOW_JC_DISPLAY_SCK,\s*MESFLOW_JC_DISPLAY_D0,\s*MESFLOW_JC_DISPLAY_D1,\s*MESFLOW_JC_DISPLAY_D2,\s*MESFLOW_JC_DISPLAY_D3\)")
        self.assertIn("MESFLOW_JC_LCD_WIDTH 480", source)
        self.assertIn("MESFLOW_JC_LCD_HEIGHT 272", source)

    def test_firmware_version_and_legacy_profile_are_not_replaced(self):
        source = (ROOT / "esp/mesflow_app.cpp").read_text()
        self.assertIn('#define FW_VERSION "5.6.21"', source)
        self.assertIn('#define TFT_BL   45', source)
        self.assertIn('#define SCANNER_RX_PIN 44', source)
        self.assertIn("Adafruit_ILI9341", source)


if __name__ == "__main__":
    unittest.main()
