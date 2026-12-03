"""Source contract (not a hardware test): the OTA Agent is bound to the MESFlow
server whose kiosk token it receives.

2026-12-03 incident: a kiosk switched DEV -> production through
/maintenance/api-url kept the DEV OTA Agent, so checkForOta() sent the
production X-Kiosk-Token to the DEV Agent (which relayed it to DEV MESFlow).
"""
from pathlib import Path

ROOT = Path(__file__).parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text(encoding="utf-8")
POLICY = (ROOT / "esp/mesflow_ota_policy.h").read_text(encoding="utf-8")


def body(signature: str, source: str = SOURCE) -> str:
    start = source.index(signature)
    i = source.index("{", start)
    depth = 0
    for j in range(i, len(source)):
        depth += {"{": 1, "}": -1}.get(source[j], 0)
        if depth == 0:
            return source[i:j + 1]
    raise AssertionError(signature)


def code(text: str) -> str:
    """Executable text only: a commented-out call must not satisfy a contract."""
    out = []
    for line in text.splitlines():
        i = line.find("//")
        while i >= 0 and line.count('"', 0, i) % 2 == 1:  # '//' inside a string literal
            i = line.find("//", i + 2)
        out.append(line if i < 0 else line[:i])
    return "\n".join(out)


SWITCH = code(body("static bool applyServerChange(const String& newServer, String& error) {"))
DROP = code(body("static void dropOtaAgentForServerChange() {"))
API = code(body("static void handleMaintenanceApiUrl() {"))


def test_accepted_server_switch_drops_the_old_agent_before_reporting_success():
    # exactly one success exit, and the Agent is dropped right before it
    tail = SWITCH[SWITCH.rindex("prefs.end();"):]
    assert "\n  dropOtaAgentForServerChange();" in tail  # a statement, not a comment
    assert tail.index("dropOtaAgentForServerChange();") < tail.index("return true;")
    assert SWITCH.count("return true;") == 2  # NO_CHANGE early exit + the single success exit
    # refusals and NO_CHANGE return before the drop: they keep the current pairing
    drop_at = SWITCH.index("dropOtaAgentForServerChange();")
    for early in ("REFUSE_QUEUE_BUSY", "REFUSE_SPARE_OCCUPIED", "Switch::NO_CHANGE) return true;"):
        assert SWITCH.index(early) < drop_at, early
    assert SWITCH.count("dropOtaAgentForServerChange();") == 1


def test_drop_clears_ram_nvs_source_and_check_state():
    assert "OTA_AGENT_BASE[0] = '\\0';" in DROP
    assert "otaAgentSource = mfota::AgentSource::NONE;" in DROP
    assert 'cfg.remove("ota_agent")' in DROP and "saveOtaAgentSource();" in DROP
    for state in ("lastOtaCheckAt = 0", "otaCheckSucceeded = false", "otaAvailableWaitingIdle = false"):
        assert state in DROP, state
    # the helper is defined after the globals it resets (single translation unit)
    assert SOURCE.index("uint32_t lastOtaCheckAt = 0;") < SOURCE.index("static void dropOtaAgentForServerChange() {")


def test_maintenance_pairing_is_checked_before_any_credential_change():
    guard = "\n  if (!mfota::manualAgentAllowedForServer(otaUrl.c_str(), url.c_str())) {"
    assert API.count(guard) == 1  # exact, unconditional guard (no `false &&`, no extra terms)
    check = API.index(guard)
    assert check < API.index("applyServerChange(url, credError)")
    assert check < API.index("safeCopy(SERVER_BASE")
    refused = API[check:API.index("applyServerChange(url, credError)")]
    assert "409" in refused and "return;" in refused


def test_send_time_guard_covers_already_mismatched_manual_agents():
    eff = body("inline const char* effectiveAgentBase(const char* agent, AgentSource src, const char* serverBase) {", POLICY)
    assert "src == AgentSource::MANUAL && !manualAgentAllowedForServer(agent, serverBase)" in eff
    # checkForOta() resolves the Agent through that policy with the CURRENT server
    assert "return mfota::effectiveAgentBase(OTA_AGENT_BASE, otaAgentSource, SERVER_BASE);" in body("static const char* otaAgentBase() {")
    assert "const char* base = otaAgentBase();" in body("static void checkForOta() {")


def test_token_header_senders_are_exactly_the_two_reviewed_paths():
    # addAuthHeaders(): token of the CURRENT server; the catalog job: token and
    # URL snapshotted together at prepare time. A new sender needs the same review.
    assert SOURCE.count('"X-Kiosk-Token"') == 2
    assert 'if (rt.kioskToken[0]) http.addHeader("X-Kiosk-Token", rt.kioskToken);' in body("void addAuthHeaders(HTTPClient& http) {")
    prep = body("static bool prepareCatalogJob(")
    assert "safeCopy(in.url, sizeof(in.url)" in prep and "safeCopy(in.token, sizeof(in.token), rt.kioskToken);" in prep


def test_catalog_job_from_the_previous_server_is_cancelled_and_never_published():
    assert "\n  ++serverChangeGeneration;" in SWITCH
    assert SWITCH.index("++serverChangeGeneration;") < SWITCH.rindex("return true;")
    prep = body("static bool prepareCatalogJob(")
    assert "catalogJobServerGeneration = serverChangeGeneration;" in prep
    svc = body("static void serviceCatalogJob() {")
    running = svc[:svc.index("return;")]
    assert "catalogJobServerGeneration != serverChangeGeneration" in running and "requestCancel()" in running
    assert "const bool discard = catalogJobOwner.readyExpired(now) || serverChanged;" in svc
    assert svc.index("serverChanged") < svc.index("applyCatalogJob(catalogJobOutput, message, workers, operations, discard)")
