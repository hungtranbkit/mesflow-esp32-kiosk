"""Locked Arduino toolchain (#54/#55): tool behaviour + wiring contracts."""
from __future__ import annotations

import hashlib
import io
import json
import os
import re
import sys
import zipfile
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import arduino_toolchain as tc  # noqa: E402

LOCK = json.loads((ROOT / "toolchain/arduino-toolchain.lock.json").read_text())
WORKFLOW = (ROOT / ".github/workflows/esp-ota-ci.yml").read_text()


# ------------------------------------------------------------------ fixture world
def make_tree(root: Path, files: dict[str, bytes]) -> None:
    for rel, data in files.items():
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)


@pytest.fixture()
def world(tmp_path, monkeypatch):
    data = tmp_path / "data"; user = tmp_path / "user"
    pkg = data / "packages" / "esp32"
    make_tree(pkg / "hardware/esp32/3.3.11", {"platform.txt": b"p", "cores/a.c": b"c", "installed.json": b"x"})
    make_tree(pkg / "tools/esp-x32/2601", {"bin/gcc": b"g"})
    lib_files = {"ArduinoJson": {"src/ArduinoJson.h": b"v7"}, "Adafruit_BusIO": {"a.h": b"b"}}
    for d, f in lib_files.items():
        make_tree(user / "libraries" / d, f)
    lock = {
        "schema": "mesflow-esp-toolchain-lock/1", "arduino_cli": "1.5.1", "board_manager_url": "u",
        "core": {"id": "esp32:esp32", "version": "3.3.11", "tools": {"esp-x32": "2601"},
                 "tree_sha256": {"hardware": tc.tree_sha256(pkg / "hardware/esp32/3.3.11"),
                                 "esp-x32/2601": tc.tree_sha256(pkg / "tools/esp-x32/2601")}},
        "libraries": [{"name": "ArduinoJson", "version": "7.4.3",
                       "tree_sha256": tc.tree_sha256(user / "libraries/ArduinoJson")},
                      {"name": "Adafruit BusIO", "version": "1.17.4",
                       "tree_sha256": tc.tree_sha256(user / "libraries/Adafruit_BusIO")}],
    }
    monkeypatch.setenv("ARDUINO_DIRECTORIES_DATA", str(data))
    state = {"cli": "1.5.1", "core": "3.3.11",
             "libs": [("ArduinoJson", "7.4.3"), ("Adafruit BusIO", "1.17.4")]}

    def run(args, env):
        if args[0] == "version":
            return json.dumps({"VersionString": state["cli"]})
        if args[:2] == ["core", "list"]:
            return json.dumps({"platforms": [{"id": "esp32:esp32", "installed_version": state["core"]}]})
        if args[:2] == ["lib", "list"]:
            return json.dumps({"installed_libraries": [
                {"library": {"name": n, "version": v, "location": "user"}} for n, v in state["libs"]]})
        raise AssertionError(args)

    env = {"ARDUINO_DIRECTORIES_USER": str(user)}
    return lock, env, run, state, pkg, user


def check(world):
    lock, env, run, *_ = world
    return tc.verify(lock, env, run)


def test_exact_lock_verifies(world):
    r = check(world)
    assert r["libraries"] == {"ArduinoJson": "7.4.3", "Adafruit BusIO": "1.17.4"}


@pytest.mark.parametrize("mutate, needle", [
    (lambda s, pkg, user: s.update(cli="1.4.0"), "arduino-cli"),
    (lambda s, pkg, user: s.update(core="3.3.10"), "core esp32:esp32"),
    (lambda s, pkg, user: s.update(libs=[("ArduinoJson", "6.21.5"), ("Adafruit BusIO", "1.17.4")]), "library ArduinoJson"),
    (lambda s, pkg, user: s["libs"].append(("SD", "1.3.0")), "unlocked library present: SD"),
    (lambda s, pkg, user: (user / "libraries/ArduinoJson/src/ArduinoJson.h").write_bytes(b"v6"), "library tree ArduinoJson"),
    (lambda s, pkg, user: (pkg / "hardware/esp32/3.3.11/cores/a.c").write_bytes(b"patched"), "core tree hardware"),
    (lambda s, pkg, user: __import__("shutil").rmtree(pkg / "tools/esp-x32/2601"), "core tool esp-x32@2601 missing"),
])
def test_every_mismatch_fails_with_reason(world, mutate, needle):
    lock, env, run, state, pkg, user = world
    mutate(state, pkg, user)
    with pytest.raises(tc.Mismatch, match=re.escape(needle)):
        tc.verify(lock, env, run)


