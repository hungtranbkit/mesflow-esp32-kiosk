from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text()


def _operation_scan_body() -> str:
    start = SOURCE.index("if (isOperationQr(line.c_str())) {")
    online = SOURCE.index("if (!lookupQr(line.c_str(), false))", start)
    return SOURCE[start:online + len("if (!lookupQr(line.c_str(), false))")]


def test_operation_scan_uses_recent_authenticated_heartbeat_only_for_read_lookup():
    body = _operation_scan_body()
    assert "lastHeartbeatTransportOk && lastHeartbeatSuccessAt" in body
    assert "now - lastHeartbeatSuccessAt <= 2UL * HEARTBEAT_MS" in body
    assert "hasPendingTransaction() || countPendingOfflineEvents() > 0" in body
    assert "mflink::shouldUseOfflineOperationLookup(lookupInputs)" in body
    assert "offlineLookupOperationAndStart(line.c_str())" in body
    assert "lookupQr(line.c_str(), false)" in SOURCE


def test_operation_worker_guard_precedes_online_and_offline_lookup():
    body = _operation_scan_body()
    guard = body.index("if (!rt.hasWorker || !rt.workerQr[0])")
    offline = body.index("offlineLookupOperationAndStart(line.c_str())")
    online_input = SOURCE.index("lookupQr(line.c_str(), false)")
    assert guard < offline
    assert "WORKER_REQUIRED" in body[guard:offline]
    assert online_input > SOURCE.index("if (isOperationQr(line.c_str())) {")


def test_normal_operation_lookup_remains_authenticated_api_lookup():
    start = SOURCE.index("bool lookupQr(const char* qr, bool expectingWorker) {")
    end = SOURCE.index("void resetForNextWorker();", start)
    lookup = SOURCE[start:end]
    heartbeat_start = SOURCE.index("bool sendHeartbeat() {")
    heartbeat_end = SOURCE.index("static bool otaEvent(", heartbeat_start)
    heartbeat = SOURCE[heartbeat_start:heartbeat_end]

    assert "httpGetJson(path, response, true, &filter)" in lookup
    assert "addAuthHeaders(http)" in heartbeat
    assert "lookupQr(line.c_str(), false)" in _operation_scan_body()
