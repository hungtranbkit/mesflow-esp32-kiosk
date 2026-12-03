# Firmware toolchain lock (#54 / #55)

Every firmware compile, local or CI, uses exactly `toolchain/arduino-toolchain.lock.json`:

| Item | Locked |
| --- | --- |
| arduino-cli | 1.5.1 |
| Core | esp32:esp32 3.3.11 (platform archive SHA-256 `a18203f2…bb62`; tools esp-x32 2601, esp32s3-libs 3.3.11, esptool_py 5.3.1) |
| ArduinoJson | 7.4.3 |
| Adafruit GFX Library | 1.12.6 |
| Adafruit ILI9341 | 1.6.3 |
| Adafruit BusIO | 1.17.4 |
| GFX Library for Arduino | 1.7.0 (JC4827 test profile only) |

For every library the lock records the download URL, the archive SHA-256 and a content-tree SHA-256. For the core it records content-tree SHA-256s of the hardware dir and of the tools that shape the binary.

## Why this set

This is the library set that every Dell-built DEV binary of the last week was compiled with: the soaked `g6724e1e357` (app `549fe1fd…`), its rollback `geaa90418e2` (`7d9ae5e7…`), and the #51 candidate `gfd1ca0575b` (`31b2dc6a…`). On 2026-12-03 the official index archives were verified byte-identical, as content trees, to Dell's `~/Arduino/libraries`.

Until this change, CI pinned a different set (ArduinoJson 6.21.5, GFX 1.13.0, ILI9341 1.7.0). As a result, CI artifacts were different programs from the ones that ran on DEV, for example fd1ca05: CI app `80ec4bf0…` vs Dell `31b2dc6a…`.

## Use

```bash
python3 tools/arduino_toolchain.py install   # once per lock (also run by scripts/setup-arduino.sh)
./scripts/build-ota-release.sh                # refuses with TOOLCHAIN_MISMATCH unless verify passes
```

- **Isolated libraries:** libraries live in `~/.cache/mesflow-esp-kiosk/arduino-user-<lock-sha256[:16]>`, exported as `ARDUINO_DIRECTORIES_USER` by `scripts/toolchain-env.sh`. `~/Arduino/libraries` is never read or changed. Any library there, or any other unlocked library, is invisible to the build.
- **`verify` (runs before every compile) fails on:**
  - a different arduino-cli or core version;
  - a missing tool version;
  - a modified core or tool tree;
  - a missing library, a wrong version, or modified library content;
  - any unlocked library in the sketchbook;
  - any symlink in a library;
  - a symlink in a tool tree that escapes it.
- **`check-build` (runs after every release compile):** reads `build.options.json` and `includes.cache` and fails unless the compiler saw only the locked sketchbook and the locked core.
- **Receipt:** `dist/release/toolchain.json` is written next to the package, not inside it, so the Deploy Agent package format is unchanged. CI uploads it with the release.

## Reproducibility

Release builds are bit-for-bit reproducible for a given commit and lock:
- `SOURCE_DATE_EPOCH` is set to the commit time. It pins the core's `__DATE__`/`__TIME__` diagnostic string and the zip entry times.
- `--clean` means no cached `core.a` from another toolchain or epoch is reused.
- `-ffile-prefix-map` removes the checkout, sketchbook and core paths from `__FILE__` strings and debug info.
- Zip entries are written in a fixed order with fixed permissions.

Measured on Dell, 2026-12-03:

| Experiment | App | OTA zip | Legacy zip |
| --- | --- | --- | --- |
| Same commit, same path, 2 clean builds | identical | identical | identical |
| Same commit, two different checkout paths | identical | identical | identical |
| fd1ca05 rebuilt with the lock (no prefix map/epoch yet) vs the staged `31b2dc6a` | same size; 70 bytes differ: compile time string, app-descriptor ELF hash, image hash | n/a | n/a |

The last row shows that the locked toolchain reproduces the soaked/candidate program code exactly. Only the timestamp and derived hashes differ, which the epoch now pins. **The staged candidate `31b2dc6a` was not rebuilt or replaced** and stays the binary for the DEV step (see `docs/DEPLOY_MANIFEST_M910_DEV_FD1CA05.md`). Binaries built under this lock have different hashes from the earlier Dell builds because the prefix map and epoch change path and date strings. They are new candidates and need their own soak and acceptance before production.

**Reproducible is not the same as identical across commits.** The build id embeds the commit, so every commit has its own hashes. A deploy gate must keep pinning the exact app SHA-256. The parity check between CI and a local build is "same commit + same lock ⇒ same app SHA-256".

## ArduinoJson 7 vs 6: what the owner is choosing

Locking 7.4.3 ships what was soaked. The firmware source was written for v6, and it still compiles because v7 keeps `DynamicJsonDocument`/`BasicJsonDocument` as deprecated shims. Under v7:

1. **No fixed document capacity.** `DynamicJsonDocument doc(N)` ignores `N`, and documents grow on demand. Under v6, a response larger than `N` failed with `NoMemory`. Under v7 it grows until the allocator fails. MES responses are server-controlled; the catalog body is already capped at 1.5 MB before parsing. The fixed per-request ceilings that v6 gave are gone, though.
2. **`doc.capacity() == 0` is not an allocation check.** The catalog `fail-json-alloc` guard is dead code under v7 (its string is absent from v7 binaries). Allocation failure surfaces as `DeserializationError::NoMemory` from `deserializeJson()`, which the code already treats as a parse failure, keeping the stale cache.
3. **PR #52 memory constant.** `kCatalogPsramReserveBytes` (640 KB) assumed a fixed 384 KB v6 document. It must be re-derived from the measured v7 peak, or replaced with a NoMemory/`overflowed()`-based check.
4. `memoryUsage()` is deprecated in v7. It is used only in a diagnostic log.

Items 1–3 are follow-ups, not part of this toolchain change. If the owner decides to go back to v6, change the lock in one place; the old CI artifacts show v6 also compiles. That would need a new soak, because no v6 binary has DEV field evidence for the #47/#49/#51 line.
