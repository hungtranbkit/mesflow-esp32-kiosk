"""Unit tests for the M910 DEV physical-acceptance harness and label kit.

No network, no device: the harness logic runs against synthetic health
samples. Run: python3 -m unittest tools.test_acceptance_harness -v
"""
import html
import importlib.util
import json
import re
import sys
import unittest
from pathlib import Path
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ACC = ROOT / "tools" / "acceptance"
spec = importlib.util.spec_from_file_location("scan_session", ACC / "scan_session.py")
ss = importlib.util.module_from_spec(spec)
sys.modules["scan_session"] = ss  # dataclasses resolve annotations via sys.modules
spec.loader.exec_module(ss)

LABELS = {l["id"]: l for l in json.loads((ACC / "dev_test_labels.json").read_text(encoding="utf-8"))["labels"]}
PLAN = json.loads((ACC / "acceptance_plan.json").read_text(encoding="utf-8"))


def sample(t, count, boot=68, **kw):
    data = {"count": count, "boot": boot, "ui": "READY", "source": "UART"}
    data.update(kw)
    return ss.Sample(ok=True, t=t, data=data)


def step(label_id, **kw):
    return {**LABELS[label_id], "id": "T", "label": label_id, "phase": "A", **kw}


class ClassifyTest(unittest.TestCase):
    def test_physical_employee_success(self):
        rec = ss.classify(step("E1"), 1, sample(0, 5),
                          [sample(1, 5), sample(2, 6, kind="EMP", result="SUCCESS", bytes=16, lookup_ms=420)])
        self.assertEqual((rec.outcome, rec.evidence, rec.delta), ("OK", "PHYSICAL", 1))

    def test_unicode_op_framing_bytes_are_checked(self):
        damaged = sample(1, 6, kind="LEGACY_OP", result="REJECTED", bytes=65)
        rec = ss.classify(step("L1", expect_result="REJECTED"), 1, sample(0, 5), [damaged])
        self.assertEqual(rec.outcome, "MISMATCH")
        self.assertIn("bytes 65!=70", rec.detail)
        ok = ss.classify(step("L1", expect_result="REJECTED"), 1, sample(0, 5),
                         [sample(1, 6, kind="LEGACY_OP", result="REJECTED", bytes=70)])
        self.assertEqual(ok.outcome, "OK")

    def test_simulated_source_never_counts_as_physical(self):
        rec = ss.classify(step("E1"), 1, sample(0, 5),
                          [sample(1, 6, kind="EMP", result="SUCCESS", bytes=16, source="USB_VIRTUAL")])
        self.assertEqual((rec.outcome, rec.evidence), ("SIMULATED", "SIMULATED"))

    def test_miss_and_reboot(self):
        self.assertEqual(ss.classify(step("E1"), 1, sample(0, 5), [sample(1, 5)]).outcome, "MISS")
        self.assertEqual(ss.classify(step("E1"), 1, sample(0, 5), [sample(1, 1, boot=69)]).outcome, "REBOOT")

    def test_double_read_suppressed_vs_double_dispatch(self):
        sup = ss.classify(step("E1"), 1, sample(0, 5), [sample(1, 7, kind="EMP", result="DUPLICATE", bytes=16)])
        self.assertEqual(sup.outcome, "DOUBLE_READ_SUPPRESSED")
        bad = ss.classify(step("E1"), 1, sample(0, 5), [sample(1, 7, kind="EMP", result="SUCCESS", bytes=16)])
        self.assertEqual(bad.outcome, "DOUBLE_DISPATCH")

    def test_deliberate_duplicate_and_two_scan_steps(self):
        dup = ss.classify(step("E1", expect_delta=2, expect_result="DUPLICATE"), 1, sample(0, 5),
                          [sample(1, 6, kind="EMP", result="SUCCESS", bytes=16),
                           sample(2, 7, kind="EMP", result="DUPLICATE", bytes=16)])
        self.assertEqual(dup.outcome, "OK")
        two = ss.classify(step("N3", expect_delta=2, expect_result="NOT_FOUND"), 1, sample(0, 5),
                          [sample(1, 6, kind="EMP", result="SUCCESS", bytes=16),
                           sample(5, 7, kind="LEGACY_OP", result="NOT_FOUND", bytes=65, http=404)])
        self.assertEqual((two.outcome, two.kind, two.bytes), ("OK", "LEGACY_OP", 65))
        # The PO6391 regression returning: damaged label resolves -> must fail.
        back = ss.classify(step("N3", expect_delta=2, expect_result="NOT_FOUND"), 1, sample(0, 5),
                           [sample(5, 7, kind="LEGACY_OP", result="SUCCESS", bytes=65, http=200)])
        self.assertEqual(back.outcome, "MISMATCH")


