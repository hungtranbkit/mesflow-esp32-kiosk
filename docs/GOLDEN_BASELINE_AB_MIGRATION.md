# Golden Baseline: migrate Máy 2 (84:C7:BB:79:39:84) from huge_app serial to the A/B OTA profile

Tracker: #36 (comment 7431561209). Status: **PLAN ONLY**. Nothing has been written, reset or flashed. Every step below is human-operated over USB on the Dell bench, with the owner present.

## 1. Evidence: current board vs target profile

| Region | Máy 2 now (`es3c28p-n16r8-m910-hugeapp-serial`) | Target (`es3c28p-n16r8-m910-gm65uart1`, VERIFIED) | Evidence |
| --- | --- | --- | --- |
| Partition table @0x8000 | `huge_app`, sha `aaae2888…` | `default_8MB`, sha `1d9cca96…` | Both regenerated with core 3.3.11 `gen_esp32part.py`; bytes equal the profile hashes. The 12-05 board read gives aaae2888. |
| Bootloader @0x0 | IDF **v5.4.1** (19,968-B prefix sha `f7bfa5af…`) | Arduino 3.3.11 / IDF v5.5.5, sha **`31b3c1be…`** (19,968 B), `bootloader_requirement: esp32s3-arduino-3.3.11-rollback-enabled` | The locked build's bootloader is **byte-identical** to the bootloader on DEV `:39:6C`, an A/B board that already took OTAs. Máy 2's value comes from its full 11-29 backup. |
| otadata @0xE000 (0x2000) | `f94c5d78…` (initial, seq 1/0 → ota_0) | Same bytes (`boot_app0.bin`) | Both board backups and the build output match. Not written. |
| NVS @0x9000 (0x5000) | identity `mf_identity`, config, `evt_counter`, `mf_ota` | **Same offset and size** | Not written, so preserved. Proof is the NVS hash taken before and after the write, while the chip is still stopped (step 5). |
| app0 | 0x10000, 0x300000 | 0x10000, 0x330000. app1 0x340000, 0x330000 | The CI app `b5aa52b2…` (main 4fdf00f, 1,527,120 B) fits both slots. A locked local rebuild is bit-identical. |
| LittleFS (`spiffs`) | 0x310000, 0xE0000 = 224 blocks | 0x670000, 0x180000 = 384 blocks | **Mismatch.** See §2. |
| coredump | 0x3F0000 | 0x7F0000 | Diagnostic only. |

## 2. Layout mismatches and decisions

1. **The offline journal, catalog, offline sessions and action queue CANNOT be carried over.** LittleFS records `block_count` in its superblock.
   - A 224-block image refuses to mount as 384 blocks (LFS_ERR_INVAL, reproduced on the host with littlefs 2.11).
   - The data also changes offset.
   - **Decision:** drain the device first. The gate requires OfflineQ 0, Pending NO, offline sessions 0, and 0 OPEN server sessions for the UUID. Accept that local telemetry/action-queue lines and the catalog cache are discarded; the catalog downloads again.
   - The old region stays only inside the full backup.
2. **A blank data partition breaks both offline mode and OTA.**
   - The firmware mounts with `LittleFS.begin(false)` and never formats on boot.
   - `otaLocalSelfCheck()` needs `fsReady` before it marks a new image valid. Without a filesystem, every later OTA would **roll back after 15 min**.
   - **Decision:** write a pre-formatted blank LittleFS image at 0x670000.
   - The stock `mklittlefs` 4.0.2 image is **not usable**: it records name_max 255, and a config with the device's `CONFIG_LITTLEFS_OBJ_NAME_LEN=64` refuses it (verified on the host).
   - The image used here mirrors esp_littlefs 1.22.2 / core 3.3.11 exactly: block 4096, 384 blocks, name_max 64, read/prog 128, lookahead 128, cache 512, disk v2.1. It is generated with littlefs-python 0.19.1 (littlefs 2.11), and a host mount plus read/write test passes.
   - Device mount is **not proven** until step 7.
3. **Bootloader replacement is required.** The OTA artifact requires the 3.3.11 rollback-enabled bootloader, and whether the v5.4.1 bootloader supports rollback is unproven. Write the exact `:39:6C` bootloader bytes.
   - A bad bootloader is recoverable: the ROM USB-Serial/JTAG download mode is in mask ROM, so the full-backup restore in §5 always remains possible.
