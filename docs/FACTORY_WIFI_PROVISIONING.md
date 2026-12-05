# Factory Wi-Fi provisioning (4 Kimex networks)

The firmware has 8 Wi-Fi slots (see `esp/mesflow_wifi_failover_policy.h`). Slots 4–7 carry the public factory SSID labels `KIMEXVN-OFFICE`, `KIMEX VN`, `Kimex - Viet Nam` and `KIMEX-FACTORY`. They start **without a password** and are never joined until one is provisioned locally. No Wi-Fi password exists in source, in the build or in `app.bin`.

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
