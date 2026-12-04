#!/usr/bin/env bash
# Compile the opt-in diagnostic branch. Never package, upload or touch a device.
set -Eeuo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PROFILE="$ROOT/profiles/es3c28p-n16r8-m910-gm65uart1.json"
HEADER="$ROOT/esp/mesflow_build_profile.h"
[[ ! -e "$HEADER" ]] || { echo 'Refusing to replace an existing build profile' >&2; exit 1; }
command -v arduino-cli >/dev/null || { echo "arduino-cli is required" >&2; exit 1; }
source "$ROOT/scripts/toolchain-env.sh"
mf_toolchain_enter "$ROOT" || exit 3
SCANNER_AB_TMP="$(mktemp -d "${TMPDIR:-/tmp}/scanner-ab-compile.XXXXXX")"
trap 'rm -f "$HEADER"; rm -rf "$SCANNER_AB_TMP"' EXIT
python3 - "$PROFILE" "$HEADER" <<'PY'
import json, pathlib, sys
profile = json.loads(pathlib.Path(sys.argv[1]).read_text())
assert profile['status'] == 'VERIFIED'
pathlib.Path(sys.argv[2]).write_text(
    '#pragma once\n#define MESFLOW_HW_PROFILE "' + profile['profile_id'] +
    '"\n#define MESFLOW_BUILD_ID "scanner-ab-dev-compile-only"\n')
PY
SCANNER_AB_FQBN="$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["fqbn"])' "$PROFILE")"
arduino-cli compile --fqbn "$SCANNER_AB_FQBN" --jobs 2 \
  --build-property 'compiler.cpp.extra_flags=-DMESFLOW_SCANNER_AB_DIAGNOSTIC=1' \
  --build-path "$SCANNER_AB_TMP/build" "$ROOT/esp"
test -s "$SCANNER_AB_TMP/build/esp.ino.bin"
echo 'Scanner A/B opt-in compile PASS; temporary binary removed on exit.'
