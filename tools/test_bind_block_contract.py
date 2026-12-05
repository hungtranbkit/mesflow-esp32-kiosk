"""Contract: a kiosk refused by the server (bind 401/403) must SHOW it, never just beep."""
import re
from pathlib import Path

SRC = (Path(__file__).resolve().parents[1] / "esp" / "mesflow_app.cpp").read_text(encoding="utf-8")


def body(signature):
    start = SRC.index(signature)
    depth, i = 0, SRC.index("{", start)
    for j in range(i, len(SRC)):
        depth += {"{": 1, "}": -1}.get(SRC[j], 0)
        if depth == 0:
            return SRC[i:j + 1]
    raise AssertionError(signature)


def test_bind_failure_is_classified_and_redraws_ready():
    b = body("bool bindKiosk() {")
    assert "mfbind::classify(rt.lastHttpStatus, errCode, response[\"message\"]" in b
    assert "rt.lastHttpStatus == 401 || rt.lastHttpStatus == 403" in b  # transport errors keep state
    assert "redrawProductionUi()" in b.split("mfbind::classify")[1].split("[BIND] That bai")[0]
    # success and enrollment clear it
    assert b.count("bindBlock = mfbind::Block::NONE;") == 2


def test_ready_screen_shows_block_without_secrets():
    d = body("void drawReady(uint8_t frame) {")
    blk = d.split("bindBlock != mfbind::Block::NONE")[1].split("return;")[0]
    assert "mfbind::title(bindBlock)" in blk and "mfbind::instruction(bindBlock)" in blk
    assert "%.8s" in blk and "DEVICE_UUID" in blk  # 8-char public prefix only
    for secret in ("kioskToken", "DEVICE_SECRET", "enrollmentCode", "WIFI_PASSWORD"):
        assert secret not in blk
    # enrollment-code screen keeps priority over the block screen
    assert d.index("enrollmentPending && enrollmentCode[0]") < d.index("bindBlock != mfbind::Block::NONE")


def test_scan_while_unbound_is_never_silent():
    m = re.search(r"if \(!rt\.bound && !bindKiosk\(\)\) \{(.*?)\n      \}\n      clearRuntimeSelection\(\);", SRC, re.S)
    assert m, "employee-scan bind failure branch"
    branch = m.group(1)
    assert "scanAnsweredByBlockScreen(rt.bound, bindBlock)" in branch
    assert "[SCAN EMP] BLOCKED reason=" in branch and "setUi(UiState::READY)" in branch
    assert 'setError(rt.lastHttpStatus, "CHƯA KẾT NỐI ĐƯỢC MÁY CHỦ")' in branch  # network failure visible too
    assert "return;" in branch


def test_normal_bound_scan_path_unchanged():
    # bound kiosks skip the bind branch entirely and go straight to lookupQr
    seg = SRC.split("if (!rt.bound && !bindKiosk()) {", 1)[1]
    after = seg.split("clearRuntimeSelection();", 1)[1][:1200]
    # lookup runs right away (keys typed meanwhile are captured, see
    # test_lookup_latency_contract.py) and a failed lookup still returns
    assert "const bool lookupOk = lookupQr(line.c_str(), true);" in after
    assert after.index("lookupQr(line.c_str(), true)") < after.index("if (!lookupOk) return;")
    assert "bindKiosk" not in after


def test_status_reports_block_and_never_auto_changes_identity():
    assert 'out += "BindBlock: "' in SRC and 'Serial.printf("BindBlock: %s\\n"' in SRC
    hdr = (Path(__file__).resolve().parents[1] / "esp" / "mesflow_bind_status.h").read_text(encoding="utf-8")
    assert "Preferences" not in hdr and "putString" not in hdr  # display-only policy


def test_heartbeat_403_identity_state_unbinds_in_ram_only():
    i = SRC.index("identity not ACTIVE on server; re-bind")
    blk = SRC[i - 400:i + 120]
    assert "mfbind::heartbeatRevokesBinding(status, mfbind::classify(status" in blk
    assert "rt.bound = false;" in blk and "responseJsonValid" in blk
    for forbidden in ("putString", "clear-token", "kioskToken[0]", "Preferences"):
        assert forbidden not in blk
