# Factory Wi-Fi provisioning (4 Kimex networks)

The firmware has 8 Wi-Fi slots (see `esp/mesflow_wifi_failover_policy.h`). Slots 4–7 carry the public factory SSID labels `KIMEXVN-OFFICE`, `KIMEX VN`, `Kimex - Viet Nam` and `KIMEX-FACTORY`. They start **without a password** and are never joined until one is provisioned locally. No Wi-Fi password exists in source, in a public build or in a public `app.bin`. The only exception is the opt-in **internal build** described at the end, which is private and never distributed.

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

Output starting with `STOP:` means nothing more was done. Read the reason. The firmware rolls back a failed save itself.

## Local fallback: phone setup portal, protected
On the kiosk: hold `*` for 10 s (or recovery menu → 3, or maintenance → 1). The LCD shows the setup AP name, its access key (`MK: …`, shown only on the device screen) and `192.168.4.1`. Join that AP, open the page, and use **Cấu hình 4 WiFi Kimex** (one password for the 4 networks) or pick a single slot. Press `#` on the kiosk to leave without saving.

## OTA and rotation
- App-only OTA and app-only serial flashing write only the application partition. NVS (Wi-Fi slots, identity, token) and LittleFS (journal) are preserved. Covered by `test_ota_phase1.py`, `test_verify_ota_release.py`, `test_serial_release.py`, `test_wifi_failover_contract.py::test_app_only_ota_never_writes_wifi_or_config_namespace`.
- Firmware updates never carry Wi-Fi passwords. **Rotating the shared password** needs authenticated per-device configuration while the kiosk is still reachable: this USB installer at each board, or a future authenticated server-side channel. It is never done through plaintext OTA. Keep the old password valid on the APs until every kiosk has been re-provisioned and is confirmed online, then retire it.

## Optional: internal Kimex build with a factory default (private, opt-in)
Use this to skip the per-device password entry on Kimex boards. It is **off** unless you opt in. Public, CI and OTA builds never include it and stay secret-free.

**Read this first: the password can be extracted.** An internal binary holds the password as plain bytes. Anyone with the `app.bin`, or with USB access to a flashed board (flash/NVS are not encrypted), can read it. Treat every internal binary like the password itself:
- never upload it to GitHub (artifacts, releases, issues), the Deploy Agent, normal OTA, release manifests, chat or shared drives;
- keep it only on the operator PC and flash it locally by USB;
- delete it when done (`rm -rf dist/private-internal-wifi`).

The build script refuses an internal build in OTA mode and in CI. `tools/verify_ota_release.py` rejects any package with a private binary. The binary carries a `MESFLOW_PRIVATE_FACTORY_WIFI_DEFAULT` marker, and its build id ends with `.kimex-wifi`.

### Local build (operator PC only)
```sh
cp esp/wifi_defaults.local.h.template esp/wifi_defaults.local.h
chmod 600 esp/wifi_defaults.local.h
$EDITOR esp/wifi_defaults.local.h   # set the real value locally; never paste it anywhere else
MESFLOW_INTERNAL_WIFI_DEFAULT=1 ./scripts/build-serial-release.sh es3c28p-n16r8-m910-hugeapp-serial
# -> dist/private-internal-wifi/stage/<profile>/app.bin  (manifest: distribution PRIVATE-LOCAL-USB-ONLY)
```
`esp/wifi_defaults.local.h` is git-ignored. The build stops (fail-closed) in any of these cases:
- the file is missing, a link, not yours, readable by others, tracked or not ignored;
- the value is still the placeholder, or is not 8–63 printable ASCII;
- the build id is not tagged.

`MESFLOW_INTERNAL_WIFI_DEFAULT` accepts only `0` or `1`. Without it, the file is never read, even if it exists.

### What the firmware does
- **Once per device.** On the first boot of an internal build, the four factory labels in slots 4–7 get the default. This applies only to slots that are still fresh: label SSID present, no password, not provisioned. The NVS key `wifi_fdef = 1` then records that the default was used. Later boots and app-only OTA leave Wi-Fi untouched.
- **Never overwrites.** It leaves alone a slot with a password a person entered, an explicit open-network choice, a slot a person cleared or renamed, the primary and slots 1–3, and every non-Wi-Fi key (server, identity, token, binding).
- **Fresh or legacy device.** A legacy 3-slot device keeps slots 1–3 byte-identical. The labels are migrated, then given the default.
- **Clears stay cleared.** `clear-wifi`, `clear-config`, `factory-reset` and the remote `factory-reset confirm` all set `wifi_fdef = 1`, so the default never comes back on its own. To re-apply it, use the USB-only command `wifi-kimex-default confirm` (internal builds only). It overwrites the 4 Kimex slots, like `wifi-kimex-set`.
- **Failed writes.** If a write fails, the marker is not recorded and the next boot retries. The log shows only a slot count, never the password.
- **Older firmware.** Firmware older than this change does not write `wifi_fdef` on a clear. A board cleared under old firmware, then flashed with an internal build, gets the default once.
- **Rotation.** To rotate the password, rebuild with the new value. Already-initialised boards are not changed by reflashing (the default is one-shot). Use `wifi-kimex-default confirm` or `usb_wifi_group_install.py` per board.

Tests (synthetic dummy password only): `tools/test_factory_wifi_default.py`, `tests/host/test_wifi_failover_policy.cpp`.
