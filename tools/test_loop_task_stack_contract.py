from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
STACK_FLAG = "-DARDUINO_LOOP_STACK_SIZE=24576"


def test_release_and_manual_build_paths_use_tls_safe_loop_stack():
    scripts = (
        "scripts/build-ota-release.sh",
        "scripts/build.sh",
        "scripts/build-ota.sh",
        "scripts/flash.sh",
        "scripts/auto-flash.sh",
    )
    for relative in scripts:
        source = (ROOT / relative).read_text(encoding="utf-8")
        assert STACK_FLAG in source, f"{relative} must size loopTask for TLS verification"

