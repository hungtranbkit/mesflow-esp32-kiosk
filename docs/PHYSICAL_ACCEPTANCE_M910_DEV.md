# Physical acceptance — M910 DEV kiosk `:39:6C` (#31 / #33 / #34 / #35 / #36)

Prepared 2026-12-02 by the Release & QA lane. **Nothing in this document has been
executed physically yet.** It is the executable plan, label sheet and measurement
harness for the owner session. Its verdict decides whether release candidate
`20261128.0007.g6724e1e357` (manifest §0/§2b) becomes the accepted baseline,
together with the 24 h soak.

## 1. Kit

| File | What |
| --- | --- |
| `docs/acceptance/DEV_TEST_LABELS.html` | Printable sheet with 11 synthetic labels. Rendered with the exact MESFlow labels-page renderer (qrcode 8.2, SVG, box 8, border 2, ECC M). All 11 were decoded back byte-exact with zxing-cpp on 2026-12-02. |
| `tools/acceptance/dev_test_labels.json` | Label spec: payload, expected kind/bytes/result, DEV target. |
| `tools/acceptance/render_labels.py` | Re-renders the sheet: `python3 tools/acceptance/render_labels.py --emit-self \| docker run --rm -i --network none --entrypoint python mesflow-app:dev-71.0.0.398-b7e1923 - > docs/acceptance/DEV_TEST_LABELS.html` |
| `tools/acceptance/acceptance_plan.json` | Steps, repeat counts and pass criteria. |
| `tools/acceptance/scan_session.py` | Guided harness. It is read-only: 1 Hz `GET /api/device/health` through M910, plus metadata only. It never reads previews, never sends commands, and refuses to start inside the scanner rest window. |
| `tools/test_acceptance_harness.py` | 16 unit tests (classifier, criteria, fake-stream run, plan safety, sheet ↔ spec), run in CI. |

### Labels (synthetic DEV only, no personal data)

