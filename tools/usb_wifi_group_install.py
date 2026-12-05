#!/usr/bin/env python3
"""Local USB installer: stage the four Kimex factory Wi-Fi slots on ONE kiosk.

    python3 -I tools/usb_wifi_group_install.py --mac 84:C7:BB:79:39:84 \
        --config ~/private/kimex-wifi.json [--reboot]

* The password comes ONLY from a private local JSON file
  {"kimex_group_password": "..."}: owned by you, mode 0600, a regular file,
  outside any git work tree. There is no password argument, and the tool never
  prints the password; it aborts if the device ever echoes it back.
* The device is selected explicitly by MAC (exactly one Espressif by-id port,
  not held by another process). Nothing else is ever touched.
* It calls the firmware's validated USB command `wifi-kimex-set`
  (setFactoryGroupPassword: validate -> write the 4 slots -> roll back on any
  failure), then re-reads `status` and verifies, using SSID names only, that
  the four slots are provisioned, every other slot is unchanged, and the
  device identity, station, server and binding are unchanged.
* The serial line is opened reset-safe (no DTR/RTS toggling, no HUPCL), like
  task-artifacts' usb_console_ro.py.
"""
import argparse
import glob
import json
import os
import re
import stat
import subprocess
import sys
import time

KIMEX_SSIDS = ("KIMEXVN-OFFICE", "KIMEX VN", "Kimex - Viet Nam", "KIMEX-FACTORY")
CONFIG_KEY = "kimex_group_password"
IDENTITY_FIELDS = ("Device", "Station", "Server", "Bound")


class InstallError(Exception):
    pass


# ---------------------------------------------------------------- config
def load_private_config(path):
    """Return the password from a private, untracked local file (never printed)."""
    path = os.path.expanduser(path)
    try:
        st = os.lstat(path)
    except FileNotFoundError:
        raise InstallError("config file not found")
    if stat.S_ISLNK(st.st_mode) or not stat.S_ISREG(st.st_mode):
        raise InstallError("config must be a regular file (not a link)")
    if st.st_uid != os.getuid():
        raise InstallError("config must be owned by the current user")
    if st.st_mode & 0o077:
        raise InstallError("config must be private: chmod 600")
    inside = subprocess.run(["git", "-C", os.path.dirname(os.path.abspath(path)), "rev-parse",
                             "--is-inside-work-tree"], capture_output=True, text=True)
    if inside.returncode == 0 and inside.stdout.strip() == "true":
        raise InstallError("config must live outside any git work tree")
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except (ValueError, UnicodeDecodeError):
        raise InstallError("config is not valid JSON")
    pw = data.get(CONFIG_KEY) if isinstance(data, dict) else None
    if not isinstance(pw, str) or not 8 <= len(pw) <= 64 or not all(32 <= ord(c) < 127 for c in pw):
        raise InstallError(f"config needs '{CONFIG_KEY}': 8..64 printable ASCII characters")
    return pw


# ---------------------------------------------------------------- device
def select_port(mac, by_id_glob=glob.glob, busy=None):
    mac = mac.upper()
    if not re.fullmatch(r"([0-9A-F]{2}:){5}[0-9A-F]{2}", mac):
        raise InstallError("--mac must look like 84:C7:BB:79:39:84")
    paths = [p for p in by_id_glob("/dev/serial/by-id/usb-Espressif*") if p.upper().endswith(mac + "-IF00")]
    if len(paths) != 1:
        raise InstallError(f"expected exactly 1 Espressif USB port for {mac}, found {len(paths)}")
    busy = busy or (lambda p: subprocess.run(["fuser", "-s", p]).returncode == 0)
    if busy(paths[0]):
        raise InstallError("serial port is busy (close the other reader first)")
    return paths[0]


class SerialLink:
    """Reset-safe raw tty: no DTR/RTS toggling, HUPCL cleared, 115200 8N1."""

    def __init__(self, path):
        import termios
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        a = termios.tcgetattr(self.fd)
        a[0] = 0; a[1] = 0; a[2] = termios.CLOCAL | termios.CREAD | termios.CS8; a[3] = 0
        a[4] = a[5] = termios.B115200
        a[6][termios.VMIN] = 0; a[6][termios.VTIME] = 1
        termios.tcsetattr(self.fd, termios.TCSANOW, a)

    def write_line(self, text):
        os.write(self.fd, (text + "\r\n").encode())

    def read_for(self, seconds):
        buf, end = b"", time.time() + seconds
        while time.time() < end:
            try:
                chunk = os.read(self.fd, 4096)
                if chunk:
                    buf += chunk
            except BlockingIOError:
                pass
            time.sleep(0.05)
        return buf.decode("utf-8", "replace")

    def close(self):
        os.close(self.fd)


