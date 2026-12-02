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

### New firmware artifact
Build-release run 46991841331, artifact `esp-ota-release`. I reviewed it independently:

| Field | Candidate `g6724e1e357` | New `gfd1ca0575b` |
| --- | --- | --- |
| OTA zip sha256 | `b21928800ae3cfcd…` | `a34baef379a170d730dcaec7ba5988c5332aa9d28c0fbf6efcb92a3067829068` |
| App sha256 (gm65uart1) | `549fe1fd534a96b0…` | `80ec4bf0a9ee57461d831071b483d2b5ce652c7c607163c90222d8965838860b` |
| App size | 1,514,464 | 1,507,152 (45 % of the 3,342,336 B slot) |
| Version / config schema | 5.6.17 / 2 | 5.6.17 / 2 (unchanged: the `build_id` is what distinguishes them) |
| Profile / partition table / bootloader | identical | identical: `1d9cca96…c80c`, `esp32s3-arduino-3.3.11-rollback-enabled` |
| Embedded identity | n/a | `version=5.6.17;build=20261128.0007.gfd1ca0575b;profile=es3c28p-n16r8-m910-gm65uart1` |

- **Release verifier:** `tools/verify_ota_release.py` reports `RELEASE_VERIFY PASS` on the zip.
- **Not a diagnostic build:** there is no `.dev-scanner-ab` suffix. The `scanner-ab` console strings are also present in normal builds, where the capture is compiled out.
- **Serial artifact** (`esp-serial-app`, huge_app, not OTA-capable): app sha256 `c9123a154a26cae2…`, for recovery only.

## 2. Sequence after the soak

| # | When | Who | Step | Go / no-go |
| --- | --- | --- | --- | --- |
| 0 | **Today, 06:00–21:00 ICT, during the soak, only if the device lane agrees** | owner at the kiosk; QA runs the harness | Phases **A and A2** of the checklist on the **candidate** `g6724e1e357`. Both are transaction-free. Scans show up as `scan_frames` in the soak log, which is expected and must be annotated. | Phase A/A2 PASS by the harness criteria, which gives the candidate its physical evidence. If it is not run, the candidate cannot be accepted, but the sequence can continue with `fd1ca05` as the next candidate. |
| 1 | 21:27:40 ICT soak end (no earlier) | QA | Freeze the soak evidence: final TSV and its sha256, and a summary against §3. | §3 soak criteria |
| 2 | after step 1 | QA → owner | **Decide on the candidate.** Soak PASS + (step 0 PASS) → `g6724e1e357` = **accepted baseline** in manifest §0. Soak FAIL → it is not accepted, and §4 rollback applies to whatever is installed. | Promote only on a full PASS. A partial result is recorded as partial. |
| 3 | 06:00–22:00 ICT, owner approval | device lane | OTA DEV `:39:6C` → `20261128.0007.gfd1ca0575b`, with the exact zip sha256 above. | Boot +1, reset `SW`, streak 0, build string exact, READY within 2 min |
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
- any physical-acceptance **MISS**, **DOUBLE_DISPATCH** or **REBOOT**, or a PO6391 damaged label (N3) that **resolves**;
- any exactly-once violation in the phase B/C SQL (duplicate START/FINISH or duplicate `client_event_id`).

**Pause and investigate (no rollback yet)** if:
- the heartbeat reports non-200 for 2–3 consecutive samples;
- the offline queue is > 0 for more than 10 min while the heartbeat is 200;
- `heap_min_free` is between 40,000 and 60,000 B;
- the stack high-water mark is between 512 and 1,024;
- there are any DNS-busy `API_ERROR` lookups during a catalog job, which are the deferred #50 P3 items.

After any rollback, verify the build string, boot +1, `SW`, READY and queues at 0 before any further action. Then record the batch id and the reason in manifest §0.

## 5. What QA did not do

There was no flash, OTA, reboot, reset, USB, network or config change, no transaction, and no forced catalog refresh. The soak logger (PID 3645179, started 21:27:40) was left untouched. I made one extra read-only health GET at 06:15 to collect watchdog, stack and heap fields that the logger does not record.
