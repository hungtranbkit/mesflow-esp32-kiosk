"""Source contract (not a hardware test): the OTA Agent is bound to the MESFlow
server whose kiosk token it receives.

2026-12-03 incident: a kiosk switched DEV -> production through
/maintenance/api-url kept the DEV OTA Agent, so checkForOta() sent the
production X-Kiosk-Token to the DEV Agent (which relayed it to DEV MESFlow).
"""
from pathlib import Path
import re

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


SWITCH = code(body("static SwitchStatus commitServerSwitch("))
ADOPT_RT = code(body("static void adoptSwitchedRuntime("))
API = code(body("static void handleMaintenanceApiUrl() {"))
SETUP = code(body("void setup() {"))


def test_every_server_switch_goes_through_the_journal():
    # The maintenance and setup/provision paths both call the single journalled switch;
    # nothing else moves the kiosk to another server at runtime.
    assert API.count("commitServerSwitch(url, true, otaUrl, error)") == 1
    assert code(body("static bool applyConfigJson(")).count("commitServerSwitch(server, false,") == 1
    assert "applyServerChange" not in SOURCE
    writers = [l.strip() for l in code(SOURCE).splitlines() if "SERVER_BASE, sizeof(SERVER_BASE)" in l and "safeCopy" in l]
    # both writes are inside adoptSwitchedRuntime (switch / https migration), after commit() APPLIED
    assert writers == ["safeCopy(SERVER_BASE, sizeof(SERVER_BASE), j.server);"] * 2, writers
    assert ADOPT_RT.count("safeCopy(SERVER_BASE, sizeof(SERVER_BASE), j.server);") == 2
    callers = [l.strip() for l in code(SOURCE).splitlines() if "commitServerSwitch(" in l and "static SwitchStatus" not in l]
    assert len(callers) == 3, callers   # maintenance, setup/provision, boot https migration
    # RAM follows NVS only after an APPLIED commit
    assert SWITCH.index("mfswitch::commit(store, j)") < SWITCH.index("adoptSwitchedRuntime(j, plan, serverChanges, migration, agentChanges,")


def test_switch_drops_the_agent_and_its_origin():
    assert 'mfswitch::putOrRemove(j, mfswitch::Ns::CFG, "ota_agent", agent.c_str());' in SWITCH
    assert 'mfswitch::putOrRemove(j, mfswitch::Ns::CFG, "agent_origin", "");' in SWITCH
    assert "OTA_AGENT_ORIGIN[0] = '\\0';" in ADOPT_RT
    assert "lastOtaCheckAt = 0; otaCheckSucceeded = false; otaAvailableWaitingIdle = false;" in ADOPT_RT


def test_maintenance_pairing_is_checked_before_any_credential_change():
    guard = "\n  if (!mfota::manualAgentAllowedForServer(otaUrl.c_str(), url.c_str())) {"
    assert API.count(guard) == 1  # exact, unconditional guard
    check = API.index(guard)
    assert check < API.index("commitServerSwitch(url, true, otaUrl, error)")
    refused = API[check:API.index("commitServerSwitch(url, true, otaUrl, error)")]
    assert "409" in refused and "return;" in refused


def test_send_time_guards():
    eff = body("inline const char* effectiveAgentBase(const char* agent, AgentSource src, const char* serverBase,", POLICY)
    assert "src == AgentSource::MANUAL && !manualAgentAllowedForServer(agent, serverBase)" in eff
    assert "src == AgentSource::MESFLOW && !mfcred::sameServer(agentOrigin, serverBase)" in eff
    assert "return mfota::effectiveAgentBase(OTA_AGENT_BASE, otaAgentSource, SERVER_BASE, OTA_AGENT_ORIGIN);" in body("static const char* otaAgentBase() {")
    assert "const char* base = otaAgentBase();" in body("static void checkForOta() {")


def test_token_header_senders_are_exactly_the_two_reviewed_paths():
    assert SOURCE.count('"X-Kiosk-Token"') == 2
    assert 'if (rt.kioskToken[0] && !serverSwitchFailClosed) http.addHeader("X-Kiosk-Token", rt.kioskToken);' in body("void addAuthHeaders(HTTPClient& http) {")
    prep = body("static bool prepareCatalogJob(")
    assert "safeCopy(in.url, sizeof(in.url)" in prep and "safeCopy(in.token, sizeof(in.token), rt.kioskToken);" in prep


def test_no_request_follows_a_redirect():
    assert "mfdns::configureRedirects(http_, followRedirects && mfswitch::kFollowRedirects, HTTPC_STRICT_FOLLOW_REDIRECTS);" in SOURCE
    for call in re.findall(r"net\.begin\([^;]*;", code(SOURCE)):
        args = [a.strip() for a in call[len("net.begin("):].split(",")]
        assert len(args) < 6 or args[5] == "false", call


def test_no_insecure_transport_fallback():
    assert "PREFER_PLAIN_HTTP_FOR_MESFLOW" not in SOURCE
    assert '"http://mesflow.net"' not in code(SOURCE)
    assert "return mfswitch::serverUrlAcceptable(value.c_str(), sizeof(SERVER_BASE));" in body("static bool validServerBase(const String& value) {")


