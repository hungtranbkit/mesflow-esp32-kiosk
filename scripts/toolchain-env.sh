# shellcheck shell=bash
# Source from every firmware build/compile script (#54/#55):
#   source "$ROOT/scripts/toolchain-env.sh"; mf_toolchain_enter "$ROOT"
# Points arduino-cli at the isolated, lock-keyed sketchbook (never
# ~/Arduino/libraries), verifies cli/core/tools/libraries against
# toolchain/arduino-toolchain.lock.json (versions + content hashes), and pins
# __DATE__/__TIME__ to the commit time so a rebuild of a commit is
# bit-identical. Any mismatch aborts the build with TOOLCHAIN_MISMATCH.
mf_toolchain_enter() {
  local root="$1"
  local envs
  envs="$(python3 "$root/tools/arduino_toolchain.py" env)" || { echo "ERROR: TOOLCHAIN_LOCK_UNREADABLE" >&2; return 3; }
  eval "$envs"
  python3 "$root/tools/arduino_toolchain.py" verify || { echo "ERROR: TOOLCHAIN_MISMATCH (see above); build refused" >&2; return 3; }
  SOURCE_DATE_EPOCH="$(git -C "$root" log -1 --format=%ct HEAD)"
  export SOURCE_DATE_EPOCH
  echo "TOOLCHAIN_LOCK_SHA256=$(sha256sum "$root/toolchain/arduino-toolchain.lock.json" | cut -d' ' -f1) SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH"
}
