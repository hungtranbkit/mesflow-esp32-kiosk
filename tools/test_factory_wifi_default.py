"""Optional internal Kimex factory default (4 label SSIDs): firmware boot path (real
functions, in-memory NVS), compile gate, build-script opt-in guard, OTA/legacy
packaging refusal and repo hygiene.

Only synthetic dummy credentials are used ("dummy-test-pass-0000")."""
from __future__ import annotations

import json
import re
import shutil
import subprocess
from pathlib import Path

import pytest

import test_serial_release as sr
from test_enrollment_display import function
from test_wifi_slots_firmware import PREFIX

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp" / "mesflow_app.cpp").read_text()
DUMMY = "dummy-test-pass-0000"
GXX = ["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror"]

# ---------------------------------------------------------------------------
# 1. Real firmware functions + the real Wi-Fi block of loadDeviceConfig().
# ---------------------------------------------------------------------------
HARNESS_MAIN = r"""
static const char* FACTORY_WIFI_DEFAULT_PASSWORD = nullptr;  // toggled: public (nullptr) / internal
static void copyConfigValue(char* d, size_t n, const String& v) { strlcpy(d, v.c_str(), n); }
static bool bootWifi() {   // returns setup()'s gate: any usable Wi-Fi slot (wifiAnyUsable)
  Preferences prefs;
  prefs.begin("mesflow_cfg", true);
  String ssid = prefs.getString("wifi_ssid", "");
  String pass = prefs.getString("wifi_pass", "");
@@WIFI_BLOCK@@
  for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) if (wifiSlotUsable(k)) return true;
  return false;
}
static std::string pw(int k) { return k == 0 ? nvs["wifi_pass"] : nvs["wifi_pass" + std::to_string(k + 1)]; }
static int usable() { int n = 0; for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) n += wifiSlotUsable(k); return n; }
static void wipe() { nvs.clear(); u8.clear(); writes.clear(); failKey.clear(); }
static void ramClear() { for (int8_t k = 0; k < mfwifi::SLOT_COUNT; ++k) wifiSsidBuf(k)[0] = wifiPassBuf(k)[0] = '\0'; wifiProvisioned = 0; }
static void legacyNvs() {
  wipe();
  nvs = {{"wifi_ssid", "fixture-primary"}, {"wifi_pass", "fixture-pass-primary"},
         {"wifi_ssid2", "fixture-test"}, {"wifi_pass2", "fixture-pass-fallback"},
         {"wifi_ssid3", ""}, {"wifi_pass3", ""},
         {"server", "https://fixture.example"}, {"device_id", "FIXTURE-1"}, {"station", "ST-1"},
         {"device_name", "fixture-kiosk"}, {"ota_agent", "https://agent.fixture.example"}};
  u8 = {{"other_flag", 7}, {"kp_cal", 3}};   // stands in for calibration / other non-Wi-Fi keys
}
static bool onlyWifiWrites() {
  for (const auto& w : writes) if (w.rfind("wifi_", 0) != 0) return false;
  return true;
}
static void reboots(int n, int expectUsable) {   // reboot / app-only OTA: NVS kept, RAM lost
  for (int boot = 0; boot < n; ++boot) {
    const auto snap = nvs; const auto snapU8 = u8; writes.clear(); ramClear();
    bootWifi();
    assert(writes.empty() && nvs == snap && u8 == snapU8 && usable() == expectUsable);
  }
}
int main() {
  const char* DUMMY = "dummy-test-pass-0000";
  String err;
  // A. Public build, fresh NVS: nothing seeded/written -> setup portal as before.
  wipe(); ramClear(); FACTORY_WIFI_DEFAULT_PASSWORD = nullptr;
  assert(!bootWifi() && writes.empty() && usable() == 0);

  // B. Internal build, fresh NVS (first boot after a fresh flash): the 4 Kimex
  //    SSIDs (slots 4-7) get the shared password and are stored; primary stays
  //    empty; wifi_ssid is the LAST (commit) write.
  wipe(); ramClear(); FACTORY_WIFI_DEFAULT_PASSWORD = DUMMY;
  assert(bootWifi());
  assert(WIFI_SSID[0] == '\0' && usable() == 4 && wifiProvisioned == 0x78);
  assert(nvs["wifi_ssid4"] == "KIMEXVN-OFFICE" && nvs["wifi_ssid5"] == "KIMEX VN" &&
         nvs["wifi_ssid6"] == "Kimex - Viet Nam" && nvs["wifi_ssid7"] == "KIMEX-FACTORY");
  for (int k = 3; k <= 6; ++k) assert(pw(k) == DUMMY);
  assert(nvs.count("wifi_ssid") && nvs["wifi_ssid"].empty() && pw(0).empty() && u8["wifi_ver"] == 2 && u8["wifi_prov"] == 0x78);
  assert(nvs["wifi_ssid8"] == "panda" && pw(7).empty());
  assert(onlyWifiWrites() && writes.back() == "wifi_ssid");
  // B2. Reboots and app-only OTA (NVS kept): nothing rewritten.
  reboots(3, 4);
  // B3. Public firmware OTA'd over it: keeps the stored Kimex slots, writes nothing.
  FACTORY_WIFI_DEFAULT_PASSWORD = nullptr; reboots(2, 4);
  assert(pw(4) == DUMMY);
  FACTORY_WIFI_DEFAULT_PASSWORD = DUMMY;

  // C. Manual change after seeding (portal / USB wifi-set): kept forever.
  assert(setWifiSlotFromRequest(0, true, "fixture-site", "fixture-site-pass", false, false, err));
  assert(setWifiSlotFromRequest(4, false, "", "fixture-kimex-new", false, false, err));
  reboots(2, 5);
  assert(!strcmp(WIFI_SSID, "fixture-site") && nvs["wifi_pass"] == "fixture-site-pass" && pw(4) == "fixture-kimex-new");

  // D. Existing configured device (schema 2) flashed/OTA'd to the internal build:
  //    Wi-Fi, server, identity, other keys byte-identical, no write.
  legacyNvs(); FACTORY_WIFI_DEFAULT_PASSWORD = nullptr; ramClear(); bootWifi();   // public schema-2 migration
  assert(setWifiSlotFromRequest(3, false, "", "fixture-person-pw", false, false, err));
  FACTORY_WIFI_DEFAULT_PASSWORD = DUMMY;
  reboots(2, 3);
  assert(nvs["wifi_ssid"] == "fixture-primary" && pw(0) == "fixture-pass-primary" && pw(3) == "fixture-person-pw");
  assert(nvs["server"] == "https://fixture.example" && u8["kp_cal"] == 3 && u8["other_flag"] == 7);

  // D2. Wrong stored password / AP absent: the stored config is what it is; boots never replace it.
  wipe(); nvs = {{"wifi_ssid", "fixture-ssid"}, {"wifi_pass", "fixture-wrong-pass"}}; u8 = {{"wifi_ver", 2}, {"wifi_prov", 0}};
  for (int k = 1; k < mfwifi::SLOT_COUNT; ++k) { nvs["wifi_ssid" + std::to_string(k + 1)] = ""; nvs["wifi_pass" + std::to_string(k + 1)] = ""; }
  reboots(3, 1);
  assert(!strcmp(WIFI_PASSWORD, "fixture-wrong-pass"));
  wipe(); nvs = {{"wifi_ssid", "fixture-absent-ap"}, {"wifi_pass", "fixture-pass"}}; u8 = {{"wifi_ver", 2}};
  reboots(2, 1);
  assert(!strcmp(WIFI_SSID, "fixture-absent-ap"));
  // ... and the manual fix still works (USB wifi-set / portal path).
  assert(setWifiSlotFromRequest(0, true, "fixture-ssid", "fixture-fixed-pass", false, false, err));
  reboots(1, 1);
  assert(nvs["wifi_pass"] == "fixture-fixed-pass");

  // E. Legacy 3-slot NVS (pre-5.6.18) + internal build: migration only, slots 0-2 identical, no seed.
  legacyNvs(); ramClear();
  const auto legacy = nvs;
  bootWifi();
  for (const auto& kv : legacy) assert(nvs[kv.first] == kv.second);
  assert(onlyWifiWrites() && nvs["wifi_ssid"] == "fixture-primary" && u8["other_flag"] == 7);

  // F. Intentional clears are never undone: clear-wifi, then clear-config/factory-reset.
  wipe(); ramClear(); bootWifi(); assert(usable() == 4);
  assert(resetWifiSlotsToFactoryLabels());
  for (int boot = 0; boot < 2; ++boot) { writes.clear(); ramClear(); assert(!bootWifi() && usable() == 0 && writes.empty()); }
  wipe(); assert(resetWifiSlotsToFactoryLabels());   // namespace wiped, then forceSetupOnNextBoot()
  writes.clear(); ramClear(); assert(!bootWifi() && usable() == 0 && writes.empty());

  // G. Write failure: commit key not stored -> next boot is still "fresh" and retries.
  wipe(); ramClear(); failKey = "wifi_pass3";
  bootWifi();
  assert(!nvs.count("wifi_ssid") && serialOut.find("retry next boot") != std::string::npos);
  failKey = "wifi_ssid"; writes.clear(); ramClear(); bootWifi(); assert(!nvs.count("wifi_ssid"));
  failKey.clear(); writes.clear(); ramClear();
  assert(bootWifi() && nvs.count("wifi_ssid") && pw(3) == DUMMY && pw(6) == DUMMY);
  reboots(1, 4);

  // H. Invalid default at runtime (defence in depth): nothing applied.
  wipe(); ramClear(); FACTORY_WIFI_DEFAULT_PASSWORD = "REPLACE_WITH_LOCAL_PASSWORD";
  assert(!bootWifi() && usable() == 0 && writes.empty());

  // I. No password ever reached Serial output; marker stays referenced.
  assert(serialOut.find("dummy") == std::string::npos && serialOut.find("fixture-") == std::string::npos);
  assert(serialOut.find("REPLACE") == std::string::npos);
  assert(serialOut.find("MESFLOW_PRIVATE_FACTORY_WIFI_DEFAULT") != std::string::npos);
  assert(serialOut.find("Kimex factory networks seeded (internal build, fresh NVS): 4 slot(s) stored") != std::string::npos);
  puts("kimex factory default firmware: fresh seed, reboot/OTA keep, manual edit, existing, wrong pass, legacy, clears, retry, no leak PASS");
}
"""