def test_tree_hash_ignores_mtime_and_index_snapshot_but_not_content(tmp_path):
    make_tree(tmp_path / "a", {"x.h": b"1", "installed.json": b"index-A"})
    make_tree(tmp_path / "b", {"x.h": b"1", "installed.json": b"index-B"})
    os.utime(tmp_path / "b/x.h", (1, 1))
    assert tc.tree_sha256(tmp_path / "a") == tc.tree_sha256(tmp_path / "b")
    (tmp_path / "b/x.h").write_bytes(b"2")
    assert tc.tree_sha256(tmp_path / "a") != tc.tree_sha256(tmp_path / "b")


def _zip(entries: dict[str, bytes]) -> bytes:
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        for n, d in entries.items():
            z.writestr(n, d)
    return buf.getvalue()


class _Resp(io.BytesIO):
    def __enter__(self): return self
    def __exit__(self, *a): return False


def test_fetch_checks_download_sha_and_rejects_zip_slip(tmp_path, monkeypatch):
    good = _zip({"ArduinoJson-7.4.3/src/A.h": b"ok"})
    monkeypatch.setattr(tc.urllib.request, "urlopen", lambda *a, **k: _Resp(good))
    lib = {"name": "ArduinoJson", "url": "u", "zip_sha256": hashlib.sha256(good).hexdigest()}
    tc.fetch_library(lib, tmp_path)
    assert (tmp_path / "ArduinoJson/src/A.h").read_bytes() == b"ok"
    with pytest.raises(tc.Mismatch, match="sha256"):
        tc.fetch_library(dict(lib, zip_sha256="0" * 64), tmp_path)
    evil = _zip({"../escape.h": b"x"})
    monkeypatch.setattr(tc.urllib.request, "urlopen", lambda *a, **k: _Resp(evil))
    with pytest.raises(tc.Mismatch, match="unsafe path"):
        tc.fetch_library(dict(lib, zip_sha256=hashlib.sha256(evil).hexdigest()), tmp_path)


# ------------------------------------------------------------------ contracts
def test_lock_pins_the_validated_dell_set():
    libs = {l["name"]: l["version"] for l in LOCK["libraries"]}
    assert libs == {"ArduinoJson": "7.4.3", "Adafruit GFX Library": "1.12.6", "Adafruit ILI9341": "1.6.3",
                    "Adafruit BusIO": "1.17.4", "GFX Library for Arduino": "1.7.0"}
    assert LOCK["core"]["id"] == "esp32:esp32" and LOCK["core"]["version"] == "3.3.11"
    for l in LOCK["libraries"]:
        assert re.fullmatch(r"[0-9a-f]{64}", l["zip_sha256"]) and re.fullmatch(r"[0-9a-f]{64}", l["tree_sha256"])
        assert l["url"].startswith("https://downloads.arduino.cc/libraries/")


def test_ci_uses_only_the_lock():
    assert "lib install" not in WORKFLOW
    assert "~/Arduino/libraries" not in WORKFLOW
    assert WORKFLOW.count("python3 tools/arduino_toolchain.py install") == 3
    versions = re.findall(r'setup-arduino-cli@v2\n\s+with:\n\s+version: "([^"]+)"', WORKFLOW)
    assert versions == [LOCK["arduino_cli"]] * 3
    assert "hashFiles('toolchain/arduino-toolchain.lock.json')" in WORKFLOW
    assert "tools/test_arduino_toolchain.py" in WORKFLOW


def test_every_compiling_script_enters_the_locked_toolchain():
    for script in sorted((ROOT / "scripts").glob("*.sh")):
        text = script.read_text()
        if "arduino-cli compile" in text:
            assert 'mf_toolchain_enter "$ROOT"' in text, script.name
            assert text.index("mf_toolchain_enter") < text.index("arduino-cli compile"), script.name


