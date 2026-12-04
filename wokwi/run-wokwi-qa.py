#!/usr/bin/env python3
"""MESFlow ESP32-S3 kiosk virtual QA runner (Wokwi simulator + host tests).

Every result carries a `kind` so evidence never blurs:
  STATIC  offline checks (catalog, rendered YAML, wokwi-cli lint --offline, image manifest)
  HOST    existing g++ host tests of the firmware's policy headers (no simulator)
  MOCK    native self-test of the two custom-chip MOCKS against a stub API (proves the mocks, not the firmware)
  SIM     a real Wokwi simulation of the real firmware image (needs WOKWI_CLI_TOKEN)
Statuses: PASS / FAIL / SKIP (not applicable or not simulatable, with reason) /
BLOCKED (could not run: missing token, quota guard, stale image, opt-in absent).

  python3 wokwi/run-wokwi-qa.py                 # STATIC + HOST + every non-opt-in SIM scenario
  python3 wokwi/run-wokwi-qa.py --only S02 S07  # subset (prefix match)
  python3 wokwi/run-wokwi-qa.py --no-sim        # never contacts Wokwi
  python3 wokwi/run-wokwi-qa.py --emit-yaml     # re-render wokwi/scenarios/*.yaml from catalog.json

Exit code: 0 = no FAIL and no BLOCKED, 1 = any FAIL, 2 = BLOCKED only (nothing failed).
The token is read from the environment only and is never written to any log.
Simulator images are SIMULATOR_ONLY_NEVER_FLASH (see wokwi/build-sim-image.sh).
"""
from __future__ import annotations

import argparse
import csv
import datetime as dt
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WOKWI = ROOT / "wokwi"
CATALOG = WOKWI / "scenarios" / "catalog.json"
IMAGE_DIR = ROOT / "dist" / "wokwi"
CHIPS = ("gm65-scanner", "pcf8574-keypad")
CLI_VERSION = "0.29.1"
LEDGER = Path(os.environ.get("MESFLOW_WOKWI_LEDGER",
                             Path.home() / ".local" / "state" / "mesflow-wokwi" / "ledger.json"))
# Free plan: 50 simulated minutes per rolling 30 days, 5 min wall clock per session
# (docs.wokwi.com/wokwi-ci/getting-started). Keep a margin for manual use.
DEFAULT_MONTHLY_MINUTES = 45.0
HOST_TESTS = (  # policy headers on the scanner/keypad/link paths this rig also exercises in SIM
    "test_scanner_uart_policy", "test_scanner_qr_policy", "test_last_scan_policy",
    "test_keypad_policy", "test_link_state_policy", "test_wifi_failover_policy",
    "test_offline_journal_policy", "test_usb_console_policy",
)


def now() -> str:
    return dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def git(*args: str) -> str:
    return subprocess.run(["git", *args], cwd=ROOT, capture_output=True, text=True, check=True).stdout.strip()


def load_catalog() -> dict:
    return json.loads(CATALOG.read_text())


def render_yaml(sc: dict) -> str:
    """Wokwi automation scenario (alpha, version 1). Only documented step types."""
    def q(s: str) -> str:
        return json.dumps(s, ensure_ascii=False)  # JSON string == valid YAML double-quoted scalar
    out = [f"name: {q(sc['id'] + ': ' + sc['title'])}", "version: 1", "author: MESFlow QA", "steps:"]
    for step in sc["steps"]:
        (k, v), = step.items()
        if k == "wait-serial":
            out.append(f"  - wait-serial: {q(v)}")
        elif k == "write-serial":
            out.append(f"  - write-serial: {q(v)}")
        elif k == "delay":
            out.append(f"  - delay: {v}")
        elif k == "take-screenshot":
            out += ["  - take-screenshot:", "      part-id: lcd", f"      save-to: {q('screenshots/' + v + '.png')}"]
        else:
            raise ValueError(f"unsupported step {k}")
    return "\n".join(out) + "\n"


def emit_yaml(cat: dict) -> list[Path]:
    paths = []
    for sc in cat["scenarios"]:
        p = WOKWI / "scenarios" / f"{sc['id']}.yaml"
        p.write_text(render_yaml(sc))
        paths.append(p)
    return paths


