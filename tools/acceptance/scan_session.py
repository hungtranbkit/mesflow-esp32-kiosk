#!/usr/bin/env python3
"""Guided, read-only measurement harness for M910 DEV physical scan acceptance.

It never sends anything to the kiosk. It only polls the kiosk's read-only
`/api/device/health` through the M910 host, at 1 Hz, and records scan metadata
(count, kind, result, bytes, source, device-measured lookup/elapsed ms, HTTP
status, UI state). It never records `last_scan_preview` / `last_input_preview`
or any payload. The operator scans the printed labels when prompted.

    python3 tools/acceptance/scan_session.py --plan tools/acceptance/acceptance_plan.json \
        --phase A --out ~/workspace/task-artifacts/<dir>

Evidence rules built in:
* Only `source == UART` counts as PHYSICAL evidence. USB_VIRTUAL / USB_SERIAL /
  KEYPAD rows are labelled SIMULATED and never satisfy a physical step.
* A step that needs READY first (every operation scan in phase A) waits for
  `ui_state == READY`, so an operation label can never start a DEV session by
  accident after an employee scan.
* A boot-count change aborts the session (REBOOT) instead of guessing.
"""
from __future__ import annotations

import argparse
import json
import statistics
import subprocess
import sys
import time
from dataclasses import asdict, dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import Iterable, Iterator

REMOTE_POLLER = r'''
import json, sys, time, urllib.request
url = "http://192.168.1.254:17892/api/device/health"
interval = float(sys.argv[1])
while True:
    t0 = time.time()
    try:
        d = json.load(urllib.request.urlopen(url, timeout=8))
        dv, n, h, m = d.get("device", {}), d.get("network", {}), d.get("hardware", {}), d.get("mes", {})
        mem = d.get("memory", {})
        row = {"ok": True, "t": t0, "build": dv.get("firmware_build"), "boot": dv.get("boot_count"),
               "uptime": dv.get("uptime_seconds"), "reset": dv.get("reset_reason"),
               "streak": dv.get("abnormal_reset_streak"), "safe": dv.get("safe_mode"),
               "ui": m.get("ui_state"), "hb": n.get("heartbeat_last_http_status"),
               "offlineq": m.get("offline_queue"), "telq": m.get("telemetry_queue"),
               "pending": m.get("pending_transaction"), "gap": h.get("main_loop_gap_max_ms"),
               "heap_min": mem.get("heap_min_free", h.get("min_free_heap")),
               "count": h.get("last_scan_count"), "kind": h.get("last_scan_kind"),
               "result": h.get("last_scan_result"), "bytes": h.get("last_scan_bytes"),
               "source": h.get("last_scan_source"), "lookup_ms": h.get("last_scan_lookup_ms"),
               "elapsed_ms": h.get("last_scan_elapsed_ms"), "http": h.get("last_scan_http_status"),
               "frame_error": h.get("last_scan_frame_error"),
               "uart_err": h.get("scanner_uart_error_events"), "frames": h.get("scanner_frame_count"),
               "suppressed": h.get("scanner_suppressed"), "window": h.get("scanner_window_enabled")}
    except Exception as exc:
        row = {"ok": False, "t": t0, "error": type(exc).__name__}
    print(json.dumps(row), flush=True)
    time.sleep(max(0.0, interval - (time.time() - t0)))
'''

TERMINAL_WAIT_S = 12.0      # a lookup result may show LOOKUP first, then SUCCESS/...
SETTLE_S = 2.5              # extra samples after the result to catch a second frame


@dataclass
class Sample:
    ok: bool
    t: float
    data: dict = field(default_factory=dict)

    def get(self, key, default=None):
        return self.data.get(key, default)


