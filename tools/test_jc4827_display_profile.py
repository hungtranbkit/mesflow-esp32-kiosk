"""Keep the JC4827W543 QSPI proof isolated from product release profiles."""
import json
from pathlib import Path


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


def test_release_builder_skips_test_only_profiles():
    builder = (ROOT / "scripts/build-ota-release.sh").read_text()
    assert 'if [[ "$status" != VERIFIED ]]' in builder
    assert 'status="$(python3 -c' in builder