def test_release_build_is_clean_and_timestamp_pinned():
    build = (ROOT / "scripts/build-ota-release.sh").read_text()
    assert "arduino-cli compile --clean" in build
    for flag in ("compiler.c.extra_flags=$PREFIX_MAP", "compiler.cpp.extra_flags=$PREFIX_MAP", "compiler.S.extra_flags=$PREFIX_MAP"):
        assert flag in build
    assert "-ffile-prefix-map=$ROOT=" in build and "-ffile-prefix-map=$ARDUINO_DIRECTORIES_USER=" in build
    helper = (ROOT / "scripts/toolchain-env.sh").read_text()
    assert 'SOURCE_DATE_EPOCH="$(git -C "$root" log -1 --format=%ct HEAD)"' in helper
    assert "arduino_toolchain.py\" verify" in helper
    assert 'record --out "$OUT/toolchain.json"' in build


def _build_dir(tmp_path, other: str, hw: str, includes: list[str]) -> Path:
    b = tmp_path / "work"; b.mkdir(parents=True)
    (b / "build.options.json").write_text(json.dumps({"otherLibrariesFolders": other, "hardwareFolders": hw}))
    (b / "includes.cache").write_text(json.dumps([{"added_include_path": i} for i in includes] + [{"missing_include_h": ""}]))
    return b


def test_check_build_accepts_only_locked_sketchbook_and_core(world, tmp_path):
    lock, env, run, state, pkg, user = world
    hw = str(pkg / "hardware/esp32/3.3.11")
    libs = str(user / "libraries")
    ok = _build_dir(tmp_path / "ok", libs, hw, [hw + "/cores/esp32", libs + "/ArduinoJson/src"])
    assert tc.check_build(lock, ok, env) == ["ArduinoJson"]


@pytest.mark.parametrize("case, needle", [
    ("global_sketchbook", "otherLibrariesFolders"),
    ("unlocked_lib", "unlocked library used: SD"),
    ("outside", "include path outside lock"),
    ("other_core", "hardwareFolders has"),
])
def test_check_build_rejects_anything_outside_the_lock(world, tmp_path, case, needle):
    lock, env, run, state, pkg, user = world
    hw = str(pkg / "hardware/esp32/3.3.11")
    libs = str(user / "libraries")
    other, hws, inc = libs, hw, [hw + "/cores/esp32"]
    if case == "global_sketchbook":
        other = str(tmp_path / "Arduino/libraries")
    elif case == "unlocked_lib":
        inc.append(libs + "/SD/src")
    elif case == "outside":
        inc.append(str(tmp_path / "Arduino/libraries/ArduinoJson/src"))
    elif case == "other_core":
        hws = hw + "," + str(tmp_path / "hardware/esp32/3.3.10")
    with pytest.raises(tc.Mismatch, match=re.escape(needle)):
        tc.check_build(lock, _build_dir(tmp_path / case, other, hws, inc), env)


def test_symlink_in_locked_tree_is_refused(tmp_path):
    make_tree(tmp_path / "lib", {"a.h": b"1"})
    (tmp_path / "lib/link.h").symlink_to(tmp_path / "lib/a.h")
    with pytest.raises(tc.Mismatch, match="symlink"):
        tc.tree_sha256(tmp_path / "lib")


def test_release_build_checks_library_paths_after_compile():
    build = (ROOT / "scripts/build-ota-release.sh").read_text()
    assert build.index("arduino-cli compile --clean") < build.index('arduino_toolchain.py" check-build --build-path "$bdir/work"')


def test_tool_trees_hash_internal_symlinks_and_refuse_escaping_ones(tmp_path):
    make_tree(tmp_path / "t", {"bin/gcc": b"g"})
    (tmp_path / "t/bin/cc").symlink_to("gcc")
    h1 = tc.tree_sha256(tmp_path / "t", allow_internal_symlinks=True)
    (tmp_path / "t/bin/cc").unlink(); (tmp_path / "t/bin/cc").symlink_to("gcc-other")
    make_tree(tmp_path / "t", {"bin/gcc-other": b"g"})
    assert tc.tree_sha256(tmp_path / "t", allow_internal_symlinks=True) != h1
    (tmp_path / "t/bin/esc").symlink_to("/usr/bin/gcc")
    with pytest.raises(tc.Mismatch, match="symlink"):
        tc.tree_sha256(tmp_path / "t", allow_internal_symlinks=True)
