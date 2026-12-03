# M910 DEV `:39:6C`: post-soak sequence and rollback criteria

Prepared 2026-12-03 06:30 ICT by the Release & QA lane (read-only). **Nothing here has been executed.** All device actions (OTA, rollback, network) belong to the device lane, and the owner approves transactions. This document fixes the order of the remaining steps and the go/no-go numbers in advance, so that nobody decides them under pressure.

Related documents:
- the candidate and the hashes: `docs/RELEASE_BASELINE_20261202.md` §0;
- the scan checklist: `docs/PHYSICAL_ACCEPTANCE_M910_DEV.md`;
- the printable labels: `docs/acceptance/DEV_TEST_LABELS.html` (print at 100 %).

## 1. Where things stand (verified 2026-12-03 06:15 ICT)

### Soak of the candidate `20261128.0007.g6724e1e357`
**In progress, NOT complete.** It started 2026-12-02 21:27:40 ICT and is due to end **2026-12-03 21:27:40 ICT**.

At 8.78 h (last sample 06:14:28):

| Metric | Value |
| --- | --- |
| Samples | 520 health samples, 0 unreachable, no gap > 150 s (mean interval 60.9 s) |
| Boot | **68 throughout**, reset `SW`, abnormal-reset streak 0, safe_mode false |
| Uptime | monotonic, 8 → 31,615 s (direct read: 31,680 s) |
| UI | READY throughout, no pending transaction |
| Heartbeat | 200, apart from two single-sample transients (−1 at 21:34:48, −11 at 21:37:58) |
| Offline queue | 0 |
| Telemetry queue | max 1 (one sample) |
| `main_loop_gap_max_ms` | 24,943. This is the boot catalog block from #50; it has not grown since 21:28:43. |
| `heap_min_free` | 133,788 → 95,836 → 84,852 → 83,448 (21:38) → **79,156 (04:13:46)**. Free heap now is 181,880. |
| Catalog debug probes | 35, all `success`. Worst unfed stage gap: 10,480 ms (first refresh), 7,775 ms (03:33 and 03:48 rows). |
| Scanner | 0 frames, 0 UART errors, 0 UART recoveries |
| Watch item | `main_task_stack_high_water_bytes` = **2,296**: low headroom, see §4 |

Evidence (Dell, private, not in git) is in `~/workspace/task-artifacts/dt7d4c-verify-20261203/`:
- `soak-snapshot-20261203-061511.tsv` (sha256 `f7c9c032…8e49d`);
- `soak-analysis.txt`;
- `health-direct-*.json` (previews and tokens stripped).

### Merged fix for #50: PR #51, `fd1ca05` (squash of the reviewed head `71e4a2a`)
I checked the following independently:
- **The merge is exactly what was reviewed:** the merge tree equals the head tree.
- **Tests:** a local replay of the CI `host-tests` and `cache-tests` steps on a `git archive` of `fd1ca05` passed. That includes all C++ policy tests (the catalog-job owner plain + TSan) and pytest 182 passed + 27 subtests.
- **Main-branch CI:** `host-tests`, `cache-tests` and `build-release` = success.

### New firmware artifact (two different binaries share build id `gfd1ca0575b`)
**The binary to deploy is the Dell build, app `31b2dc6a…` (ArduinoJson 7.4.3).** The hosted CI artifact `80ec4bf0…` (ArduinoJson 6.21.5) is reviewed evidence only and must **not** be installed. See `docs/DEPLOY_MANIFEST_M910_DEV_FD1CA05.md`.

