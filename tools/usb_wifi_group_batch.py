#!/usr/bin/env python3
"""Batch local USB provisioning of the 4 Kimex Wi-Fi slots on several kiosks.

    python3 -I tools/usb_wifi_group_batch.py --config ~/private/kimex-wifi.json \
        --mac 84:C7:BB:79:39:6C --mac B8:1F:3F:C4:40:D0 [--reboot] [--reprovision]

Wraps tools/usb_wifi_group_install.py (same private-config rules, same
reset-safe serial link, same leak guard and post-write verification):

1. The config is loaded ONCE. The password is never an argument, never printed
   and never written to a receipt.
2. PREFLIGHT ALL boards before writing anything: each MAC resolves to exactly
   one free USB port, runs firmware with 8 Wi-Fi slots, and answers `status`.
   If any board fails preflight, nothing is written to any board.
3. Per board, using SSID names from `status` only:
   - all 4 Kimex slots already provisioned -> SKIP (unless --reprovision);
   - none provisioned -> `wifi-kimex-set` (atomic, rolls back on failure);
   - some provisioned -> `wifi-set {"slot":N}` for the missing ones only, so an
     existing password is kept (unless --reprovision, which uses the group set).
   Then re-read `status`: the 4 slots must be provisioned, and every other slot
   plus Device/Station/Server/Bound must be unchanged.
4. A redacted JSON receipt per board (SSID names, [NO PASS] flags, action,
   result) goes to --receipts (mode 0700, files 0600).
"""
import argparse
import datetime
import json
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import usb_wifi_group_install as inst  # noqa: E402


def kimex_state(slots):
    """{ssid: (slot, provisioned)} for the four Kimex SSIDs present in `status`."""
    out = {}
    for n, line in slots.items():
        name = line.replace(" [NO PASS]", "")
        if name in inst.KIMEX_SSIDS:
            out[name] = (n, not line.endswith("[NO PASS]"))
    return out


def provision_board(link, password, reprovision=False, reboot=False):
    """Returns (action, before, after). Raises InstallError on any failure."""
    def guard(text):
        if password in text:
            raise inst.InstallError("LEAK GUARD: device output contained the password; aborted")
        return text

    before = inst.read_status(link)
    guard(str(before))
    state = kimex_state(before[1])
    missing = [s for s in inst.KIMEX_SSIDS if not state.get(s, (0, False))[1]]
    if not missing and not reprovision:
        return "SKIP_ALREADY_PROVISIONED", before, before
    if reboot and (before[0]["Pending"] != "NO" or before[0]["OfflineQ"] != "0"):
        raise inst.InstallError("device is not idle (Pending/OfflineQ); refusing --reboot")
    if reprovision or len(missing) == len(inst.KIMEX_SSIDS) or any(s not in state for s in missing):
        action = "GROUP_SET"
        link.write_line("wifi-kimex-set " + json.dumps({"password": password}))
        reply = guard(link.read_for(4))
        if "[WIFI-KIMEX] OK" not in reply:
            raise inst.InstallError("device refused the group set")
    else:
        action = "SLOT_SET " + ",".join(str(state[s][0]) for s in missing)
        for s in missing:
            n = state[s][0]
            link.write_line("wifi-set " + json.dumps({"slot": n, "password": password}))
            reply = guard(link.read_for(3))
            if f"[WIFI-SET] Saved slot {n}=" not in reply:
                raise inst.InstallError(f"device refused slot {n}")
    after = inst.read_status(link)
    guard(str(after))
    inst.verify(before, after)
    if reboot:
        link.write_line("restart")
    return action, before, after


def write_receipt(directory, mac, port, action, result, before, after):
    directory.mkdir(parents=True, exist_ok=True)
    os.chmod(directory, 0o700)
    path = directory / (mac.replace(":", "") + ".json")
    body = {"mac": mac, "port": port, "action": action, "result": result,
            "time": datetime.datetime.now().astimezone().isoformat(timespec="seconds")}
    for tag, snap in (("before", before), ("after", after)):
        if snap:
            body[tag] = {"fields": snap[0], "slots": snap[1]}  # SSID names only
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        json.dump(body, f, ensure_ascii=False, indent=1)
    return path


def run(macs, password, receipts, open_link, select, reprovision=False, reboot=False, out=print):
    macs = [m.upper() for m in macs]
    if len(set(macs)) != len(macs):
        raise inst.InstallError("duplicate --mac")
    # 1. preflight every board; no write anywhere unless all pass
    ports = {}
    for mac in macs:
        ports[mac] = select(mac)
        link = open_link(ports[mac])
        try:
            fields, _ = inst.read_status(link)
        finally:
            link.close()
        out(f"PREFLIGHT OK {mac} {fields['Device']} station={fields['Station']}")
    # 2. provision per board, with a redacted receipt for each
    failures = 0
    for mac in macs:
        link = open_link(ports[mac])
        before = after = None
        try:
            action, before, after = provision_board(link, password, reprovision, reboot)
            result = "OK"
        except inst.InstallError as e:
            action, result, failures = "STOPPED", f"STOP: {e}", failures + 1
            # Receipt the ACTUAL state, not the intent: a partial SLOT_SET only
            # ever wrote the target group password into [NO PASS] slots, so a
            # re-run converges; the receipt shows which slots already have it.
            try:
                after = inst.read_status(link)
                if password in str(after):
                    after = None  # leak guard: never receipt anything containing it
            except Exception:  # link dropped: receipt says after-state unknown
                after = None
        finally:
            link.close()
        receipt = write_receipt(receipts, mac, ports[mac], action, result, before, after)
        out(f"{mac}: {action} {result} receipt={receipt}")
    return failures


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--mac", action="append", required=True, help="board MAC; repeat for each board")
    ap.add_argument("--config", required=True, help="private local JSON with kimex_group_password")
    ap.add_argument("--receipts", default=None, help="receipt directory (default ~/esp-wifi-receipts/<time>)")
    ap.add_argument("--reprovision", action="store_true", help="also overwrite already provisioned Kimex slots")
    ap.add_argument("--reboot", action="store_true", help="restart each idle board after a verified save")
    args = ap.parse_args(argv)
    receipts = Path(args.receipts or Path.home() / "esp-wifi-receipts" /
                    datetime.datetime.now().strftime("%Y%m%dT%H%M%S")).expanduser()
    try:
        password = inst.load_private_config(args.config)
        failures = run(args.mac, password, receipts, inst.SerialLink, inst.select_port,
                       args.reprovision, args.reboot)
    except inst.InstallError as e:
        print(f"STOP (nothing written): {e}")
        return 2
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