4. **Unique identity.** OTA keys on `DEVICE_UUID`, which is unique (0f2d2ad3…). But `device_id` is still the shared `ESP32-KIOSK-001`, so event ids collide (ESP #72, mesflow #87, both open). **This blocks the Golden Baseline acceptance, not the migration.**

## 3. Bundle (Dell): `~/workspace/task-artifacts/esp-ota-golden-20261205/migration/`

| File | Offset | sha256 |
| --- | --- | --- |
| `bootloader-arduino3.3.11-0x0.bin` | 0x0 | `31b3c1be45dc5a76aa85c82540d6787b675e711eaf11021a5eea7e36f469c6de` |
| `partitions-default8MB-0x8000.bin` | 0x8000 | `1d9cca96de0fe07ad7fc0648b9878ddecd9ce565e38b589ad20fea698ed4c80c` |
| `app-gm65uart1-4fdf00f-0x10000.bin` | 0x10000 | `b5aa52b2cf54f37a32551276b61e85cb68c963cbac52639c70845f9808d5b6ea` |
| `littlefs-blank-default8MB-spiffs-0x670000.bin` | 0x670000 | `4f59203d79345a6b6e427e423cbc6a44aa2f0078070d60184dbd49a6e84ed9ba` |
| `otadata-boot_app0-0xe000.reference.bin` | (not written) | `f94c5d786a7a8fab06ac5d10e33bf37711a6697636dc037559ea19cc410a17f0` |

## 4. Human-operated USB runbook (daytime, owner at the kiosk, no other lane on the port)

```sh
E=~/.arduino15/packages/esp32/tools/esptool_py/5.3.1/esptool
P=/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_84:C7:BB:79:39:84-if00
K=~/workspace/task-artifacts/esp-ota-golden-20261205/migration
B=~/secure-backups/may2-ab-$(date -u +%Y%m%dT%H%M%SZ); install -d -m 700 "$B"
NR="--chip esp32s3 -p $P --before no-reset --after no-reset"
```

0. **Gates.** Stop on any failure.
   - `cd $K && sha256sum -c SHA256SUMS` passes, and `fuser $P` is empty.
   - Read-only `status` shows OfflineQ 0, Pending NO, sessions=0, and the LCD is idle.
   - The server shows 0 OPEN sessions for UUID 0f2d2ad3.
   - The owner confirms the 15-minute window.
1. **Enter download mode** with the only reset: `$E --chip esp32s3 -p $P --after no-reset read-flash 0x8000 0xC00 $B/pt-before.bin`. Its sha must be `aaae2888…`.
2. **Full backup in 1 MiB chunks.** The single 16 MiB read aborted at 84% on 12-05.
   ```sh
   for i in $(seq 0 15); do $E $NR read-flash $((i*0x100000)) 0x100000 $B/part$(printf %02d $i).bin || break; done
   cat $B/part??.bin > $B/full-flash.bin
   test $(stat -c %s $B/full-flash.bin) -eq 16777216
   $E $NR verify-flash 0x0 $B/full-flash.bin   # on-chip digest == backup
   chmod 600 $B/*
   ```
   This backup contains credentials. Keep it in the 0700 directory and never copy it to repos or chat.
3. **Record the protected regions:**
   ```sh
   dd if=$B/full-flash.bin of=$B/nvs-before.bin bs=4096 skip=9 count=5 status=none
   dd if=$B/full-flash.bin of=$B/otadata-before.bin bs=4096 skip=14 count=2 status=none
   sha256sum $B/full-flash.bin $B/nvs-before.bin $B/otadata-before.bin > $B/SHA256SUMS
   ```
   `otadata-before` must equal `f94c5d78…`. If it does not, STOP: the plan assumes the initial otadata.
4. **Write.** One call, four regions, no erase-all. NVS (0x9000–0xDFFF) and otadata are not addressed.
   ```sh
   $E $NR write-flash 0x0 $K/bootloader-arduino3.3.11-0x0.bin 0x8000 $K/partitions-default8MB-0x8000.bin \
      0x10000 $K/app-gm65uart1-4fdf00f-0x10000.bin 0x670000 $K/littlefs-blank-default8MB-spiffs-0x670000.bin
   ```
5. **Verify while the chip is still stopped:**
   ```sh
   $E $NR verify-flash 0x0 $K/bootloader-arduino3.3.11-0x0.bin 0x8000 $K/partitions-default8MB-0x8000.bin \
      0x10000 $K/app-gm65uart1-4fdf00f-0x10000.bin 0x670000 $K/littlefs-blank-default8MB-spiffs-0x670000.bin
   $E $NR verify-flash 0x9000 $B/nvs-before.bin 0xe000 $B/otadata-before.bin   # NVS + otadata untouched
   ```
6. **Boot.** Use `$E --chip esp32s3 -p $P --before no-reset --after watchdog-reset read-mac`. Never use an RTS reset: on this board it leaves the chip in ROM download mode.
7. **Accept the migration.** Read-only `status` and health must show all of the following:
   - build `20261128.0007.g4fdf00f5a6` and profile gm65uart1;
   - **same UUID 0f2d2ad3**, Bound YES, the same Wi-Fi slots and server;
   - `LittleFS : READY` with total 1,572,864;
   - OfflineQ 0, the catalog reloaded, heartbeat 200;
   - an LCD at "Chờ quét thẻ";
   - one employee card plus one op scan.

## 5. Restore

- **Before step 6, or if step 7 fails:** download mode is still reachable through the ROM (USB re-enumeration or BOOT+RST).
  1. `$E --chip esp32s3 -p $P --after no-reset write-flash 0x0 $B/full-flash.bin`, then `verify-flash 0x0 $B/full-flash.bin`, then the watchdog exit from step 6.
  2. This restores the exact pre-migration chip, including NVS as backed up minutes earlier.
- An app-only fallback onto the old layout is **not** supported, because the partition table differs. Restore the full image instead.

## 6. OTA acceptance after migration (separate gated window)

1. **Release gates:**
   - A v2 Agent is required: mesflow-agent main `5888e1d` (2.24.49, merged #1). **Production `deploy.mesflow.net` still runs 2.24.37, the legacy engine**: no profile pinning, no claims, no instance scope.
   - Use an isolated or test Agent instance. Pointing the bench device at it requires an owner-approved config step.
   - Upload the release with `tools/verify_ota_release.py` PASS.
   - Assign the device's profile, then preview, then force **selected device only** in the existing Agent OTA tab, which already supports preview, selected targets, cancel and retry. No new UI is needed.
2. **A→B:** OTA to a newer build (B). Expect DOWNLOADING → FLASHING → REBOOTING → VERIFYING, then SUCCESS only after `OTA_HEALTHCHECK_OK` for the pinned artifact. The device must run from app1.
3. **Rollback:** on the next OTA, power-cycle twice within the first 60 s after the new image boots, while it is still PENDING_VERIFY. The bootloader must return to the previous slot. The Agent shows `OTA_ROLLBACK`, recorded as FAILED, not SUCCESS.
4. **Interrupted download:** cut Wi-Fi mid-download. Expect `OTA_SIZE_MISMATCH`/`DOWNLOAD_TIMEOUT`, the running image unchanged, then a retry with backoff that succeeds after reconnect.
5. **Journal across OTA:** queue one offline event, run the OTA, and confirm the event drains after boot. This works because LittleFS is not touched by OTA.

## 7. Known gates (HOLD until closed)

- **Unique `device_id`:** ESP #72 / mesflow #87.
- **Firmware profile check:**
  - The check `HW_PROFILE[0] && profile[0] && …` intentionally accepts a profile-less offer from the legacy Agent; `tools/test_legacy_agent_ota.py` pins this.
  - Make it fail-closed only **after** every production Agent runs ≥2.24.49. Until then, fleet OTA through the legacy Agent has no profile pinning, so no fleet rollout.
- **Boot ACK semantics:**
  - The local mark-valid requires LittleFS + Wi-Fi + 60 s.
  - The Agent SUCCESS requires an `OTA_HEALTHCHECK_OK` that is sent only after mark-valid with the MES link online.
  - Server reachability is deliberately not a rollback trigger.
- Device-side mount of the generated LittleFS image is proven only at step 7.