@dataclass
class StepRecord:
    step: str
    label: str
    rep: int
    phase: str
    outcome: str            # OK | MISS | MISMATCH | DOUBLE_DISPATCH | DOUBLE_READ_SUPPRESSED | SIMULATED | BLOCKED_UI | REBOOT
    evidence: str           # PHYSICAL | SIMULATED | NONE
    delta: int = 0
    kind: str | None = None
    result: str | None = None
    bytes: int | None = None
    source: str | None = None
    lookup_ms: int | None = None
    elapsed_ms: int | None = None
    http: int | None = None
    ui_after: str | None = None
    wall_s: float | None = None
    detail: str = ""


def classify(step: dict, rep: int, base: Sample, window: list[Sample]) -> StepRecord:
    """Pure decision for one prompted scan, given the baseline sample taken at
    the prompt and every sample seen until the window closed."""
    rec = StepRecord(step=step["id"], label=step["label"], rep=rep, phase=step.get("phase", ""),
                     outcome="MISS", evidence="NONE")
    good = [s for s in window if s.ok]
    if any(s.get("boot") != base.get("boot") for s in good):
        rec.outcome, rec.detail = "REBOOT", "boot_count changed during the step"
        return rec
    changed = [s for s in good if (s.get("count") or 0) > (base.get("count") or 0)]
    if not changed:
        return rec
    last = changed[-1]
    rec.delta = int(last.get("count") or 0) - int(base.get("count") or 0)
    for key in ("kind", "result", "bytes", "source", "lookup_ms", "elapsed_ms", "http"):
        setattr(rec, key, last.get(key))
    rec.ui_after = last.get("ui")
    rec.wall_s = round(changed[0].t - base.t, 2)
    rec.evidence = "PHYSICAL" if rec.source == "UART" else "SIMULATED"
    expect_delta = int(step.get("expect_delta", 1))
    if rec.evidence != "PHYSICAL":
        rec.outcome, rec.detail = "SIMULATED", f"source={rec.source}; physical steps need UART"
        return rec
    if rec.delta > expect_delta:
        if rec.result == "DUPLICATE":
            rec.outcome = "DOUBLE_READ_SUPPRESSED"
            rec.detail = "extra frame inside the 3 s repeat window; firmware suppressed it"
        else:
            rec.outcome, rec.detail = "DOUBLE_DISPATCH", f"delta={rec.delta} final result {rec.result}"
        return rec
    problems = []
    if step.get("expect_kind") and rec.kind != step["expect_kind"]:
        problems.append(f"kind {rec.kind}!={step['expect_kind']}")
    allowed = step.get("expect_result")
    if allowed:
        allowed = [allowed] if isinstance(allowed, str) else allowed
        if rec.result not in allowed:
            problems.append(f"result {rec.result} not in {allowed}")
    if step.get("expect_bytes") is not None and rec.bytes != step["expect_bytes"]:
        problems.append(f"bytes {rec.bytes}!={step['expect_bytes']}")
    if rec.delta < expect_delta:
        problems.append(f"delta {rec.delta}<{expect_delta}")
    if problems:
        rec.outcome, rec.detail = "MISMATCH", "; ".join(problems)
    else:
        rec.outcome = "OK"
    return rec


def percentile(values: list[int], q: float) -> float | None:
    if not values:
        return None
    ordered = sorted(values)
    k = (len(ordered) - 1) * q
    lo, hi = int(k), min(int(k) + 1, len(ordered) - 1)
    return round(ordered[lo] + (ordered[hi] - ordered[lo]) * (k - lo), 1)