def test_boot_order_recovers_before_config_and_checks_origin_before_token():
    assert SETUP.index("recoverServerSwitchAtBoot();") < SETUP.index("loadDeviceConfig();")
    origin = SETUP.index("applyDataOriginPolicyAtBoot();")
    assert SETUP.index("loadPendingTransaction();") < origin < SETUP.index("safeCopy(rt.kioskToken, sizeof(rt.kioskToken), storedToken.c_str());")
    assert "!serverSwitchFailClosed && hasServerConfig() && storedToken.length()" in SETUP
    assert "if (serverSwitchFailClosed || !hasServerConfig()) return false;" in body("bool bindKiosk() {")


def test_catalog_job_from_the_previous_server_is_cancelled_and_never_published():
    assert "serverChangeGeneration = j.generation;" in ADOPT_RT
    prep = body("static bool prepareCatalogJob(")
    assert "catalogJobServerGeneration = serverChangeGeneration;" in prep
    svc = body("static void serviceCatalogJob() {")
    running = svc[:svc.index("return;")]
    assert "catalogJobServerGeneration != serverChangeGeneration" in running and "requestCancel()" in running
    assert "const bool discard = catalogJobOwner.readyExpired(now) || serverChanged;" in svc
    assert svc.index("serverChanged") < svc.index("applyCatalogJob(catalogJobOutput, message, workers, operations, discard)")


def test_quarantined_data_is_never_sent_or_used():
    assert "if(dataOriginQuarantined){setError(-45" in body("bool offlineLookupWorker(const char* qr){")
    assert "if(dataOriginQuarantined){setError(-45" in body("bool offlineLookupOperationAndStart(const char* qr){")
    assert "if(dataOriginQuarantined||safeDegradedMode" in body("bool syncOneOfflineEvent(){")
    assert "if (dataOriginQuarantined) return false;" in body("bool syncPendingTransaction(bool foreground) {")


# ---------------------------------------------------------------- #63 review fixes
def test_every_request_passes_the_strict_https_transport_gate():
    begin = code(body("  bool begin(const String& url,"))
    gate = begin.index("if (!mfswitch::requestUrlAllowed(url.c_str())) {")
    assert gate < begin.index("resolveHostWithDeadline(") < begin.index("beginAtOriginalUrl(")
    assert "return false;" in begin[gate:begin.index("resolveHostWithDeadline(")]
    # the single HTTP session class is the only HTTPClient begin path
    assert code(SOURCE).count("beginAtOriginalUrl(") == 2


def test_bind_never_posts_the_device_secret_to_an_unacceptable_server():
    bind = code(body("bool bindKiosk() {"))
    assert bind.index("if (serverSwitchFailClosed || !hasServerConfig()) return false;") < bind.index("DynamicJsonDocument request")


def test_boot_migrates_insecure_url_after_config_and_before_the_token_load():
    setup = code(body("void setup() {"))
    assert (setup.index("recoverServerSwitchAtBoot();") < setup.index("loadDeviceConfig();") <
            setup.index("migrateInsecureServerUrlAtBoot();") <
            setup.index("if (!serverSwitchFailClosed && hasServerConfig() && storedToken.length()"))
    mig = code(body("static void migrateInsecureServerUrlAtBoot() {"))
    assert "mfswitch::httpsUpgradeOf(SERVER_BASE" in mig and "commitServerSwitch(String(upgraded), false" in mig


def test_switch_recovers_an_existing_journal_before_planning():
    rec = SWITCH.index("mfswitch::recover(pendingStore, pending)")
    assert rec < SWITCH.index("mfswitch::plan(SERVER_BASE")
    assert SWITCH.index("if (serverSwitchFailClosed) {") < SWITCH.index("mfswitch::plan(SERVER_BASE")
    assert "return SwitchStatus::APPLIED;" not in SWITCH[:SWITCH.index("mfswitch::plan(SERVER_BASE")]


def test_clock_only_from_a_verified_tls_heartbeat():
    hb = code(body("bool sendHeartbeat() {"))
    assert 'if (strncmp(SERVER_BASE, "https://", 8) == 0 && response["server_epoch"].is<uint32_t>()) {' in hb


def test_wifi_only_setup_save_carries_the_https_migration():
    cfg = code(body("static bool applyConfigJson(JsonDocument& doc, bool allowWifi, String& error) {"))
    assert cfg.index('mfswitch::httpsUpgradeOf(SERVER_BASE, upgraded') < cfg.index("validServerBase(server)")


def test_every_url_helper_uses_the_strict_authority_parser():
    sw = (ROOT / "esp/mesflow_server_switch.h").read_text(encoding="utf-8")
    cred = (ROOT / "esp/mesflow_server_credential_policy.h").read_text(encoding="utf-8")
    assert "mfurl::parse(url, a)" in code(body("inline bool originOf(", POLICY))
    assert "mfurl::parse(agent, a)" in code(body("inline bool manualAgentAllowedForServer(", POLICY))
    assert "mfurl::parse(url, a)" in code(body("inline bool urlHost(", sw))
    assert "mfurl::parse(url, a)" in code(body("inline bool serverUrlAcceptable(", sw))
    assert "mfurl::parse(a, x) && mfurl::parse(b, y)" in code(body("inline bool sameServer(", cred))
    # no hand-rolled authority scanning left
    for text in (POLICY, sw):
        assert "!= '?' && *end != '#'" not in text and "*e != '?'" not in text