| Field | Installed now: `g6724e1e357` (Dell) | **Deploy:** `gfd1ca0575b` (Dell) | Do not deploy: `gfd1ca0575b` (hosted CI run 46991841331) |
| --- | --- | --- | --- |
| Libraries | ArduinoJson 7.4.3, GFX 1.12.6, ILI9341 1.6.3 | ArduinoJson 7.4.3, GFX 1.12.6, ILI9341 1.6.3 | ArduinoJson 6.21.5, GFX 1.13.0, ILI9341 1.7.0 |
| OTA zip sha256 | `b21928800ae3cfcd…09ec` | `a143cf954ef73deda49878587cb34a0f2e0552399366d9250da76970f5c31ca2` | `a34baef379a170d7…9068` |
| App sha256 (gm65uart1) | `549fe1fd534a96b0…3760` | `31b2dc6a77801913637f84547f0fe34690a46f9999f7526a59c5993b4661eb2a` | `80ec4bf0a9ee5746…860b` |
| App size | 1,514,464 | 1,519,488 | 1,507,152 |
| `fail-json-alloc` string | absent (ArduinoJson 7) | absent (ArduinoJson 7) | present (ArduinoJson 6) |
| Version / config schema | 5.6.17 / 2 | 5.6.17 / 2 | 5.6.17 / 2 |
| Profile / partition table / bootloader | `es3c28p-n16r8-m910-gm65uart1` / `1d9cca96…c80c` / `esp32s3-arduino-3.3.11-rollback-enabled` | identical | identical |
| `RELEASE_VERIFY` | PASS | PASS (re-run 2026-12-03 08:2x) | PASS |

- **Release verifier:** `tools/verify_ota_release.py` reports `RELEASE_VERIFY PASS` on all three zips.
- **Not a diagnostic build:** there is no `.dev-scanner-ab` suffix. The `scanner-ab` console strings are also present in normal builds, where the capture is compiled out.
- **Serial artifact** (hosted CI `esp-serial-app`, huge_app, not OTA-capable, ArduinoJson 6): app sha256 `c9123a154a26cae2…`. For bench recovery only, never for M910 DEV acceptance.

### ⚠ Deployed binaries are local builds with different libraries than CI (found 2026-12-03 07:10)

Every DEV binary is built by the hardware lane on Dell with `~/Arduino/libraries`. Its library versions do **not** match the versions pinned in the CI `build-release` job:

| Library | Dell local (used for DEV) | CI pin (`esp-ota-ci.yml`) |
| --- | --- | --- |
| **ArduinoJson** | **7.4.3** | **6.21.5** |
| Adafruit GFX | 1.12.6 | 1.13.0 |
| Adafruit ILI9341 | 1.6.3 | 1.7.0 |
| Adafruit BusIO | 1.17.4 | 1.17.4 |

| Build | CI artifact (pinned) | Hardware-lane local build (deployed or staged) |
| --- | --- | --- |
| `g6724e1e357` (soaking now) | app `b34d4861…`, 1,502,416 B (run 46898458345) | app `549fe1fd…`, 1,514,464 B: **this is what is soaking** |
| `gfd1ca0575b` (next) | app `80ec4bf0…`, 1,507,152 B, zip `a34baef3…` | app `31b2dc6a77801913637f84547f0fe34690a46f9999f7526a59c5993b4661eb2a`, 1,519,488 B, zip `a143cf954ef73deda49878587cb34a0f2e0552399366d9250da76970f5c31ca2` |

Both pairs come from the same commit and `build_id`, both pass `RELEASE_VERIFY`, and they have identical profiles and partition tables. They are still **different programs**.

Under ArduinoJson 7, `DynamicJsonDocument` and `BasicJsonDocument` are deprecated shims (`compatibility.hpp`):
- `capacity()` returns the requested size, so the firmware's `doc.capacity() == 0` allocation-failure guard (`fail-json-alloc`) is dead code. It is absent from both local binaries and present in both CI binaries.
- Documents grow on demand from the heap instead of being preallocated at a fixed size.

The JSON memory behaviour on the device therefore differs from what the source assumes and from what CI compiles. ArduinoJson is not part of the host tests.

