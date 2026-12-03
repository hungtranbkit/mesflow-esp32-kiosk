"""Source contract: kiosk credentials are scoped per MESFlow server, a server
change never deletes the production credential, bind shows the enrollment
code, and LAN provisioning needs maintenance (not a hardware test)."""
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


def test_both_config_paths_go_through_server_switch_before_replacing_url():
    api = body("static void handleMaintenanceApiUrl() {")
    assert "commitServerSwitch(url, true, otaUrl, error)" in api and "409" in api
    assert "safeCopy(SERVER_BASE" not in api  # RAM follows NVS inside the switch only
    cfg = body("static bool applyConfigJson(JsonDocument& doc, bool allowWifi, String& error) {")
    assert cfg.index("commitServerSwitch(server, false,") < cfg.index("copyConfigValue(SERVER_BASE")
    assert "if (switched != SwitchStatus::APPLIED) return false;" in cfg
    # server change no longer counts as an identity change that wipes the token
    ident = cfg[cfg.index("bool identityChanged"):cfg.index(";", cfg.index("bool identityChanged"))]
    assert "SERVER_BASE" not in ident


# The per-server stash/restore decisions moved to the pure mfswitch::plan()
# (tests/host/test_server_switch.cpp) and every write to one atomic redo
# journal; tools/test_server_switch_firmware.py runs the real code with an NVS
# failure or power cut at every single write. These contracts pin the wiring.
def test_switch_plans_slots_purely_and_writes_them_through_the_journal():
    sw = body("static SwitchStatus commitServerSwitch(")
    assert "mfswitch::plan(SERVER_BASE, newServer.c_str(), rt.kioskToken, STATION_CODE," in sw
    assert "mfswitch::addCredentialEntries(j, plan.target)" in sw
    assert "unsentBusinessRecords() && !toDataOrigin" in sw
    unsent = body("static bool unsentBusinessRecords() {")
    assert "hasPendingTransaction()" in unsent and "countPendingOfflineEvents()" in unsent
    assert "REFUSE_SPARE_OCCUPIED" in sw and "REFUSE_QUEUE_BUSY" in sw
    for bad in ('prefs.remove("alt_token")', 'putString("token"', 'prefs.remove("token")'):
        assert bad not in sw, bad  # no direct credential writes outside the journal


def test_nvs_failure_never_runs_ram_ahead_of_storage():
    sw = body("static SwitchStatus commitServerSwitch(")
    commit = sw.index("mfswitch::commit(store, j)")
    assert sw.index("Outcome::NOT_COMMITTED") > commit and sw.index("Outcome::PENDING_REBOOT") > commit
    assert sw.index("enterServerSwitchFailClosed(\"PENDING_REBOOT\")") < sw.index("adoptSwitchedRuntime(")
    assert "KHÔNG có gì thay đổi" in sw  # NOT_COMMITTED says nothing changed


def test_token_is_bound_only_for_its_issuing_server():
    setup = body("void setup() {")
    assert "mfcred::tokenUsableFor(true, storedTokenServer.c_str(), SERVER_BASE)" in setup
    assert 'putString("token_srv", SERVER_BASE)' in body("static bool saveCurrentCredential() {")
    # Durable-write failure behavior is executed in test_enrollment_display.py.


def test_bind_shows_enrollment_code_and_still_sends_device_secret():
    bind = body("bool bindKiosk() {")
    assert 'request["device_secret"] = DEVICE_SECRET;' in bind
    assert '"KIOSK_ENROLLMENT_PENDING"' in bind and "computeEnrollmentCode(local)" in bind
    assert "DEVICE_SECRET" not in bind[bind.index("KIOSK_ENROLLMENT_PENDING"):]  # never logged
    ready = body("void drawReady(uint8_t frame) {")
    assert "enrollmentCode" in ready and "!rt.bound && enrollmentPending" in ready


def test_lan_provision_requires_maintenance_and_token_not_published_otherwise():
    assert "return maintenanceMode && provisionWeb.hasHeader" in body("static bool provisionAuthorized() {")
    for sig in ("static void sendDeviceInfo(WebServer& web) {", "static void broadcastDiscovery() {"):
        b = body(sig)
        assert 'if (maintenanceMode) doc["provision_token"] = provisionToken;' in b
        assert b.count('doc["provision_token"]') == 1