def _wifi_block() -> str:
    body = function(SOURCE, "bool loadDeviceConfig() {")
    start = body.index("  // Wi-Fi slots: fresh device")
    end_marker = "  if (seeded) persistSeededWifiDefault(__builtin_popcount(seeded));\n"
    end = body.index(end_marker) + len(end_marker)
    block = body[start:end]
    assert "prefs.end();" in block and "migrateWifiSlotsInNvs()" in block and "seedFactoryLabels" in block
    return block


def test_firmware_boot_path_with_real_functions(tmp_path):
    globals_ = SOURCE[SOURCE.index("char WIFI_SSID[33]"):SOURCE.index("char SERVER_BASE[192]")]
    globals_ = globals_[:globals_.index("// NVS keys:")]
    keys = function(SOURCE, "static void wifiSlotKeys(int8_t k, char* ssidKey, char* passKey) {")
    parts = [function(SOURCE, sig) for sig in (
        "static bool putVerifiedString(Preferences& p, const char* key, const char* value) {",
        "static bool persistWifiSlot(Preferences& p, int8_t k) {",
        "static bool persistWifiMeta(Preferences& p) {",
        "static void migrateWifiSlotsInNvs() {",
        "static bool setWifiSlotFromRequest(",
        "static bool resetWifiSlotsToFactoryLabels() {",
        "static void persistSeededWifiDefault(int n) {")]
    prefix = PREFIX.replace("#include <map>", "#include <map>\n#include <vector>")
    prefix += 'static const char* const FACTORY_WIFI_DEFAULT_NOTICE = "MESFLOW_PRIVATE_FACTORY_WIFI_DEFAULT:do-not-distribute";\n'
    prefix = prefix.replace('assert(std::string(ns) == "mesflow_cfg" && !ro);',
                            'assert(std::string(ns) == "mesflow_cfg"); (void)ro;')
    cpp = tmp_path / "fdef.cpp"
    cpp.write_text(prefix + globals_ + keys + "\n" + "\n".join(parts) +
                   HARNESS_MAIN.replace("@@WIFI_BLOCK@@", _wifi_block()))
    binary = tmp_path / "fdef"
    subprocess.run(GXX + ["-Wno-parentheses", "-Wno-unused-function", "-I", str(ROOT / "esp"), str(cpp), "-o", str(binary)], check=True)
    result = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
    assert "PASS" in result.stdout


