# Deployment manifest: M910 DEV `:39:6C` → `20261128.0007.gfd1ca0575b` (PR #51, #50 background catalog)

Status: **SUSPENDED (2026-12-03 09:0x ICT).** On owner direction the kiosk was switched to production (`https://mesflow.net:443`, station LASER-01) for QR testing. The 24 h soak of `g6724e1e357` was **INTERRUPTED at 11.57 h** (PASS_SO_FAR, never judged; evidence `soak-final-INTERRUPTED.txt`), so G1 can no longer pass.
This plan resumes only after:
- the kiosk returns to DEV (`prod_switch_rollback.sh`, with a **matching DEV server + DEV Agent pair**);
- a **new** 24 h soak passes;
- the user authorizes in writing.

**Security note:** the DEV → production switch exposed defect #60 (the previous server's OTA Agent receives the new server's kiosk token). The binaries below all contain it; the fix is draft #61. On the return switch, the request must carry the DEV Agent together with the DEV server, and nothing else.
Nothing in this file has been executed. QA verified it read-only on 2026-12-03 between 08:15 and 08:35 ICT.

Deploy only when **all** of the following hold:
- the 24 h soak of `g6724e1e357` has ended (2026-12-03 21:27:40 ICT) and passes §3 of `POST_SOAK_SEQUENCE_M910_DEV.md`;
- the user/owner has explicitly authorized this OTA;
- the time is inside the 06:00–22:00 ICT window.

This applies to DEV only; it is not production. #52 is **not** part of this deployment.

## 1. Target (DEV identity, read 2026-12-03 08:17 ICT)

