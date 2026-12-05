"""Host tests for tools/usb_wifi_group_batch.py: fake serial devices, synthetic password only."""
import json
import os
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import usb_wifi_group_batch as batch  # noqa: E402
import usb_wifi_group_install as inst  # noqa: E402
from test_usb_wifi_group_install import FakeDevice, private_config  # noqa: E402

DUMMY = "dummy-synthetic-pw-2"
MAC_A, MAC_B, MAC_C = "84:C7:BB:79:39:6C", "B8:1F:3F:C4:40:D0", "28:84:85:85:75:10"


class SlotDevice(FakeDevice):
    """FakeDevice plus the firmware's per-slot `wifi-set {"slot":N,...}`."""

    def __init__(self, slots=None, old_firmware=False, **kw):
        super().__init__(**kw)
        if slots:
            self.slots = slots
        self.old_firmware, self.closed = old_firmware, 0

    def status(self):
        if self.old_firmware:
            return "================ MESFLOW STATUS ================\nDevice   : X\nWiFi 1/2/3: panda | - | -\n"
        return super().status()

    def write_line(self, text):
        if text.startswith("wifi-set "):
            n = json.loads(text[9:])["slot"]
            self.slots[n - 1] = self.slots[n - 1].replace(" [NO PASS]", "")
            self.sent.append(text)
            self.pending_out += f"[WIFI-SET] Saved slot {n}={self.slots[n - 1]}; reboot to apply.\n"
            return
        super().write_line(text)

    def close(self):
        self.closed += 1


def rig(devices):
    ports = {mac: f"/dev/fake-{mac}" for mac in devices}
    by_port = {ports[m]: d for m, d in devices.items()}
    return (lambda port: by_port[port]), (lambda mac: ports[mac])


def run(devices, tmp_path, **kw):
    open_link, select = rig(devices)
    lines = []
    failures = batch.run(list(devices), DUMMY, tmp_path / "r", open_link, select, out=lines.append, **kw)
    return failures, lines


def test_two_fresh_boards_group_set_and_redacted_receipts(tmp_path):
    a, b = SlotDevice(), SlotDevice()
    failures, lines = run({MAC_A: a, MAC_B: b}, tmp_path)
    assert failures == 0
    for dev in (a, b):
        assert sum(s.startswith("wifi-kimex-set") for s in dev.sent) == 1
        assert dev.slots[:3] == ["panda", "MESFlow-Dell-Test", "-"] and dev.slots[7] == "-"
    receipts = sorted((tmp_path / "r").iterdir())
    assert [p.name for p in receipts] == ["84C7BB79396C.json", "B81F3FC440D0.json"]
    assert oct((tmp_path / "r").stat().st_mode & 0o777) == "0o700"
    for p in receipts:
        assert oct(p.stat().st_mode & 0o777) == "0o600"
        body = p.read_text()
        assert DUMMY not in body and json.loads(body)["action"] == "GROUP_SET"
    assert all(DUMMY not in line for line in lines)


def test_already_provisioned_is_skipped_unless_opt_in(tmp_path):
    done = SlotDevice(slots=["panda", "-", "-", "KIMEXVN-OFFICE", "KIMEX VN", "Kimex - Viet Nam", "KIMEX-FACTORY", "-"])
    failures, lines = run({MAC_A: done}, tmp_path)
    assert failures == 0 and "SKIP_ALREADY_PROVISIONED" in lines[-1]
    assert not any(s.startswith("wifi-") for s in done.sent)
    failures, _ = run({MAC_A: done}, tmp_path, reprovision=True)
    assert failures == 0 and sum(s.startswith("wifi-kimex-set") for s in done.sent) == 1


def test_partial_board_keeps_existing_password_and_sets_only_missing(tmp_path):
    # Máy 1 shape: KIMEXVN-OFFICE already entered by a person in slot 1.
    partial = SlotDevice(slots=["KIMEXVN-OFFICE", "-", "-", "KIMEX VN [NO PASS]",
                                "Kimex - Viet Nam [NO PASS]", "KIMEX-FACTORY [NO PASS]", "-", "-"])
    failures, lines = run({MAC_A: partial}, tmp_path)
    assert failures == 0 and "SLOT_SET 4,5,6" in lines[-1]
    assert not any(s.startswith("wifi-kimex-set") for s in partial.sent)
    assert [json.loads(s[9:])["slot"] for s in partial.sent if s.startswith("wifi-set")] == [4, 5, 6]