def test_every_clear_path_stores_an_empty_primary_so_no_reseed():
    assert "resetWifiSlotsToFactoryLabels();" in function(SOURCE, "static void forceSetupOnNextBoot() {")
    assert "resetWifiSlotsToFactoryLabels()" in function(SOURCE, "static void consoleClearWifi() {")
    for sig in ("static void consoleClearConfig() {", "static void consoleFactoryReset() {"):
        assert "forceSetupOnNextBoot();" in function(SOURCE, sig)
    remote_reset = SOURCE.split('if (cmd == "factory-reset confirm") {', 1)[1].split("}", 1)[0]
    assert "forceSetupOnNextBoot();" in remote_reset


def test_seed_is_gated_on_never_stored_wifi_and_logs_no_password():
    block = _wifi_block()
    gate = block.split("if (!wifiStored) {", 1)[1].split("}", 1)[0]
    assert "mfwifi::seedFactoryLabels(ss, pp, provisioned, FACTORY_WIFI_DEFAULT_PASSWORD)" in gate
    assert block.count("seedFactoryLabels") == 1
    fn = function(SOURCE, "static void persistSeededWifiDefault(int n) {")
    for line in fn.splitlines():
        if "printf" in line or "println" in line or line.strip().startswith(("mfwifi::DEFAULT", "FACTORY_WIFI_DEFAULT_NOTICE")):
            assert "wifiPassBuf" not in line and "FACTORY_WIFI_DEFAULT_PASSWORD" not in line, line
    # Remote/web commands have no way to apply or read the default.
    remote = SOURCE.split("static String executeRemoteCommand(", 1)[1].split("\nstatic ", 1)[0]
    assert "FACTORY_WIFI_DEFAULT" not in remote