# ---------------------------------------------------------------- status
def parse_status(text):
    """Field values and slot lines from the firmware `status` block (SSID names only)."""
    if "MESFLOW STATUS" not in text:
        return None
    fields = {}
    for name in IDENTITY_FIELDS + ("Pending", "OfflineQ"):
        m = re.search(rf"^{name}\s*:\s*(.*?)\s*$", text, re.M)
        fields[name] = m.group(1) if m else None
    slots = {int(n): v.strip() for n, v in re.findall(r"^\s{2}(\d):\s(.*?)\s*$", text, re.M)}
    if len(slots) < 8:
        raise InstallError("firmware does not report 8 Wi-Fi slots (flash the 8-slot build first)")
    return fields, slots


def read_status(link, attempts=12):
    for _ in range(attempts):  # the console is busy for ~35 s while Wi-Fi connects after boot
        link.write_line("status")
        parsed = parse_status(link.read_for(5))
        if parsed:
            return parsed
    raise InstallError("no status reply from the device")


def verify(before, after):
    (f0, s0), (f1, s1) = before, after
    for name in IDENTITY_FIELDS:
        if f0[name] != f1[name]:
            raise InstallError(f"{name} changed; stop and inspect the device")
    kimex = {}
    for n, line in s1.items():
        name = line.replace(" [NO PASS]", "")
        if name in KIMEX_SSIDS:
            if line.endswith("[NO PASS]"):
                raise InstallError(f"slot {n} ({name}) still has no password")
            kimex[name] = n
    if set(kimex) != set(KIMEX_SSIDS):
        raise InstallError("not all 4 Kimex networks are present after the update")
    for n, line in s0.items():
        if n not in kimex.values() and s1.get(n) != line:
            raise InstallError(f"slot {n} changed unexpectedly")
    return kimex


# ---------------------------------------------------------------- run
def install(link, password, reboot=False, out=print):
    def guard(text):
        if password in text:
            raise InstallError("LEAK GUARD: device output contained the password; aborted")
        return text

    before = read_status(link)
    guard(str(before))
    if reboot and (before[0]["Pending"] != "NO" or before[0]["OfflineQ"] != "0"):
        raise InstallError("device is not idle (Pending/OfflineQ); refusing --reboot")
    link.write_line("wifi-kimex-set " + json.dumps({"password": password}))
    reply = guard(link.read_for(4))
    if "[WIFI-KIMEX] OK" not in reply:
        m = re.search(r"\[WIFI-KIMEX\] REFUSED: (.*)", reply)
        raise InstallError("device refused: " + (m.group(1).strip() if m else "no confirmation"))
    after = read_status(link)
    guard(str(after))
    kimex = verify(before, after)
    out("OK: Kimex networks provisioned in slots " +
        ", ".join(f"{n}={s}" for s, n in sorted(kimex.items(), key=lambda kv: kv[1])))
    out(f"Device {after[0]['Device']} | station {after[0]['Station']} | other slots unchanged")
    if reboot:
        link.write_line("restart")
        out("Reboot requested; the kiosk joins a Kimex network when one is in range.")
    else:
        out("Saved. The new networks apply after the next reboot (use --reboot, or power-cycle).")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--mac", required=True, help="exact board MAC, e.g. 84:C7:BB:79:39:84")
    ap.add_argument("--config", required=True, help="private local JSON with kimex_group_password")
    ap.add_argument("--reboot", action="store_true", help="restart the kiosk after a verified save (idle only)")
    args = ap.parse_args(argv)
    try:
        password = load_private_config(args.config)
        port = select_port(args.mac)
        print(f"Device port: {port}")
        link = SerialLink(port)
        try:
            install(link, password, args.reboot)
        finally:
            link.close()
    except InstallError as e:
        print(f"STOP: {e}")
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