def diagram_for(sc: dict) -> dict:
    d = json.loads((WOKWI / "diagram.json").read_text())
    for part in d["parts"]:
        if part["id"] == "gm65":
            g = sc.get("gm65", {})
            part["attrs"] = {"baud": str(g.get("baud", 9600)), "program": str(g.get("program", 0)),
                             "startMs": str(g.get("startMs", 40000))}
        if part["id"] == "keypad":
            k = sc.get("keypad", {})
            part["attrs"] = {"address": "32", "program": str(k.get("program", 0)),
                             "startMs": str(k.get("startMs", 40000))}
    return d


class Run:
    def __init__(self, out: Path):
        self.out = out
        self.results: list[dict] = []

    def add(self, rid: str, kind: str, status: str, detail: str = "", **extra) -> dict:
        r = {"id": rid, "kind": kind, "status": status, "detail": detail, **extra}
        self.results.append(r)
        print(f"[{status:7}] {kind:6} {rid}: {detail}", flush=True)
        return r


# ---------------------------------------------------------------- STATIC
def static_checks(run: Run, cat: dict, cli: str | None, no_sim: bool = False) -> dict | None:
    # With --no-sim the CLI and the image only matter for simulation: absent = SKIP, not BLOCKED.
    absent = "SKIP" if no_sim else "BLOCKED"
    ids = [s["id"] for s in cat["scenarios"]]
    run.add("ST01-catalog", "STATIC", "PASS" if len(ids) == len(set(ids)) else "FAIL",
            f"{len(ids)} SIM scenarios, {len(cat['not_simulated'])} documented not-simulated")
    stale = [s["id"] for s in cat["scenarios"]
             if (WOKWI / "scenarios" / f"{s['id']}.yaml").read_text() != render_yaml(s)] \
        if all((WOKWI / "scenarios" / f"{s['id']}.yaml").exists() for s in cat["scenarios"]) else ids
    run.add("ST02-yaml-in-sync", "STATIC", "FAIL" if stale else "PASS",
            f"stale: {stale}" if stale else "committed YAML == catalog render")
    if cli:
        p = subprocess.run([cli, "lint", "--offline", "--warnings-as-errors", str(WOKWI)],
                           capture_output=True, text=True, timeout=120)
        (run.out / "lint.log").write_text(p.stdout + p.stderr)
        run.add("ST03-diagram-lint", "STATIC", "PASS" if p.returncode == 0 else "FAIL",
                f"wokwi-cli lint --offline exit={p.returncode}")
    else:
        run.add("ST03-diagram-lint", "STATIC", absent, "wokwi-cli not installed (see wokwi/README.md)")
    man_p = IMAGE_DIR / "sim-manifest.json"
    if not man_p.exists():
        run.add("ST04-sim-image", "STATIC", absent, "dist/wokwi/sim-manifest.json missing: run wokwi/build-sim-image.sh")
        return None
    man = json.loads(man_p.read_text())
    head = git("rev-parse", "HEAD")
    fw_changed = git("diff", "--name-only", man["source_commit"], "HEAD", "--", "esp") if man["source_commit"] != head else ""
    ok = man.get("purpose") == "SIMULATOR_ONLY_NEVER_FLASH" and man.get("source_dirty_files") == 0 and not fw_changed
    run.add("ST04-sim-image", "STATIC", "PASS" if ok else "BLOCKED",
            f"image from {man['source_commit'][:10]} app={man['app_sha256'][:12]}"
            + ("" if ok else f" STALE/DIRTY vs HEAD {head[:10]} firmware diff={fw_changed.split() or 'dirty build'}"))
    shutil.copy(man_p, run.out / "sim-manifest.json")
    return man if ok else None


# ---------------------------------------------------------------- HOST
def host_tests(run: Run) -> None:
    cxx = shutil.which("g++")
    if not cxx:
        run.add("HOST", "HOST", "BLOCKED", "g++ not found")
        return
    bin_dir = run.out / "host-bin"
    bin_dir.mkdir(exist_ok=True)
    for name in HOST_TESTS:
        src = ROOT / "tests" / "host" / f"{name}.cpp"
        if not src.exists():
            run.add(name, "HOST", "SKIP", "test source not present at this commit")
            continue
        exe = bin_dir / name
        b = subprocess.run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "esp"), str(src), "-o", str(exe)],
                           capture_output=True, text=True, timeout=300)
        if b.returncode:
            (run.out / f"{name}.build.log").write_text(b.stdout + b.stderr)
            run.add(name, "HOST", "FAIL", "compile failed (see log)")
            continue
        t = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        (run.out / f"{name}.log").write_text(t.stdout + t.stderr)
        run.add(name, "HOST", "PASS" if t.returncode == 0 else "FAIL", f"exit={t.returncode}")


