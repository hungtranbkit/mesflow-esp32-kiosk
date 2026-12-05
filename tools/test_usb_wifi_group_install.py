"""Host tests for tools/usb_wifi_group_install.py (synthetic credentials only)."""
import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import usb_wifi_group_install as inst  # noqa: E402

DUMMY = "dummy-synthetic-pw-1"
LABELS = ["KIMEXVN-OFFICE", "KIMEX VN", "Kimex - Viet Nam", "KIMEX-FACTORY"]


class FakeDevice:
    """Speaks the firmware console protocol: status / wifi-kimex-set / restart."""

    def __init__(self, echo_password=False, refuse=None, mutate_other=False, pending="NO"):
        self.slots = ["panda", "MESFlow-Dell-Test", "-"] + [l + " [NO PASS]" for l in LABELS] + ["-"]
        self.sent, self.pending_out = [], ""
        self.echo_password, self.refuse, self.mutate_other, self.pending = echo_password, refuse, mutate_other, pending
        self.device = "ESP32-KIOSK-001 (Máy 2)"

    def status(self):
        lines = ["================ MESFLOW STATUS ================", f"Device   : {self.device}",
                 "Station  : LASER-01", "Server   : https://mesflow.net:443", "Bound    : YES",
                 f"Pending  : {self.pending}", "OfflineQ : 0", "WiFi slots (active priority 1, schema 2):"]
        lines += [f"  {i + 1}: {s}" for i, s in enumerate(self.slots)]
        return "\n".join(lines) + "\n"

    def write_line(self, text):
        self.sent.append(text)
        out = "[SERIAL RX] input received; bytes=%d\n" % len(text)
        if text == "status":
            out += self.status()
        elif text.startswith("wifi-kimex-set "):
            pw = json.loads(text[15:])["password"]
            if self.refuse:
                out += f"[WIFI-KIMEX] REFUSED: {self.refuse}\n"
            else:
                for i in range(3, 7):
                    self.slots[i] = self.slots[i].replace(" [NO PASS]", "")
                if self.mutate_other:
                    self.slots[1] = "other-network"
                out += "[WIFI-KIMEX] OK: 4 Kimex networks saved; reboot to apply.\n"
                if self.echo_password:
                    out += f"debug {pw}\n"
        self.pending_out += out

    def read_for(self, _seconds):
        out, self.pending_out = self.pending_out, ""
        return out


def private_config(tmp_path, value=DUMMY, mode=0o600):
    path = tmp_path / "kimex.json"
    path.write_text(json.dumps({inst.CONFIG_KEY: value}))
    os.chmod(path, mode)
    return str(path)


def test_success_stages_exactly_four_slots_and_never_prints_password(tmp_path):
    dev, lines = FakeDevice(), []
    inst.install(dev, inst.load_private_config(private_config(tmp_path)), out=lines.append)
    assert sum(s.startswith("wifi-kimex-set ") for s in dev.sent) == 1
    assert dev.slots[:3] == ["panda", "MESFlow-Dell-Test", "-"] and dev.slots[7] == "-"
    assert "4=KIMEXVN-OFFICE" in lines[0] and "7=KIMEX-FACTORY" in lines[0]
    assert all(DUMMY not in line for line in lines)
    assert "restart" not in dev.sent


def test_reboot_only_after_verified_save_and_only_when_idle(tmp_path):
    dev = FakeDevice()
    inst.install(dev, DUMMY, reboot=True, out=lambda _: None)
    assert dev.sent[-1] == "restart"
    busy = FakeDevice(pending="YES")
    with pytest.raises(inst.InstallError, match="not idle"):
        inst.install(busy, DUMMY, reboot=True, out=lambda _: None)
    assert not any(s.startswith("wifi-kimex-set") for s in busy.sent)


def test_leak_guard_refusal_and_unexpected_change_stop(tmp_path):
    with pytest.raises(inst.InstallError, match="LEAK GUARD"):
        inst.install(FakeDevice(echo_password=True), DUMMY, out=lambda _: None)
    with pytest.raises(inst.InstallError, match="device refused: Password must be"):
        inst.install(FakeDevice(refuse="Password must be 8..64 characters"), DUMMY, out=lambda _: None)
    with pytest.raises(inst.InstallError, match="slot 2 changed"):
        inst.install(FakeDevice(mutate_other=True), DUMMY, out=lambda _: None)


def test_identity_change_is_detected():
    before = inst.parse_status(FakeDevice().status())
    dev = FakeDevice(); dev.device = "OTHER"
    for i in range(3, 7):
        dev.slots[i] = dev.slots[i].replace(" [NO PASS]", "")
    with pytest.raises(inst.InstallError, match="Device changed"):
        inst.verify(before, inst.parse_status(dev.status()))


def test_private_config_rules(tmp_path):
    with pytest.raises(inst.InstallError, match="chmod 600"):
        inst.load_private_config(private_config(tmp_path, mode=0o644))
    with pytest.raises(inst.InstallError, match="8..64"):
        inst.load_private_config(private_config(tmp_path, value="short"))
    link = tmp_path / "link.json"; link.symlink_to(private_config(tmp_path))
    with pytest.raises(inst.InstallError, match="regular file"):
        inst.load_private_config(str(link))
    repo = tmp_path / "repo"; repo.mkdir()
    subprocess.run(["git", "init", "-q", str(repo)], check=True)
    (repo / "k.json").write_text(json.dumps({inst.CONFIG_KEY: DUMMY})); os.chmod(repo / "k.json", 0o600)
    with pytest.raises(inst.InstallError, match="outside any git"):
        inst.load_private_config(str(repo / "k.json"))
    assert inst.load_private_config(private_config(tmp_path)) == DUMMY


def test_explicit_device_selection():
    one = lambda _: ["/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_84:C7:BB:79:39:84-if00"]
    assert inst.select_port("84:c7:bb:79:39:84", one, busy=lambda _: False).endswith("39:84-if00")
    with pytest.raises(inst.InstallError, match="found 0"):
        inst.select_port("84:C7:BB:79:39:6C", one, busy=lambda _: False)
    with pytest.raises(inst.InstallError, match="busy"):
        inst.select_port("84:C7:BB:79:39:84", one, busy=lambda _: True)
    with pytest.raises(inst.InstallError, match="look like"):
        inst.select_port("all", one, busy=lambda _: False)


def test_no_password_argument_exists():
    with pytest.raises(SystemExit):
        inst.main(["--mac", "84:C7:BB:79:39:84", "--config", "x", "--password", DUMMY])
    source = Path(inst.__file__).read_text()
    assert "--password" not in source and "getpass" not in source


def test_old_firmware_without_eight_slots_is_refused():
    old = "================ MESFLOW STATUS ================\nDevice   : X\nWiFi 1/2/3: a | b | -\n"
    with pytest.raises(inst.InstallError, match="8 Wi-Fi slots"):
        inst.parse_status(old)
