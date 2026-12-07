# Factory Wi-Fi provisioning (4 Kimex networks)

The firmware has 8 Wi-Fi slots (see `esp/mesflow_wifi_failover_policy.h`). Slots 4–7 carry the public factory SSID labels `KIMEXVN-OFFICE`, `KIMEX VN`, `Kimex - Viet Nam` and `KIMEX-FACTORY`. They start **without a password** and are never joined until one is provisioned locally. No Wi-Fi password exists in source, in a public build or in a public `app.bin`. The only exception is the opt-in **private internal build** described at the end, which is never distributed.

## Operator workflow: USB, one board at a time, repeatable
1. On the operator PC, create the private config **once**, outside any git checkout:
   ```sh
   umask 077; mkdir -p ~/private
   $EDITOR ~/private/kimex-wifi.json  # {"kimex_group_password": "<the shared password>"}
   chmod 600 ~/private/kimex-wifi.json
   ```
   The tool refuses the file if it is a link, not owned by you, readable by others, or inside a git work tree. Never commit, paste or send this file.
2. Plug in one kiosk by USB. Read its MAC from the label or from `ls /dev/serial/by-id/`.
3. Run:
   ```sh
   python3 -I tools/usb_wifi_group_install.py --mac 84:C7:BB:79:39:84 --config ~/private/kimex-wifi.json --reboot
   ```
   The tool:
   - selects exactly that board;
   - refuses a busy port;
   - reads `status`;
   - sends the USB-only command `wifi-kimex-set`. The firmware validates, writes the 4 slots, and rolls back if any write fails.
   - re-reads `status` and checks the result.

   It prints only SSID names and slot numbers. The other slots, device ID, station, server and binding must be unchanged, or the tool stops. Without `--reboot`, the networks apply at the next restart. `--reboot` is refused unless the kiosk is idle (Pending NO, OfflineQ 0).
4. Repeat for the next board with its own `--mac`.

### Several boards in one run: right after flashing, no Setup UI
```sh
python3 -I tools/usb_wifi_group_batch.py --config ~/private/kimex-wifi.json \
    --mac 84:C7:BB:79:39:6C --mac B8:1F:3F:C4:40:D0 --reboot
```
- **Preflight:** every listed board must be on its own free USB port, run the 8-slot firmware and answer `status`. If any board fails, nothing is written to any board.
- **Per board, decided from SSID names only:**
  - all 4 Kimex slots already have a password → `SKIP_ALREADY_PROVISIONED`;
  - none have one → `GROUP_SET` (atomic);
  - some have one → `SLOT_SET` for the missing slots only, so a password someone already entered is kept.
  - `--reprovision` overwrites the 4 Kimex slots even when they are set.
- **Verify:** `status` is re-read. Every other slot plus Device, Station, Server and Bound must be unchanged.
- **Receipts:** a redacted JSON receipt per board (SSID names and `[NO PASS]` flags only) goes to `~/esp-wifi-receipts/<time>/` (dir 0700, files 0600).
- **Exit code:** 0 when every board is OK or skipped. 1 when a board stopped (its receipt has the reason; the other boards still ran). 2 when stopped before any write.

Output starting with `STOP:` means nothing more was done. Read the reason. The firmware rolls back a failed save itself.

## Local fallback: phone setup portal, protected
On the kiosk: hold `*` for 10 s (or recovery menu → 3, or maintenance → 1). The LCD shows the setup AP name, its access key (`MK: …`, shown only on the device screen) and `192.168.4.1`. Join that AP, open the page, and use **Cấu hình 4 WiFi Kimex** (one password for the 4 networks) or pick a single slot. Press `#` on the kiosk to leave without saving.

## OTA and rotation
- App-only OTA and app-only serial flashing write only the application partition. NVS (Wi-Fi slots, identity, token) and LittleFS (journal) are preserved. Covered by `test_ota_phase1.py`, `test_verify_ota_release.py`, `test_serial_release.py`, `test_wifi_failover_contract.py::test_app_only_ota_never_writes_wifi_or_config_namespace`.
- Firmware updates never carry Wi-Fi passwords. **Rotating the shared password** needs authenticated per-device configuration while the kiosk is still reachable: this USB installer at each board, or a future authenticated server-side channel. It is never done through plaintext OTA. Keep the old password valid on the APs until every kiosk has been re-provisioned and is confirmed online, then retire it.

