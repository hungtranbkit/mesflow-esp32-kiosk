#!/usr/bin/env bash
# Build the Wokwi simulator image for the VERIFIED es3c28p-n16r8-m910-gm65uart1
# profile from the current checkout, with a SYNTHETIC NVS partition preloaded.
#
#   wokwi/build-sim-image.sh [nvs-profile ...]   (default: offline unreachable online-dev)
#
# Output (gitignored): dist/wokwi/
#   esp.ino.bin / esp.ino.elf / esp.ino.merged.bin   firmware exactly as compiled
#   flash-<nvs-profile>.bin                          merged 16 MiB image + NVS
#   sim-manifest.json                                SHAs, commit, fqbn, toolchain
#
# This image is for the simulator ONLY. It is never a release artifact and must
# never be flashed: the NVS holds synthetic Wi-Fi/station values, not a device's.
set -Eeuo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PROFILE_ID="es3c28p-n16r8-m910-gm65uart1"
PF="$ROOT/profiles/$PROFILE_ID.json"
OUT="$ROOT/dist/wokwi"
NVS_GEN="${MESFLOW_NVS_GEN:-}"   # path to esp-idf-nvs-partition-gen's python, see wokwi/README.md
source "$ROOT/scripts/toolchain-env.sh"
mf_toolchain_enter "$ROOT" || exit 3
cd "$ROOT"
profiles=("$@"); (( ${#profiles[@]} )) || profiles=(offline unreachable online-dev)

[[ "$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["status"])' "$PF")" == VERIFIED ]] \
  || { echo "PROFILE_NOT_VERIFIED $PROFILE_ID" >&2; exit 3; }
fqbn="$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["fqbn"])' "$PF")"
commit="$(git rev-parse HEAD)"
dirty="$(git status --porcelain -- esp | wc -l)"
build_id="wokwi-sim.g$(git rev-parse --short=10 HEAD)"
SKETCH="$ROOT/esp"
PROFILE_HEADER="$SKETCH/mesflow_build_profile.h"
PREFIX_MAP="-ffile-prefix-map=$ROOT=/mesflow-esp-kiosk -ffile-prefix-map=$ARDUINO_DIRECTORIES_USER=/arduino-user -ffile-prefix-map=${ARDUINO_DIRECTORIES_DATA:-$HOME/.arduino15}=/arduino15"

backup=""
if [[ -f "$PROFILE_HEADER" ]]; then backup="$(mktemp)"; cp "$PROFILE_HEADER" "$backup"; fi
restore() { if [[ -n "$backup" ]]; then mv "$backup" "$PROFILE_HEADER"; else rm -f "$PROFILE_HEADER"; fi; }
trap restore EXIT
printf '#pragma once\n#define MESFLOW_HW_PROFILE "%s"\n#define MESFLOW_BUILD_ID "%s"\n' "$PROFILE_ID" "$build_id" > "$PROFILE_HEADER"

rm -rf "$OUT"; mkdir -p "$OUT/logs"
echo "===== wokwi sim build $PROFILE_ID ($fqbn) @ $commit ====="
arduino-cli compile --clean --fqbn "$fqbn" --build-path "$OUT/work" --output-dir "$OUT" \
  --build-property "compiler.c.extra_flags=$PREFIX_MAP" \
  --build-property "compiler.cpp.extra_flags=$PREFIX_MAP" \
  --build-property "compiler.S.extra_flags=$PREFIX_MAP" \
  "$SKETCH" > "$OUT/logs/build.log" 2>&1 || { tail -40 "$OUT/logs/build.log"; exit 1; }
tail -3 "$OUT/logs/build.log"
python3 tools/arduino_toolchain.py record --out "$OUT/toolchain.json" >/dev/null

[[ -n "$NVS_GEN" ]] || { echo "NVS_GEN_UNSET: set MESFLOW_NVS_GEN to a python with esp-idf-nvs-partition-gen" >&2; exit 4; }
for p in "${profiles[@]}"; do
  csv="$ROOT/wokwi/nvs/$p.csv"; [[ -f "$csv" ]] || { echo "NVS_PROFILE_MISSING $p" >&2; exit 4; }
  "$NVS_GEN" -m esp_idf_nvs_partition_gen generate "$csv" "$OUT/nvs-$p.bin" 0x5000 > "$OUT/logs/nvs-$p.log"
done

python3 - "$OUT" "$PF" "$commit" "$dirty" "$build_id" "$fqbn" "${profiles[@]}" <<'PY'
import hashlib, json, sys
from pathlib import Path
out, pf, commit, dirty, build_id, fqbn, *profiles = sys.argv[1:]
out = Path(out); prof = json.load(open(pf))
sha = lambda p: hashlib.sha256(Path(p).read_bytes()).hexdigest()
merged = out / "esp.ino.merged.bin"; parts = out / "esp.ino.partitions.bin"
assert merged.is_file() and parts.is_file(), "BUILD_OUTPUT_MISSING"
assert sha(parts) == prof["partition_table_sha256"], "PARTITION_TABLE_MISMATCH"
NVS_OFF, NVS_SIZE = 0x9000, 0x5000           # default_8MB.csv nvs entry, checked below
table = parts.read_bytes()
import struct
nvs = [struct.unpack_from("<HBBII", table, p) for p in range(0, len(table), 32)
       if struct.unpack_from("<H", table, p)[0] == 0x50AA]
assert any(t == 1 and s == 2 and o == NVS_OFF and z == NVS_SIZE for _, t, s, o, z in nvs), "NVS_LAYOUT_MISMATCH"
base = bytearray(merged.read_bytes())
images = {}
for p in profiles:
    blob = (out / f"nvs-{p}.bin").read_bytes(); assert len(blob) == NVS_SIZE
    img = bytearray(base)
    if len(img) < NVS_OFF + NVS_SIZE: img.extend(b"\xff" * (NVS_OFF + NVS_SIZE - len(img)))
    img[NVS_OFF:NVS_OFF + NVS_SIZE] = blob
    (out / f"flash-{p}.bin").write_bytes(img)
    images[p] = {"flash_sha256": sha(out / f"flash-{p}.bin"), "nvs_sha256": hashlib.sha256(blob).hexdigest(),
                 "nvs_csv": f"wokwi/nvs/{p}.csv"}
manifest = {
    "schema": "mesflow-esp-wokwi-sim/1", "purpose": "SIMULATOR_ONLY_NEVER_FLASH",
    "source_commit": commit, "source_dirty_files": int(dirty), "build_id": build_id,
    "profile_id": prof["profile_id"], "fqbn": fqbn,
    "partition_table_sha256": sha(parts), "app_sha256": sha(out / "esp.ino.bin"),
    "elf_sha256": sha(out / "esp.ino.elf"), "merged_sha256": sha(merged),
    "toolchain": json.load(open(out / "toolchain.json")), "images": images,
}
(out / "sim-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
print("SIM_IMAGE_OK", json.dumps({k: manifest[k] for k in ("source_commit", "app_sha256", "build_id")}))
PY
