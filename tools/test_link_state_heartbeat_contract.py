from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text()


def _function_body(signature: str, next_marker: str) -> str:
    start = SOURCE.index(signature)
    end = SOURCE.index(next_marker, start)
    return SOURCE[start:end]


def test_due_heartbeat_runs_between_durable_business_retries():
    maintain = _function_body("void maintainConnection() {", "// ============================================================\n// Arduino setup/loop")
    pending_tx = maintain.split("if (rt.bound && hasPendingTransaction())", 1)[1].split(
        "uint16_t queued = countPendingOfflineEvents();", 1
    )[0]
    offline_queue = maintain.split("uint16_t queued = countPendingOfflineEvents();", 1)[1].split(
        "offlineMode = false;\n  rt.online = serverLinkState", 1
    )[0]

    assert "syncPendingTransaction(false)" in pending_tx
    assert "else serviceHeartbeatIfDue(true)" in pending_tx
    assert "syncOneOfflineEvent()" in offline_queue
    assert "else serviceHeartbeatIfDue(true)" in offline_queue
    assert "} else rt.online = false;" in offline_queue


def test_heartbeat_success_does_not_promote_online_with_pending_work():
    heartbeat = _function_body("bool sendHeartbeat() {", "static bool otaEvent(")
    assert "mayPromoteOperationalLink(true, businessSyncPending, safeDegradedMode)" in heartbeat
    assert "network[\"heartbeat_transport_reachable\"]" in SOURCE
    assert "mes[\"sync_state\"] = businessSyncPending ? \"SYNC_PENDING\"" in SOURCE
    assert "mes[\"online\"] = linkHealth.serverOnline" in SOURCE
    assert "network[\"operational_status\"]" in SOURCE


def test_scheduler_refuses_overlap_and_foreground_or_safe_mode_work():
    scheduler = _function_body("static void serviceHeartbeatIfDue(bool businessSyncPending) {", "void maintainConnection() {")
    assert "otaCheckTaskRunning || otaInstallInProgress" in scheduler
    assert "scannerFrameLength > 0 || ScannerSerial.available() > 0" in scheduler
    assert "!canSendHeartbeat() || recentOperatorAction" in scheduler
    assert "false,  // maintainConnection() is the sole foreground HTTP owner here." in scheduler