def mock_tests(run: Run) -> None:
    cc = shutil.which("cc") or shutil.which("gcc")
    if not cc:
        run.add("MOCK", "MOCK", "BLOCKED", "C compiler not found")
        return
    for chip in ("GM65", "KEYPAD"):
        exe = run.out / "host-bin" / f"test_chip_mocks_{chip.lower()}"
        exe.parent.mkdir(exist_ok=True)
        b = subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-I", str(WOKWI / "tests"),
                            f"-DCHIP_{chip}", str(WOKWI / "tests" / "test_chip_mocks.c"), "-o", str(exe)],
                           capture_output=True, text=True, timeout=120)
        if b.returncode:
            (run.out / f"mock-{chip}.build.log").write_text(b.stdout + b.stderr)
            run.add(f"MK-{chip.lower()}", "MOCK", "FAIL", "compile failed (see log)")
            continue
        t = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        (run.out / f"mock-{chip}.log").write_text(t.stdout + t.stderr)
        run.add(f"MK-{chip.lower()}", "MOCK", "PASS" if t.returncode == 0 else "FAIL", t.stdout.strip().splitlines()[-1] if t.stdout.strip() else f"exit={t.returncode}")


# ---------------------------------------------------------------- quota guard
def ledger_load() -> list[dict]:
    try:
        return json.loads(LEDGER.read_text())
    except (OSError, ValueError):
        return []


def ledger_used_minutes(entries: list[dict]) -> float:
    cutoff = time.time() - 30 * 86400
    return sum(e["sim_ms"] for e in entries if e["t"] >= cutoff) / 60000.0


def ledger_add(sim_ms: int, sid: str) -> None:
    entries = [e for e in ledger_load() if e["t"] >= time.time() - 31 * 86400]
    entries.append({"t": time.time(), "sim_ms": sim_ms, "scenario": sid})
    LEDGER.parent.mkdir(parents=True, exist_ok=True)
    LEDGER.write_text(json.dumps(entries, indent=1))


# ---------------------------------------------------------------- SIM
def assert_log(sc: dict, defaults: dict, log: str) -> list[str]:
    problems = []
    pos = 0
    for rx in sc.get("expect", []):
        m = re.compile(rx).search(log, pos)
        if not m:
            problems.append(f"expected (in order) /{rx}/ not found after offset {pos}")
        else:
            pos = m.end()
    for rx in defaults.get("forbid", []) + sc.get("forbid", []):
        if re.search(rx, log):
            problems.append(f"forbidden /{rx}/ present")
    for c in sc.get("count", []):
        n = len(re.findall(c["re"], log))
        if not (c["min"] <= n <= c["max"]):
            problems.append(f"count /{c['re']}/ = {n}, want {c['min']}..{c['max']}")
    return problems


