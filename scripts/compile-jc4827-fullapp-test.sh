#!/usr/bin/env bash
set -Eeuo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
FQBN='esp32:esp32:esp32s3:FlashSize=4M,PartitionScheme=huge_app,PSRAM=opi,CDCOnBoot=cdc'
PROFILE="$ROOT/profiles/jc4827w543-n4r8-nv3041a-qspi-test.json"

python3 - "$PROFILE" <<'PY'
import json, sys
with open(sys.argv[1], encoding="utf-8") as source:
    profile = json.load(source)
assert profile["status"] == "TEST_ONLY_UNVERIFIED_PRODUCT"
assert profile["release_eligible"] is False
assert profile["ota_capable"] is False
assert profile["layout_status"] == "UNACCEPTED_COMPILE_ONLY"
PY

command -v arduino-cli >/dev/null || { echo "arduino-cli is required" >&2; exit 1; }
source "$ROOT/scripts/toolchain-env.sh"
mf_toolchain_enter "$ROOT" || exit 3
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/jc4827-fullapp-compile.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "Compile-only JC4827 full application: profile=TEST_ONLY_UNVERIFIED_PRODUCT"
echo "FQBN: $FQBN (4 MiB flash, huge_app single slot, max app 3,145,728 bytes)"
echo "No package, upload, serial release or OTA command is run by this script."
arduino-cli compile \
  --fqbn "$FQBN" \
  --warnings all \
  --build-path "$TMP_DIR/build" \
  --build-property 'compiler.cpp.extra_flags=-DMESFLOW_PROFILE_JC4827_COMPILE_ONLY -DMESFLOW_COMPILE_ONLY_UNVERIFIED_PRODUCT' \
  "$ROOT/esp" 2>&1 | tee "$TMP_DIR/compile.log"

APP_BIN="$TMP_DIR/build/esp.ino.bin"
[[ -s "$APP_BIN" ]] || { echo "full-app compile produced no app binary" >&2; exit 1; }
APP_BYTES="$(stat -c '%s' "$APP_BIN")"
APP_SHA256="$(sha256sum "$APP_BIN" | awk '{print $1}')"
(( APP_BYTES <= 3145728 )) || { echo "App size $APP_BYTES exceeds huge_app slot 3145728" >&2; exit 1; }
echo "FULL_APP_TEST_ONLY_BYTES=$APP_BYTES"
echo "HUGE_APP_SLOT_BYTES=3145728"
echo "SLOT_REMAINING_BYTES=$((3145728 - APP_BYTES))"
echo "TEMP_BINARY_SHA256=$APP_SHA256"
echo "Binary is temporary evidence only; removed at script exit."
