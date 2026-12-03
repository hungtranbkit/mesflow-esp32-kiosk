# Software release audit of `main` @ `4c86ea6` + Dell Linux bench runbook

**Scope:** software audit only, 2026-12-03. **No hardware acceptance is claimed.** No flash, OTA, reset, credential or production action was taken. The kiosk is unplugged on purpose; the owner will later connect it to **Dell Linux**, not M910.

The candidate record and the 20-row hardware checklist are in `docs/RELEASE_CANDIDATE_4c86ea6.md` (PR #67). This runbook adapts that checklist to Dell. Row numbers `§5 #n` refer to that file.

## 1. Merged state
| | Commit | Exact head reviewed | Review | CI |
| --- | --- | --- | --- | --- |
| #56 toolchain lock | `3eed191` | | merged by maintainer | green |
| #63 server-switch security (#60/#57/#61) | `33d0bd7` | `4ccc5c8` | independent approval at exact head | 10/10 |
| #64 heartbeat device details v1 | `4c86ea6` | `9854121` | independent approval at exact head | 10/10 against `main` (merge tree `25c776e5`) |
| **`main`** | **`4c86ea6fc9d71e495c3b4ec9ffa8a164fdf80819`** | | | push runs 47058679211 + 47058679121, **10/10** |

Local regression on Dell at `4c86ea6`:
- full CI host and cache replay: **0 failed steps**, including `test_server_switch` 365/365, URL authority 91/91, device details 150/150, OTA policy 78/78, and the firmware harnesses with power cuts at every write;
- CI pytest list: **226 passed**.

One `expectedFailure` is a known limit, P2 below: `test_worst_case_storage_sized_qr_fits_lookup_buffer`.

## 2. Final artifacts (locked toolchain `9be87895…`, bit-reproducible)
The firmware is `5.6.17`, build `20261128.0007.g4c86ea6fc9`, commit `4c86ea6`. Three builds are byte-identical: the Dell build, CI push run 47058679211, and an independent rebuild by the QA/hardware lane.

| Artifact | sha256 |
| --- | --- |
| `app.bin` (1,526,576 B, 45.7 % of the 3,342,336 B slot) | `c8d7ea01862d36f170ca03f175ad8f2af5e67a18d0e2377945a72093029f17ce` |
| app ELF | `8af8651e04f3433937a1bf3205579035c41a6120a2b8a8047f7e47e6e0ac8037` |
| OTA zip `esp-kiosk-5.6.17+20261128.0007.g4c86ea6fc9.ota.zip` | `74b7dcabb2deb20f76817674815f859487f5cd493d4cd65c948ead4fc5d13d31` |
| legacy OTA zip (gm65uart1) | `a0562d47bb05fe9275e0f4f698114d549f5125813b75ddcb1162d143e32be2ec` |
| serial app-only `es3c28p-n16r8-m910-hugeapp-serial` | `0bfbb393957bd9f9b0f7b76f5b31d7854efc4769cee6a593ba0877e06736162a` |

**Manifest validation:** `tools/verify_ota_release.py` → `RELEASE_VERIFY PASS`. An independent byte-level check also passed:
- `release.json` and the manifest both name commit `4c86ea6`, and the `build_id` carries the commit;
- the zip holds exactly 3 entries;
- the app's sha256 and size match its bytes;
- the image header is ESP32‑S3, and the app_desc ELF sha matches;
- every manifest profile field equals `profiles/es3c28p-n16r8-m910-gm65uart1.json`, including partition table `1d9cca96…`, FQBN and slot;
- the strings `5.6.17`, the build id and the profile id are embedded.

`app_desc.version` and `project_name` are the Arduino core's ESP-IDF lib-builder values (`ee57070`, `arduino-lib-builder`), as on every earlier build. Firmware identity is the embedded firmware strings.

**Preserved:**
- Dell: `~/workspace/task-artifacts/fw-release-4c86ea6/dist`, with `SHA256SUMS` (re-verified OK);
- CI: artifacts `esp-ota-release` and `esp-serial-app` for run 47058679211, until 2027‑03‑03.

## 3. Release blockers: genuine P0/P1 vs backlog
Priorities apply **to this candidate's release**. Code facts are from `main` @ `4c86ea6`.

### P0: blocks any install of this candidate
| Item | State |
| --- | --- |
| **Hardware acceptance: G1 → G4** (`RELEASE_CANDIDATE_4c86ea6.md` §4) | not started. Needs the owner prerequisites in §5 below and an explicit go. |
| **Device identity verified before any action** (§4.2) | procedure below. Required on every attach. |
| **#51 background catalog job never ran on hardware** | `fd1ca05` moved the catalog refresh into its own FreeRTOS task. It is in this candidate but has had **no** hardware run, because the post-#51 DEV step was superseded. It is the largest untested runtime change. G1/G3 must record `catalog-debug` `job_*`, `main_loop_gap_max_ms` and heap. |

### P1: must be decided before production (not before the bench)
| Item | Why P1 |
| --- | --- |
| **Field kiosks still run firmware with #60/#57** (`g6724e1e357` on the production test kiosk) | The fix exists only in this candidate. The current mitigation is operational: the Agent was cleared while on production. Do not do any further server switch on old firmware. |
| **#52 follow-ups to #51** (draft) | In this candidate: a DNS admission collision with a heartbeat lookup fails the whole background refresh (the stale cache stays, no data loss). The job checks the heap only at start. G3 must show refreshes succeed and the heap floor holds; if they don't, #52 becomes P0. |
| **Exposed kiosk credential handling** (#60 class) | an owner/admin decision, handled privately. Unchanged. |
| **#62 release gating** | `main` is unprotected, CI is advisory, and there is no artifact attestation. Process risk; owner decision. Reproducibility (§2) is the current mitigation. |
| **Backend token enforcement** (mesflow#69) | deploy gate is the fleet token check (owner). |

### P2 / backlog: not a release blocker
| Item | Assessment |
| --- | --- |
| **#66** supplied `kiosk_token` saved non-atomically with its label | Traced in the code: `saveCurrentCredential` writes `token`, then `token_srv`. A power cut between the two is **fail-closed at boot**: the label no longer matches `SERVER_BASE`, so the token is kept but not used. The residual: if the previous label named server T, a *later* switch to T would treat the slot as T's credential (`mesflow_server_switch.h` plan, the `sameServer(stored.tokenServer, newServer)` branch). That needs all of: a label mismatch, a power cut in a millisecond window during **attended** provisioning, and a later switch to exactly T. **Mitigation:** after any provisioning, read `/api/device/info` (`configured: true`) and health before leaving the kiosk; never cut power during provisioning. Fix scheduled after acceptance. |
| **QR length limits** (two; expectedFailure + #69) | 1. **Online lookup:** `lookupQr` `char encoded[256]` holds at most **255 percent-encoded characters**. 2. **Stored copies:** the runtime selection, session/offline records and cache entries are `char[96]` with a truncating copy. A QR of **≥ 96 raw bytes** still looks up online but is **silently cut to 95 bytes** in START/FINISH and offline sync (#69). The DEV maximum is 74 B / 110 encoded. **P1 rule:** any production operation/employee QR with **encoded length ≥ 256 OR raw length ≥ 96 bytes** (unreserved `A-Za-z0-9-._~` = 1, any other byte = 3). The read-only census is section 8 of `scripts/preflight/kiosk_trust_20261203.sql` (mesflow PR #78: `encoded_ge_256`, `raw_ge_96`), run by a production admin before the .399 deploy (owner gate). **UNVERIFIED** until then. |
| #65 (contract proposal) | superseded by #64's flat v1 contract; close at the maintainer's discretion. |
| #60 | fixed by #63 (`33d0bd7`); close after G1 at the maintainer's discretion. |
| #28/#30/#31/#33–#37 (pilot acceptance tracker) | hardware acceptance items, tracked there; none is a code defect in this candidate. |
| #25, #16 (open PRs), #53 (post-soak docs, superseded by #67) | not in this candidate. |
| Firmware signing / secure boot | not provided; integrity relies on TLS plus the Agent SHA‑256. |

## 4. Dell Linux bench runbook
**Hard rules** (each one stops the bench if broken):
- **Flashing:** never run `scripts/auto-flash.sh`, `scripts/flash.sh`, `esptool` or `arduino-cli upload`, nor any write to the device, before the **explicit written go** that names the device's identity (§4.2) and the image sha256.
- **Credentials:** no production credential on the bench board. If the attached board turns out to be the **production test kiosk** (it holds a production credential), only §4.1–§4.3 apply (read-only identification and health). It is not a test bench, and §4.4 onward is forbidden on it.
- **Evidence handling:** keep evidence in `~/workspace/task-artifacts/dell-bench-<date>/`, mode `0700` (never under `/tmp`: the quota on Dell fills up). Never put tokens, Wi‑Fi passwords, full MAC, UUID or SSID into GitHub; use the last 3 MAC octets at most.

### 4.1 Before plugging in (Dell, read-only)
- **ModemManager is active on Dell** (1.25.x). It may probe a new `ttyACM` port. Check right after the attach with `mmcli -L`: there should be no modem. If it probes the port, the owner adds a udev rule (sudo) so ModemManager ignores the device, or stops ModemManager for the bench. Example rule: `/etc/udev/rules.d/99-esp-bench.rules`: `ATTRS{idVendor}=="303a", ENV{ID_MM_DEVICE_IGNORE}="1"`.
- **Dell has no per-port-power USB hub** (`lsusb`: root hubs only) and no `uhubctl`. Power-cut rows need the owner-provided PPPS hub or relay (`RELEASE_CANDIDATE_4c86ea6.md` §5 setup).
- Record the baseline:
  ```bash
  OUT=~/workspace/task-artifacts/dell-bench-$(date +%Y%m%d); mkdir -p "$OUT"; chmod 700 "$OUT"
  ls -l /dev/serial/by-id/ 2>&1 | tee "$OUT/00-before.txt"
  ```

### 4.2 USB identification without opening the port
The board's console is the ESP32‑S3 **USB Serial/JTAG** (`HWCDC`, `CDCOnBoot=cdc`). It enumerates as **`303a:1001`**, and its USB serial string is the chip's **MAC**. Read it from udev; **do not open the tty** for identification.
```bash
ls -l /dev/serial/by-id/ | tee "$OUT/01-by-id.txt"          # expect exactly ONE usb-Espressif_USB_JTAG_serial_debug_unit_<MAC>-if00
P=$(readlink -f /dev/serial/by-id/usb-Espressif_*-if00)       # refuse if 0 or >1 match
udevadm info -q property -n "$P" | grep -E '^ID_(VENDOR_ID|MODEL_ID|SERIAL_SHORT|PATH)=' | tee "$OUT/02-udev.txt"
```
**Stop** unless all of the following hold:
1. exactly one `303a:1001` device is present;
2. `ID_SERIAL_SHORT` (the MAC) equals the **expected device's** MAC from the owner's private device register;
3. the board is classified **spare (DEV only)** or **production test kiosk (read-only only)**.

Use the `/dev/serial/by-id/...` path, never a bare `ttyACM0`.

### 4.3 Network identity and health (read-only, over Wi‑Fi)
Once the board is on the bench Wi‑Fi:
```bash
IP=<kiosk IP from the DHCP lease or the LCD>
curl -s -m 10 "http://$IP/api/device/info"   | jq '{mac,device_uuid,firmware,server_url,station_code,configured}' > "$OUT/03-info.json"
curl -s -m 10 "http://$IP/api/device/health" > "$OUT/03-health.json"
```
**Stop** unless:
- `mac` equals the udev `ID_SERIAL_SHORT` (same physical board);
- `server_url` is the expected **DEV/bench** server, never production, for any test beyond read-only;
- `firmware` is recorded;
- `boot_count` is recorded (reused in every later step to detect an unintended reset).

`/api/device/info` exists on the fielded firmware and on this candidate. `maintenance` must be `false`; don't enter maintenance mode.

### 4.4 Serial console (only for power-cut rows, after the go)
On the USB Serial/JTAG, **DTR=0 with RTS=1 resets the chip**. Common tools pass through that state: pyserial applies `dtr` and `rts` one after the other on open, so even `dtr=False; rts=False` can reset the board. `arduino-cli monitor`, `screen` and `esptool` can as well.
- **Open the port** only with a raw `os.open(O_RDONLY|O_NOCTTY)` plus `termios`, with `HUPCL` cleared, and **never set the modem lines**.
- **Use the hardware lane's Dell tool** `usb_console_dell.py`, which does this (QA artifacts `esp-catalog-wdt-20261202/`, alongside the udev-only probe `dell_usb_probe.sh`). Don't write an ad-hoc reader.
- **Never type into the console.** On this firmware it runs `reboot`, `clear-token` and `factory-reset` **without a confirm**, and any `WF|…` line is processed as a **real scan**. Send only the tool's allow-listed read-only commands.

After the first attach, re-read `boot_count` (§4.3). If it changed, the attach reset the board: record it and stop using serial for observation.

### 4.5 Bench power-cut and recovery (spare DEV board only, after G1 go)
Run `RELEASE_CANDIDATE_4c86ea6.md` §5, rows 1–9 and 11–20, with these Dell specifics:
- **Install:** only by the approved path named in the go, and only of the image whose sha256 equals §2 (`sha256sum` the file immediately before).
- **Before the install:** take a **full-flash backup** with `esptool read_flash 0 0x1000000`, which enters the bootloader, i.e. a reset. It is permitted only after the go. Store it `0600` in `$OUT`, never in git; it contains credentials. Confirm the board's partition table equals `1d9cca96…` from the backup *before* any install. On a mismatch, stop: the OTA package is not for this board.
- **Cut timing:** on a `[CRED]` / `[SWITCH]` line seen by §4.4, the controller script cuts the PPPS port (`uhubctl -a off -p <port>`), waits 3 s, then turns it back on. Log the offset.
- **After every cut:** record `boot_count`, `reset_reason`, `server_url`, `bound`, `server_switch_recovery`, `server_switch_fail_closed`, `data_origin`, `data_origin_quarantined`, `ota_agent_origin` (health) and `configured` (`/api/device/info`).
  - Health does **not** expose the spare credential slot, nor any token. Prove the spare survived by the round trip: switch back to the other server, then expect `bound: true` there with no re-enrollment.
- **Expected:** exactly the old or exactly the new state. If recovery reports `RECOVERY_REQUIRED`, or `fail_closed=true` persists after one more boot: **stop**. Do not retry the switch or touch NVS. Capture health and the serial log, and report.

### 4.6 Rollback (bench)
1. Precondition: `server_switch_recovery` is `NONE` or `COMPLETED`, with no pending journal. The journal is forward-only, and the previous firmware ignores it. If a journal is pending, do not roll back; boot the candidate until recovery completes.
2. Preferred path: the **rehearsed Agent OTA rollback** on DEV, to the last soaked build `g6724e1e357` (zip `b2192880…` / app `549fe1fd…`, `RELEASE_BASELINE_20261202.md`). That build still has #60/#57: never switch servers on it.
3. Fallback, on the spare board only: restore the §4.5 full-flash backup with `esptool write_flash`. This needs its own explicit go, because it rewrites NVS to the backed-up state.
4. Verify §4.3 identity and health afterwards: same MAC, the expected build, READY, heartbeat 200, queues 0.

### 4.7 24 h DEV soak (G3, after the G2 go)
- **Monitoring:** poll read-only health over Wi‑Fi once a minute from Dell. Do not attach serial unless needed, which avoids line-state resets.
  ```bash
  while sleep 60; do printf '%s ' "$(date -u +%FT%TZ)"; curl -s -m 10 "http://$IP/api/device/health" | jq -c '{b:.device.firmware_build,boot:.device.boot_count,up:.device.uptime_seconds,reset:.device.reset_reason,streak:.device.abnormal_reset_streak,ui:.mes.ui_state,hb:.network.heartbeat_last_http_status,q:.mes.offline_queue,tq:.mes.telemetry_queue,fc:.network.server_switch_fail_closed,heap:.memory.heap_min_free,gap:.hardware.main_loop_gap_max_ms}'; done >> "$OUT/soak.jsonl"
  ```
  The paths match `4c86ea6` (heap `.memory.heap_min_free`, loop gap `.hardware.main_loop_gap_max_ms`); still check the first sample for nulls before starting.
- Every 6 h, also save `/api/device/catalog-debug` (`job_*`, last result).
- **Pass:**
  - `boot_count` is constant and no `reset_reason` is PANIC/WDT/BROWNOUT;
  - heartbeats ≥ 99 % at 200;
  - `fail_closed=false` throughout;
  - queues drain to 0;
  - every catalog refresh succeeds (or fails cleanly with the stale cache kept);
  - `main_loop_gap_max_ms` stays well under the 40 s WDT (#51's goal);
  - the heap trend is flat.
- An interrupted soak is **NOT COMPLETE**; restart the 24 h.

## 5. Owner prerequisites (nothing proceeds without them)
1. Which board will be attached to Dell, plus its expected MAC (private register). If it is the production test kiosk, the bench needs a different, spare board.
2. A PPPS USB hub or relay for the power-cut rows.
3. DEV approval of the bench kiosk, plus a credential from bench server B (#67).
4. The ModemManager decision on Dell (udev ignore rule or stop it), applied by the owner.
5. A written go naming the device identity and image sha256: **G1** (bench), then **G2** (soak), then **G4** (production).
6. Optional: DEV advertising an Agent over HTTPS, for rows 16–17 on hardware.