## Optional: private internal build with the Kimex factory default (opt-in, 5.6.20+)
Use this to skip per-device Wi-Fi entry on fresh boards: the 4 Kimex SSIDs get the shared password. It is **off** unless you opt in. Public, CI and OTA builds never contain it and stay secret-free.

**The password can be extracted.** An internal binary holds the password as plain bytes. Anyone with the `app.bin`, or with USB access to a flashed board (flash/NVS are not encrypted), can read it. Treat every internal binary like the password itself:
- never upload it to GitHub (artifacts, releases, issues), the Deploy Agent, OTA, release manifests, chat or shared drives;
- keep it only on the operator PC and flash it locally by USB;
- delete it when done (`rm -rf dist/private-internal-wifi`).

Guards:
- the build script refuses an internal build in OTA mode and in CI;
- `tools/verify_ota_release.py` and `tools/make_legacy_ota_zip.py` reject a private binary;
- the binary carries the `MESFLOW_PRIVATE_FACTORY_WIFI_DEFAULT` marker, its build id ends with `.kimex-wifi`, and its manifest says `distribution: PRIVATE-LOCAL-USB-ONLY`.

### Local build (operator PC only)
```sh
cp esp/wifi_defaults.local.h.template esp/wifi_defaults.local.h
chmod 600 esp/wifi_defaults.local.h
$EDITOR esp/wifi_defaults.local.h   # the admin-issued shared Kimex password; never paste it anywhere else
# A/B boards (es3c28p-n16r8-m910-gm65uart1), fresh USB flash:
MESFLOW_INTERNAL_WIFI_DEFAULT=1 ./scripts/build-ota-release.sh --private-usb-profile es3c28p-n16r8-m910-gm65uart1
# huge_app boards, app-only USB:
MESFLOW_INTERNAL_WIFI_DEFAULT=1 ./scripts/build-serial-release.sh es3c28p-n16r8-m910-hugeapp-serial
# -> dist/private-internal-wifi/stage/<profile>/app.bin
```
`esp/wifi_defaults.local.h` is git-ignored. The build stops (fail-closed) in any of these cases:
- the file is missing, a link, not yours, readable by others, tracked or not ignored;
- the value is still the placeholder, or is not 8–63 printable ASCII;
- the build id is not tagged.

`MESFLOW_INTERNAL_WIFI_DEFAULT` accepts only `0` or `1`. Without it, the file is never read, even if it exists.

**A/B fresh flash:** the `--private-usb-profile` app goes at the first app slot (`app_offset` in its manifest, 0x10000). It boots only when otadata is blank, i.e. in a full fresh flash (bootloader + partition table + boot_app0 + app, LittleFS image per the A/B migration procedure). Never flash it app-only over a board that has already done an OTA: otadata may select the other slot.

### What the firmware does
- **Only on never-configured NVS.** At boot, if `mesflow_cfg` has no `wifi_ssid` key, the 4 Kimex label slots get the shared default password and their provisioned bits. The slots are 4–7: `KIMEXVN-OFFICE`, `KIMEX VN`, `Kimex - Viet Nam`, `KIMEX-FACTORY`.
  - The primary slot stays empty.
  - All slots plus meta are stored, with `wifi_ssid` written **last** as the commit point. If a write fails, the board still reads as fresh and the next boot retries.
  - The log shows only a slot count, never the password.
- **Network choice.** The existing multi-SSID selection applies. Boot scans and joins the first Kimex SSID by priority with RSSI ≥ −70 dBm, otherwise the strongest. Within each SSID, the driver joins the strongest AP. The roaming and hysteresis policy is unchanged.
- **Never overwrites stored Wi-Fi.** These are kept byte-for-byte:
  - stored Wi-Fi of any kind: a wrong password, an absent AP, a person-entered network, legacy 3-slot NVS;
  - every non-Wi-Fi key: server, identity, token, pairing, calibration, queue;
  - all of the above across reboot, app-only OTA and USB app-only flashing.
- **Intentional clears stay cleared.** `clear-wifi`, `clear-config`, `factory-reset` and remote `factory-reset confirm` store an empty primary, so the default never returns on its own. Re-provision with `tools/usb_wifi_group_install.py` or USB `wifi-kimex-set`.
- **Manual changes win.** The portal and USB `wifi-set` / `wifi-kimex-set` overwrite slots normally.
- **Rotation.** Reflashing does not change already-initialised boards. Use the USB installer per board.

Tests (synthetic dummy password only): `tools/test_factory_wifi_default.py`, `tests/host/test_wifi_failover_policy.cpp`.