| Field | Value |
| --- | --- |
| Device | `ESP32-KIOSK-001`, MAC `84:C7:BB:79:39:6C` (M910 DEV kiosk) |
| Server | `https://dev.mesflow.net` (DEV app `mesflow-dev-app`, DB `mesflow_snapshot_dev_20261201`) |
| Network | SSID `panda`, IP `192.168.1.254`, RSSI −48 dBm; health `http://192.168.1.254:17892/api/device/health`, reached via `ssh m910-internet` |
| Installed now | `20261128.0007.g6724e1e357`, app `549fe1fd…3760`, boot 68, reset `SW`, streak 0, safe_mode false |
| Watch values | heap_min_free 79,156 B; main stack high-water 2,296 B; loop gap since boot 24,943 ms (boot catalog block from #50) |

## 2. Binaries: deploy exactly one, identified by app sha256

All files are on Dell under `~/workspace/task-artifacts/esp-catalog-wdt-20261202/`. QA re-hashed every one of them at 08:2x and confirmed `RELEASE_VERIFY PASS` and the embedded `MESFLOW_FW_IDENTITY`.

| Role | File | Zip sha256 | App sha256 (gm65uart1) | App size | Libraries |
| --- | --- | --- | --- | --- | --- |
| **DEPLOY** | `esp-kiosk-5.6.17+20261128.0007.gfd1ca0575b.ota.zip` (staged app: `stage-fd1ca05/es3c28p-n16r8-m910-gm65uart1/app.bin`, byte-identical) | `a143cf954ef73deda49878587cb34a0f2e0552399366d9250da76970f5c31ca2` | `31b2dc6a77801913637f84547f0fe34690a46f9999f7526a59c5993b4661eb2a` | 1,519,488 | Dell: ArduinoJson 7.4.3, GFX 1.12.6, ILI9341 1.6.3, BusIO 1.17.4 |
| **ROLLBACK** (soaked) | `esp-kiosk-5.6.17+20261128.0007.g6724e1e357.ota.zip` | `b21928800ae3cfcd20640e2b95a0aff382dd458f7b16c3b12682d1d13fbd09ec` | `549fe1fd534a96b0b1ea5187ea1e5f65cdb0630c74373004a72255b458633760` | 1,514,464 | Dell, same set |
| FALLBACK (previous) | `esp-kiosk-5.6.17+20261128.0007.geaa90418e2.ota.zip` | `c6fd50912e0ebf98b2b07618f985e43fc059e9240178054fa3181957e96287d3` | `7d9ae5e7…` | 1,514,192 | Dell, same set |
| **DO NOT DEPLOY** | hosted CI artifact `esp-ota-release`, run 46991841331 (copy at `~/workspace/task-artifacts/dt7d4c-verify-20261203/artifact-fd1ca05/`) | `a34baef379a170d730dcaec7ba5988c5332aa9d28c0fbf6efcb92a3067829068` | `80ec4bf0a9ee57461d831071b483d2b5ce652c7c607163c90222d8965838860b` | 1,507,152 | CI pin: ArduinoJson 6.21.5, GFX 1.13.0, ILI9341 1.7.0 |

All four share version 5.6.17, config schema 2, profile `es3c28p-n16r8-m910-gm65uart1`, partition table `1d9cca96…c80c` and bootloader requirement `esp32s3-arduino-3.3.11-rollback-enabled`.
- **Same `build_id`, different programs.** The CI and Dell builds of `gfd1ca0575b` differ in their library set. The `fail-json-alloc` guard is present only in the CI binary.
- **Why the Dell build:** it changes one variable (#51) against a soaked rollback partner that was built with the same library set.
- **Known deviation:** library alignment is tracked in #54/#55. The toolchain lock that is being drafted pins this Dell (ArduinoJson 7) set. The owner chooses between ArduinoJson 6 and 7 before any production release.

## 3. Tools (device lane: workspace-5d)

- Runner `~/workspace/task-artifacts/esp-catalog-wdt-20261202/acceptance_post51.py`: `gates` / `deploy --go` / `measure` / `reboots --go` / `rollback --go`. It pins `NEW_APP_SHA = 31b2dc6a…` and `ROLLBACK_APP_SHA = 549fe1fd…`, plus all 4 zip hashes. If the app sha256 that the agent reports for the upload differs, the runner stops **before** the force and leaves the device untouched.
- OTA path: `dev_ota.py` through the DEV OTA agent (`mesflow-dev-ota-agent`, env `~/workspace/mesflow-dev/ota-agent.env`). There is no USB flash in this plan.
- Soak logger: `soak_logger.sh` (PID 3645179, running), log `soak-20261202-212740.tsv`.
- QA §3 checker: `~/workspace/task-artifacts/dt7d4c-verify-20261203/soak_criteria_check.py <tsv>`. It must print `VERDICT PASS` on the final log.
  - **Run it in addition to `gates`:** the `soak_verdict` in `acceptance_post51.py` does not check missing samples, unreachable or heartbeat runs, or the heap floor.
  - The stack high-water value is read directly from `/api/device/health` (≥ 1,024 B).

## 4. Go / no-go

| Gate | GO when |
| --- | --- |
| G1 soak | the final log passes the QA checker (`VERDICT PASS`, window COMPLETE) **and** the `acceptance_post51.py gates` show `GATES PASS` |
| G2 authorization | the user/owner explicitly approves this OTA, with date and time, in writing |
| G3 identity | MAC `84:C7:BB:79:39:6C`, `server_url https://dev.mesflow.net`, build `g6724e1e357`, boot 68 (or the owner explains why it changed) |
| G4 idle | READY, offline queue 0, telemetry queue 0, pending false, USB console free, no catalog job RUNNING |
| G5 binary | the runner reports the uploaded app sha256 = `31b2dc6a…eb2a` (`GATE uploaded_app_sha256 PASS`) |
| G6 people | device lane at the console. For phases A–D, the owner is reachable at the kiosk with the printed labels. |

Any gate not met → **NO-GO**, and the device stays on `g6724e1e357`.

## 5. After the OTA (in order)

1. **Postcheck** (runner): new build `gfd1ca0575b`, boot +1, reset `SW`, streak 0, safe_mode false. The runner rolls back automatically on a hard failure.
2. **Firmware self-check:** the image is marked valid after LittleFS is ready, WiFi has been seen and 60 s of uptime. If WiFi is not seen and the kiosk is READY with no pending transaction, the bootloader **rolls back by itself** after 15 min.
3. **#50 proof** (+5 min, `measure`):
   - `job_state` goes RUNNING → READY → IDLE;
   - `job_applied` +1;
   - the loop gap after the first auto refresh is < 1,000 ms (it was 24,943 ms on `g6724e1e357`);
   - heap_min_free ≥ 60,000 B.
4. **Physical QR:** the 100-scan plan (§6) and then, with owner approval, phases B/C.
5. **New 24 h soak** on `31b2dc6a`, with the same logger and the same §3 criteria.

## 6. 100-scan physical QR plan (transaction-free)

- **Labels:** `docs/acceptance/DEV_TEST_LABELS.html` from `main`, printed at **100 % scale** with each code ≥ 35 mm. QA verified them read-only on 2026-12-03:
  - the file regenerates byte-identically from `tools/acceptance/dev_test_labels.json`;
  - all 11 QR codes decode byte-exact;
  - DEV-synthetic badges only, no personal data. Never scan them on a production kiosk.
- **DEV DB targets** (read-only `SELECT` in a `READ ONLY` transaction at 08:3x):
  - `DEV-00001` and `DEV-00003` exist, are active, and their QR = `WF|EMP|<no>`;
  - ops 3730 (IN_PROGRESS) and 3732 (PLANNED) exist, with 0 open sessions on them;
  - `DEV-99999` and op `999999999` are absent, as the NOT_FOUND labels require.
- **Harness:** `tools/acceptance/scan_session.py` (read-only 1 Hz health; only `source == UART` counts as physical evidence; a boot change aborts the run).
  - Before each run, check the kit's preflight (`PHYSICAL_ACCEPTANCE_M910_DEV.md` §4.0) **with build `20261128.0007.gfd1ca0575b`** in place of the `g6724e1e357` written there.

| Run | Command (`OUT` is private, chmod 700, not in git) | Scans | Content |
| --- | --- | --- | --- |
| R1 | `scan_session.py --phase A --out $OUT/A-run1` | 46 | L1 ×5, L2 ×5, O1 ×3, O2 ×3, N3 ×2, N4 ×2, N5 ×2, N1 ×3, E1 ×10, E3 ×5, E1 double-read ×3 (×2 scans) |
| R2 | `scan_session.py --phase A --out $OUT/A-run2` | 46 | repeat of R1 (repeatability) |
| R3 (**DEV only**: on production N3 → op 3730 would START a session after the badge) | `scan_session.py --phase A2 --out $OUT/A2` | 8 | E1 → N3 ×2, E1 → N2 ×2: negative operation lookup after a badge |
| | **Total** | **100** | no START/FINISH: an operation label is scanned only from READY, or after a badge only when its target does not exist |

**Pass criteria (each run, `acceptance_plan.json`):**
- MISS 0, mismatch 0, DOUBLE_DISPATCH 0, blocked UI 0, SIMULATED 0, suppressed double reads ≤ 2;
- p95 lookup ≤ 2,000 ms and p95 elapsed ≤ 3,000 ms;
- L1/L2 arrive as 70 B, N3 as 65 B; **N3 resolves to op 3730 or NOT_FOUND, never to another op**: mesflow migration 0059 deliberately resolves the printable-ASCII projection of damaged legacy QR, which is live on production;
- no reboot (boot count unchanged), `uart_err` +0.

The operator presses `*` after each badge, as instructed. **Never** scan E1/E3 followed by L1/L2/O1/O2 outside the owner-approved phase B: that STARTS a DEV session.

## 7. Rollback and stop

Stop and roll back to `g6724e1e357` (app `549fe1fd…`; runner `rollback --go`, which pins that sha) on any of the following:
- any MISS, DOUBLE_DISPATCH or REBOOT, or N3 resolving to any op other than 3730;
- a non-`SW` reset, streak ≥ 1, or safe_mode;
- a loop gap ≥ 5,000 ms after the first post-boot refresh;
- `job_overdue`, or RUNNING for more than 4 min;
- heap_min_free < 40,000 B;
- stack < 512 B.

The fallback is `geaa90418e2` (`7d9ae5e7…`). The OTA rollback/forward rehearsal passed on 2026-12-02 (manifest §2b). A USB/full-flash restore is not part of this plan and needs its own authorization.

**WiFi recovery:**
1. The firmware handles outages itself (`maintainConnection()`):
   - it lets ESP-IDF auto-reconnect and issues a non-destructive `WiFi.reconnect()` at intervals, never a `disconnect`;
   - after 45 s it shows OFFLINE and queues scans offline;
   - if fallback networks 2/3 are configured in NVS, it scans and switches to one. The health output does not show whether any are configured; ask the owner.
2. If the new image never sees WiFi, it rolls itself back after 15 min (§5.2).
3. If the kiosk stays OFFLINE on the old image, the owner uses the kiosk's recovery menu → Setup Portal at the kiosk. Cancel restores STA with the stored credentials, with no reboot or config write. Saving new credentials is a config change and needs owner approval.
4. QA and the device lane change **no** network settings. The Phase C offline method is the device lane's, with owner approval.

## 8. Owner dependencies (open)

| # | Who | What | Blocks |
| --- | --- | --- | --- |
| D1 | user/owner | written authorization for the OTA after the soak verdict | the deployment |
| D2 | owner | at the kiosk with the printed labels (≥ 35 mm, N3 dashed border visible) | the 100-scan plan, B, C |
| D3 | owner / backend owner (workspace-ad) | close the stale DEV session **DEV-00002 / op 3950** (open since 2026-12-02 12:30 UTC) | phase B only |
| D4 | backend owner | **no DEV snapshot activation** (`activate-dev-snapshot.sh`) or `mesflow-dev-app` restart during the deploy, the 100-scan plan or the new soak. If a new snapshot is needed, confirm first that DEV-00001/00003 and ops 3730/3732 keep their ids and QR codes. | the validity of all evidence |
| D5 | toolchain-lock owner (workspace-5d) | do not rebuild or replace the staged `31b2dc6a` binary or change `~/Arduino/libraries` before the deployment. The ArduinoJson 6-or-7 choice (#54/#55) is the owner's, before production. | binary identity |
| D6 | maintainer | merge PR #53 (docs only) | nothing on the device |
| D7 | owner | approve the Phase C offline method and the Phase B DEV transactions | B, C |

#52 (`bb66af5`) stays a separate later DEV step, after the `fd1ca05` verdict and with its own soak. Fix its review finding P2-a (the loop-gap counter excludes the apply) before then.
