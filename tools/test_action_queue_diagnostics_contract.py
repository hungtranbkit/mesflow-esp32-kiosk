from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text()


def test_action_queue_validation_reports_each_non_payload_failure_class():
    validator = SOURCE.split("bool validateActionQueueFile(", 1)[1].split("bool recoverActionQueueFiles(", 1)[0]
    for marker in (
        "FileIssue::OPEN_FAILED",
        "FileIssue::READ_FAILED",
        "FileIssue::JSON_NO_MEMORY",
        "FileIssue::JSON_INVALID",
        "FileIssue::NON_OBJECT",
        "FileIssue::RECORD_TOO_LARGE",
        "failedRecord = recordIndex",
        "f.position() < expectedSize",
    ):
        assert marker in validator


def test_recovery_failure_reasons_cover_preserved_backup_and_temp_paths():
    recovery = SOURCE.split("bool recoverActionQueueFiles(", 1)[1].split("size_t actionQueueBytes(", 1)[0]
    for marker in (
        "failureForBlockedPrimaryRecovery",
        "failureForPrimaryPreserve(false)",
        "RecoveryStep::BACKUP_RESTORE",
        "RecoveryStep::TEMP_RESTORE",
        "actionQueueHealthy=false",
    ):
        assert marker in recovery


def test_serial_and_health_diagnostics_expose_only_codes_and_metadata():
    status = SOURCE.split("static void consolePrintStatus() {", 1)[1].split("static void consolePrintHelp()", 1)[0]
    health = SOURCE.split("static void handleDeviceHealthApi() {", 1)[1].split("static String webConsolePage()", 1)[0]
    for marker in ("Telemetry:", "actionQueueCount()", "actionQueueDiagnostic.fileSize", "actionQueueDiagnostic.writtenBytes"):
        assert marker in status
    for marker in (
        'mes["telemetry_storage_reason"]',
        'mes["telemetry_storage_file_issue"]',
        'mes["telemetry_storage_record_index"]',
        'mes["telemetry_storage_expected_bytes"]',
        'mes["telemetry_storage_written_bytes"]',
    ):
        assert marker in health
    assert "payload.c_str()" not in status
    assert "serializeJson(event" not in status


def test_action_queue_append_writes_exactly_one_lf_and_checks_both_writes():
    append = SOURCE.split("bool enqueueActionPayload(", 1)[1].split("bool emitActionEvent(", 1)[0]
    assert "f.print(payload)" in append
    assert "f.write('\\n')" in append
    assert "actionAppendComplete(payload.length(), payloadWritten, newlineWritten)" in append
    assert "f.println(payload)" not in append