**Consequences:**
1. Soak and acceptance evidence applies to the **exact app sha256 that ran**. The candidate being soaked is `549fe1fd…`, not the CI artifact of the same build id. Manifest §0 already pins `549fe1fd`, so promoting means promoting *that binary*.
2. **Decided: (b), see below.** The options that were considered, with the app sha256 and library set recorded in the manifest:
   - **(a)** install the reviewed CI artifact `a34baef3…`/`80ec4bf0…`, which uses the pinned toolchain but means a library change on the device in the same step; or
   - **(b)** install the local `a143cf95…`/`31b2dc6a…`, which keeps the same library set as the soaked rollback target `549fe1fd` and is the smaller change, and record "ArduinoJson 7.4.3 local" as a known deviation; or
   - **(c)** align `~/Arduino/libraries` with the CI pins and rebuild. This affects every lane on Dell, so it needs owner approval.

   QA recommends **(b) for this DEV step**, because it changes one variable at a time against a soaked rollback partner. In parallel, open an issue to make the deployed and CI library sets identical before any production release.
   **Decision (hardware lane, 2026-12-03 ~07:30): (b).** The DEV step deploys the local app `31b2dc6a…eb2a` (1,519,488 B), recorded as a known deviation in the lane's `KNOWN_GOOD.md`. `acceptance_post51.py` now pins the app sha256 reported by the agent's upload: `31b2dc6a…` for deploy and `549fe1fd…` for rollback. A mismatch stops before the forced install. Library alignment is tracked in #54/#55; `~/Arduino/libraries` is unchanged and that is the owner's call. #52's local build `g48a9096a39` also uses ArduinoJson 7.
3. Builds are not byte-reproducible anyway: `__DATE__` and the build-host paths are embedded. Identify every binary by its **app sha256**, never only by `build_id`.

## 2. Sequence after the soak

| # | When | Who | Step | Go / no-go |
| --- | --- | --- | --- | --- |
| 0 | **Today, 06:00–21:00 ICT, during the soak, only if the device lane agrees** | owner at the kiosk; QA runs the harness | Phases **A and A2** of the checklist on the **candidate** `g6724e1e357`. Both are transaction-free. Scans show up as `scan_frames` in the soak log, which is expected and must be annotated. | Phase A/A2 PASS by the harness criteria, which gives the candidate its physical evidence. If it is not run, the candidate cannot be accepted, but the sequence can continue with `fd1ca05` as the next candidate. |
| 1 | 21:27:40 ICT soak end (no earlier) | QA | Freeze the soak evidence: final TSV and its sha256, and a summary against §3. | §3 soak criteria |
| 2 | after step 1 | QA → owner | **Decide on the candidate.** Soak PASS + (step 0 PASS) → `g6724e1e357` = **accepted baseline** in manifest §0. Soak FAIL → it is not accepted, and §4 rollback applies to whatever is installed. | Promote only on a full PASS. A partial result is recorded as partial. |
| 3 | 06:00–22:00 ICT, owner approval | device lane | OTA DEV `:39:6C` → `20261128.0007.gfd1ca0575b`, using **exactly** zip `a143cf95…` / app `31b2dc6a…` (Dell, ArduinoJson 7.4.3; see `docs/DEPLOY_MANIFEST_M910_DEV_FD1CA05.md`). **Never** use the hosted CI zip `a34baef3…` / app `80ec4bf0…`. | Boot +1, reset `SW`, streak 0, build string exact, READY within 2 min |
| 4 | +5 min after the boot | device lane, QA read-only | **#50 hardware proof:** `main_loop_gap_max_ms` after the first auto catalog refresh; `/api/device/catalog-debug` `job_state` sequence `RUNNING → READY → IDLE` and `job_applied` +1; `heap_min_free` during the job; checklist step **C3** (physical E1 scan while the job is `RUNNING`). | Loop gap **< 1,000 ms** (it was 24,943 ms); job applied; heap_min ≥ 60,000 B; C3 has no MISS and gives a SUCCESS lookup (a DNS-busy API_ERROR is logged separately and is not a MISS) |
| 5 | same day, after step 4 | owner, QA harness | Re-run phase **A** on `fd1ca05`, and phase A2. With owner approval, run **B** (DEV START/FINISH; resolve DEV-00002 / op 3950 first) and **C** (offline; network method chosen by the device lane). | Checklist criteria |
| 6 | 24 h from step 3 | QA read-only logger | New soak on `fd1ca05` with the same logger (one sample per minute). | §3 soak criteria, and the loop gap stays < 1,000 ms throughout |
| 7 | after step 6 | QA → owner | `fd1ca05` becomes the accepted baseline **only** if steps 4–6 all pass. The rollback target is then `g6724e1e357`, or `geaa90418e2` if `g6724e1e357` was never accepted. | Promote only on a full PASS |