def heap_check(sc: dict, defaults: dict, csv_path: Path) -> tuple[list[str], dict]:
    if not csv_path.exists():
        return ["heap CSV not produced"], {}
    rows = list(csv.DictReader(csv_path.open()))
    cols = [c for c in (rows[0].keys() if rows else []) if "free" in c.lower() and "min" not in c.lower()]
    if not rows or not cols:
        return [f"heap CSV has no free-bytes column (columns={list(rows[0].keys()) if rows else []})"], {}
    vals = [int(float(r[cols[0]])) for r in rows if r.get(cols[0])]
    q = max(1, len(vals) // 4)
    stats = {"column": cols[0], "samples": len(vals), "min": min(vals), "first_quarter_mean": sum(vals[:q]) // q,
             "last_quarter_mean": sum(vals[-q:]) // q}
    probs = []
    if stats["min"] < defaults.get("heap_min_free_bytes", 0):
        probs.append(f"heap min {stats['min']} < {defaults['heap_min_free_bytes']}")
    drop = stats["first_quarter_mean"] - stats["last_quarter_mean"]
    stats["trend_drop"] = drop
    if "heap" in sc and drop > sc["heap"].get("max_drop_bytes", 1 << 30):
        probs.append(f"heap trend drop {drop} > {sc['heap']['max_drop_bytes']}")
    return probs, stats


def sim_scenario(run: Run, sc: dict, cat: dict, man: dict, cli: str, args) -> None:
    sid = sc["id"]
    rdir = run.out / sid
    (rdir / "screenshots").mkdir(parents=True, exist_ok=True)
    image = IMAGE_DIR / f"flash-{sc['nvs']}.bin"
    rel = lambda p: os.path.relpath(p, rdir)
    (rdir / "wokwi.toml").write_text(
        "[wokwi]\nversion = 1\n"
        f"firmware = '{rel(image)}'\nelf = '{rel(IMAGE_DIR / 'esp.ino.elf')}'\n"
        + "".join(f"\n[[chip]]\nname = '{c}'\nbinary = '{rel(WOKWI / 'chips' / (c + '.chip.wasm'))}'\n" for c in CHIPS))
    (rdir / "diagram.json").write_text(json.dumps(diagram_for(sc), indent=2))
    (rdir / "scenario.yaml").write_text(render_yaml(sc))
    timeout = int(sc["timeout_ms"])
    cmd = [cli, str(rdir), "--diagram-file", str(rdir / "diagram.json"), "--scenario", str(rdir / "scenario.yaml"),
           "--timeout", str(timeout), "--serial-log-file", str(rdir / "serial.log"),
           "--heap-csv", str(rdir / "heap.csv"), "--heap-interval", str(sc.get("heap", {}).get("interval_ms", 1000))]
    started = time.time()
    try:
        p = subprocess.run(cmd, cwd=rdir, capture_output=True, text=True, timeout=330)  # free plan: 5 min wall clock
        rc, cli_out = p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired:
        rc, cli_out = -1, "runner wall-clock timeout (330 s)"
    wall = round(time.time() - started, 1)
    ledger_add(timeout, sid)
    (rdir / "cli.log").write_text(cli_out.replace(os.environ.get("WOKWI_CLI_TOKEN", "\0"), "<redacted>"))
    log = (rdir / "serial.log").read_text(errors="replace") if (rdir / "serial.log").exists() else ""
    probs = [] if rc == 0 else [f"wokwi-cli exit={rc}" + (" (simulation timeout before scenario finished)" if rc == 42 else "")]
    probs += assert_log(sc, cat["defaults"], log)
    hp, hstats = heap_check(sc, cat["defaults"], rdir / "heap.csv")
    if "heap" in sc:
        probs += hp
    shots = sorted(str(p.relative_to(run.out)) for p in (rdir / "screenshots").glob("*.png"))
    run.add(sid, "SIM", "FAIL" if probs else "PASS", "; ".join(probs) or sc["title"],
            wall_s=wall, sim_timeout_ms=timeout, cli_exit=rc, serial_log=f"{sid}/serial.log",
            screenshots=shots, heap=hstats or None, covers=sc.get("covers", []), network=sc.get("network", "none"))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--only", nargs="*", default=[])
    ap.add_argument("--no-sim", action="store_true")
    ap.add_argument("--no-host", action="store_true")
    ap.add_argument("--allow-dev-network", action="store_true",
                    help="run opt-in scenarios that reach isolated dev.mesflow.net with synthetic data")
    ap.add_argument("--monthly-minutes", type=float, default=float(os.environ.get("MESFLOW_WOKWI_MONTHLY_MINUTES", DEFAULT_MONTHLY_MINUTES)))
    ap.add_argument("--out", type=Path)
    ap.add_argument("--emit-yaml", action="store_true")
    args = ap.parse_args()
    cat = load_catalog()
    if args.emit_yaml:
        for p in emit_yaml(cat):
            print(p.relative_to(ROOT))
        return 0

    stamp = dt.datetime.now().strftime("%Y%m%dT%H%M%S")
    out = args.out or (ROOT / "dist" / "wokwi-qa" / stamp)
    out.mkdir(parents=True, exist_ok=True)
    run = Run(out)
    cli = shutil.which("wokwi-cli") or (str(Path.home() / ".wokwi/bin/wokwi-cli") if (Path.home() / ".wokwi/bin/wokwi-cli").exists() else None)
    cli_version = subprocess.run([cli, "--short-version"], capture_output=True, text=True).stdout.strip() if cli else None
    man = static_checks(run, cat, cli, args.no_sim)
    if not args.no_host:
        host_tests(run)
        mock_tests(run)

    selected = [s for s in cat["scenarios"] if not args.only or any(s["id"].startswith(o) for o in args.only)]
    token = bool(os.environ.get("WOKWI_CLI_TOKEN"))
    chip_error: list[str] = []  # [] = not built yet, [""] = built, [msg] = build failed

    def ensure_chips() -> str:
        # Built lazily, right before the first simulation that passed every guard
        # (quota included), so a fully BLOCKED run never touches the network
        # (WASI SDK auto-download), and a failed build is recorded, not a crash.
        if not chip_error:
            try:
                for c in CHIPS:  # never committed (gitignored)
                    wasm = WOKWI / "chips" / f"{c}.chip.wasm"
                    src = WOKWI / "chips" / f"{c}.chip.c"
                    if not wasm.exists() or wasm.stat().st_mtime < src.stat().st_mtime:
                        subprocess.run([cli, "chip", "compile", str(src), "-o", str(wasm)], check=True,
                                       capture_output=True, text=True, timeout=600)
                chip_error.append("")
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired, OSError) as exc:
                tail = (getattr(exc, "stderr", None) or getattr(exc, "output", None) or str(exc) or "")
                chip_error.append(f"custom chip compile failed: {str(tail).strip()[-300:]}")
        return chip_error[0]

    for sc in selected:
        sid = sc["id"]
        if args.no_sim:
            run.add(sid, "SIM", "SKIP", "--no-sim requested")
        elif sc.get("opt_in") == "dev-network" and not args.allow_dev_network:
            run.add(sid, "SIM", "BLOCKED", "opt-in: needs --allow-dev-network and a DEV admin to approve the synthetic kiosk")
        elif not cli:
            run.add(sid, "SIM", "BLOCKED", "wokwi-cli not installed")
        elif not token:
            run.add(sid, "SIM", "BLOCKED", "WOKWI_CLI_TOKEN not set (create at https://wokwi.com/dashboard/ci)")
        elif man is None:
            run.add(sid, "SIM", "BLOCKED", "simulator image missing or stale (ST04)")
        elif ledger_used_minutes(ledger_load()) + sc["timeout_ms"] / 60000.0 > args.monthly_minutes:
            run.add(sid, "SIM", "BLOCKED", f"quota guard: {ledger_used_minutes(ledger_load()):.1f} sim-min used in 30 d, cap {args.monthly_minutes}")
        elif ensure_chips():
            run.add(sid, "SIM", "BLOCKED", chip_error[0])
        else:
            sim_scenario(run, sc, cat, man, cli, args)
    for n in cat["not_simulated"]:
        run.add(n["id"], "SIM", n["status"], n["reason"])

    counts = {}
    for r in run.results:
        counts.setdefault(r["kind"], {}).setdefault(r["status"], 0)
        counts[r["kind"]][r["status"]] += 1
    head = git("rev-parse", "HEAD")
    report = {
        "schema": "mesflow-esp-wokwi-qa-result/1", "generated_at": now(), "host": socket.gethostname(),
        "repo_commit": head, "repo_branch": git("rev-parse", "--abbrev-ref", "HEAD"),
        "task_id": os.environ.get("MESFLOW_QA_TASK_ID"), "requested_by": os.environ.get("MESFLOW_QA_REQUESTED_BY"),
        "wokwi_cli": cli_version, "token_present": token, "image": man and {k: man[k] for k in ("source_commit", "app_sha256", "elf_sha256", "build_id", "profile_id")},
        "quota": {"used_sim_minutes_30d": round(ledger_used_minutes(ledger_load()), 2), "cap": args.monthly_minutes},
        "release_gate": False, "note": "Virtual QA is advisory. It is not hardware evidence and gates no flash, OTA or release.",
        "counts": counts, "results": run.results,
    }
    (out / "results.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n")
    lines = [f"# Wokwi virtual QA {report['generated_at']}", "", f"commit `{head}` · cli {cli_version} · token {'present' if token else 'ABSENT'}", "",
             "| id | kind | status | detail |", "|---|---|---|---|"]
    lines += [f"| {r['id']} | {r['kind']} | {r['status']} | {r['detail'].replace('|', '/')} |" for r in run.results]
    (out / "summary.md").write_text("\n".join(lines) + "\n")
    print(f"RESULTS {out / 'results.json'} counts={json.dumps(counts)}")
    statuses = {r["status"] for r in run.results}
    return 1 if "FAIL" in statuses else 2 if "BLOCKED" in statuses else 0


if __name__ == "__main__":
    sys.exit(main())