# ---------------------------------------------------------------------------
# 2. Compile gate (mesflow_factory_wifi_default.h), dummy credentials only.
# ---------------------------------------------------------------------------
GATE_MAIN = r'''
#include <cstdio>
#include <cstring>
#include "mesflow_factory_wifi_default.h"
int main() { std::puts(FACTORY_WIFI_DEFAULT_PASSWORD ? FACTORY_WIFI_DEFAULT_PASSWORD : "NO-DEFAULT");
             std::printf("HAS=%d\n", MESFLOW_HAS_FACTORY_WIFI_DEFAULT); }
'''


def _gate(tmp_path: Path, local: str | None, defines: list[str]) -> subprocess.CompletedProcess:
    d = tmp_path / "esp"
    shutil.rmtree(d, ignore_errors=True)
    d.mkdir()
    for name in ("mesflow_factory_wifi_default.h", "mesflow_wifi_failover_policy.h"):
        shutil.copy2(ROOT / "esp" / name, d / name)
    if local is not None:
        (d / "wifi_defaults.local.h").write_text(local)
    (d / "main.cpp").write_text(GATE_MAIN)
    out = tmp_path / "gate"
    r = subprocess.run(GXX + defines + ["-I", str(d), str(d / "main.cpp"), "-o", str(out)],
                       capture_output=True, text=True)
    if r.returncode == 0:
        run = subprocess.run([str(out)], capture_output=True, text=True, check=True)
        r = subprocess.CompletedProcess(r.args, 0, run.stdout + "\n" + out.read_bytes().hex(), r.stderr)
    return r


