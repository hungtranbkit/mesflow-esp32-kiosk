"""Keep the JC4827W543 QSPI proof isolated from product release profiles."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def test_jc4827_is_inactive_and_non_ota_with_explicit_legacy_pin_conflict():
    profile = json.loads(
        (ROOT / "profiles/jc4827w543-n4r8-nv3041a-qspi-test.json").read_text()
    )
    assert profile["status"] == "TEST_ONLY_UNVERIFIED_PRODUCT"
    assert profile["release_eligible"] is False
    assert profile["ota_capable"] is False
    assert profile["app_slot_size"] == 0x300000
    assert profile["display_pins"]["cs"] == 45
    assert "GPIO45" in " ".join(profile["notes"])
    assert profile["public_io_distribution_candidate"]["uart0_rx"] == 44
    assert "GPIO44" in " ".join(profile["notes"])
    assert "UNVERIFIED" in profile["touch_interface"]
    assert "UNVERIFIED" in profile["scanner_interface"]


def test_ota_and_serial_release_builders_skip_test_only_profile():
    with tempfile.TemporaryDirectory(prefix="jc4827-release-exclusion-") as temp_dir:
        repo = Path(temp_dir) / "repo"
        fake_bin = Path(temp_dir) / "bin"
        fake_home = Path(temp_dir) / "home"
        fake_bin.mkdir(parents=True)
        fake_home.mkdir()
        for directory in ("esp", "profiles", "scripts"):
            (repo / directory).mkdir(parents=True)
        shutil.copy(ROOT / "scripts/build-ota-release.sh", repo / "scripts")
        shutil.copy(ROOT / "scripts/build-serial-release.sh", repo / "scripts")
        shutil.copy(ROOT / "scripts/toolchain-env.sh", repo / "scripts")
        (repo / "toolchain").mkdir(exist_ok=True)
        (repo / "toolchain/arduino-toolchain.lock.json").write_text("{}\n")
        (repo / "tools").mkdir(exist_ok=True)
        (repo / "tools/arduino_toolchain.py").write_text(  # synthetic locked toolchain
            "import sys,pathlib\na=sys.argv[1:]\n"
            "if a[0]=='env': print(\"export ARDUINO_DIRECTORIES_USER='/nonexistent'\")\n"
            "elif a[0]=='record': pathlib.Path(a[a.index('--out')+1]).write_text('{}')\n"
            "else: print('TOOLCHAIN_OK fake')\n")
        (repo / "esp/mesflow_app.cpp").write_text(
            '#define FW_VERSION "5.6.17"\n#define FW_BUILD "20261128.0007"\n'
        )

        profile = json.loads(
            (ROOT / "profiles/jc4827w543-n4r8-nv3041a-qspi-test.json").read_text()
        )
        (repo / "profiles" / f'{profile["profile_id"]}.json').write_text(
            json.dumps(profile)
        )

        compile_marker = Path(temp_dir) / "compiler-was-invoked"
        fake_cli = fake_bin / "arduino-cli"
        fake_cli.write_text(f"#!/bin/sh\nprintf called > '{compile_marker}'\nexit 91\n")
        fake_cli.chmod(0o755)

        subprocess.run(["git", "init", "-q", str(repo)], check=True)
        subprocess.run(["git", "-C", str(repo), "config", "user.name", "test"], check=True)
        subprocess.run(
            ["git", "-C", str(repo), "config", "user.email", "test@example.invalid"],
            check=True,
        )
        subprocess.run(["git", "-C", str(repo), "add", "."], check=True)
        subprocess.run(
            ["git", "-C", str(repo), "commit", "-qm", "fixture"], check=True
        )

        env = os.environ.copy()
        env["PATH"] = f"{fake_bin}{os.pathsep}{env['PATH']}"
        env["HOME"] = str(fake_home)
        env["XDG_CONFIG_HOME"] = str(fake_home / ".config")
        for key in ("MESFLOW_OTA_CA_FILE", "MESFLOW_BUILD_TAG", "MESFLOW_ALLOW_DIRTY"):
            env.pop(key, None)

        ota = subprocess.run(
            ["bash", "scripts/build-ota-release.sh"], cwd=repo, env=env,
            text=True, capture_output=True,
        )
        assert ota.returncode != 0
        assert "status=TEST_ONLY_UNVERIFIED_PRODUCT" in ota.stdout
        assert "NO_VERIFIED_PROFILE" in ota.stderr
        assert not compile_marker.exists()

        # Exercise the serial path's VERIFIED gate after satisfying its separate
        # delivery selector, so the test proves the status gate itself excludes it.
        profile["delivery"] = "serial-app-only"
        profile["app_offset"] = 65536
        (repo / "profiles" / f'{profile["profile_id"]}.json').write_text(
            json.dumps(profile)
        )
        subprocess.run(["git", "-C", str(repo), "add", "."], check=True)
        subprocess.run(
            ["git", "-C", str(repo), "commit", "-qm", "serial fixture"], check=True
        )
        serial = subprocess.run(
            ["bash", "scripts/build-serial-release.sh", profile["profile_id"]],
            cwd=repo, env=env, text=True, capture_output=True,
        )
        assert serial.returncode != 0
        assert "status=TEST_ONLY_UNVERIFIED_PRODUCT" in serial.stdout
        assert "NO_VERIFIED_PROFILE" in serial.stderr
        assert not compile_marker.exists()