## 3. Soak criteria (for the current and every later soak)

A soak **passes** only if all of the following hold for 24 h:
- the boot count does not change;
- the reset reason stays as it was at the start;
- `abnormal_reset_streak` = 0 and `safe_mode` = false;
- no more than 2 % of samples are unreachable, with no unreachable run longer than 5 min;
- the heartbeat never reports non-200 for more than 3 consecutive samples;
- the offline queue is 0 at the end, and never > 0 for more than 10 min while the heartbeat is 200;
- `heap_min_free` stays ≥ 60,000 B, with no further step-down in the last 6 h;
- `main_task_stack_high_water_bytes` stays ≥ 1,024;
- the UI is READY at every sample outside annotated test windows.

## 4. Rollback and stop criteria (for the device lane)

**Roll back immediately** to the last good build if any of the following happens on a newly installed build. Use the rehearsed batch method: target `g6724e1e357`, zip `b2192880…`, app `549fe1fd…`; fallback `geaa90418e2`, zip `c6fd5091…`, app `7d9ae5e7…`.
- any non-`SW` reset (task-WDT, panic, brownout), a boot loop, or `abnormal_reset_streak` ≥ 1;
- `safe_mode` = true;
- `main_loop_gap_max_ms` ≥ 5,000 after the first post-boot catalog refresh on `fd1ca05`. That means #50 has regressed: the background job is not in use, or the loop is blocked elsewhere.
- `job_overdue` = true, or `job_state` stuck in `RUNNING` for more than 4 min;
- `heap_min_free` < 40,000 B;
- `main_task_stack_high_water_bytes` < 512;
- any physical-acceptance **MISS**, **DOUBLE_DISPATCH** or **REBOOT**, or a PO6391 damaged label (N3) that resolves to **any op other than 3730** (resolving to 3730 is the deliberate mesflow 0059 ASCII alias);
- any exactly-once violation in the phase B/C SQL (duplicate START/FINISH or duplicate `client_event_id`).

**Pause and investigate (no rollback yet)** if:
- the heartbeat reports non-200 for 2–3 consecutive samples;
- the offline queue is > 0 for more than 10 min while the heartbeat is 200;
- `heap_min_free` is between 40,000 and 60,000 B;
- the stack high-water mark is between 512 and 1,024;
- there are any DNS-busy `API_ERROR` lookups during a catalog job, which are the deferred #50 P3 items.

After any rollback, verify the build string, boot +1, `SW`, READY and queues at 0 before any further action. Then record the batch id and the reason in manifest §0.

## 5. Final QR acceptance checklist (go/no-go, verified 2026-12-03 08:10 ICT)

Tick every box in order. A box that cannot be ticked is a **no-go** for the step after it.

### 5.1 Kit (verified by QA, read-only)
- [x] Labels: `docs/acceptance/DEV_TEST_LABELS.html` on `main`. Print it at 100 % scale with each code ≥ 35 mm.
  - It regenerates **byte-identically** from `tools/acceptance/dev_test_labels.json` (`render_labels.py`, `qrcode`).
  - All **11 QR codes decode** (zxing-cpp, from the committed SVGs) to exactly their spec payloads: E1/E3/N1 16 B, L1/L2 70 B, O1/O2/N5 12 B, N2 17 B, N3 65 B, N4 19 B; ECC M.
  - The only payloads are synthetic `DEV-` badges and the public-repo PO6391 regression fixtures. There is no personal data.
- [x] Harness: `tools/acceptance/{scan_session.py,acceptance_plan.json}`; `tools/test_acceptance_harness.py` **16/16 pass** at `main` `fd1ca05`.
- [ ] **Printed sheet physically at the kiosk.** Owner: confirm that the N3 card shows the dashed border. Its printed "must never resolve" wording is outdated: see the 0059 note in §5.3.

