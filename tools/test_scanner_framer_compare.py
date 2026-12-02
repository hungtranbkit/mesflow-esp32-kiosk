"""Host-only tests for the shared, capture-only legacy/current UART comparator."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ScannerFramerCompare(unittest.TestCase):
    def test_bounded_compare_policy(self):
        with tempfile.TemporaryDirectory(prefix="scanner-framer-compare-") as directory:
            binary = Path(directory) / "compare"
            subprocess.run([
                "g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "esp"),
                str(ROOT / "tests/host/test_scanner_framer_compare.cpp"),
                "-o", str(binary),
            ], check=True)
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
            self.assertEqual(result.stdout.strip(),
                             "bounded scanner framer comparison: PASS (metadata only; no dispatch)")


if __name__ == "__main__":
    unittest.main()
