# JC4827W543 NV3041A QSPI test evidence

This is a display-only test-board receipt, not proof that any Kimex production kiosk is a JC4827W543. Keep the adapter test-only and inactive. No firmware was flashed as part of this proof.

## Hardware receipt already present in this repository

- MCU/module: ESP32-S3-WROOM-1-N4R8; 4 MiB QSPI flash; 8 MiB OPI PSRAM.
- Display: NV3041A, 480x272, QSPI; backlight GPIO1 active high.
- QSPI: CS45, SCK47, D0=21, D1=48, D2=40, D3=39.
- Historical test connection: COM5; MAC `a4:cb:8f:ec:1d:9c`. This is not authenticated current kiosk inventory and has no production UUID join.
- Receipt provenance in git: `docs/hardware/JC4827W543_TEST_PROFILE.md` was first recorded in the canonical integration history; it does not include a schematic/photo attachment or board revision identifier. Treat the pin map as test receipt data, not as a universal JC4827W543 revision guarantee.
- The public board repo's `Docs/4.3 inches IO pin distribution.pdf` maps touch SCL=GPIO4, SDA=GPIO8, INT=GPIO3, reset=GPIO38; UART1 TX/RX=GPIO17/18; UART0 TX/RX=GPIO43/44. These are candidate public-doc pins, not a confirmed owner-board revision receipt. Its companion specifications PDF describes an ESP32-4827S043N/R/C family but names the display chip `ST3401A`, while the public project README says NV3041A. This discrepancy must be resolved from the exact physical board revision/marking before product integration.

## Public references and license

- Board/project reference: [profi-max/JC4827W543_4.3inch_ESP32S3_board](https://github.com/profi-max/JC4827W543_4.3inch_ESP32S3_board), fetched source revision `089cad41d664e3a814077a779fd1bbe7e2fada4e`. Its public repository root has no `LICENSE`/`COPYING` file. We use it only as factual reference and do not copy its source code.
- Related configuration notes: [ralsina/esposito GUITION_DISPLAY_CONFIG.md](https://github.com/ralsina/esposito/blob/main/GUITION_DISPLAY_CONFIG.md). This is secondary documentation and does not prove owner-board revision/wiring.
- Display dependency: [moononournation/Arduino_GFX](https://github.com/moononournation/Arduino_GFX), Library Manager package `GFX Library for Arduino` 1.7.0, fetched source revision `568b4de7bfa8dbd468dd44d163e468ea9b88e54c`. The library repository includes its license text (`license.txt`, BSD License). The package exposes `Arduino_ESP32QSPI` and `Arduino_NV3041A`; its source has an ESP Arduino core major-version 3 implementation path. Exact compatibility is verified here only by the compile on ESP32 Arduino core 3.3.11.

## Test-only build and resource limits

- Standalone adapter: `tests/arduino/jc4827_nv3041a/jc4827_nv3041a.ino`; profile record: `profiles/jc4827w543-n4r8-nv3041a-qspi-test.json`.
- Build settings: `esp32:esp32:esp32s3:FlashSize=4M,PartitionScheme=huge_app,PSRAM=opi,CDCOnBoot=cdc`.
- Local clean compile: Arduino CLI 1.5.1, ESP32 core 3.3.11, GFX Library for Arduino 1.7.0; proof app 385,072 bytes / 3,145,728 byte app slot (12%), SHA256 `cbc10dde4d22af0225b4e76d05eef262da284937ce6dc8da2229e0c223e541e0`. This proves only the isolated display adapter fits the selected single-slot test partition, not that the full kiosk application fits.
- `huge_app` has one app slot. OTA/rollback is not supported by this test layout; do not assume OTA or package this sketch for delivery. No 4 MiB dual-slot product partition has been verified.
- CI runs the existing legacy host/release gates first, then separately compiles this proof sketch. The test-only profile is excluded by the existing release builder because it is not `VERIFIED`.

## Pin conflicts and unverified interfaces

- QSPI pins do not overlap the legacy keypad/touch I2C GPIO16/15 or GM65 RX GPIO44 at a numeric-pin level. However, the public JC pin-distribution sheet labels GPIO44 as UART0 RX, colliding with the legacy scanner assignment/routing; UART/debug use must be resolved before combining them. Public touch candidates GPIO8/4 differ from the product I2C pins 16/15, but actual touch wiring remains unverified.
- GPIO45 is QSPI CS on this board but the legacy application uses GPIO45 as the backlight pin during deep sleep. Combining this adapter with the app requires an explicitly reviewed profile-specific sleep/backlight policy.
- Touch variant and its actual pins are not identified in the receipt. The public examples mention capacitive GT911 and resistive XPT2046 variants; do not select either without physical evidence. GM65 and keypad connectivity on this board are also unknown.
- Production pilot remains blocked until an authorized fresh receipt joins the exact UUID and MAC to the board revision, pin/wiring profile, partition table, idle/no-session state, and verified backup/rollback path. Do not reset, erase, flash, OTA, or change NVS/auth/config while those gates are absent.

## Owner evidence needed to advance

Provide one of: (a) clear photos of both board sides plus readable revision/markings and the attached scanner/keypad/touch wiring, or (b) the board's invoice/receipt and exact manufacturer revision plus its official pinout/schematic. If the board is currently available over USB, provide its physical connection location or an authorized, read-only capture path and confirm it is idle; first read must capture identity/version/partition without issuing reset or write commands. For any pilot, also supply/approve a known-good firmware backup and a proven rollback route compatible with the board's actual partition.

## Full-app compile-only adapter (source baseline 5.6.17 / PR13)

- The source-only adapter is selected with `MESFLOW_PROFILE_JC4827_COMPILE_ONLY`; the isolated build script additionally requires `MESFLOW_COMPILE_ONLY_UNVERIFIED_PRODUCT`. It uses Arduino_GFX 1.7.0's NV3041A panel and QSPI bus on only the receipt display pins. The legacy ES3C28P profile retains its Adafruit ILI9341/SPI implementation and defaults.
- If accidentally loaded, this build starts only the display on documented backlight GPIO1, shows a compile-only banner, then halts before NVS, Wi-Fi, authentication, OTA, or MES requests. Scanner UART/GPIO44, touch/keypad I²C, keypad commands, touch commands, screenshot RAM-readback, and sleep are disabled in this mode. GPIO45 is only the QSPI CS assigned by the display bus; it is never used as the legacy sleep backlight.
- Existing shared UI coordinates remain logical 240x320 while the panel is 480x272. No UI reflow, clipping acceptance, typography fit, touch-coordinate mapping, or visual QA is claimed. Profile field `layout_status=UNACCEPTED_COMPILE_ONLY` keeps this explicit; full kiosk usability is not accepted.
- The test script compiles the complete app for 4 MiB flash / `huge_app` (one 3,145,728-byte app slot), checks size, and deletes its temporary binary. It does not emit OTA or serial packages. Profile remains `TEST_ONLY_UNVERIFIED_PRODUCT`, `ota_capable=false`, and excluded from both release builders.
- Required hardware evidence before a product build: exact board revision/controller marking; confirmed QSPI timing/orientation/backlight behavior; complete wiring for scanner, keypad and touch with GPIO44/UART0 and GPIO45/QSPI-CS conflicts resolved; 4 MiB partition readback and backup/rollback strategy; then display layout/touch visual qualification. No JC firmware has been flashed.