LOCAL_DUMMY = f'#pragma once\n#define MESFLOW_FACTORY_WIFI_DEFAULT_PASSWORD "{DUMMY}"\n'
TAG = ['-DMESFLOW_BUILD_ID="20261206.0001.gabc.kimex-wifi"']


def test_public_build_has_no_default_even_with_a_local_header_on_disk(tmp_path):
    r = _gate(tmp_path, LOCAL_DUMMY, [])
    assert r.returncode == 0, r.stderr
    assert "NO-DEFAULT" in r.stdout and "HAS=0" in r.stdout
    assert DUMMY.encode().hex() not in r.stdout
    assert b"MESFLOW_PRIVATE_FACTORY_WIFI_DEFAULT".hex() not in r.stdout


def test_private_marker_is_referenced_so_the_linker_keeps_it():
    gate = (ROOT / "esp/mesflow_factory_wifi_default.h").read_text()
    assert "FACTORY_WIFI_DEFAULT_NOTICE = MESFLOW_PRIVATE_BUILD_MARKER;" in gate
    assert "FACTORY_WIFI_DEFAULT_NOTICE" in function(SOURCE, "static void persistSeededWifiDefault(int n) {")


def test_internal_dummy_build_compiles_and_is_marked(tmp_path):
    r = _gate(tmp_path, LOCAL_DUMMY, ["-DMESFLOW_FACTORY_WIFI_DEFAULT=1"] + TAG)
    assert r.returncode == 0, r.stderr
    assert DUMMY in r.stdout and "HAS=1" in r.stdout
    # Extractable: the password sits in the binary as plain bytes (documented).
    assert DUMMY.encode().hex() in r.stdout
    assert b"MESFLOW_PRIVATE_FACTORY_WIFI_DEFAULT".hex() in r.stdout


@pytest.mark.parametrize("local, defines, why", [
    (None, TAG, "wifi_defaults.local.h is missing"),
    ("#pragma once\n", TAG, "must define MESFLOW_FACTORY_WIFI_DEFAULT_PASSWORD"),
    ((ROOT / "esp/wifi_defaults.local.h.template").read_text(), TAG, "not the placeholder"),
    ('#define MESFLOW_FACTORY_WIFI_DEFAULT_PASSWORD "short"\n', TAG, "8..63"),
    ('#define MESFLOW_FACTORY_WIFI_DEFAULT_PASSWORD "' + "x" * 64 + '"\n', TAG, "8..63"),
    (LOCAL_DUMMY, [], "tagged MESFLOW_BUILD_ID"),
    (LOCAL_DUMMY, ['-DMESFLOW_BUILD_ID="20261206.0001.gabc"'], ".kimex-wifi"),
])
def test_opt_in_without_valid_config_fails_closed(tmp_path, local, defines, why):
    r = _gate(tmp_path, local, ["-DMESFLOW_FACTORY_WIFI_DEFAULT=1"] + defines)
    assert r.returncode != 0
    assert why in r.stderr, r.stderr