def test_preflight_failure_writes_nothing_anywhere(tmp_path):
    good, old = SlotDevice(), SlotDevice(old_firmware=True)
    with pytest.raises(inst.InstallError, match="8 Wi-Fi slots"):
        run({MAC_A: good, MAC_B: old}, tmp_path)
    assert not any(s.startswith("wifi-") for s in good.sent + old.sent)
    open_link, _ = rig({MAC_A: good})
    def missing(mac):
        raise inst.InstallError("expected exactly 1 Espressif USB port")
    with pytest.raises(inst.InstallError):
        batch.run([MAC_A, MAC_C], DUMMY, tmp_path / "r2", open_link, missing, out=lambda _: None)
    with pytest.raises(inst.InstallError, match="duplicate"):
        batch.run([MAC_A, MAC_A.lower()], DUMMY, tmp_path / "r3", open_link, missing, out=lambda _: None)


def test_one_board_failure_is_isolated_and_receipted(tmp_path):
    bad, good = SlotDevice(echo_password=True), SlotDevice()
    failures, lines = run({MAC_A: bad, MAC_B: good}, tmp_path)
    assert failures == 1
    assert "STOP: LEAK GUARD" in lines[-2] and "GROUP_SET OK" in lines[-1]
    body = (tmp_path / "r" / "84C7BB79396C.json").read_text()
    assert DUMMY not in body and json.loads(body)["action"] == "STOPPED"


def test_reboot_only_when_idle(tmp_path):
    idle, busy = SlotDevice(), SlotDevice(pending="YES")
    failures, _ = run({MAC_A: idle, MAC_B: busy}, tmp_path, reboot=True)
    assert failures == 1 and idle.sent[-1] == "restart"
    assert "restart" not in busy.sent and not any(s.startswith("wifi-") for s in busy.sent)


def test_cli_has_no_password_option_and_uses_private_config(tmp_path):
    with pytest.raises(SystemExit):
        batch.main(["--mac", MAC_A, "--config", "x", "--password", DUMMY])
    cfg = private_config(tmp_path, mode=0o644)
    assert batch.main(["--mac", MAC_A, "--config", cfg]) == 2  # refused before any device access
    source = Path(batch.__file__).read_text()
    assert "--password" not in source and "getpass" not in source


def test_partial_failure_receipts_actual_after_state(tmp_path):
    # Review #77: a refusal mid SLOT_SET leaves earlier slots set; the receipt
    # must show the real state so the operator knows a re-run converges.
    class RefuseSecond(SlotDevice):
        def write_line(self, text):
            if text.startswith("wifi-set ") and json.loads(text[9:])["slot"] == 5:
                self.sent.append(text)
                self.pending_out += "[WIFI-SET] REFUSED: write failed\n"
                return
            super().write_line(text)
    dev = RefuseSecond(slots=["KIMEXVN-OFFICE", "-", "-", "KIMEX VN [NO PASS]",
                              "Kimex - Viet Nam [NO PASS]", "KIMEX-FACTORY [NO PASS]", "-", "-"])
    failures, _ = run({MAC_A: dev}, tmp_path)
    assert failures == 1
    body = json.loads((tmp_path / "r" / "84C7BB79396C.json").read_text())
    assert body["action"] == "STOPPED" and "slot 5" in body["result"]
    slots = body["after"]["slots"]
    assert slots["4"] == "KIMEX VN" and slots["5"].endswith("[NO PASS]")
    assert DUMMY not in json.dumps(body)
    # re-run converges: only the still-missing slots are sent
    failures, lines = run({MAC_A: SlotDevice(slots=dev.slots)}, tmp_path)
    assert failures == 0 and "SLOT_SET 5,6" in lines[-1]
