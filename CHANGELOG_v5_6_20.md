# v5.6.20 - Kimex factory Wi-Fi default for private internal builds + same-SSID strongest AP / roaming (QA candidate, not released)

- Based on 5.6.19 (PR #83, keypad grid test); every 5.6.19 behaviour is kept.
- **Public / CI / OTA builds: no functional change.** They contain no Wi-Fi password, and a fresh device still opens the setup portal.
- **Private internal build only** (`MESFLOW_INTERNAL_WIFI_DEFAULT=1`, password only in the git-ignored `esp/wifi_defaults.local.h`): if the NVS has **never** held Wi-Fi (no `wifi_ssid` key, i.e. the first boot after a fresh/erased flash), the 4 Kimex SSID slots (`KIMEXVN-OFFICE`, `KIMEX VN`, `Kimex - Viet Nam`, `KIMEX-FACTORY`) get the shared password and are stored. The primary slot stays empty. The kiosk then connects through the existing multi-SSID selection without per-device setup. (Admin correction, 2026-12-06: this replaces the earlier mesflow-only seed, which was never built with a real secret.)
- **Never overwritten:** stored Wi-Fi (including a wrong password or an absent AP), OTA/reboot, legacy 3-slot NVS, pairing/token, device ID, server, calibration, queue. `clear-wifi`, `clear-config` and `factory-reset` store an empty primary, so the default never returns after an intentional clear. Manual edits (portal, USB `wifi-set`) work as before.
- Build: `--private-usb-profile <A/B profile>` (fresh USB flash) or `--serial-profile <huge_app profile>`. Both are refused in OTA mode and in CI. `verify_ota_release.py` and `make_legacy_ota_zip.py` refuse a private binary.

## Same-SSID AP selection and conservative roaming (build 20261206.0002)
Audit: Arduino-ESP32 3.3.11 / ESP-IDF 5.5.5. Arduino starts the station with `WIFI_FAST_SCAN`, which joins the first AP of the SSID it hears, not the strongest. Every station start now goes through `wifiStartStation()`. It sets native IDF options, and the driver keeps them for its own auto-reconnect:
- `WIFI_ALL_CHANNEL_SCAN` and `WIFI_CONNECT_AP_BY_SIGNAL`: join the strongest compatible 2.4 GHz AP of the configured SSID;
- `failure_retry_cnt = 2`: when auth or association fails, move to the next AP;
- no BSSID pin, no NVS write.

Roaming while connected (`esp/mesflow_wifi_roam_policy.h`):
- **Trigger:** RSSI below −75 dBm for 30 s continuously. A stronger sample or a sampling gap restarts the window, so a fluctuating RSSI never triggers it.
- **Scan:** one async scan, at most every 120 s.
- **Switch:** only to an AP of the **same SSID** with a compatible auth mode that is ≥15 dB stronger; at most one proactive switch per 120 s. The reconnect is unpinned; the driver picks the strongest AP.
- **Only when idle:** READY, no pending transaction, no queued offline event, no scanner bytes, no operator action in the last 1.5 s, no catalog job, no OTA.
- **Real disconnect:** never held by the cooldown. The driver auto-reconnect plus the existing bounded reconnect (20 s interval, 45 s slot switch) are unchanged.
- **DHCP failure** (associated but no IP on 2 consecutive reconnect checks): one async scan, then **one** attempt pinned to the strongest *other* AP of the SSID. The next reconnect check starts unpinned again.

Unchanged: NVS, credentials, slots, identity, token, calibration and the offline queue. The new code has no NVS or queue access. Thresholds are proposals to tune on hardware.

## Build 20261206.0003
The private default now seeds the 4 Kimex SSIDs instead of a primary `mesflow`. Public binaries are unaffected because the seed code is compiled out.