# ---------------------------------------------------------------------------
# 3. Build script opt-in guard (real script, synthetic compiler edge).
# ---------------------------------------------------------------------------
FAKE_COMPILER = sr.FAKE_COMPILER.replace(
    'app[300:300+len(identity)]=identity\n',
    'app[300:300+len(identity)]=identity\n'
    'if "-DMESFLOW_FACTORY_WIFI_DEFAULT=1" in " ".join(args):\n'
    '    m=b"MESFLOW_PRIVATE_FACTORY_WIFI_DEFAULT:do-not-distribute";app[600:600+len(m)]=m\n'
    '(root/"dist").mkdir(exist_ok=True)\n'
    '(root/"dist/last-flags.txt").write_text(" ".join(args))\n')
assert FAKE_COMPILER != sr.FAKE_COMPILER


class InternalBuild(sr.SerialRelease):
    def setUp(self):
        super().setUp()
        (self.root / "bin/arduino-cli").write_text(FAKE_COMPILER)
        gi = self.root / ".gitignore"
        gi.write_text(gi.read_text() + "esp/wifi_defaults.local.h\n")
        self.commit()
        self.header = self.root / "esp/wifi_defaults.local.h"
        self.header.write_text(LOCAL_DUMMY)
        self.header.chmod(0o600)
        for k in ("CI", "GITHUB_ACTIONS", "MESFLOW_INTERNAL_WIFI_DEFAULT"):
            self.env.pop(k, None)

    def internal(self, *args, **env):
        self.env.update({"MESFLOW_INTERNAL_WIFI_DEFAULT": "1", **env})
        return self.build(*args)

    def test_public_serial_build_never_passes_the_flag(self):
        r = self.build("--serial-profile", "p-serial")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn("MESFLOW_FACTORY_WIFI_DEFAULT", (self.root / "dist/last-flags.txt").read_text())
        m = json.loads((self.root / "dist/serial-release/stage/p-serial/manifest.json").read_text())
        self.assertNotIn("kimex-wifi", m["build_id"])
        self.assertNotIn("private_factory_wifi_default", m)

    def test_internal_serial_build_is_private_tagged_and_isolated(self):
        r = self.internal("--serial-profile", "p-serial")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn(DUMMY, r.stdout + r.stderr)
        self.assertIn("-DMESFLOW_FACTORY_WIFI_DEFAULT=1", (self.root / "dist/last-flags.txt").read_text())
        stage = self.root / "dist/private-internal-wifi/stage/p-serial"
        m = json.loads((stage / "manifest.json").read_text())
        self.assertTrue(m["build_id"].endswith(".kimex-wifi"))
        self.assertEqual(m["distribution"], "PRIVATE-LOCAL-USB-ONLY")
        self.assertTrue(m["private_factory_wifi_default"])
        self.assertFalse((self.root / "dist/serial-release").exists())
        self.assertFalse(list((self.root / "dist").rglob("*.zip")))

    def test_internal_refused_for_ota_mode(self):
        r = self.internal()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("INTERNAL_WIFI_DEFAULT_SERIAL_ONLY", r.stderr)
        self.assertFalse((self.root / "dist/compiled-profiles.txt").exists())

    def test_internal_refused_in_ci(self):
        for var in ("CI", "GITHUB_ACTIONS"):
            self.env.pop("CI", None); self.env.pop("GITHUB_ACTIONS", None)
            r = self.internal("--serial-profile", "p-serial", **{var: "true"})
            self.assertNotEqual(r.returncode, 0)
            self.assertIn("INTERNAL_WIFI_DEFAULT_NOT_IN_CI", r.stderr)

    def test_internal_refuses_bad_config_file(self):
        self.header.chmod(0o644)
        self.assertIn("CONFIG_PERMISSIONS", self.internal("--serial-profile", "p-serial").stderr)
        self.header.unlink()
        self.assertIn("CONFIG_MISSING", self.internal("--serial-profile", "p-serial").stderr)
        (self.root / "elsewhere.h").write_text(LOCAL_DUMMY)
        self.header.symlink_to(self.root / "elsewhere.h")
        self.assertIn("CONFIG_MISSING", self.internal("--serial-profile", "p-serial").stderr)
        self.header.unlink()
        self.header.write_text(LOCAL_DUMMY); self.header.chmod(0o600)
        gi = self.root / ".gitignore"
        gi.write_text(gi.read_text().replace("esp/wifi_defaults.local.h\n", ""))
        self.assertIn("CONFIG_NOT_IGNORED", self.internal("--serial-profile", "p-serial").stderr)
        self.git("add", "-f", "esp/wifi_defaults.local.h")
        self.assertIn("CONFIG_TRACKED", self.internal("--serial-profile", "p-serial").stderr)
        self.assertFalse((self.root / "dist/compiled-profiles.txt").exists())

    def test_invalid_opt_in_value_and_custom_tag_refused(self):
        self.assertIn("INTERNAL_WIFI_DEFAULT_INVALID", self.internal("--serial-profile", "p-serial",
                                                                     MESFLOW_INTERNAL_WIFI_DEFAULT="yes").stderr)
        self.assertIn("TAG_FIXED", self.internal("--serial-profile", "p-serial", MESFLOW_BUILD_TAG="staging").stderr)

    def test_internal_private_usb_ab_build_is_private_and_never_packaged(self):
        r = self.internal("--private-usb-profile", "p-ota")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn(DUMMY, r.stdout + r.stderr)
        self.assertIn("PRIVATE_USB_FRESH_FLASH_ONLY", r.stdout)
        stage = self.root / "dist/private-internal-wifi/stage/p-ota"
        m = json.loads((stage / "manifest.json").read_text())
        self.assertEqual(m["delivery"], "private-usb-fresh-flash")
        self.assertEqual(m["schema"], "mesflow-esp-private-usb-artifact/1")
        self.assertEqual(m["app_offset"], 0x10000)
        self.assertFalse(m["ota_capable"])
        self.assertEqual(m["distribution"], "PRIVATE-LOCAL-USB-ONLY")
        self.assertTrue(m["build_id"].endswith(".kimex-wifi"))
        self.assertEqual({p.name for p in stage.iterdir()}, {"app.bin", "manifest.json"})
        self.assertFalse(list((self.root / "dist").rglob("*.zip")))
        self.assertFalse((self.root / "dist/release").exists())
        self.assertEqual((self.root / "dist/compiled-profiles.txt").read_text(), "p-ota\n")

    def test_private_usb_mode_needs_opt_in_and_an_ab_profile(self):
        r = self.build("--private-usb-profile", "p-ota")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("PRIVATE_USB_PROFILE_REQUIRES_INTERNAL_WIFI_DEFAULT", r.stderr)
        r = self.internal("--private-usb-profile", "p-serial")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("PRIVATE_USB_PROFILE_REQUIRES_AB_PROFILE", r.stderr)
        self.assertFalse((self.root / "dist/compiled-profiles.txt").exists())

    def test_public_build_whose_binary_carries_the_private_marker_is_refused(self):
        (self.root / "bin/arduino-cli").write_text(FAKE_COMPILER.replace(
            'if "-DMESFLOW_FACTORY_WIFI_DEFAULT=1" in " ".join(args):', 'if True:'))
        r = self.build("--serial-profile", "p-serial")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("PRIVATE_WIFI_DEFAULT_MARKER_MISMATCH", r.stdout + r.stderr)


