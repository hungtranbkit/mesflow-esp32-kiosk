# ESP Kiosk project context

## Canonical source and safety boundaries

- Canonical firmware is `main` at `8687c97a5fc25da3b15c76db9d0e1c94c8fa86ec`, version 5.6.17. The production application remains the ES3C28P/ILI9341 source; this task does not change it or its version.
- Shared application source and separate evidence-backed hardware profiles are the product model. Only profiles with `status: VERIFIED` enter `scripts/build-ota-release.sh`; serial-only profiles remain explicit and cannot be substituted for OTA profiles. Do not infer identity, pins, partitions, or OTA capability from a model label or USB descriptor.
- New-board work is on `agent/codex/jc4827-nv3041a-proof-20261129`, isolated from the release worktree. The JC4827W543 adapter is a standalone compile proof under `tests/arduino/`, with an inactive test-only profile. It is not a product/release binary.

## JC4827W543 NV3041A evidence and limits

- Repository receipt `docs/hardware/JC4827W543_TEST_PROFILE.md` identifies a separate COM5 test board with ESP32-S3-WROOM-1-N4R8, 4 MiB flash, 8 MiB OPI PSRAM, NV3041A QSPI 480x272, CS45/SCK47/D0=21/D1=48/D2=40/D3=39 and backlight GPIO1. It is not joined to a production kiosk UUID. The public board repo does not expose a license file in its root tree; no vendor code is copied into this repository.
- The vendor repository's IO map labels GPIO44 as UART0 RX, while legacy GM65 uses RX44; its public PDFs also disagree on NV3041A versus ST3401A. These conflicts require exact physical revision/wiring evidence before product integration.
- Arduino_GFX Library Manager package 1.7.0 provides `Arduino_ESP32QSPI` and `Arduino_NV3041A`; its code has an ESP Arduino core 3.x path. The project toolchain is Arduino ESP32 core 3.3.11. The isolated proof compile is 385,072 bytes against the 4 MiB `huge_app` single app slot (3,145,728 bytes). This does not prove the complete MESFlow app fits and does not establish OTA/rollback.
- GPIO45 is QSPI CS on this board and the legacy app uses GPIO45 for the deep-sleep backlight path: those roles conflict. Existing product pins include GM65 RX GPIO44 and shared keypad/touch I2C SDA16/SCL15. Public JC docs candidate touch I2C GPIO8/4 and UART1 GPIO17/18 are not verified on the receipt board. Touch C/R variant and product wiring remain unverified.
- Keep JC profile inactive and USB provisioning OFF. Do not flash or activate until exact device UUID/MAC, board revision and peripheral wiring, partition table, idle state, and verified backup/rollback are joined in an authorized receipt. `huge_app` here is single-slot; no OTA is assumed.

## Verification and next action

- At this branch, a clean isolated display compile passed with Arduino CLI 1.5.1, ESP32 core 3.3.11 and GFX Library for Arduino 1.7.0. App size is 385,072/3,145,728 bytes, SHA256 `cbc10dde4d22af0225b4e76d05eef262da284937ce6dc8da2229e0c223e541e0`. Focused profile/release tests: 8 passed; `git diff --check` passed. Existing CI release job builds verified legacy profiles; new proof CI job requires both host and release jobs first.
- Current kiosk1 read-only USB inventory shows `/dev/ttyACM0` with USB serial MAC `28:84:85:85:75:10`, not the historical test-board MAC `a4:cb:8f:ec:1d:9c`; no serial session was opened. No exact board/UUID/partition/idle/backup/rollback join exists, so no pilot or production write is authorized.
- PR #13 is open from this branch to `main`; source commit `1fe9ae87a5a520a47fd197f463264aca97b0b634`. Initial exact-head host-tests passed; both workflow build-release jobs were still running, and review had not been recorded. This context-only follow-up commit will trigger fresh PR checks; do not merge until the new exact head has all checks and review.
- No firmware version bump, release/OTA package, production change, or hardware write was made.
