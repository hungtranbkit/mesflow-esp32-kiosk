# UART receive-error observation and recovery

Code-only follow-up for [ESP-01 #29](https://github.com/hungtranbkit/mesflow-esp32-kiosk/issues/29)
under tracker #28, based on merged main `0dcdd20ae0b4aaa413fd76a532efdb26da7b66b6`.
The [verified inventory](https://github.com/hungtranbkit/mesflow-esp32-kiosk/issues/37#issuecomment-7329480961)
and reconnect source `fe46523` supplied the comparison. They do not establish
the cause of the M910 scanner symptom. Dell owns device/pilot acceptance.

## Policy

- The UART event callback only copies saturating scalar counters and an event
  timestamp under a short critical section. It does not read UART, print,
  allocate, write NVS, restart UART or dispatch a business event. Arduino ESP32
  3.3.11 delivers error callbacks even without received data and clears the
  callback on `end()`; startup and each reattach register it explicitly.
- The loop coalesces errors until 300 ms without another observed error.
  A continuous storm is one observation. Two separate observations within
  10 seconds are required. A single error, silence, or malformed QR alone
  never changes baud. An unobserved interval may merge bursts conservatively.
- Two line-error observations (frame/parity/break) permit AUTO mode to try
  the other field GM65 speed: AUTO alternates only between 115200 and 9600
  (one step either way); 57600/38400/19200 etc. are reachable only through an
  explicit `scanner-baud <n>`. A baud proven by a valid MESFlow frame since
  boot/reconfiguration is never rotated away: further errors only restart the
  receiver at that baud (health `scanner_baud_proven`). Overflow/buffer-full
  evidence permits only a restart at the same baud. These are recovery hypotheses, not diagnoses of baud mismatch.
  Recovery is limited to one reattach per five seconds, requires fresh evidence
  after every action, and discards at most 1,024 queued bytes after reattach.
- Recovery runs only in the loop, after frame handling and with no queued or
  partial input. A valid MESFlow frame cancels the error streak and pending
  recovery before the existing duplicate/business gates. UTF-8 payload bytes,
  UART1 RX GPIO44 / TX disabled, 8N1 and the existing QR decoder are preserved.
- Rest, maintenance, setup, keypad diagnostics/calibration, recovery menu,
  safe mode, OTA activity, active worker/operation/session and pending business
  work suppress recovery and clear its evidence. Unknown or unhealthy cached
  journal state also suppresses recovery; the recovery path never scans the
  journal. Modes cannot leave a queued surprise recovery for their exit.
  Only the two verified M910 profiles permit recovery; compile-only profiles
  remain excluded. A valid frame may still be suppressed by business policy.

## Manual and saved baud

`scanner-baud <baud>` remains the explicit receiver override. It now persists
`mesflow_cfg/scan_manual=true` along with the existing `scan_baud` value and
reports `MANUAL_FIXED`. Errors can restart UART at that same baud, but cannot
silently change it. This choice survives reboot. It changes the ESP receiver,
not the scanner module's EEPROM or wiring.

`scanner-baud auto` explicitly clears manual mode, keeps the current receiver
baud as the starting point and enables the error-gated policy. A valid accepted
frame confirms and saves an automatically discovered baud. Existing installations
with only `scan_baud` load that valid saved value as a confirmed AUTO seed; the
firmware cannot infer whether an old value came from learning or a manual command.
Reissue the verified manual override once on an idle candidate to make that
intent persistent. Without a valid saved baud the existing 115200 default applies.
Silence never initiates auto probing, including after reboot.

Both commands require the verified profile, idle READY state, empty known
business queue, and no input or suppressed operating mode. Existing USB
maintenance command restrictions remain in force. Commands report refusal or
NVS write failure; they do not silently apply a different baud. NVS writes are
not a multi-key transaction: if saving the baud fails after the manual flag is
saved, the running receiver stays unchanged, and reboot can pin the previously
saved baud. The failure response does not claim persistence rollback; verify
the saved mode/baud before relying on an override.

## Diagnostic interpretation

The existing health response gains `scanner_baud_mode`, `scanner_baud_confirmed`,
`scanner_uart_error_events`, `scanner_uart_line_error_events`,
`scanner_uart_overflow_events`, `scanner_uart_zero_byte_error_events`,
`scanner_uart_error_observations`, `scanner_uart_error_streak`, and
`scanner_uart_recoveries`. These are boot-local, saturating counts. Observations
count eligible, quiet-delimited bursts; raw event totals include suppressed modes.

`zero_byte_error_events` counts callbacks collected when the loop sees neither
queued RX bytes nor a partial frame. Callback timing and UART buffering can
affect this observation. It is not proof of electrical silence, a disconnected
scanner, a wrong baud, or the cause of an earlier failed scan. Recovery messages
contain only action/baud and `cause=UNPROVEN`; no raw QR payload is logged.

## Verification and boundaries

Native tests execute the shared policy and actual extracted firmware entry
points with deterministic clock, UART and NVS doubles. CI builds the pinned
firmware/profile configurations and runs operation-cache compatibility tests.
Host tests do not prove physical UART signal integrity, real event-task timing,
or successful M910 scanning. Hardware acceptance remains on #29.

Same-code intentional retry remains a separate #29/#33/#34 follow-up. The
existing fingerprint-only three-second suppression and START/FINISH/journal
identity are unchanged. Reproduce post-error/cancel retries and slow-lookup
duplicate bursts, then prove no duplicate business events before changing that
policy. This PR does not replay a discarded scan or change UI lifecycle; those
changes belong to the MacBook UI lane.

## Field incident 2026-12-04 (old build g5a342f1588, single-slot board)

The build predated this policy (37abe0d / PR #40). Its content-based
auto-detect read a 115200 badge frame at the saved 9600 as one garbage byte,
dropped it with no LCD feedback and silently moved to 57600 (each further scan
would rotate again). Fixed in the field with `scanner-baud 115200`; guarded by
`tools/test_scanner_no_silent_baud_cycle.py` and the two-speed/proven cases in
`tests/host/test_scanner_uart_policy.cpp`.
