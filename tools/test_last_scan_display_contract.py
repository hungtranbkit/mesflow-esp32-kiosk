from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text(encoding="utf-8")


def function_body(signature: str) -> str:
    start = SOURCE.rindex(signature)
    opening = SOURCE.index("{", start)
    depth = 0
    for index in range(opening, len(SOURCE)):
        if SOURCE[index] == "{":
            depth += 1
        elif SOURCE[index] == "}":
            depth -= 1
            if depth == 0:
                return SOURCE[opening + 1 : index]
    raise AssertionError(f"unterminated function: {signature}")


def test_uart_summary_is_recorded_before_qr_classification_and_lookup():
    body = function_body("void dispatchScannerFrame(const char* reason)")
    record = body.index("recordLastScan(")
    classify = body.index("mfqr::isDataByte")
    dispatch = body.index("handleSerialLine(scannerText)")
    assert record < classify < dispatch
    assert "mfls::Source::UART" in body
    assert "LastScanCompletion completion" in body


def test_suppressed_scan_is_framed_for_diagnostics_only():
    body = function_body("static void finishSuppressedScannerFrame(const char* reason)")
    assert "mfls::Result::REST" in body
    assert "mfls::Source::UART" in body
    assert "handleSerialLine" not in body
    assert "dispatchScannerFrame" not in body
    reader = function_body("void readScannerCommands()")
    assert "scannerSuppressed) finishSuppressedScannerFrame" in reader
    assert 'else dispatchScannerFrame("CR_LF")' in reader
    assert 'else dispatchScannerFrame("TIMEOUT")' in reader


def test_overflow_fails_closed_without_dispatching_truncated_prefix():
    body = function_body("void dispatchScannerFrame(const char* reason)")
    overflow = body.index("if (scannerFrameOverflow)")
    record_error = body.index("mfls::Result::FRAME_ERROR", overflow)
    clear = body.index("clearScannerFrame();", record_error)
    dispatch = body.index("handleSerialLine(scannerText)")
    assert overflow < record_error < clear < dispatch
    assert "never dispatch a truncated QR prefix" in body


def test_lcd_and_health_expose_only_safe_metadata():
    for field in (
        '"scanner_suppressed"',
        '"scanner_byte_count"',
        '"scanner_last_byte_age_ms"',
        '"last_scan_kind"',
        '"last_scan_source"',
        '"last_scan_result"',
        '"last_scan_preview"',
        '"last_scan_bytes"',
        '"last_scan_age_ms"',
        '"last_scan_lookup_ms"',
        '"last_scan_elapsed_ms"',
        '"last_scan_http_status"',
    ):
        assert field in SOURCE
    header = function_body("static void drawLastScanHeaderRow()")
    assert "summary.preview" in header
    assert "privacyExpired" in header
    assert "lastScanSourceShort" in header
    assert "lastScanResultShort" in header
    assert "TAM NGHI QUET" in header


def test_build_label_comes_from_running_firmware_macros_and_shared_header():
    label = function_body("static void drawFirmwareBuildLabel()")
    assert "FW_VERSION" in label and "FW_BUILD_ID" in label
    assert 'snprintf(label, sizeof(label), "%.6s %.7s"' in label
    header = function_body("void drawIndustrialHeader(uint16_t statusColor = C_OK)")
    assert "drawFirmwareBuildLabel();" in header
    assert 'device["firmware_build"] = FW_BUILD_ID' in SOURCE


def test_scanner_payload_is_not_logged_or_reflected_in_debug_response():
    assert 'Serial.printf("[SCANNER STRING]' not in SOURCE
    assert 'Serial.print("HEX  :' not in SOURCE
    assert 'Serial.print("DATA :' not in SOURCE
    assert 'remoteLogf("VIRTUAL SCAN: %s"' not in SOURCE
    assert '"Da gui vao kiosk nhu may quet: " + payload' not in SOURCE
    assert 'logHttpEndpoint("GET", path);' in SOURCE
    assert 'query ? " query=[redacted]"' in SOURCE


def test_duplicate_guard_keeps_only_bounded_fingerprint():
    body = function_body("void dispatchScannerFrame(const char* reason)")
    assert "static uint64_t lastFingerprint" in body
    assert "static String lastDispatchedScan" not in body