# ---------------------------------------------------------------------------
# 4. OTA verifier refuses a private binary; repo stays secret-free.
# ---------------------------------------------------------------------------
def test_ota_verifier_refuses_private_binary():
    import test_verify_ota_release as tv
    import verify_ota_release as v
    case = tv.VerifyRelease("test_good_release_passes")
    case.setUp()
    try:
        assert v.verify(case.pkg([("p-ok", tv.app_image(), None)]), case.profiles) == []
        img = bytearray(tv.app_image())
        marker = b"MESFLOW_PRIVATE_FACTORY_WIFI_DEFAULT:do-not-distribute"
        img[600:600 + len(marker)] = marker
        errs = v.verify(case.pkg([("p-ok", bytes(img), None)]), case.profiles)
        assert "[p-ok] PRIVATE_WIFI_DEFAULT_BUILD (never OTA/shared)" in errs
    finally:
        shutil.rmtree(case.tmp, ignore_errors=True)


def test_legacy_agent_zip_refuses_private_binary(tmp_path):
    import zipfile
    import make_legacy_ota_zip as lz
    marker = b"MESFLOW_PRIVATE_FACTORY_WIFI_DEFAULT:do-not-distribute"
    for data, extra in ((b"\xe9" + b"\0" * 99 + marker, {}), (b"\xe9" + b"\0" * 99, {"private_factory_wifi_default": True}),
                        (b"\xe9" + b"\0" * 99, {"build_id": "20261206.0001.gabc.kimex-wifi"})):
        import hashlib
        man = {"artifact_type": "app", "version": "5.6.20", "sha256": hashlib.sha256(data).hexdigest(), "size": len(data),
               "build_id": "20261206.0001.gabc", "profile": {"hardware_model": "ES3C28P", "profile_id": "p"}, **extra}
        pkg = tmp_path / "r.ota.zip"
        with zipfile.ZipFile(pkg, "w") as z:
            z.writestr("release.json", json.dumps({"version": "5.6.20", "artifacts": [{"path": "p/app.bin", "manifest": "p/manifest.json"}]}))
            z.writestr("p/app.bin", data); z.writestr("p/manifest.json", json.dumps(man))
        with pytest.raises(SystemExit, match="LEGACY_OTA_PRIVATE_WIFI_DEFAULT_BUILD"):
            lz.convert(pkg, tmp_path / "out")
        assert not list((tmp_path / "out").glob("*.zip"))