class SummaryTest(unittest.TestCase):
    def rec(self, outcome="OK", lookup=500, result="SUCCESS"):
        return ss.StepRecord("T", "E1", 1, "A", outcome, "PHYSICAL", 1, "EMP", result, 16, "UART",
                             lookup, lookup + 100, 200)

    def test_pass_and_latency(self):
        out = ss.summarize([self.rec(lookup=v) for v in (300, 400, 500, 600)], PLAN["criteria"])
        self.assertEqual(out["verdict"], "PASS")
        self.assertEqual(out["lookup_ms"]["n"], 4)

    def test_any_miss_or_slow_p95_fails(self):
        self.assertEqual(ss.summarize([self.rec(), self.rec("MISS")], PLAN["criteria"])["verdict"], "FAIL")
        slow = ss.summarize([self.rec(lookup=v) for v in (300, 400, 5000, 6000)], PLAN["criteria"])
        self.assertEqual(slow["verdict"], "FAIL")
        self.assertTrue(any("p95 lookup" in f for f in slow["failures"]))

    def test_empty_session_is_not_a_pass(self):
        self.assertEqual(ss.summarize([], PLAN["criteria"])["verdict"], "FAIL")


class RunTest(unittest.TestCase):
    def test_end_to_end_with_fake_stream(self):
        plan = {"labels": list(LABELS.values()), "criteria": PLAN["criteria"],
                "steps": [{"phase": "A", "id": "X1", "label": "L1", "repeat": 2, "require_ui": ["READY"],
                           "expect_result": "REJECTED", "min_spacing_s": 0, "timeout_s": 3,
                           "instruction": "scan"}]}
        state = {"n": 0, "count": 10}

        def stream():
            import time
            while True:
                state["n"] += 1
                if state["n"] in (4, 12):   # one physical frame per prompt
                    state["count"] += 1
                time.sleep(0.01)
                yield ss.Sample(True, time.time(), {"count": state["count"], "boot": 68, "ui": "READY",
                                                    "source": "UART", "kind": "LEGACY_OP",
                                                    "result": "REJECTED", "bytes": 70})
        old = ss.SETTLE_S
        ss.SETTLE_S = 0.05
        try:
            with tempfile.TemporaryDirectory() as tmp:
                out = ss.run(plan, "A", stream(), Path(tmp), prompt=lambda *_: None)
                files = sorted(p.name for p in Path(tmp).iterdir())
        finally:
            ss.SETTLE_S = old
        self.assertEqual(out["verdict"], "PASS", out)
        self.assertEqual(out["outcomes"], {"OK": 2})
        self.assertTrue(any(f.endswith(".json") for f in files) and any(f.endswith(".tsv") for f in files))


class PlanAndLabelTest(unittest.TestCase):
    def test_labels_are_synthetic_and_byte_lengths_match(self):
        for l in LABELS.values():
            self.assertEqual(len(l["payload"].encode("utf-8")), l["expect_bytes"], l["id"])
            if l["group"] == "employee":
                self.assertRegex(l["payload"], r"^WF\|EMP\|DEV-\d{5}$")
        self.assertNotIn("WF|EMP|DEV-00002", {l["payload"] for l in LABELS.values()})  # has an OPEN DEV session

    def test_po6391_labels_are_the_exact_70_byte_payloads(self):
        self.assertTrue(LABELS["L1"]["payload"].endswith("-OP01") and LABELS["L2"]["payload"].endswith("-OP02"))
        self.assertIn("GHẾ CÓ TAY", LABELS["L1"]["payload"])
        self.assertIn("( GH C TAY )", LABELS["N3"]["payload"])

    def test_plan_steps_reference_labels_and_phase_a_cannot_start_sessions(self):
        op_groups = {"legacy-unicode-op", "opid", "invalid"}
        for s in PLAN["steps"]:
            self.assertIn(s["label"], LABELS, s["id"])
            self.assertIn(s["phase"], {"A", "A2", "B"})
            label = LABELS[s["label"]]
            if s["phase"] == "A" and label["group"] in op_groups:
                # A single operation scan in phase A must start from READY (no worker selected).
                self.assertEqual(s.get("require_ui"), ["READY"], s["id"])
                self.assertEqual(s.get("expect_delta", 1), 1, s["id"])
            if s["phase"] == "B":
                self.assertIn("OWNER-APPROVED", PLAN["steps"][[x["id"] for x in PLAN["steps"]].index("B1-start-L1")]["instruction"])

    def test_rendered_sheet_matches_spec(self):
        page = (ROOT / "docs" / "acceptance" / "DEV_TEST_LABELS.html").read_text(encoding="utf-8")
        self.assertEqual(page.count("<svg"), len(LABELS))
        for l in LABELS.values():
            self.assertIn(html.escape(l["payload"]), page, l["id"])
        self.assertIn("DEV ONLY", page)

    def test_run_refuses_inside_scanner_rest_window(self):
        def stream():
            while True:
                yield ss.Sample(True, 0.0, {"count": 0, "boot": 68, "ui": "READY", "suppressed": True})
        with self.assertRaises(SystemExit) as ctx:
            ss.run({"labels": list(LABELS.values()), "steps": [], "criteria": {}}, "A", stream(),
                   Path(tempfile.gettempdir()), prompt=lambda *_: None)
        self.assertIn("rest window", str(ctx.exception))

    def test_harness_never_reads_previews(self):
        src = (ACC / "scan_session.py").read_text(encoding="utf-8")
        poller = src[src.index("REMOTE_POLLER"):src.index("'''", src.index("REMOTE_POLLER") + 20)]
        self.assertNotIn("preview", poller)
        self.assertNotRegex(src, re.compile(r"urlopen\([^)]*(POST|data=)"))


if __name__ == "__main__":
    unittest.main()
