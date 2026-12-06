# v5.6.20 - Default network "mesflow" for private internal builds (QA candidate, not released)

- Based on 5.6.19 (PR #83, keypad grid test); every 5.6.19 behaviour is kept.
- **Public / CI / OTA builds: no functional change.** They contain no Wi-Fi password, and a fresh device still opens the setup portal.
- **Private internal build only** (`MESFLOW_INTERNAL_WIFI_DEFAULT=1`, password from the git-ignored `esp/wifi_defaults.local.h`): if the NVS has **never** held Wi-Fi (no `wifi_ssid` key, i.e. the first boot after a fresh/erased flash), the primary slot is seeded with SSID `mesflow` + that password and stored. The kiosk then connects without per-device setup.
- **Never overwritten:** stored Wi-Fi (including a wrong password or an absent AP), OTA/reboot, legacy 3-slot NVS, pairing/token, device ID, server, calibration, queue. `clear-wifi`, `clear-config` and `factory-reset` store an empty primary, so the default never returns after an intentional clear. Manual edits (portal, USB `wifi-set`) work as before.
- Build: `--private-usb-profile <A/B profile>` (fresh USB flash) or `--serial-profile <huge_app profile>`. Both are refused in OTA mode and in CI. `verify_ota_release.py` and `make_legacy_ota_zip.py` refuse a private binary.
