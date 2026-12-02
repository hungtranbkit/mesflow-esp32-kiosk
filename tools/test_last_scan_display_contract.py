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
    assert "mfscan::inputSuppressed(scannerRestScheduleSuppressed," in reader
    assert 'dispatchScannerFrame("CR_LF")' in reader
    assert 'dispatchScannerFrame("TIMEOUT")' in reader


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
    assert "mfls::formatUnknownStatusRow" in header
    assert "lastScan.result == mfls::Result::UNKNOWN" in header
    assert "TAM NGHI QUET" in header


def test_build_label_comes_from_running_firmware_macros_and_shared_header():
    label = function_body("static void drawFirmwareBuildLabel()")
    assert "FW_VERSION" in label and "FW_BUILD_ID" in label
    assert 'snprintf(label, sizeof(label), "%.6s %.6s"' in label
    assert "HEADER_LAYOUT.build.bounds" in label
    assert "drawTextBox(label" in label
    header = function_body("void drawIndustrialHeader(uint16_t statusColor = C_OK)")
    assert "drawFirmwareBuildLabel();" in header
    assert "HEADER_LAYOUT.deviceNumber.bounds" in header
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


def test_ready_scan_detail_refreshes_on_frame_result_and_privacy_age():
    record = function_body("static void recordLastScan(")
    completion = function_body("~LastScanCompletion()")
    service = function_body("static void serviceLastScanDisplay()")
    dispatch = function_body("void dispatchScannerFrame(const char* reason)")
    assert "refreshLastScanDisplay();" in record
    assert "refreshLastScanDisplay();" in completion
    assert "refreshLastScanDisplay();" in service
    assert "lastScan.result = mfls::Result::UNKNOWN;\n    refreshLastScanDisplay();" in dispatch
    assert "const bool acceptedFormat = employee || operation;" in dispatch
    assert "summary.preview" in function_body("static void drawLastScanReadyDetail()")
    header_paint = function_body("static void drawLastScanHeaderRow()")
    ready_paint = function_body("static void drawLastScanReadyDetail()")
    assert header_paint.index("paintHeader(row, color") < header_paint.index("tft.fillRect")
    assert ready_paint.index("paintRestNotice(restNotice, restColor") < ready_paint.index("tft.fillRect")
    assert ready_paint.index("paintReadyDetail(line, color") < ready_paint.rindex("tft.fillRect")
    assert "privacyJustExpired" in service
    assert "lastScanHeaderSecond" not in SOURCE


def test_full_redraw_and_owner_change_invalidate_cached_scan_regions():
    ready = function_body("void drawReady(uint8_t frame)")
    header = function_body("void drawIndustrialHeader(uint16_t statusColor = C_OK)")
    cache = (ROOT / "esp/mesflow_last_scan_display_cache.h").read_text()
    assert "lastScanRenderCache.invalidate();" in ready
    assert "lastScanRenderCache.invalidateHeader();" in header
    assert "setScreenOwner(ownsScreen)" in function_body("static void serviceLastScanDisplay()")
    assert "invalidate();" in cache


def test_layout_reserves_last_scan_row_before_all_screen_content():
    layout = (ROOT / "esp/mesflow_header_layout.h").read_text()
    assert "{6, 36, 228, 16}" in layout
    assert "{6, 52, 228, 58}" in layout
    assert "{10, 52, 220, 16}" in layout
    assert "HEADER_LAYOUT.pageTitle" in SOURCE
    assert "HEADER_LAYOUT.sectionLabel" in SOURCE
    assert 'drawSectionLabel("MESFLOW")' not in SOURCE
    assert 'drawSectionLabel("KẾT THÚC")' not in SOURCE
    assert "SCREEN_LEFT_MARGIN, 70, 216, 30" in SOURCE
    assert "SCREEN_LEFT_MARGIN, 78, 216, 78" in SOURCE
    assert "SCREEN_LEFT_MARGIN, 70, 216, 50" in SOURCE


def test_scan_diagnostics_do_not_own_overlay_screens_or_sleep_activity():
    owner = function_body("static bool lastScanDisplayOwnsScreen()")
    record = function_body("static void recordLastScan(")
    handler = function_body("void handleSerialLine(String line)")
    loop = function_body("void loop()")
    for guard in ("maintenanceMode", "setupPortalActive", "keypadTestActive",
                  "keypadCalibrationRequested", "recoveryMenuActive",
                  "recoveryCountdownShown", "enrollmentPending", "otaInstallInProgress"):
        assert guard in owner
    assert "lastInputAtMs" not in record
    assert "rest-window frames update Last Scan only" in SOURCE
    assert "lastInputAtMs = millis();" in handler
    assert loop.index("serviceLastScanDisplay();") < loop.index("if (keypadTestActive)")
    assert "lastScanRenderCache.setScreenOwner(ownsScreen)" in function_body("static void serviceLastScanDisplay()")
    assert "millis() / 1000UL" not in function_body("static void serviceLastScanDisplay()")


def test_three_review_fixes_are_wired_to_the_production_call_paths():
    handler = function_body("void handleSerialLine(String line)")
    keypad = function_body("void serviceKeypad()")
    record = function_body("static void recordLastScan(")
    assert handler.index("captureInputContext(") < handler.index("line.trim();")
    assert "inputContext.source" in handler and "applyAcceptedInputMetadata(inputContext, lastScan.summary" in handler
    assert "inputContext.source != mfls::Source::KEYPAD" in handler
    assert "lastScan.workflowOutcome.begin();" in record
    assert "recordWorkflowOutcome(lastScan.workflowOutcome," in handler
    assert "recordWorkflowLookup(lastScan.workflowOutcome" in handler
    assert "offlineLookupWorker(line.c_str())" in handler
    assert "offlineLookupOperationAndStart(line.c_str())" in handler
    assert "workflowOutcome.accepted" in function_body("~LastScanCompletion()")
    assert "stateBeforeScan" not in function_body("~LastScanCompletion()")
    assert "stateBeforeScan" not in SOURCE
    assert "mfrecovery::cancelWifiSetupHold(" in keypad
    assert "redrawProductionUi();" in keypad
    assert "recoveryCountdownShown, anotherOverlayOwnsScreen" in SOURCE


def test_rest_exit_discards_queued_uart_until_quiet_before_dispatch():
    update = function_body("static void updateScannerRest()")
    reader = function_body("void readScannerCommands()")
    assert "mfscan::leavingSuppressedWindow(wasScheduledRest, next)" in update
    assert "scannerRestBoundaryDiscarding = true;" in update
    assert "mfscan::inputSuppressed(scannerRestScheduleSuppressed,\n                                    scannerRestBoundaryDiscarding)" in reader
    assert "finishSuppressedScannerFrame(\"CR_LF\")" in reader
    assert "finishSuppressedScannerFrame(\"TIMEOUT\")" in reader
    assert "millis() - scannerRestBoundaryLastByteAt >= SCANNER_FRAME_TIMEOUT_MS" in reader
