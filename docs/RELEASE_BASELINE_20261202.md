# Release & QA baseline — M910 DEV pilot, 2026-12-02 (#37 / #36 / #28)

Owner: Dell Release & QA lane (task dt_0062fe6b3aca4984, taken over from the
MacBook `mesflow-claude-release-baseline-20261202` lane after its login
expired). Code/docs only: this lane made no flash, OTA, serial, config, queue
or production change. The Dell `mesflow-claude-scanner-audit-p0-20261202` lane
is still the only hardware/device-release owner for `:39:6C`.

## 0. Status (updated 2026-12-03 08:40 ICT)

**Release candidate (not accepted):** `20261128.0007.g6724e1e357` from main `6724e1e` (§2b), installed on M910 DEV `:39:6C`.
**Soak at 8.78 h (2026-12-03 06:14):** clean. Boot 68 SW throughout, 0 unreachable samples, heap_min 79,156. **Not complete**: it ends 2026-12-03 21:27:40 ICT.
**Next candidate, merged but not installed:** `20261128.0007.gfd1ca0575b` (main `fd1ca05`, PR #51, #50 background catalog). **Deploy binary (decision (b), 2026-12-03): Dell build, zip `a143cf95…31ca2` / app `31b2dc6a…eb2a`, 1,519,488 B, ArduinoJson 7.4.3. That is the same library set as the soaked `549fe1fd`.** The hosted CI artifact of the same build id (zip `a34baef3…9068` / app `80ec4bf0…860b`, ArduinoJson 6.21.5) is a different program and must **not** be installed. Deployment is prepared, not authorized: `docs/DEPLOY_MANIFEST_M910_DEV_FD1CA05.md` has the go/no-go, the artifact locations, the rollback to `549fe1fd`, the 100-scan plan and the owner dependencies.
**Accepted baseline:** none yet. The candidate becomes the baseline only after both of these pass:
1. the 24 h soak (started 2026-12-02 21:27:40 ICT) completes with no non-SW reset;
2. the physical acceptance checklist (`docs/PHYSICAL_ACCEPTANCE_M910_DEV.md`, #31/#33/#34/#35/#36) passes with the owner at the kiosk.

The tables below §2 are a point-in-time history; §2b is the current candidate.

Rollback artifacts were re-hashed 2026-12-02 21:5x ICT and all match this manifest:
- ZIP + embedded app for `g6724e1e357` (`b2192880…09ec` / `549fe1fd…3760`);
- ZIP + embedded app for `geaa90418e2` (`c6fd5091…87d3` / `7d9ae5e7…202d`);
- diagnostic `g34f9931da3` (ZIP `bf8f8354…3476`, app `64111616…b012`);
- `g1eefbb222d` ZIP (`e9d0d4c9…19bf6`);
- M910 full flash `pr27-predelete-20261201T0111Z` (16,777,216 B, mode 0600, `f3a9f504…fc01`).

Soak snapshot (read-only, from the owner's per-minute logger `task-artifacts/esp-catalog-wdt-20261202/soak-20261202-212740.tsv`):

| Field | Value |
| --- | --- |
| Elapsed | 23.5 min, 24 samples, 0 unreachable |
| Build / boot | one build `g6724e1e357`, boot 68 only |
| Resets | reset `SW` (the forward OTA), streak 0, safe mode false |
| Uptime | monotonic 8 → 1416 s |
| UI / queues | READY throughout; offline queue 0, pending false; telemetry queue 1 only in the first sample, then 0 |
| Heartbeat | 200 except two single-sample transients (−1 at 21:34:48, −11 at 21:37:58), each recovered by the next minute |
| Loop gap | `main_loop_gap_max_ms` 24,943 (set at boot, flat after) |
| Catalog | refresh 21:43 `success` in 24.9 s, copy OK 324,945 B, worst unfed stage gap 10,480 ms (< 40 s WDT) |
| Heap | `heap_min_free` 133,788 → 83,448 B, flat since 21:38 |
| Scanner | `scan_frames` 0, UART errors 0 (no scans yet) |

## 1. Canonical source

| Item | Value |
| --- | --- |
| Canonical branch | `main` |
| Canonical HEAD | `34f9931da39cabde1eca60fa5e01db690acac95e` (PR #44 merge) |
| Firmware version | 5.6.17 |
| M910 profile | `es3c28p-n16r8-m910-gm65uart1` (partition table SHA256 `1d9cca96de0fe07ad7fc0648b9878ddecd9ce565e38b589ad20fea698ed4c80c`) |
| Default release build | from `main` with `MESFLOW_SCANNER_AB_DIAGNOSTIC=0` (default) |

## 2. Installed build per device (read-only health, 2026-12-02 ~12:55Z)

| Device | Build | App SHA256 | Notes |
| --- | --- | --- | --- |
| M910 DEV-1, MAC `84:C7:BB:79:39:6C` | `20261128.0007.g34f9931da3.dev-scanner-ab` | `641116161743f248c8af90582c38169860bf8600bc90c2ac2c204eec8159b012` (ELF `4167926c…0197`) | Diagnostic build (scanner A/B compile flag on) from main `34f9931`. OTA batch `2ae50244-02b9-4dd6-827e-f8074a29f9f8` SUCCESS. Health: READY, HB 200, `dev.mesflow.net`, RSSI -48, queues 0, safe mode off, boot 58, uptime 2223 s, **reset_reason TASK-WDT, previous boot phase CATALOG/HTTP_RESPONSE**, main loop gap max 29,610 ms (#46). |

This is a diagnostic image, **not a release baseline**. The release baseline
can only be fixed after #46 (PR #47, now merged as `eaa9041`) is built with the
diagnostic flag off, deployed by the hardware owner and soaked (candidate in 2a).

### 2a. Installed release candidate after #46 (verified installed, soak pending)

The Dell hardware/device-release lane deployed it. This lane did not run the OTA; it independently read the live health afterwards.

| Item | Value |
| --- | --- |
| Source | main `eaa90418e283f9e4ecc9599c143b9753847c9529` (PR #47 merge, head `8b03b67`; ancestry verified; 10/10 CI per owner) |
| Release id | `esp-kiosk-5.6.17+20261128.0007.geaa90418e2` |
| Artifact | `044a2d2d-1c36-4c9e-bc0c-2e6d79190985`, profile `es3c28p-n16r8-m910-gm65uart1`, 1,514,192 B |
| App SHA256 | `7d9ae5e79f952cffae25a1888c730e92b1f879fc612175b9933c6ad90593202d` |
| OTA ZIP SHA256 | `c6fd50912e0ebf98b2b07618f985e43fc059e9240178054fa3181957e96287d3` |
| Flags / scope | diagnostic flag **off**; PR #41 **not** included; single DEV target `fc0c33a9…` (`:39:6C`), DEV agent only |
| Immediate rollback | `esp-kiosk-5.6.17+20261128.0007.g34f9931da3.dev-scanner-ab` (ZIP `bf8f83545525ea304dab21e08654632054553a4d40ee3efeef91c95b06323476`) |
| OTA batch | `a7af4294-4503-4ca9-b409-284499ac61b9` (receipt: #46 comment 2026-12-02T13:18Z) |
| Independent post-OTA health (read-only, ~13:20Z) | build `20261128.0007.geaa90418e2`, boot 59, uptime 136 s, reset_reason `SW` (OTA reboot), abnormal streak 0, safe mode off, READY, HB 200, `dev.mesflow.net`, RSSI -49, offline/telemetry queues 0/0, no pending transaction |
| Catalog refresh (owner receipt) | 3/3 OK at 20.2 / 20.9 / 20.1 s, copy `OK`, parse from PSRAM, no reset |

Reboot series (owner): boots 59→62 were three intentional USB-console reboots, all `reset_reason=SW`. They are expected, not abnormal resets.

**Superseded as candidate by PR #49 (P0, open).** The reboot series found that with USB enumerated but unread, every `Serial.print` blocks 2.0 s (HWCDC 20 × 100 ms). Catalog refresh measured 31.0 s with no reader vs 20.4 s with a reader, and post-reboot loop gaps reached 83–119 s. QA review [#49 comment](https://github.com/hungtranbkit/mesflow-esp32-kiosk/pull/49#issuecomment-7347301471) found that `setTxTimeoutMs(1)` also makes `flush()` drop queued output; the `USB_CONFIG_APPLIED` ack the M910 provisioner waits for is the case at risk. Deployed as §2b.

Installed and healthy, but **not yet the accepted baseline**: the reboot series and the 24 h soak (no TASK-WDT recurrence) are still open.

Risk to watch: `main_loop_gap_max_ms` was **24,362 ms** at 136 s uptime; the owner reports that it includes two manual catalog refreshes run back to back. That is under the 40 s WDT, but `loop()` still blocks about 20 s per catalog refresh, so scans, UI and heartbeat wait during it. The owner is tracking the gap in the 24 h read-only soak started 20:19 ICT (`task-artifacts/esp-catalog-wdt-20261202/soak-20261202-201918.tsv`, receipt on #46/#36); moving the catalog off the loop task is a follow-up, not a blocker.

### 2b. Current DEV candidate after #49 (installed; reboot series running, soak to restart)

Deployed by the Dell hardware/device-release lane; this lane did not run the OTA.

| Item | Value |
| --- | --- |
| Source | main `6724e1e357225cc30850d90827b362b57424a3a3` (PR #49 merge; exact head `ed5d24c` ancestry verified; 10/10 CI per owner). Includes #47. |
| Release id | `esp-kiosk-5.6.17+20261128.0007.g6724e1e357` |
| Artifact | `e612ec0c-1e36-405e-8651-5f7324411769`, profile `es3c28p-n16r8-m910-gm65uart1`, 1,514,464 B |
| App SHA256 | `549fe1fd534a96b0b1ea5187ea1e5f65cdb0630c74373004a72255b458633760` |
| OTA ZIP SHA256 | `b21928800ae3cfcd20640e2b95a0aff382dd458f7b16c3b12682d1d13fbd09ec` |
| OTA batch | `e642f7be-e42f-44b9-b043-073e5593a2f1` |
| Immediate rollback | `esp-kiosk-5.6.17+20261128.0007.geaa90418e2` (ZIP `c6fd50912e0ebf98b2b07618f985e43fc059e9240178054fa3181957e96287d3`) |
| Owner post-OTA | boot 63, `SW`, READY, HB 200. USB A/B with no reader: print gaps 0–13 ms (were 2,000 ms). Catalog OK: body download 17–45 s (fed) plus about 12 s compute. |
| Independent health (read-only, during reboot series) | build `20261128.0007.g6724e1e357`, boot 64, uptime 64 s, `SW`, streak 0, safe mode off, READY, HB 200, offline queue 0, telemetry queue 1, no pending transaction |
| Reboot series (owner) | 3 cycles on `g6724e1e357`: READY in 7 / 50 / 7 s; loop gaps 39.5 / 31.5 / 29.2 s (fed, no non-SW reset) |
| **Rollback rehearsal (owner) — PASS** | rollback batch `00c0e696-23b5-4b9f-b55a-653a262ecbe9` → `geaa90418e2` (boot 67, `SW`, HB 200). The preview gate then correctly refused the forward with `OTA_IN_PROGRESS` until the agent closed that batch. Forward batch `c552e3f3-7fe6-4e4c-ae0f-155306e2d546` → `g6724e1e357` (boot 68, `SW`, HB 200, streak 0). |
| Independent health after forward (read-only) | build `20261128.0007.g6724e1e357`, boot 68, `SW`, streak 0, safe mode off, READY, HB 200, offline queue 0, telemetry queue 1 |
| 24 h soak | restarted 21:27:40 ICT on `g6724e1e357`; logs a catalog stage-gap upper bound (worst unfed window) every 15 min, separately from the loop gap |

The first 24 h soak on `geaa90418e2` is superseded after 45 samples with no non-SW reset. The 24 h soak restarts on this build after the 3-cycle reboot series. **Not yet the accepted baseline.**

Watch item: `main_loop_gap_max_ms` was **39,481 ms at 64 s uptime** (likely the boot catalog refresh: up to 45 s of fed body download). The WDT is fed on progress, so this is not a reset by itself. But `loop()` (scanner, UI, heartbeat) was unavailable for about 40 s after boot, and the gap metric now sits at the WDT period. The soak receipt should report the worst *unfed* window separately from the loop gap. The structural follow-up is tracked in #50 (options: a download task, deferring the boot refresh, or server-side station filtering).

## 3. Rollback chain (all preserved, none used by this lane)

| Level | Artifact | SHA256 |
| --- | --- | --- |
| Previous OTA build (main `1eefbb222d`, LCD flicker fix) | `esp-kiosk-5.6.17+20261128.0007.g1eefbb222d.ota.zip`, batch `bd7b48ed-cda4-4b62-893c-37fb2d8c13d4` | app `6cc044d962108590d828743393e779c20011dd6b0cd7c7544e60a73ab2a8ba61`, ZIP `e9d0d4c9df8a60655ef6b6bf22e1b272be83da0e5aa92ba7852e9b737a719bf6` |
| Earlier OTA build (main `0dcdd20ae0`) | batch `aa290fa9-03f6-4503-b210-2424e254438c` | recorded in #36 |
| Full-flash backup on M910 | `pr27-predelete-20261201T0111Z/full-flash.bin` (16,777,216 B, mode 0600) + app0/LittleFS/otadata/partition | full flash `f3a9f504092529d4465d1c9e51fb6be31598318e25199917fc01084728ecfc01` |
| Historical UTF-8 canary 5.6.6 | `20261130.0001.g49160ee12f.utf8` | app `0d95021dc53071ac9bc239c814024f5cc1de1bd6a97da8e5908cc02dee5009d4` — receipt-backed patched image only, no reproducible source tree (see #28 comment 2026-12-02T08:32Z) |

OTA writes only the inactive dual slot; NVS, LittleFS, identity and queues are
preserved. Controlled OTA rollback/forward rehearsal PASSED on 2026-12-02 (owner, batches `00c0e696…` → `geaa90418e2` and `c552e3f3…` → `g6724e1e357`, see §2b). The full-flash backup path has not been exercised.

## 4. PR / branch reconciliation

| Ref | State | Verdict (evidence) |
| --- | --- | --- |
| PR #16 `66fc65fd9e` | open, CLEAN | **Superseded by #38** (`3751555cc4`). Its only change (PO6391 OP01/OP02 70-byte UTF-8 assertions) is in `tests/host/test_scanner_qr_policy.cpp` on main, rewritten with stronger checks (damaged 65-byte variants, `isOperationQr`) and run in CI. Safe to close as superseded. |
| PR #25 `69154d49be` | open, CONFLICTING | **Superseded by #38.** Every added line in `esp/`, `tests/`, `tools/`, workflow is present on main; only its `PROJECT_CONTEXT.md` hunk is not. Safe to close as superseded. |
| PR #41 `3ab79db5e3` | open, CLEAN, CI green at its head | Still needed (OTA outcome isolation + reconnect reservation). `git merge-tree` onto main `34f9931` is conflict-free (tree `04caf05564dd`). On that local merge (not pushed): `test_ota_isolation_firmware`, `test_background_dispatch`, `test_scanner_safety_contract`, `test_operation_online_lookup_contract`, `test_link_state_heartbeat_contract` 19 passed + 9 subtests; `test_scanner_ab_firmware` OK; scanner QR/UART native PASS. Also merges cleanly with PR #47. Recommended order: #47 (P0 WDT) then #41, rebuild once. |
| PR #47 `589ebdbae7` | open (Dell P0 lane) | Under review; see QA comment on the PR. |
| `agent/codex/scanner-compare-diagnostic-20261202` `cc45c1c` | PR #45 closed superseded | Preserve; its worktree has uncommitted edits that must not be built/merged. |
| mesflow-agent PR #1 `8a59f11cff` | open, MERGEABLE, CI SUCCESS | 11 ahead / 0 behind agent `main`. The running DEV OTA agent container is image `mesflow-dev-ota-agent:pr1-8a59f11` (exact head). Production deploy agents untouched. |
| mesflow PR #53 `a88f185af8` | draft | Read-only M910 USB watcher canary for mesflow#51; not reconciled with current firmware; no provisioning claim. |

### MacBook unpublished work (inaccessible from Dell)

`d0d16b879cf29f037e44a78379e20e7448e4ac43` (UI-only #33/#31/#35 patch) and
`232c7159f4b3e1b7258c7086ce26da2536425077` (compiled Wi-Fi default removal)
are **not on GitHub** (commit API 422) and not in any Dell clone. They exist
only in the MacBook checkout. Nothing was reconstructed or overwritten.
They need the Mac owner (or the owner with a sanitized publication route) to
publish them; the credential-rotation question in #37 stays with the
credential owner.

## 5. QR regression review (employee + PO6391 Unicode operation)

- Main covers framing (`isDataByte` keeps bytes >= 0x80), PO6391 OP01/OP02
  70-byte payloads, damaged 65-byte negatives, USB dispatcher byte preservation,
  and the operation cache. Focused run at main `34f9931`: scanner QR policy,
  UART policy, USB console policy native PASS; `tools.test_usb_console_firmware`
  + `tools.test_scanner_uart_firmware` OK; online-lookup/safety/offline-queue
  contracts 14 passed.
- **Gap closed by this branch:** nothing exercised the real `urlEncode()` that
  builds `/api/lookup?qr=`. New `tools/test_qr_lookup_url_encoding.py` extracts
  it from `esp/mesflow_app.cpp`, compiles it, and checks byte-exact RFC 3986
  percent-encoding for PO6391 OP01/OP02, a Vietnamese OP label, OPID and EMP,
  plus an ASCII-dropping mutation negative. Wired into CI (firmware workflow unittest line, kept off the pytest line PR #47 edits).
- **Latent limit (strict unittest expectedFailure, not a live defect):** `lookupQr` uses
  `encoded[256]` (255 chars ⇒ 85 reserved bytes) while stored QR fields are
  `qr[96]` (95 bytes). A long reserved-heavy QR would be sent truncated and get
  404. Read-only DEV census 2026-12-02: 1,246 operations + 26 employees, longest
  74 bytes / 110 encoded chars, 287 non-ASCII legacy OP QRs (all PO6391), 0
  employees without `WF|EMP|` (mesflow#64 repair holds). Fix later by enlarging
  the buffer or rejecting long QRs explicitly; not needed for the pilot.
- Offline events send `operation_qr` (line ~2231); for resolved operations the
  firmware stores canonical `WF|OPID|<id>` first, so legacy UTF-8 text only
  reaches offline sync when the ID was unknown.

## 6. Still open for acceptance (no claim made here)

#31 LCD physical scan UI, #33 repeat/negative employee scan, #34 physical legacy
Unicode OP01/OP02 + OPID scan, #35 START/FINISH exactly-once online/offline,
#36 reconnect test + 24 h soak (OTA rollback rehearsal passed, §2b), #46 WDT fix deploy, mesflow#51
unattended USB provisioning, Mac commits publication. Each needs the hardware
owner and, for scans, the person at the kiosk.
