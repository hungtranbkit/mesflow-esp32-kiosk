# Release candidate `5.6.17+20261128.0007.g4c86ea6fc9`: NOT accepted

**Status:** a built and reproducible **candidate only**. It is **not** installable on any kiosk until every gate in §4 is signed off. No flash, OTA, Agent publication or production action has been taken.

## 1. Source
| | |
| --- | --- |
| Commit | `4c86ea6fc9d71e495c3b4ec9ffa8a164fdf80819` (`main`, merge of #64) |
| Version / build id | `5.6.17` / `20261128.0007.g4c86ea6fc9` |
| Contents beyond the last candidate line (`fd1ca05`) | #56 toolchain lock (`3eed191`) · #63 server-switch security fixes for #60/#57 (`33d0bd7`, head `4ccc5c8`) · #64 heartbeat device details v1 (`4c86ea6`, head `9854121`) |
| Reviews | #63 and #64 were independently approved at their exact heads (PR comments 7370120662 / 7370121225). #64 had fresh CI against `main` before it was merged. |
| Follow-up, not included | #66 (supplied-token save not journalled; pre-existing) |

## 2. Artifacts (locked toolchain, bit-reproducible)
Toolchain: `TOOLCHAIN_LOCK_SHA256=9be8789537755685deab77aad684bf186570606bdcb12eb21843033822df0f30`. It pins arduino-cli 1.5.1, esp32 core 3.3.11, ArduinoJson 7.4.3, Adafruit GFX 1.12.6, ILI9341 1.6.3, BusIO 1.17.4 and GFX Library for Arduino 1.7.0. `SOURCE_DATE_EPOCH=1796283109`.

| Artifact | Size | sha256 | Dell (`build-ota-release.sh`) | CI push run 47058679211 |
| --- | --- | --- | --- | --- |
| `es3c28p-n16r8-m910-gm65uart1/app.bin` | 1,526,576 | `c8d7ea01862d36f170ca03f175ad8f2af5e67a18d0e2377945a72093029f17ce` | ✅ | ✅ identical |
| app ELF | | `8af8651e04f3433937a1bf3205579035c41a6120a2b8a8047f7e47e6e0ac8037` | ✅ | ✅ identical |
| `esp-kiosk-5.6.17+20261128.0007.g4c86ea6fc9.ota.zip` | | `74b7dcabb2deb20f76817674815f859487f5cd493d4cd65c948ead4fc5d13d31` | ✅ `RELEASE_VERIFY PASS` | ✅ identical, `RELEASE_VERIFY PASS` |
| legacy OTA zip (gm65uart1) | | `a0562d47bb05fe9275e0f4f698114d549f5125813b75ddcb1162d143e32be2ec` | ✅ | ✅ identical |
| serial app-only `es3c28p-n16r8-m910-hugeapp-serial` | 1,526,560 | `0bfbb393957bd9f9b0f7b76f5b31d7854efc4769cee6a593ba0877e06736162a` | ✅ | ✅ identical |

Manifest details:
- profile `es3c28p-n16r8-m910-gm65uart1`;
- partition table sha256 `1d9cca96de0fe07ad7fc0648b9878ddecd9ce565e38b589ad20fea698ed4c80c`;
- OTA slot 3,342,336 B, with the app using 45 %;
- bootloader requirement `esp32s3-arduino-3.3.11-rollback-enabled`.

CI also uploaded the artifacts `esp-ota-release` and `esp-serial-app` for run 47058679211 (they expire 2027‑03‑03).

**Before any install:** recompute the sha256 of the exact file to be flashed and compare it with this table. Do not install on a mismatch.

## 3. Behaviour changes to know before testing
- **First boot after upgrade:**
  - the data origin is unknown, so the catalog cache is dropped once and refetched; sessions and the event journal are kept;
  - a stored **public `http://`** server URL is migrated once to `https://` on the same host, keeping credentials, queue and Agent. A MESFLOW-sourced Agent stays inert until the server advertises it again.
- **HTTPS only:**
  - every request to a public host must be HTTPS, and no request follows a redirect;
  - plain `http://` is allowed only for loopback, RFC1918, link-local and `*.local` addresses.
- **Server switch** (maintenance `/maintenance/api-url`): the response is one of the following.

  | HTTP | Outcome | Meaning |
  | --- | --- | --- |
  | 200 | `APPLIED` | The switch is applied. |
  | 409 | `REFUSED` | Refused: unsent events, an in-flight catalog/OTA job, a third-server spare, or a bad Agent pairing. |
  | 500 | `NOT_COMMITTED` | Nothing changed. |
  | 503 | `PENDING_REBOOT` | Committed; the kiosk reboots to finish. |
  | 503 | `RECOVERED_PREVIOUS_SWITCH` | An earlier switch was completed; this request was not applied; the kiosk reboots. |
  | 503 | `RECOVERY_REQUIRED` | The kiosk is fail-closed. |
  | 503 | `REBOOT_REQUIRED` | Reboot needed. |

  Rollback scripts must treat every 503 as "read health after the reboot", never as success.
- **Heartbeat:**
  - it carries the `device_details_version: 1` fields;
  - the body buffer is 2560 B, about 1 KB more transient internal RAM per heartbeat;
  - the clock is set only from an HTTPS heartbeat (NTP otherwise).
- **New health fields** under `network`: `data_origin`, `data_origin_quarantined`, `server_switch_recovery`, `server_switch_fail_closed`, `ota_agent_origin`.

## 4. Gates (in order; each needs written evidence and a sign-off)
| # | Gate | Owner | Evidence |
| --- | --- | --- | --- |
| G1 | Spare-board power-cut proof (§5): **every** row passes | hardware lane | §5 table filled in, serial logs, health JSON |
| G2 | Owner's written go for a DEV soak of this exact sha256 | owner | message / PR comment |
| G3 | 24 h DEV soak (§6), passed | hardware lane | soak log |
| G4 | Owner's written go for any production kiosk | owner | message / PR comment |

The production kiosk is **not** a test bench. G1 runs on a **spare** ES3C28P‑N16R8 that is **only** on DEV servers.

## 5. Hardware test evidence checklist (spare ES3C28P-N16R8, DEV only)
**Setup** (as adjusted in the hardware-lane review of #67):
- a spare board on USB serial;
- a switchable power source driven by a script that cuts power **on a serial log marker**, either:
  - a per-port-power (PPPS) USB hub driven by `uhubctl`, with cut latency of tens to hundreds of ms, so short windows are sampled randomly (row 5); or
  - a microcontroller-driven relay, for sub-20 ms cuts;
- **Server A:** DEV (`https`).
- **Server B:** a Dell-published **RFC1918 `http://` bench instance**. The candidate allows plain http only for private hosts. B also carries the 302 proxy for row 15 and runs the mesflow#73 backend for row 20.

**Owner prerequisites for G1:**
- the spare ES3C28P‑N16R8;
- a PPPS hub or relay;
- DEV approval of the bench kiosk, plus a kiosk credential issued by server B.

**Record for every row:**
- UTC time;
- the sha256 of the flashed image;
- the serial log from boot to the next stable `READY`;
- `GET /api/device/health` before and after;
- the HTTP status and body of any maintenance call.

**Never record:** tokens, Wi‑Fi passwords, or device secrets. The health JSON contains none of these; scrub any log line that does.

### 5a. Install and first boot
| # | Step | Expected | Pass |
| --- | --- | --- | --- |
| 1 | Flash the candidate on the bench board, which runs an older 5.6.x bound to DEV A | boots to READY; `server_switch_recovery=NONE`, `server_switch_fail_closed=false` | ☐ |
| 2 | First boot: catalog | catalog refetched from A; `data_origin` = A; sessions and events kept | ☐ |
| 3 | Older firmware with a stored public `http://` URL for A (seeded before the upgrade) | after boot the URL is `https://` on the same host, still bound, queue unchanged, no plain‑HTTP request on the wire | ☐ |

### 5b. Power cut during a server switch (A → B with B's credential in the spare slot, and back)
Cut at each marker, boot, then read health. **Expected for every row:**
- the durable state is exactly the old one or exactly the new one;
- `server_switch_fail_closed=false` after boot;
- both credentials are still present, each with its own server;
- no catalog, session or telemetry data of the old server is live under the new one.

| # | Cut at | Expected after boot | Pass |
| --- | --- | --- | --- |
| 4 | before the journal write (`[CRED] server … ->` logged) | old state, `server_switch_recovery=NONE` | ☐ |
| 5 | **during** the ~3.1 KB journal blob write: cut at a **randomized offset of 0–300 ms** after the `[CRED]` line, **×20**, logging each offset (with a µC relay instead, 0–20 ms ×10) | old OR new, never a mix; never `CORRUPT` unless the flash itself is damaged; the offset distribution must include cuts before and after the `[SWITCH] … gen=` line | ☐ |
| 6 | after the journal and before the purge | new state, `server_switch_recovery=COMPLETED` | ☐ |
| 7 | during the purge (LittleFS renames/removes) | new state; files only in their old or quarantined place (`*.prev_origin.*`), never truncated | ☐ |
| 8 | during the key apply (cut between `[SWITCH]` progress lines) | new state, `COMPLETED` | ☐ |
| 9 | after the apply, before the journal is removed | new state, `COMPLETED` | ☐ |
| 10 | dead storage simulation is NOT feasible on hardware | n/a; covered by the host fault-injection tests | – |

### 5c. Re-apply and status truthfulness
| # | Step | Expected | Pass |
| --- | --- | --- | --- |
| 11 | During row 8's next boot loop, interrupt boot recovery (power cut during the replay), then POST api-url | `503 RECOVERED_PREVIOUS_SWITCH` with `request_applied:false`, reboot; after boot a re-POST gives 200 | ☐ |
| 12 | POST api-url with unsent offline events present | `409 REFUSED`, nothing changed | ☐ |
| 13 | POST api-url with a public `http://` URL | `400`, nothing changed | ☐ |
| 14 | POST api-url to an `https://` same‑host URL with an explicit wrong port for the Agent | `409 REFUSED` | ☐ |

### 5d. Transport and Agent
| # | Step | Expected | Pass |
| --- | --- | --- | --- |
| 15 | The DEV server answers a heartbeat with a 302 to a bench sink | request failed; **the sink receives nothing** | ☐ |
| 16 | A stale manual Agent (another host) while the server advertises its own over HTTPS | the advertised Agent is adopted; `ota_agent_origin` = server | ☐ |
| 17 | Power cut during Agent adoption (4 NVS writes) | after boot the old Agent is never effective for the new origin; the new one is effective only with its origin | ☐ |

Rows 16–17 need DEV to **advertise an Agent over HTTPS** with a certificate chained to the compiled root (GTS). That is a DEV configuration change for the owner/backend. Without it, rows 16–17 are marked **host-test only** and covered by `tools/test_ota_agent_adoption_firmware.py`, which cuts power at every write for 5 stored states. Record which applies.

### 5e. Resources and heartbeat details
| # | Step | Expected | Pass |
| --- | --- | --- | --- |
| 18 | NVS free space before and after 20 switches. The firmware has no NVS statistics output, so read the **NVS partition with `esptool read_flash`** on the spare board, then count free entries offline (e.g. ESP-IDF `nvs_partition_tool` / `nvs_tool.py`). Never run this on the production kiosk; the dump contains credentials, so delete it after counting. | margin stays ≥ 25 % (record the numbers only) | ☐ |
| 19 | Heartbeat during a long worker/operation session (longest names) | no `JSON qua lon`; `min_free_heap` and `largest_free_block` recorded; no low-memory deferral spike vs the 5.6.17 baseline | ☐ |
| 20 | Backend kiosk management (mesflow#73) | SSID, RSSI, IP, MAC (vs USB-proven), UUID, firmware/build, server origin, uptime, boot count, reset reason and last heartbeat shown, labelled device-reported | ☐ |

**G1 sign-off:** rows 1–9 and 11–20 pass. Signed by: hardware lane ______ · date ______ · flashed sha256 ______

## 6. DEV soak (G3, after G2)
Run for 24 h on DEV with normal scanning load.

**Pass requires all of:**
- no unexpected reboot (`boot_count` stable, `reset_reason` not PANIC/WDT/BROWNOUT);
- heartbeats ≥ 99 % successful;
- `server_switch_fail_closed=false` throughout;
- telemetry and offline queues drain to 0;
- `min_free_heap` trend flat.

**Rollback:** reinstall the previous accepted image through the approved path, then check health. The switch journal is forward-compatible only, so record `server_switch_recovery` before a rollback.

## 7. Not covered by this candidate
- Firmware signing / secure boot. Integrity relies on verified TLS plus the Agent-supplied SHA‑256.
- #66.
- Backend token enforcement rollout (backend lane, observe-then-enforce).
