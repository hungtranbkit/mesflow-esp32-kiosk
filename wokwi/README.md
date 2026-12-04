# Wokwi virtual QA rig (ESP32-S3 kiosk), opt-in and advisory

This rig runs the real kiosk firmware in the Wokwi simulator against synthetic mocks. It is a development aid only:

- It is never a release, flash or OTA gate.
- A simulator PASS is not hardware evidence.
- Every result names its kind:

| kind | what actually ran |
|---|---|
| `STATIC` | catalog/YAML sync, `wokwi-cli lint --offline`, image manifest vs HEAD |
| `HOST` | existing g++ tests of the firmware policy headers (`tests/host/`) |
| `MOCK` | the two custom-chip mocks compiled natively against a stub API (`wokwi/tests/`). This proves the mocks, not the firmware |
| `SIM` | a real Wokwi simulation of the real firmware image. Needs `WOKWI_CLI_TOKEN` |

Statuses:

- **PASS / FAIL**: the check ran and passed or failed.
- **SKIP**: not applicable, or not simulatable; the reason is given.
- **BLOCKED**: could not run, because of no token, the quota guard, a stale image, or a missing opt-in.

## Baseline for the next virtual image

- **Source:** current `main` @ `e972e51` (FW 5.6.17, includes PR #71 dual-baud scanner fix). The image must be rebuilt from this revision before any SIM run; no simulation pass is claimed.
- **Profile:** the VERIFIED `es3c28p-n16r8-m910-gm65uart1` profile.
- **FQBN:** `esp32:esp32:esp32s3:FlashSize=16M,PartitionScheme=default_8MB,PSRAM=opi,CDCOnBoot=cdc`.
- **Toolchain:** the locked one (`toolchain/arduino-toolchain.lock.json`, core 3.3.11).
- **Partition table:** `wokwi/build-sim-image.sh` refuses any table other than the profile's `1d9cca96…`.
- **Image (not a release artifact):** a `--clean` compile, then the merged 16 MiB image with a **synthetic** NVS partition (0x9000, 0x5000) written in.
  - `dist/wokwi/sim-manifest.json` records the commit, the app, ELF and merged SHA-256, and each NVS image SHA.
  - The image is `SIMULATOR_ONLY_NEVER_FLASH`.

Synthetic NVS profiles (`wokwi/nvs/*.csv`):

| profile | Wi-Fi | server | used by |
|---|---|---|---|
| `offline` | `SIM-NO-AP-0000` (does not exist) | `https://kiosk-sim.invalid` | S01–S11 |
| `unreachable` | `Wokwi-GUEST` | `https://kiosk-sim.invalid` (NXDOMAIN) | S12 |
| `online-dev` | `Wokwi-GUEST` | `https://dev.mesflow.net` | S13, opt-in only |

All profiles share these settings:

- station `SIM-ST-01` and device `SIM-WOKWI-01`;
- `mesflow_cfg/scan_baud=9600`;
- the keypad mapping `mf_keypad` (rows P0..P3, columns P4..P6).

They hold no token and no real identity. The kiosk token, if any, is issued at bind time.

## Rig vs. real board

| real (ES3C28P, `esp/mesflow_app.cpp`) | simulator part | fidelity |
|---|---|---|
| ESP32-S3 N16R8, USB-Serial-JTAG console | `board-esp32-s3-devkitc-1`, `flashSize 16`, `psramSize 8`, `psramType octal`, `serialInterface USB_SERIAL_JTAG` | Wokwi marks this part "undocumented" (lint info). The CPU clock is simulated |
| ILI9341 240x320 SPI: CS10 DC46 MOSI11 SCK12 MISO13 BL45, RST −1 | `wokwi-ili9341` on the same pins | framebuffer only: no panel inversion or timing |
| GM65/GM865 TX → GPIO44 (UART1 RX), 9600 per NVS | custom chip `gm65-scanner` (`chips/gm65-scanner.chip.c`) TX → `esp:RX` (GPIO44) | replays fixed synthetic frames at a set baud: no optics, EEPROM or command protocol |
| PCF8574T + 3x4 keypad at I2C 0x20..0x27, SDA16 SCL15 (shared with touch) | custom chip `pcf8574-keypad`, quasi-bidirectional P0..P7 | scripted key presses: no bounce, ghosting, INT or bus faults |
| FT6336G touch at 0x38 | none | not simulated (N03) |

Custom-chip notes:

- Chip attributes are integers only (official chips API), so each scripted frame or key program is chosen by number (`program`).
- `startMs` sets when a program starts, in simulated time, after boot.

## Scenarios (`scenarios/catalog.json` is the single source)

The runner renders `scenarios/<id>.yaml`. `tools/test_wokwi_qa.py` checks that the committed copies match the catalog.

| id | covers |
|---|---|
| S01 | boot, NVS preload, LCD, keypad detect, OFFLINE, `task_wdt=READY`, console `status`, screenshot |
| S02 | employee QR over the real UART1 framing |
| S03 | operation before employee is refused, then employee + operation |
| S04 | fragmented frame: a 30 ms gap stays one frame; a 120 ms gap splits at the 50 ms timeout (regression boundary) |
| S05 | back-to-back burst + DUPLICATE inside 3 s (no double count) |
| S06 | binary/control bytes → `UNKNOWN_QR`; 300-byte burst → `FRAME_ERROR`, never dispatched; recovery |
| S07 | printed PO6391 OP01 label, Vietnamese UTF-8 preserved (70 bytes); regression of #16 |
| S08 | wrong baud (module 115200, kiosk 9600): nothing is accepted as a MESFlow QR, no crash |
| S09 | keypad `1`,`2`,`#` decoded through the synthetic mapping |
| S10 | console `restart` → clean second boot with NVS intact |
| S11 | 145 s idle with scans and keys: ESP-IDF heap trend (`--heap-csv`); min free ≥ 30000 and drop ≤ 8192 |
| S12 | Wi-Fi up, server unreachable (`.invalid`): scan stays local, no crash (public gateway DNS only) |
| S13 | **opt-in:** enrolment against isolated `dev.mesflow.net` with a synthetic kiosk, pending admin approval |

Every SIM scenario also fails on panic, backtrace, abort, a task-WDT trigger, `[SAFE MODE]`, a stack canary or a load/store fault.

The `startMs` timings are first estimates in simulated time. Re-calibrate them from the first real run's `serial.log` if a scenario fails on timing only.

### Not simulated

These report SKIP with a reason:

- **N01: Wi-Fi reconnect.** It needs a toggleable AP, which is a paid plan. The HOST policy tests cover the logic.
- **N02: forced watchdog reset.** No fault hook is added to product firmware.
- **N03: touch.**
- **N04: GM65 optics and EEPROM.**
- **N05: power cut during flash writes.**
- **N06: OTA.**
- **N07: real panel.**

These stay **HIL** (spare board on Dell USB, `docs/` bench runbook). This rig never claims to cover them.

## Commands

```bash
# one-time, user scope (done on Dell 2026-12-03): pinned CLI, verified sha256
gh release download v0.29.1 -R wokwi/wokwi-cli -p wokwi-cli-linuxstatic-x64 -O ~/.wokwi/bin/wokwi-cli
echo "3c9d6da007d008a3822ab468318037285440055132c59fd659d7306e40f14258  $HOME/.wokwi/bin/wokwi-cli" | sha256sum -c - && chmod +x ~/.wokwi/bin/wokwi-cli
python3 -m venv ~/.cache/mesflow-nvsgen && ~/.cache/mesflow-nvsgen/bin/pip install esp-idf-nvs-partition-gen==0.1.9

MESFLOW_NVS_GEN=~/.cache/mesflow-nvsgen/bin/python wokwi/build-sim-image.sh   # dist/wokwi/ (gitignored)
python3 wokwi/run-wokwi-qa.py --no-sim        # STATIC + HOST + MOCK, never contacts Wokwi
python3 wokwi/run-wokwi-qa.py --only S01 S07  # + real simulations (needs WOKWI_CLI_TOKEN)
python3 wokwi/run-wokwi-qa.py --emit-yaml     # after editing catalog.json
```

Output goes to `dist/wokwi-qa/<stamp>/`. Exit codes: 0 = no FAIL or BLOCKED, 1 = any FAIL, 2 = BLOCKED only. Each run writes:

- `results.json` and `summary.md`;
- per scenario: `serial.log`, `cli.log`, `heap.csv`, `screenshots/*.png`, and the generated `wokwi.toml`, `diagram.json` and `scenario.yaml`.

## Activating the simulator (admin, about 2 min, free)

The token is never pasted into chat, an issue, a PR or a commit.

1. Sign in at <https://wokwi.com> and open <https://wokwi.com/dashboard/ci>.
2. Create a CI token. It starts with `wok_` and is 44 characters long.
3. On Dell, in your own shell, store it in a file that only your user can read:
   ```bash
   install -m 600 /dev/null ~/.config/mesflow-wokwi.env
   printf 'WOKWI_CLI_TOKEN=%s\n' "$(read -rsp 'token: ' t; echo "$t")" > ~/.config/mesflow-wokwi.env
   ```
   Then run it with `set -a; . ~/.config/mesflow-wokwi.env; set +a; python3 wokwi/run-wokwi-qa.py --only S01`.
4. For GitHub, add the repository secret `WOKWI_CLI_TOKEN` (Settings → Secrets and variables → Actions). Then start **Wokwi virtual QA (manual, opt-in)** from the Actions tab.

### Quota

- **Free plan:** 50 simulated minutes per rolling 30 days, and 5 min of wall clock per session. The official getting-started page states this.
- **Local runs:** the runner keeps a ledger at `~/.local/state/mesflow-wokwi/ledger.json` and BLOCKS a scenario that would exceed `--monthly-minutes` (default 45).
- **Full catalog cost:** about 14.3 simulated minutes per run (the sum of the timeouts, an upper bound) (S13 excluded), so run subsets.
- **CI:** the manual workflow takes a per-run cap (`max_sim_minutes`, default 6) and never triggers on push or PR. The offline checks are in the normal `host-tests` job, which needs no token and spends no Wokwi quota.

## Integrations

- **QA Center:** `python3 -m qualification.cli esp-virtual --esp-repo <checkout>` (mesflow-qa-center PR).
  - Suite `esp_virtual`, `required=0`.
  - Drivers are `WOKWI_SIM` and `HOST_TEST`, never `ESP_HIL`.
  - Evidence is stored with the firmware commit and the image SHA.
- **ProjectFlow:** local-CI gate `wokwi-virtual-qa-offline` (projectflow-workspace-manager PR).
  - Opt-in (`LOCAL_CI_ALLOW_WOKWI_QA=1`), informational, offline only.
  - Gates get no secrets.
- **Agent skills and MCP (not registered yet; they need the token):**
  - The skills are `wokwi/skills`, MIT. Install them with `/plugin marketplace add wokwi/skills`, then `/plugin install wokwi@wokwi-skills`, typed by the user in Claude Code.
  - The MCP server is `wokwi-cli mcp` (experimental). Register it per worktree with `claude mcp add --scope local wokwi -- ~/.wokwi/bin/wokwi-cli mcp`, with `WOKWI_CLI_TOKEN` in that shell's environment.
  - Both consume the same CI quota.
