# B04: yield to foreground input between autonomous background operations

Scope: canonical main `5116547784c090111344c0848259ff99eed0d60c`, after PR19
(`2e2e15c`) and PR21 (`5116547`). Dedicated worktree/branch; Dell owns B03,
hardware and integration. No device access, flash, server/config/credential
changes, version bump or merge is part of B04.

## Source audit

| Path | Existing synchronous work | B04 change |
| --- | --- | --- |
| Auto bind | `bindKiosk` → HTTP helpers; originally before the scanner guard | Recheck queued UART/keypad/OTA before reserving an attempt |
| Wi-Fi outage fallback | `scanNetworks(false, true)`; originally before the scanner guard | Guard the synchronous scan before changing its attempt timestamp |
| Pending transaction / offline retry | HTTP plus existing durable persistence/ACK logic | Reserve one dispatch before changing retry timestamps; internals unchanged |
| Automatic catalog refresh | GET, stream to LittleFS, commit cache; configured 15000/35000 ms connect/read settings | One dispatch; yield before heartbeat/telemetry; cache internals unchanged |
| Heartbeat | Direct synchronous POST with 1500/2500 ms connect/read settings | Shares the dispatch budget; PR21 retry-backoff heartbeat retained |
| Telemetry service | Existing queue guards and synchronous POST, 1200/2500 ms connect/read settings | Lowest-priority call site shares budget; queue/recovery internals unchanged |
| Foreground/manual/boot HTTP | Generic GET/POST and manual catalog paths | Unchanged; not covered by this autonomous budget |
| OTA | Existing core-0 task and shared application state | No new task; defer guarded autonomous work while OTA busy, and do not start OTA after consuming the loop's dispatch slot |

PR19 moved large HTTP scratch buffers to checked heap allocation and retained
the default loop stack. It does not make HTTP asynchronous. PR21 allows due
heartbeats during durable retry backoff without promoting operational ONLINE
before pending events are ACKed. B04 retains both behaviors.

Transport settings are **not an end-to-end deadline**. In the pinned core:

- [`NetworkClient::connect(host, ..., timeout)`](https://github.com/espressif/arduino-esp32/blob/3.3.11/libraries/Network/src/NetworkClient.cpp#L310)
  resolves the host before calling the timed IP connect.
- [`NetworkManager::hostByName`](https://github.com/espressif/arduino-esp32/blob/3.3.11/libraries/Network/src/NetworkManager.cpp#L47)
  calls `lwip_getaddrinfo`; it receives no HTTP connect/read timeout.
- [`NetworkClientSecure`](https://github.com/espressif/arduino-esp32/blob/3.3.11/libraries/NetworkClientSecure/src/NetworkClientSecure.cpp#L138)
  also resolves synchronously. Its constructor initializes a separate 120000 ms
  handshake timeout; `MesHttpSession` sets read/connect timeouts, not
  `setHandshakeTimeout`. This is a source setting, not a measured wall-clock bound.

A full worker/task migration would require explicit ownership of configuration,
`rt`, error/UI state, FS and replies. Moving the current helpers to another task
would introduce additional shared-state races. This patch deliberately ships a
smaller dispatch-count bound, with no new threads, queues or HTTP/FS concurrency.
Existing OTA/foreground shared-state interactions are not solved here.

## Behavior and diagnostics

`loopTask` alone owns the budget. Each loop resets it, services scanner/keypad,
then permits at most one of the guarded autonomous service calls. At its actual
entry, the call rechecks queued UART bytes, partial scanner frames, mapped keypad
candidate/held keys, recent operator/web actions, setup/recovery/maintenance/test
modes and OTA activity. Deferral does not consume a retry timestamp or count.
Keypad fault sentinels do not permanently suppress network recovery.

The existing device health response's `hardware` object adds:

- `background_last_work`, `background_last_ms`: last service invocation and elapsed time.
- `background_max_work`, `background_max_ms`: longest completed invocation since boot.
- `background_dispatch_count`: accepted service invocations, **including no-ops**.
- `background_over_100ms_count`: completed invocations lasting at least 100 ms.

These are allocation-free counters/timers, with wrap-safe elapsed arithmetic and
saturating counts. They contain no URLs, credentials, payloads or personal data.
`telemetry_service` can return without HTTP, so it often becomes the last work
with 0 ms. These are not HTTP-request counts. Compare the maximum with the
existing `main_loop_gap_max_ms`; neither field is a live watchdog or percentile.

An operation already running remains synchronous and cannot be preempted by a
new key/scan. One operation can still make multiple requests and FS calls under
its existing semantics. Manual calls, Wi-Fi reconnect/preferred async scan and
existing OTA scheduling are outside this service budget. A held valid key can
intentionally defer background work until release. No new timeout guarantee.

## Verification

- Test first: new host policy test failed to compile with its missing header,
  then passed after implementation.
- Host regression in a disposable, network-disabled container, source and tools
  mounted read-only, one CPU / 512 MiB: **14 C++ suites; 127 Python tests and 5
  subtests passed**. Includes scanner, Wi-Fi cancel, credentials, offline ACK,
  OTA, PR19 and PR21 regression coverage.
- New compiled harness executes the actual `tryStartBackgroundWork`, heartbeat
  scheduler and `maintainConnection` source with fake clock/IO. Five scenarios:
  15000 ms catalog → heartbeat next loop; pending UART → bind next loop at same
  timestamp; OTA → pending retry → heartbeat in backoff; held keypad → offline
  retry with unchanged counters → heartbeat; held keypad → outage scan without
  consuming the scan interval. The simulated times are **not hardware results**.
- Pure policy test covers shared slot exclusion, modes, elapsed/max/count data,
  millis wrap and keypad fault sentinels. A loop contract verifies input precedes
  dispatch and telemetry uses the same budget.
- Independent read-only review found no blocking defect; requested timestamp and
  next-loop eligibility tests are included. Telemetry no-op interpretation and
  unguarded paths are documented above.
- HP local firmware compile not attempted: no installed matching Arduino
  toolchain and disk 96% used. CI retains pinned ESP32 core 3.3.11, verified OTA
  profile and explicit `es3c28p-n16r8-m910-hugeapp-serial` build/verification.
  See PR checks for the exact commit's compile outcome.

## Physical acceptance remaining (Dell owns)

Use only an approved, identified idle test board and its exact profile/artifact.
Capture health before/after catalog, failed-network retry and normal idle loops;
check maximum work/loop gap, scanner and keypad response, heartbeat during retry
backoff and preserved pending ACKs. Exercise degraded DNS/TLS on an isolated test
network: the expected residual is a single blocking request, not a promised
latency ceiling. Verify authenticated OTA behavior only on an OTA-capable test
profile; huge_app remains serial-only. B04 performed no physical test and grants
no rollout/merge approval.