def test_repo_contains_no_private_header_and_only_a_placeholder_template():
    tracked = subprocess.run(["git", "ls-files"], cwd=ROOT, capture_output=True, text=True, check=True).stdout.split()
    assert "esp/wifi_defaults.local.h" not in tracked
    assert "esp/wifi_defaults.local.h" in (ROOT / ".gitignore").read_text().splitlines()
    tpl = (ROOT / "esp/wifi_defaults.local.h.template").read_text()
    values = re.findall(r'#define\s+MESFLOW_FACTORY_WIFI_DEFAULT_PASSWORD\s+"([^"]*)"', tpl)
    assert values == ["REPLACE_WITH_LOCAL_PASSWORD"]
    # Public firmware source only reaches the private header through the gated header.
    assert '#include "wifi_defaults.local.h"' not in SOURCE
    gate = (ROOT / "esp/mesflow_factory_wifi_default.h").read_text()
    assert gate.index("#if defined(MESFLOW_FACTORY_WIFI_DEFAULT)") < gate.index('#include "wifi_defaults.local.h"')
    for wf in (ROOT / ".github/workflows").glob("*.yml"):
        text = wf.read_text()
        assert "MESFLOW_INTERNAL_WIFI_DEFAULT" not in text and "MESFLOW_FACTORY_WIFI_DEFAULT" not in text, wf
        assert "private-internal-wifi" not in text, wf


def test_ota_path_never_touches_the_factory_default_marker():
    start = SOURCE.rindex("\n", 0, SOURCE.index("Update.begin(otaExpectedSize, U_FLASH)"))
    fn_start = max(SOURCE.rindex("\nbool ", 0, start), SOURCE.rindex("\nstatic ", 0, start))
    body = SOURCE[fn_start:SOURCE.index("\n}\n", start)]
    assert "persistSeededWifiDefault" not in body and "FACTORY_WIFI_DEFAULT_PASSWORD" not in body
