#!/usr/bin/env python3
"""Pinned, hermetic Arduino toolchain for every firmware build (#54/#55).

One lock file (toolchain/arduino-toolchain.lock.json) is the single source of
truth for local release builds AND CI. Libraries are installed into an
isolated sketchbook (ARDUINO_DIRECTORIES_USER) keyed by the lock hash, never
into ~/Arduino/libraries, so a library another lane installed globally can no
longer change a release binary.

  python3 tools/arduino_toolchain.py env       # print `export ...` lines (eval them)
  python3 tools/arduino_toolchain.py install   # core + libraries exactly as locked, then verify
  python3 tools/arduino_toolchain.py verify    # fail (exit 3) on ANY mismatch; prints TOOLCHAIN_OK
  python3 tools/arduino_toolchain.py record    # verify + write a toolchain.json receipt (--out)
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LOCK = ROOT / "toolchain" / "arduino-toolchain.lock.json"


class Mismatch(Exception):
    pass


def load_lock(path: Path = LOCK) -> dict:
    lock = json.loads(path.read_text())
    if lock.get("schema") != "mesflow-esp-toolchain-lock/1":
        raise Mismatch(f"LOCK_SCHEMA {lock.get('schema')}")
    return lock


def lock_sha256(path: Path = LOCK) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def user_dir(path: Path = LOCK) -> Path:
    override = os.environ.get("MESFLOW_ARDUINO_USER_DIR")
    if override:
        return Path(override)
    cache = Path(os.environ.get("XDG_CACHE_HOME", str(Path.home() / ".cache")))
    return cache / "mesflow-esp-kiosk" / f"arduino-user-{lock_sha256(path)[:16]}"


def data_dir() -> Path:
    return Path(os.environ.get("ARDUINO_DIRECTORIES_DATA", str(Path.home() / ".arduino15")))


def tree_sha256(root: Path, allow_internal_symlinks: bool = False) -> str:
    """Content hash of a directory: sorted relative paths + file bytes.
    Ignores mtimes/permissions, so archives extracted anywhere hash the same."""
    h = hashlib.sha256()
    entries = sorted(p for p in root.rglob("*") if p.is_symlink() or p.is_file())
    for p in entries:
        rel = p.relative_to(root).as_posix()
        if rel.startswith(".") or "/." in rel or "__pycache__" in rel or rel == "installed.json":
            continue  # VCS/editor metadata; installed.json = index snapshot arduino-cli writes at install
        if p.is_symlink():
            target = os.readlink(p)
            inside = not os.path.isabs(target) and (p.parent / target).resolve().is_relative_to(root.resolve())
            if not allow_internal_symlinks or not inside:
                # libraries: never; tool trees: only links that stay inside the tree
                raise Mismatch(f"symlink in locked tree {root}: {rel} -> {target}")
            h.update(b"L:" + rel.encode() + b"\0" + target.encode() + b"\0")
            continue
        h.update(rel.encode() + b"\0")
        h.update(hashlib.sha256(p.read_bytes()).digest())
    return h.hexdigest()


def library_dir_name(name: str) -> str:
    return name.replace(" ", "_")


def cli(args: list[str], env: dict | None = None) -> str:
    return subprocess.run(["arduino-cli", *args], check=True, capture_output=True, text=True,
                          env=env or os.environ).stdout


def hermetic_env(lock: dict) -> dict:
    env = dict(os.environ)
    env["ARDUINO_DIRECTORIES_USER"] = str(user_dir())
    env["ARDUINO_BOARD_MANAGER_ADDITIONAL_URLS"] = lock["board_manager_url"]
    env["ARDUINO_LIBRARY_ENABLE_UNSAFE_INSTALL"] = "false"
    return env


def verify(lock: dict, env: dict | None = None, run=cli) -> dict:
    env = env or hermetic_env(lock)
    problems: list[str] = []
    version = json.loads(run(["version", "--format", "json"], env)).get("VersionString", "")
    if version != lock["arduino_cli"]:
        problems.append(f"arduino-cli {version!r} != locked {lock['arduino_cli']!r}")

    core = lock["core"]
    platforms = json.loads(run(["core", "list", "--format", "json"], env))
    platforms = platforms.get("platforms", platforms) if isinstance(platforms, dict) else platforms
    installed = {p.get("id"): p.get("installed_version", p.get("installed")) for p in platforms or []}
    if installed.get(core["id"]) != core["version"]:
        problems.append(f"core {core['id']} {installed.get(core['id'])!r} != locked {core['version']!r}")
    pkg = data_dir() / "packages" / core["id"].split(":")[0]
    hw = pkg / "hardware" / core["id"].split(":")[1] / core["version"]
    for rel, want in core.get("tree_sha256", {}).items():
        target = hw if rel == "hardware" else pkg / "tools" / rel
        got = tree_sha256(target, allow_internal_symlinks=True) if target.is_dir() else "missing"
        if got != want:
            problems.append(f"core tree {rel} {got[:16]} != locked {want[:16]}")
    for tool, ver in core.get("tools", {}).items():
        if not (pkg / "tools" / tool / ver).is_dir():
            problems.append(f"core tool {tool}@{ver} missing")

    libs = json.loads(run(["lib", "list", "--format", "json"], env))
    libs = libs.get("installed_libraries", libs) if isinstance(libs, dict) else libs
    have = {}
    for entry in libs or []:
        lib = entry.get("library", entry)
        if lib.get("location") in ("user", None):
            have[lib["name"]] = lib.get("version")
    want = {l["name"]: l["version"] for l in lock["libraries"]}
    for name, ver in want.items():
        if have.get(name) != ver:
            problems.append(f"library {name} {have.get(name)!r} != locked {ver!r}")
    for name in sorted(set(have) - set(want)):
        problems.append(f"unlocked library present: {name} {have[name]}")
    udir = Path(env["ARDUINO_DIRECTORIES_USER"]) / "libraries"
    for l in lock["libraries"]:
        d = udir / library_dir_name(l["name"])
        got = tree_sha256(d) if d.is_dir() else "missing"
        if got != l["tree_sha256"]:
            problems.append(f"library tree {l['name']} {got[:16]} != locked {l['tree_sha256'][:16]}")
    if problems:
        raise Mismatch("; ".join(problems))
    return {"schema": "mesflow-esp-toolchain-receipt/1", "lock_sha256": lock_sha256(),
            "arduino_cli": version, "core": {core["id"]: core["version"]},
            "libraries": {l["name"]: l["version"] for l in lock["libraries"]},
            "user_dir": env["ARDUINO_DIRECTORIES_USER"]}


def check_build(lock: dict, build_path: Path, env: dict | None = None) -> list[str]:
    """After `arduino-cli compile`: prove the compiler saw ONLY the locked
    sketchbook and the locked core (no ~/Arduino/libraries, no stray paths)."""
    env = env or hermetic_env(lock)
    libs_root = (Path(env["ARDUINO_DIRECTORIES_USER"]) / "libraries").resolve()
    core = lock["core"]
    hw = (data_dir() / "packages" / core["id"].split(":")[0] / "hardware" / core["id"].split(":")[1] / core["version"]).resolve()
    opts = json.loads((build_path / "build.options.json").read_text())
    problems = []
    other = [Path(x).resolve() for x in opts.get("otherLibrariesFolders", "").split(",") if x]
    if other != [libs_root]:
        problems.append(f"otherLibrariesFolders {[str(o) for o in other]} != [{libs_root}]")
    for h in {Path(x).resolve() for x in opts.get("hardwareFolders", "").split(",") if x}:
        if h != hw:
            problems.append(f"hardwareFolders has {h}")
    used = []
    for e in json.loads((build_path / "includes.cache").read_text()):
        inc = e.get("added_include_path")
        if not inc:
            continue
        p = Path(inc).resolve()
        if p.is_relative_to(libs_root):
            used.append(p.relative_to(libs_root).parts[0])
        elif not p.is_relative_to(hw):
            problems.append(f"include path outside lock: {p}")
    allowed = {library_dir_name(l["name"]) for l in lock["libraries"]}
    for d in sorted(set(used) - allowed):
        problems.append(f"unlocked library used: {d}")
    if problems:
        raise Mismatch("; ".join(problems))
    return sorted(set(used))


def fetch_library(l: dict, dest: Path) -> None:
    with urllib.request.urlopen(l["url"], timeout=120) as r:
        blob = r.read()
    got = hashlib.sha256(blob).hexdigest()
    if got != l["zip_sha256"]:
        raise Mismatch(f"download {l['name']} sha256 {got} != locked {l['zip_sha256']}")
    with zipfile.ZipFile(io.BytesIO(blob)) as z, tempfile.TemporaryDirectory() as tmp:
        for info in z.infolist():
            p = Path(info.filename)
            if p.is_absolute() or ".." in p.parts:
                raise Mismatch(f"unsafe path in {l['name']} archive: {info.filename}")
        z.extractall(tmp)
        tops = [p for p in Path(tmp).iterdir()]
        src = tops[0] if len(tops) == 1 and tops[0].is_dir() else Path(tmp)
        target = dest / library_dir_name(l["name"])
        if target.exists():
            shutil.rmtree(target)
        shutil.copytree(src, target)


def install(lock: dict) -> dict:
    env = hermetic_env(lock)
    udir = Path(env["ARDUINO_DIRECTORIES_USER"])
    (udir / "libraries").mkdir(parents=True, exist_ok=True)
    core = lock["core"]
    run = lambda a: subprocess.run(["arduino-cli", *a], check=True, env=env)
    platforms = json.loads(cli(["core", "list", "--format", "json"], env))
    platforms = platforms.get("platforms", platforms) if isinstance(platforms, dict) else platforms
    if not any(p.get("id") == core["id"] and p.get("installed_version", p.get("installed")) == core["version"]
               for p in platforms or []):
        # Only when missing: never touches an already-installed shared core.
        run(["core", "update-index"])
        run(["core", "install", f"{core['id']}@{core['version']}"])
    for l in lock["libraries"]:
        target = udir / "libraries" / library_dir_name(l["name"])
        if target.is_dir() and tree_sha256(target) == l["tree_sha256"]:
            continue
        fetch_library(l, udir / "libraries")
    return verify(lock, env)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["env", "install", "verify", "record", "check-build"])
    ap.add_argument("--out")
    ap.add_argument("--build-path")
    a = ap.parse_args()
    try:
        lock = load_lock()
        if a.cmd == "env":
            env = hermetic_env(lock)
            for k in ("ARDUINO_DIRECTORIES_USER", "ARDUINO_BOARD_MANAGER_ADDITIONAL_URLS"):
                print(f"export {k}='{env[k]}'")
            return 0
        if a.cmd == "check-build":
            used = check_build(lock, Path(a.build_path))
            print(f"BUILD_LIBRARIES_OK used={','.join(used)} (locked sketchbook + core only)")
            return 0
        receipt = install(lock) if a.cmd == "install" else verify(lock)
    except Mismatch as exc:
        print(f"TOOLCHAIN_MISMATCH {exc}\n  fix: python3 tools/arduino_toolchain.py install "
              f"(installs exactly toolchain/arduino-toolchain.lock.json; never edits ~/Arduino/libraries)",
              file=sys.stderr)
        return 3
    if a.out:
        Path(a.out).write_text(json.dumps(receipt, indent=2) + "\n")
    print(f"TOOLCHAIN_OK lock={receipt['lock_sha256'][:16]} cli={receipt['arduino_cli']} "
          f"core={json.dumps(receipt['core'])} libs={json.dumps(receipt['libraries'])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