def summarize(records: list[StepRecord], criteria: dict) -> dict:
    physical = [r for r in records if r.evidence == "PHYSICAL"]
    by_outcome: dict[str, int] = {}
    for r in records:
        by_outcome[r.outcome] = by_outcome.get(r.outcome, 0) + 1
    online_ok = [r for r in physical if r.outcome == "OK" and r.result == "SUCCESS"]
    lookup = [int(r.lookup_ms) for r in online_ok if r.lookup_ms]
    elapsed = [int(r.elapsed_ms) for r in online_ok if r.elapsed_ms]
    failures = []
    if by_outcome.get("REBOOT"):
        failures.append("kiosk rebooted during the session")
    for bad in ("MISS", "MISMATCH", "DOUBLE_DISPATCH", "BLOCKED_UI", "SIMULATED"):
        allowed = int(criteria.get(f"max_{bad.lower()}", 0))
        if by_outcome.get(bad, 0) > allowed:
            failures.append(f"{bad}={by_outcome.get(bad, 0)} > {allowed}")
    suppressed = by_outcome.get("DOUBLE_READ_SUPPRESSED", 0)
    if suppressed > int(criteria.get("max_double_read_suppressed", 2)):
        failures.append(f"DOUBLE_READ_SUPPRESSED={suppressed} > {criteria.get('max_double_read_suppressed', 2)}")
    p95_lookup, p95_elapsed = percentile(lookup, 0.95), percentile(elapsed, 0.95)
    if p95_lookup is not None and p95_lookup > criteria.get("p95_lookup_ms", 2000):
        failures.append(f"p95 lookup {p95_lookup} ms > {criteria.get('p95_lookup_ms', 2000)}")
    if p95_elapsed is not None and p95_elapsed > criteria.get("p95_elapsed_ms", 3000):
        failures.append(f"p95 elapsed {p95_elapsed} ms > {criteria.get('p95_elapsed_ms', 3000)}")
    return {
        "verdict": "PASS" if not failures and records else "FAIL",
        "failures": failures, "steps": len(records), "physical": len(physical),
        "outcomes": by_outcome,
        "lookup_ms": {"n": len(lookup), "p50": percentile(lookup, 0.5), "p95": p95_lookup,
                      "max": max(lookup) if lookup else None},
        "elapsed_ms": {"n": len(elapsed), "p50": percentile(elapsed, 0.5), "p95": p95_elapsed,
                       "max": max(elapsed) if elapsed else None},
        "criteria": criteria,
    }


