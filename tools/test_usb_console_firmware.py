"""Exercise the real firmware USB dispatcher without hardware or network access."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class UsbConsoleFirmware(unittest.TestCase):
    def test_dispatch_with_verified_and_unverified_peripherals(self):
        source = (ROOT / "esp/mesflow_app.cpp").read_text()
        start = source.index("static void handleUsbConsoleLine(String line) {")
        end = source.index("void readSerialCommands() {", start)
        with tempfile.TemporaryDirectory(prefix="usb-console-test-") as tmp:
            tmp = Path(tmp)
            (tmp / "usb_console_function.h").write_text(source[start:end])
            for enabled in (0, 1):
                with self.subTest(peripherals=enabled):
                    binary = tmp / f"test-{enabled}"
                    subprocess.run([
                        "g++", "-static", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        f"-DMESFLOW_ENABLE_UNVERIFIED_PERIPHERALS={enabled}",
                        "-I", str(ROOT / "esp"), "-I", str(tmp),
                        str(ROOT / "tests/host/test_usb_console_firmware.cpp"),
                        "-o", str(binary),
                    ], check=True)
                    command = [str(binary)]
                    if os.environ.get("MESFLOW_HOST_TEST_CONTAINER") == "1":
                        command = ["docker", "run", "--rm", "--network", "none",
                                   "--memory", "64m", "--cpus", "1", "--read-only",
                                   "--mount", f"type=bind,src={binary},dst=/test,readonly",
                                   "alpine:3.22", "/test"]
                    subprocess.run(command, check=True)


if __name__ == "__main__":
    unittest.main()