### 5.2 Before any scan
- [ ] Soak §3 judged at 21:27:40. Run `soak_criteria_check.py <final tsv>` → `VERDICT PASS` (`~/workspace/task-artifacts/dt7d4c-verify-20261203/soak_criteria_check.py` on Dell).
  - It checks every §3 item the log can prove, including **missing samples**, unreachable runs and heartbeat runs, which the device lane's `acceptance_post51.py` soak gate does not check.
  - Stack high-water is not a logger column, so read it directly from `/api/device/health` (≥ 1,024 B; 2,296 B at 06:15).
  - Interim at 07:56 (10.47 h, 620/620 samples): **PASS_SO_FAR**. The heap step-down item is PENDING; it clears at 10:14 if heap_min stays at 79,156 B.
- [ ] Installed app sha256 = `31b2dc6a…eb2a` (Dell, ArduinoJson 7) for the `fd1ca05` step, **not** the hosted `80ec4bf0…`. It is pinned by `acceptance_post51.py`. Run the kit preflight with build `gfd1ca0575b`, not the `g6724e1e357` written in it.
- [ ] READY, offline queue 0, telemetry queue 0, no pending transaction, USB console free.

### 5.3 Phase gates (detail in `docs/PHYSICAL_ACCEPTANCE_M910_DEV.md` §4–5)
- [ ] **100-scan transaction-free plan** (`DEPLOY_MANIFEST_M910_DEV_FD1CA05.md` §6): phase A twice (46 + 46) + A2 (8). It must pass in each run.
- [ ] **A** (no transactions):
  - L1/L2 ×5 arrive as 70 B LEGACY_OP;
  - O1/O2 12 B OPID;
  - N3 65 B resolves to **op 3730 or NOT_FOUND, never another op** (mesflow 0059 ASCII alias for damaged legacy QR; owner to confirm this is wanted);
  - N4/N5 give UNKNOWN_QR;
  - N1 gives NOT_FOUND;
  - E1 ×10 / E3 ×5 SUCCESS;
  - E1 twice within 2 s → DUPLICATE, not dispatched.
- [ ] **A2:** a negative operation lookup after a badge. **DEV ONLY. FORBIDDEN while the kiosk is on production:** step A12 scans N3 after badge E1, and production resolves N3 to op 3730 (0059 alias), so it would **START a real production session**.
- [ ] **B** (owner approval; resolve DEV-00002 / op 3950 first): DEV START/FINISH **exactly once**. No DOUBLE_DISPATCH; the server row count matches the scans.
- [ ] **C** (device lane's network method, owner approval): offline queue drains once after reconnect, with no duplicate.
- [ ] **D:** the rollback path to `g6724e1e357` (`549fe1fd…`) is proven or rehearsed.
- [ ] LCD evidence photos (#31).
- [ ] During the catalog jobs in A–C: count heartbeat/telemetry **DNS-busy `API_ERROR`s** (the #52 P2-b baseline before #52 changes admission).

### 5.4 Stop immediately (→ §4 rollback)
Any MISS, DOUBLE_DISPATCH or REBOOT; N3 resolving to any op other than 3730; a non-`SW` reset or streak ≥ 1; `safe_mode`; `heap_min_free` < 40,000 B; stack < 512 B.

### 5.5 Kept separate
- **#52** (`bb66af5`) is **not** part of this acceptance. It goes on DEV only after the `fd1ca05` verdict, as its own one-variable step with its own soak.
- Before #52's hardware step, fix the #52 review's **P2-a**: `catalog_job_loop_gap_max_ms` does not include the loop-side apply, so the harness's ≤ 100 ms direct verdict would miss an apply stall.
- The CI artifact for #52 is `d6946449…` (ArduinoJson 6); the Dell build is ArduinoJson 7. Deploy and judge by the app sha256 only.

## 6. What QA did not do

There was no flash, OTA, reboot, reset, USB, network or config change, no transaction, and no forced catalog refresh. The soak logger (PID 3645179, started 21:27:40) was left untouched. I made one extra read-only health GET at 06:15 to collect watchdog, stack and heap fields that the logger does not record. At 08:10 QA only read the logger TSV (a copy and its sha256 are in the evidence directory). Nothing was printed, scanned or deployed.