| ID | Payload | Bytes | Expected |
| --- | --- | --- | --- |
| E1 | `WF\|EMP\|DEV-00001` | 16 | EMP lookup SUCCESS |
| E3 | `WF\|EMP\|DEV-00003` | 16 | EMP lookup SUCCESS |
| L1 | `WF\|OP\|6391 - NEWARK ARM CHAIR ( GHẾ CÓ TAY )-KM-967-232006L-01-OP01` | **70** | LEGACY_OP → op 3730 |
| L2 | `… -OP02` | **70** | LEGACY_OP → op 3732 |
| O1 / O2 | `WF\|OPID\|3730` / `WF\|OPID\|3732` | 12 | OPID → same ops as L1 / L2 |
| N1 | `WF\|EMP\|DEV-99999` | 16 | NOT_FOUND |
| N2 | `WF\|OPID\|999999999` | 17 | NOT_FOUND |
| N3 | `… ( GH C TAY ) … -OP01` (the 2026-11-30 damaged form) | **65** | never resolves to any op **other than 3730**. Servers with mesflow migration 0059 (production) deliberately resolve it to 3730 through the ASCII alias. |
| N4 | `TEST-NOT-MESFLOW-QR` | 19 | UNKNOWN_QR |
| N5 | `DEV-WORKER-1` (mesflow#64 shape) | 12 | UNKNOWN_QR |

All of these were verified read-only on DEV `mesflow_snapshot_dev_20261201` (2026-12-02):
- ops 3730/3732 hold exactly the L1/L2 payloads, and each payload is unique;
- the N1, N2 and N3 targets are absent;
- DEV-00001 and DEV-00003 are active.

**DEV-00002 is deliberately not used:** it has the one pre-existing OPEN session (op 3950), which the owner must account for before #35.

Print at 100 % scale (no "fit to page"); each code should be at least 35 mm.

## 2. Firmware behaviour this plan relies on (main `6724e1e`)

- **Badge then operation starts a session at once.** With a worker selected, a successful operation lookup calls `startSession()` with no keypad confirmation (`esp/mesflow_app.cpp`, "START ngay"). Phase A never scans an operation after a badge, except the two negative lookups in A2.
- **An operation scanned from READY** (no worker) is rejected with `QUET THE TRUOC`, result `REJECTED`, and no HTTP request. That gives transaction-free physical evidence of UART capture, UTF-8 framing (70 vs 65 bytes) and classification.
- **Error screens clear the selection.** `QUET THE TRUOC`, 404 and other business errors leave ERROR_STATE via the state watchdog (`recoverUiFromStuck` → `clearRuntimeSelection()` → READY). A failed lookup after a badge therefore cannot leave a hidden worker selection. Each such return also sends a `STUCK_STATE` kiosk event (severity CRITICAL) to DEV. That is expected noise from the negative tests; it was reported to the firmware owner as a P3 observation and is not a test failure.
- **Every UART frame increments `last_scan_count`** (`recordLastScan`). A repeat of the same MESFlow code within 3,000 ms is then marked `DUPLICATE` and not dispatched. The harness classifies outcomes as follows:

  | Outcome | Meaning | Verdict |
  | --- | --- | --- |
  | `MISS` | no new frame within the timeout | fail |
  | `DOUBLE_READ_SUPPRESSED` | extra frame that the firmware suppressed | warning |
  | `DOUBLE_DISPATCH` | extra frame that was **not** suppressed | fail |

- **Physical vs simulated:** only `last_scan_source = UART` (GM65) counts as physical evidence. `USB_VIRTUAL`, `USB_SERIAL` (console injection) and `KEYPAD` rows are recorded as `SIMULATED` and fail a physical step. CI/host tests are code evidence only.
- **Scanner rest window:** default 22:00–06:00 device time. Inside it every frame is `REST_SUPPRESSED`. **Run acceptance 06:00–22:00 ICT**; the harness refuses to start otherwise (verified live at 22:01 on 2026-12-02).
- **Known #50:** `loop()` is blocked about 25–40 s during a catalog refresh after boot, and periodically after that (fed, no reset). Do not start a phase in the first 2 minutes after a boot. A scan during a refresh is buffered and must still be processed afterwards (optional step C3).

## 3. Roles: what the owner must do

| Who | Does |
| --- | --- |
| **Owner at the kiosk** | Prints the sheet. Stands at `:39:6C` 06:00–22:00 ICT. Scans exactly what the harness prompts, one label at a time. Uses the keypad for FINISH in phase B. Takes a phone photo of the LCD for each result type (#31). Approves phase B (DEV transactions) and the offline method in phase C. |
| **Hardware/device lane** (Dell `mesflow-claude-scanner-audit-p0-20261202`) | Sole device owner: any USB console, Wi-Fi/network change, OTA or rollback. Confirms the soak keeps running, and notes the acceptance window in the soak receipt (scan frames will appear in it). |
| **Release & QA lane** | Runs the harness from Dell. Runs the read-only SQL before and after. Posts the evidence to the issues. Does not touch USB, network, OTA or data. |

## 4. Procedure

### 4.0 Preflight (read-only, Dell)

```bash
cd ~/workspace/mesflow-esp32-kiosk-issue51   # any checkout of main with this kit
OUT=~/workspace/task-artifacts/m910-acceptance-$(date +%Y%m%d)   # private, not in git
mkdir -p "$OUT"; chmod 700 "$OUT"
ssh m910-internet 'curl -s -m 10 http://192.168.1.254:17892/api/device/health' \
  | jq '{b:.device.firmware_build,boot:.device.boot_count,up:.device.uptime_seconds,reset:.device.reset_reason,
         streak:.device.abnormal_reset_streak,ui:.mes.ui_state,hb:.network.heartbeat_last_http_status,
         q:.mes.offline_queue,tq:.mes.telemetry_queue,pending:.mes.pending_transaction,
         suppressed:.hardware.scanner_suppressed}'
```

Required before continuing:
- build `20261128.0007.g6724e1e357`, uptime > 120 s, streak 0;
- READY, heartbeat 200, both queues 0, pending false, suppressed false.

### 4.1 Phase A: physical framing and lookup, no transactions (#31, #33, #34)

```bash
python3 tools/acceptance/scan_session.py --phase A --out "$OUT"
```

| Steps | Labels × repeats | Proves |
| --- | --- | --- |
| A1–A2 | L1 ×5, L2 ×5 from READY | PO6391 Unicode frames arrive intact: **70 B**, LEGACY_OP, `REJECTED` (no worker) |
| A3–A4 | O1 ×3, O2 ×3 from READY | OPID framing, 12 B |
| A5 | N3 ×2 from READY | the damaged form is 65 B, i.e. the label really differs |
| A6–A7 | N4 ×2, N5 ×2 | non-MESFlow and bare-badge codes give `UNKNOWN_QR`, no lookup |
| A8 | N1 ×3 | EMP `NOT_FOUND` |
| A9–A10 | E1 ×10, E3 ×5, ≥ 4 s apart, from READY | EMP lookup `SUCCESS`, repeatability, latency (no operation scanned after) |
| A11 | E1 scanned twice within 2 s, ×3 | the second read is `DUPLICATE` and not dispatched |

That is 43 physical frames in total. **After every badge scan, press `*` on the keypad.** WORKER_OK has no timeout (`maxStateDurationMs` returns 0), and only `*` (`resetForNextWorker`) returns the kiosk to READY without starting anything. Error screens (`QUET THE TRUOC`, 404) return to READY by themselves. The harness waits for READY before every step.

### 4.2 Phase A2: negative operation lookup after a badge (#34)

> **DEV ONLY. Never run phase A2 while the kiosk points at production.** Production resolves N3 to op 3730 (mesflow 0059 ASCII alias), so A12 (badge → N3) would **START a real production work session**. On production, scan a badge only and press `*` immediately; never scan any operation label after a badge.

`python3 tools/acceptance/scan_session.py --phase A2 --out "$OUT"`. Each prompt is E1 followed by N3 (×2), then E1 followed by N2 (×2); press `*` after each.

- **Expected:** `NOT_FOUND`. No session is created, because a failed lookup returns before `startSession()`.
- **If N3 ever returns `SUCCESS`:** the PO6391 regression is back and a DEV session was opened on op 3730. Stop and report.

### 4.3 Phase B: DEV START/FINISH exactly-once (#35). Owner approval required.

This creates DEV work sessions only (dev.mesflow.net, DB `mesflow_snapshot_dev_20261201`). It never touches production.

1. **Before (read-only):** record T0 and the baseline.

   ```sql
   SET default_transaction_read_only = on;
   SELECT e.employee_no, w.id, w.operation_id, w.status, w.started_at, w.ended_at, w.start_request_id, w.finish_request_id
     FROM work_sessions w JOIN employees e ON e.id = w.employee_id
    WHERE e.employee_no IN ('DEV-00001','DEV-00003') ORDER BY w.id DESC LIMIT 10;
   SELECT count(*) FROM work_sessions WHERE ended_at IS NULL;   -- 1 before B (DEV-00002/op 3950)
   ```

2. **Run:** `python3 tools/acceptance/scan_session.py --phase B --out "$OUT"`.

   | Step | Action | Expected |
   | --- | --- | --- |
   | B1 | E1 → L1 | START on op 3730 |
   | B2 | E1 → L1 → keypad good 1 / defect 0 → confirm | FINISH |
   | B3 | E3 → O2 | START on op 3732 |
   | B4 | E3 → **L2** | the legacy label selects the same open op 3732, then FINISH 1/0 |

3. **After (read-only), pass criteria:**
   - exactly **2** new sessions since T0:
     - DEV-00001 on op 3730;
     - DEV-00003 on op 3732;
   - both sessions are CLOSED with `ended_at` set;
   - each has exactly one `start_request_id` and one `finish_request_id`, with no duplicates;
   - the open-session count is back to the baseline;
   - the kiosk is READY with offline queue 0 and pending false.

### 4.4 Phase C: offline / reconnect (#35, #36). Hardware lane executes, owner approves the method.

The method of taking the kiosk offline is the hardware lane's decision, on DEV only, and is recorded in the evidence. The QA lane must not change any network. Steps:

1. **C1:** with the link down, run E1 → O1 (START) and then FINISH. The kiosk shows offline; offline queue = 2.
2. **C2:** restore the link. The queue drains to 0 within 5 min. The read-only SQL shows exactly one session with matching START and FINISH, and no duplicate `client_event_id` in `kiosk_client_events`.
3. **C3 (optional, #50):** scan E1 during a catalog refresh. The frame must be processed after the block, giving `last_scan_count` +1 and no MISS.

### 4.5 Phase D: rollback (#36)

The OTA rollback/forward rehearsal already **passed** on 2026-12-02 (batches `00c0e696…` and `c552e3f3…`, manifest §2b). Re-run only if the owner asks. If it is re-run, it is done by the hardware lane, and the device must come back on `g6724e1e357` with boot +2, `SW`, streak 0 and READY. Restoring the full-flash backup is not part of this acceptance.

### 4.6 LCD evidence (#31)

Take one phone photo, or one read-only `GET /debug/screenshot` by the hardware lane, for each of:
- EMP SUCCESS;
- LEGACY_OP rejected (`QUET THE TRUOC`);
- NOT_FOUND;
- UNKNOWN_QR;
- DUPLICATE (`QUET LAP`);
- START_SUCCESS;
- FINISH_SUCCESS.

The Last Scan row must show the right byte count (70 for L1/L2) and the privacy expiry after 60 s.

## 5. Pass criteria (`acceptance_plan.json`)

| Criterion | Limit |
| --- | --- |
| Physical misses | 0 |
| Kind/result/byte mismatches | 0 |
| Unsuppressed double dispatch | 0 |
| Suppressed double reads (unprompted) | ≤ 2 per phase |
| Simulated rows in a physical phase | 0 |
| Reboots during a phase | 0 (any non-SW reset fails the candidate) |
| Device lookup ms (online SUCCESS), p95 | ≤ 2,000 |
| Device frame→result ms, p95 | ≤ 3,000 |
| Phase B / C SQL exactly-once | all checks in 4.3 / 4.4 |
| LCD photos | all result types in 4.6 |

The harness exits 0 only on PASS. It writes `scan-session-<phase>-<UTC>.json` and `.tsv` to `$OUT`, metadata only.

## 6. Evidence to post

- **#33, #34 and #31:** post the phase A/A2/B summaries (verdict, outcome counts, p50/p95), the start/end health, and the build/boot. Do not post previews, names or photos with personal data.
- **#35:** post the before/after SQL counts (ids only).
- **#36:** post the phase C result.
- **Release baseline:** the candidate becomes the accepted baseline in manifest §0 only when the 24 h soak passes **and** all of the above pass. A partial pass is recorded as partial.