def remote_stream(host: str, interval: float) -> Iterator[Sample]:
    # ssh joins argv into one remote shell line, so the poller goes over stdin
    # (`python3 -` reads the whole script, then runs it).
    proc = subprocess.Popen(["ssh", "-o", "BatchMode=yes", host, "python3", "-I", "-u", "-",
                             str(float(interval))], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    assert proc.stdout is not None and proc.stdin is not None
    proc.stdin.write(REMOTE_POLLER)
    proc.stdin.close()
    try:
        for line in proc.stdout:
            try:
                d = json.loads(line)
            except ValueError:
                continue
            yield Sample(ok=bool(d.get("ok")), t=time.time(), data=d)
    finally:
        proc.terminate()


def run(plan: dict, phase: str, samples: Iterable[Sample], out: Path, prompt=print) -> dict:
    it = iter(samples)

    def next_ok(deadline: float) -> Sample | None:
        while time.time() < deadline:
            s = next(it)
            if s.ok:
                return s
        return None

    labels = {l["id"]: l for l in plan["labels"]}
    steps = [s for s in plan["steps"] if s.get("phase") == phase]
    records: list[StepRecord] = []
    start = next_ok(time.time() + 30)
    if start is None:
        raise SystemExit("health endpoint unreachable; aborting before any prompt")
    header = {k: start.get(k) for k in ("build", "boot", "uptime", "reset", "streak", "ui", "hb",
                                        "offlineq", "telq", "pending", "gap", "heap_min", "suppressed")}
    prompt(f"[start] {json.dumps(header)}")
    if start.get("suppressed"):
        # Default rest window 22:00-06:00 device time: every frame would read
        # REST_SUPPRESSED and be dropped, which is not a scanner failure.
        raise SystemExit("scanner is in its rest window (scanner_suppressed=true); run 06:00-22:00 ICT")
    last_scan_at = 0.0
    for step in steps:
        label = {**labels[step["label"]], **step}
        for rep in range(1, int(step.get("repeat", 1)) + 1):
            if step.get("require_ui"):
                wanted = step["require_ui"]
                deadline = time.time() + float(step.get("ui_wait_s", 60))
                cur = next_ok(deadline)
                while cur is not None and cur.get("ui") not in wanted:
                    prompt(f"  waiting for UI {wanted} (now {cur.get('ui')}): if a badge is still selected (WORKER_OK/OPERATION_OK) press * on the keypad; errors return by themselves")
                    cur = next_ok(deadline)
                if cur is None:
                    records.append(StepRecord(step["id"], step["label"], rep, phase, "BLOCKED_UI", "NONE",
                                              detail=f"UI not in {wanted} within {step.get('ui_wait_s', 60)} s"))
                    continue
            wait = float(step.get("min_spacing_s", 4.0)) - (time.time() - last_scan_at)
            if wait > 0:
                time.sleep(wait)
            base = next_ok(time.time() + 15)
            if base is None:
                records.append(StepRecord(step["id"], step["label"], rep, phase, "MISS", "NONE",
                                          detail="health unreachable at prompt"))
                continue
            prompt(f"\n>>> [{step['id']} {rep}/{step.get('repeat', 1)}] {step['instruction']}  (label {step['label']})")
            window: list[Sample] = []
            deadline = time.time() + float(step.get("timeout_s", 20))
            seen_at = None
            need = int(step.get("expect_delta", 1))
            while time.time() < deadline:
                s = next(it)
                window.append(s)
                delta = (s.get("count") or 0) - (base.get("count") or 0) if s.ok else 0
                if delta >= need:
                    # Settle only once every expected frame (e.g. badge + operation) arrived.
                    seen_at = seen_at or time.time()
                    terminal = s.get("result") not in ("LOOKUP", "NONE")
                    if terminal and time.time() - seen_at >= SETTLE_S:
                        break
                    if time.time() - seen_at >= TERMINAL_WAIT_S:
                        break
            rec = classify(label, rep, base, window)
            records.append(rec)
            last_scan_at = time.time()
            prompt(f"    -> {rec.outcome} {rec.evidence} kind={rec.kind} result={rec.result} bytes={rec.bytes} "
                   f"lookup={rec.lookup_ms}ms elapsed={rec.elapsed_ms}ms ui={rec.ui_after} {rec.detail}")
            if rec.outcome == "REBOOT":
                break
        if records and records[-1].outcome == "REBOOT":
            break
    end = next_ok(time.time() + 15)
    summary = summarize(records, plan.get("criteria", {}))
    summary["phase"] = phase
    summary["start_health"] = header
    summary["end_health"] = {k: end.get(k) for k in header} if end else None
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out.mkdir(parents=True, exist_ok=True)
    (out / f"scan-session-{phase}-{stamp}.json").write_text(
        json.dumps({"summary": summary, "records": [asdict(r) for r in records]}, indent=2), encoding="utf-8")
    with (out / f"scan-session-{phase}-{stamp}.tsv").open("w", encoding="utf-8") as fh:
        cols = list(asdict(records[0]).keys()) if records else ["step"]
        fh.write("\t".join(cols) + "\n")
        for r in records:
            fh.write("\t".join("" if v is None else str(v) for v in asdict(r).values()) + "\n")
    prompt(f"\n[summary] {json.dumps(summary, indent=2)}")
    return summary


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--plan", default=str(Path(__file__).with_name("acceptance_plan.json")))
    ap.add_argument("--phase", required=True, help="A (no transactions) or B (DEV START/FINISH, owner-approved)")
    ap.add_argument("--host", default="m910-internet")
    ap.add_argument("--interval", type=float, default=1.0)
    ap.add_argument("--out", required=True, help="private evidence dir (not in git)")
    args = ap.parse_args()
    plan = json.loads(Path(args.plan).read_text(encoding="utf-8"))
    plan["labels"] = json.loads(Path(args.plan).with_name("dev_test_labels.json").read_text(encoding="utf-8"))["labels"]
    summary = run(plan, args.phase, remote_stream(args.host, args.interval), Path(args.out).expanduser())
    return 0 if summary["verdict"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
