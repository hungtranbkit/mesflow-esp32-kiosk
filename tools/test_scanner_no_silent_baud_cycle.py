"""Regression guard: a dropped scanner frame must never change the UART baud.

Field incident 2026-12-04 (board on firmware build g5a342f1588, single-slot
hugeapp-serial profile): the GM65 sent at 115200 while the stored baud was 9600.
One badge scan arrived as 1 garbage byte, the frame was dropped with no LCD
feedback, and the old content-based auto-detect silently moved the receiver
9600 -> 57600. Each further scan would rotate again (57600 -> 38400 -> 19200 ->
115200), so the scanner looked dead and drifted with every attempt.

Main replaced that path in 37abe0d (PR #40): baud changes only through the
error-gated UART policy (repeated receive errors) or the console command, and
a MANUAL_FIXED baud is pinned. These contracts keep the old path from coming back.
"""
import re
from pathlib import Path

ROOT = Path(__file__).parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text()


def body(signature: str) -> str:
    start = SOURCE.index(signature)
    i = SOURCE.index("{", start)
    depth = 0
    for j in range(i, len(SOURCE)):
        depth += {"{": 1, "}": -1}.get(SOURCE[j], 0)
        if depth == 0:
            return SOURCE[i:j + 1]
    raise AssertionError(signature)


def test_content_based_auto_baud_is_gone():
    for banned in ("SCANNER_BAUD_CANDIDATES", "noteScannerFrameGarbage", "scannerBaudConfirmed"):
        assert banned not in SOURCE, banned


def test_reattach_only_from_console_command_or_error_gated_recovery():
    callers = [m.start() for m in re.finditer(r"\breattachScanner\(", SOURCE)]
    definition = SOURCE.index("static void reattachScanner(uint32_t baud)")
    owners = {
        "String applyScannerBaudCommand(const String& arg)",
        "static void recoverScannerUartIfNeeded()",
    }
    spans = {sig: (SOURCE.index(sig), SOURCE.index(sig) + len(body(sig)) + 200) for sig in owners}
    for pos in callers:
        if pos == definition + len("static void "):
            continue
        assert any(a <= pos < b for a, b in spans.values()), SOURCE[max(0, pos - 200):pos + 40]


def test_recovery_is_error_gated_and_manual_baud_is_pinned():
    recover = body("static void recoverScannerUartIfNeeded()")
    assert "scannerUartPolicy.poll(" in recover
    assert "evidence=REPEATED_ERRORS" in recover
    policy = (ROOT / "esp/mesflow_scanner_uart_policy.h").read_text()
    assert re.search(r"!manual\s*&&\s*!proven\s*&&\s*lineStreak_\s*>=\s*2", policy)
    assert "return current == 115200 ? 9600 : 115200;" in policy  # two field speeds only


def test_frame_dispatch_never_touches_the_receiver():
    # Every scanned frame (valid, non-MESFlow or garbage) goes through here.
    dispatch = body("void dispatchScannerFrame(const char* reason)")
    for banned in ("reattachScanner", "noteScannerFrameGarbage", "ScannerSerial.begin",
                   "ScannerSerial.updateBaudRate", "putUInt(\"scan_baud\""):
        assert banned not in dispatch, banned
