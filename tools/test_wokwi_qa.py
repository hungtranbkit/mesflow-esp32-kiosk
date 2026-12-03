"""Off-line tests for the Wokwi virtual QA rig (never contacts Wokwi)."""
from __future__ import annotations

import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("wokwi_qa", ROOT / "wokwi" / "run-wokwi-qa.py")
qa = importlib.util.module_from_spec(spec)
spec.loader.exec_module(qa)


class CatalogTests(unittest.TestCase):
    def setUp(self):
        self.cat = qa.load_catalog()

    def test_committed_yaml_matches_catalog(self):
        for sc in self.cat["scenarios"]:
            path = ROOT / "wokwi" / "scenarios" / f"{sc['id']}.yaml"
            self.assertEqual(path.read_text(), qa.render_yaml(sc), sc["id"])

    def test_scenarios_reference_existing_nvs_and_only_documented_steps(self):
        for sc in self.cat["scenarios"]:
            self.assertTrue((ROOT / "wokwi" / "nvs" / f"{sc['nvs']}.csv").exists(), sc["id"])
            for step in sc["steps"]:
                self.assertIn(next(iter(step)), {"wait-serial", "write-serial", "delay", "take-screenshot"})

    def test_free_plan_wall_clock_and_opt_in(self):
        for sc in self.cat["scenarios"]:
            self.assertLessEqual(sc["timeout_ms"], 150000, sc["id"])  # 5 min wall clock per CI session (free)
        online = [s["id"] for s in self.cat["scenarios"] if "dev.mesflow.net" in json.dumps(s) or s["nvs"] == "online-dev"]
        self.assertTrue(all(s.get("opt_in") == "dev-network" for s in self.cat["scenarios"] if s["id"] in online))

    def test_nvs_profiles_are_synthetic(self):
        for csv in (ROOT / "wokwi" / "nvs").glob("*.csv"):
            text = csv.read_text()
            self.assertNotRegex(text, r"(?i)kimex|token|secret_|192\.168\.|10\.42\.", csv.name)
            servers = [l.split(",", 3)[3] for l in text.splitlines() if l.startswith("server,")]
            self.assertTrue(servers and all(s in ("https://kiosk-sim.invalid", "https://dev.mesflow.net") for s in servers), servers)
            self.assertIn("SIM-", text)

    def test_diagram_wires_verified_profile_pins(self):
        d = json.loads((ROOT / "wokwi" / "diagram.json").read_text())
        wires = {(a, b) for a, b, *_ in d["connections"]}
        for want in [("lcd:CS", "esp:10"), ("lcd:D/C", "esp:46"), ("lcd:MOSI", "esp:11"), ("lcd:SCK", "esp:12"),
                     ("lcd:MISO", "esp:13"), ("lcd:LED", "esp:45"), ("gm65:TX", "esp:RX"),
                     ("keypad:SDA", "esp:16"), ("keypad:SCL", "esp:15")]:
            self.assertIn(want, wires)
        src = (ROOT / "esp" / "mesflow_app.cpp").read_text()
        for define in ("#define TFT_CS   10", "#define TFT_DC   46", "#define SCANNER_RX_PIN 44",
                       "#define TOUCH_SDA 16", "#define TOUCH_SCL 15", "#define TFT_BL   45"):
            self.assertIn(define, src)


class EvaluatorTests(unittest.TestCase):
    def test_assert_log_order_forbid_count(self):
        sc = {"expect": ["A=1", "B=2"], "count": [{"re": "X", "min": 1, "max": 1}]}
        d = {"forbid": ["Guru Meditation"]}
        self.assertEqual(qa.assert_log(sc, d, "A=1\nX\nB=2\n"), [])
        self.assertTrue(qa.assert_log(sc, d, "B=2\nA=1\nX\n"))           # wrong order
        self.assertTrue(qa.assert_log(sc, d, "A=1\nB=2\n"))              # count 0
        self.assertTrue(qa.assert_log(sc, d, "A=1\nX\nB=2\nGuru Meditation Error"))

    def test_ledger_window(self):
        with tempfile.TemporaryDirectory() as t:
            qa.LEDGER = Path(t) / "ledger.json"
            qa.LEDGER.write_text(json.dumps([{"t": time.time() - 40 * 86400, "sim_ms": 600000, "scenario": "old"}]))
            self.assertEqual(qa.ledger_used_minutes(qa.ledger_load()), 0)
            qa.ledger_add(120000, "S01")
            self.assertAlmostEqual(qa.ledger_used_minutes(qa.ledger_load()), 2.0)

    def test_no_sim_run_never_blocks_on_token_and_writes_evidence(self):
        with tempfile.TemporaryDirectory() as t:
            env = {k: v for k, v in os.environ.items() if k != "WOKWI_CLI_TOKEN"}
            p = subprocess.run([sys.executable, str(ROOT / "wokwi" / "run-wokwi-qa.py"), "--no-sim", "--no-host", "--out", t],
                               env=env, capture_output=True, text=True, timeout=300)
            report = json.loads((Path(t) / "results.json").read_text())
            self.assertFalse(report["release_gate"])
            sims = [r for r in report["results"] if r["kind"] == "SIM"]
            self.assertTrue(sims and all(r["status"] in ("SKIP", "BLOCKED") for r in sims))
            self.assertNotEqual(p.returncode, 1, p.stdout)


if __name__ == "__main__":
    unittest.main()
