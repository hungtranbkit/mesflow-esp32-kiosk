"""Contract: QR diagnostic mode is local, temporary, sanitized and never production."""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text(encoding="utf-8")
HEADER = (ROOT / "esp/mesflow_qr_diag.h").read_text(encoding="utf-8")


def body(signature):
    start = SOURCE.index(signature)
    depth, i = 0, SOURCE.index("{", start)
    while True:
        depth += {"{": 1, "}": -1}.get(SOURCE[i], 0)
        i += 1
        if depth == 0:
            return SOURCE[start:i]


def test_frame_recorded_before_any_dispatch_and_not_dispatched_in_diag_mode():
    d = body("void dispatchScannerFrame(const char* reason) {")
    rec, diag = d.index("qrDiagRing.record(diag)"), d.index("if (qrDiagScreen.active) {")
    assert rec < diag < d.index("recordLastScan(") < d.index("handleSerialLine(scannerText)")
    block = d[diag:d.index("qrDiagFinishSeq = seq;")]
    assert '"DIAG_ONLY"' in block and "clearScannerFrame();" in block and "return;" in block
    assert "handleSerialLine" not in block and "lookupQr" not in block


def test_serial_log_and_screen_use_masked_text_only_unless_debug():
    d = body("void dispatchScannerFrame(const char* reason) {")
    log = d[d.index('"[QR DIAG] seq='):d.index("if (qrDiagScreen.active) {")]
    assert "diag.masked" in log and "diag.full" not in log
    draw = body("static void drawQrDiagScreen() {")
    assert "(qrDiagScreen.debug && e->full[0]) ? e->full : e->masked" in draw


def test_ram_only_no_persistence_or_telemetry():
    code = re.sub(r"//[^\n]*", "", HEADER)
    for forbidden in ("LittleFS", "Preferences", "nvs_", "emitActionEvent", "File ", "#include \"mesflow_"):
        assert forbidden not in code, forbidden
    assert re.findall(r"#include <(\w+)>", code) == ["cstddef", "cstdint", "cstdio", "cstring"]
    for fn in ("static void drawQrDiagScreen() {", "static void serviceQrDiag() {"):
        b = body(fn)
        assert "emitActionEvent" not in b and "httpPost" not in b and "LittleFS" not in b


def test_operator_access_and_temporary():
    rec = body("static void handleRecoveryMenuKey(char key) {")
    # 5.6.21: reachable as menu 8 and (unchanged) as Thông tin thiết bị > 8.
    assert "key == '8'" in rec and "case '8':" in rec
    assert rec.count("openQrDiagFromRecoveryMenu();") == 2
    assert "qrDiagScreen.open(millis())" in body("static void openQrDiagFromRecoveryMenu() {")
    assert "Screen::open" not in HEADER  # open() always clears debug
    assert "void open(uint32_t now) { active = true; debug = false;" in HEADER
    assert "serviceQrDiag();" in body("void loop() {")
    assert "qrDiagScreen.close();" in body("void startSetupPortal(const char* reason) {")
    keys = body("void handleKeypadKey(char key) {")
    assert keys.index("qrDiagScreen.active") < keys.index("handleRecoveryMenuKey(key)")
