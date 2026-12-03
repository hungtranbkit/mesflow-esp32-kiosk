from pathlib import Path
import re


ROOT = Path(__file__).resolve().parents[1]
APP = (ROOT / "esp/mesflow_app.cpp").read_text(encoding="utf-8")
POLICY = (ROOT / "esp/mesflow_bounded_dns_policy.h").read_text(encoding="utf-8")


def test_http_session_gates_host_resolution_before_http_request():
    begin = APP[APP.index("class MesHttpSession") : APP.index("static void addJsonHeaders")]
    assert "resolveHostWithDeadline(" in begin
    assert begin.index("resolveHostWithDeadline(") < begin.index("beginAtOriginalUrl(")
    assert "DNS_RESOLVE_TIMEOUT_MS" in APP
    assert "DNS_RESOLVE_TIMEOUT" in APP


def test_http_clients_connect_to_resolved_address_without_a_second_dns_lookup():
    clients = APP[APP.index("class MesResolvedPlainClient") : APP.index("class MesHttpSession")]
    plain = clients[clients.index("class MesResolvedPlainClient") : clients.index("class MesResolvedSecureClient")]
    secure = clients[clients.index("class MesResolvedSecureClient") :]
    assert "NetworkClient::connect(address, targetPort, targetTimeout)" in plain
    assert "NetworkClient::connect(host, port, timeout)" not in plain
    assert "NetworkClientSecure::connect(address, targetPort, hostname, _CA_cert, _cert, _private_key)" in secure
    assert "NetworkClientSecure::connect(host, port, timeout)" not in secure
    assert "resolveHostAddressWithDeadline(redirectHost, requestKind_, address)" in clients
    assert "_resolvedAddress" in clients and "_resolvedHost" in clients


def test_redirect_host_is_resolved_through_bounded_worker_and_tls_name_is_kept():
    clients = APP[APP.index("class MesResolvedPlainClient") : APP.index("class MesHttpSession")]
    assert "connectResolvedEndpoint(" in clients
    assert "resolveHostAddressWithDeadline(redirectHost, requestKind_, address)" in clients
    assert "NetworkClientSecure::connect(address, targetPort, hostname, _CA_cert, _cert, _private_key)" in clients
    assert "DNS_RESOLVE_TIMEOUT_MS = 1200" in APP


def test_unresolved_host_fails_closed_before_http_get_or_post():
    begin = APP[APP.index("class MesHttpSession") : APP.index("static void addJsonHeaders")]
    assert "if (!resolveHostWithDeadline" in begin
    assert "return false;" in begin[begin.index("if (!resolveHostWithDeadline") :]
    assert "WiFi.hostByName(request.host" in APP
    assert "DNS worker busy" in APP or "DNS timeout" in APP


def test_network_phase_diagnostic_is_bounded_and_contains_no_request_data():
    assert "enum class NetworkPhase" in APP
    assert "RTC_NOINIT_ATTR" in APP
    assert "setNetworkPhase(NetworkPhase::" in APP
    assert "last_network_phase" in APP
    # Diagnostic payloads must not persist the URL, query, headers, or body.
    phase = APP[APP.index("struct NetworkPhaseRecord") : APP.index("struct DnsResolveRequest")]
    assert "String" not in phase
    assert "char url" not in phase


def test_every_direct_http_transaction_records_its_phase_and_duration():
    for match in re.finditer(r"http\.(?:GET|POST)\(", APP):
        before = APP[max(0, match.start() - 180) : match.start()]
        after = APP[match.end() : match.end() + 180]
        assert re.search(r"beginHttpPhase\(NetworkRequestKind::[A-Z_]+\);", before)
        assert re.search(r"finishHttpPhase\(httpStartedAt, NetworkRequestKind::[A-Z_]+\);", after)
    assert "httpRequestStartedAtMs" not in APP


def test_dns_wait_is_bounded_and_does_not_feed_the_main_task_watchdog():
    resolver = APP[APP.index("static void dnsResolverWorker") : APP.index("class MesResolvedPlainClient")]
    assert "DNS_RESOLVE_TIMEOUT_MS = 1200" in APP
    assert "pdMS_TO_TICKS(waitMs)" in resolver
    assert "const uint32_t remaining = timeoutMs - elapsed;" in POLICY
    assert "esp_task_wdt_reset" not in resolver
    assert "dnsResolverWorker" in resolver
    assert "WiFi.hostByName(request.host" in resolver
    assert "return dnsWorkerTask && dnsRequestQueue && dnsResultQueue && dnsRequestMutex;" in resolver
    assert '"dns_worker_stack_high_water_bytes"' in APP
    assert '"main_task_stack_high_water_bytes"' in APP
    assert '"http_max_request_ms"' in APP


def test_shared_resolver_policy_is_the_firmware_implementation_and_tls_stays_verified():
    assert '#include "mesflow_bounded_dns_policy.h"' in APP
    assert "mfdns::resolveHostWithDeadline(host, DNS_RESOLVE_TIMEOUT_MS, driver, address)" in APP
    assert "if (!completed || !driver.resultSucceeded(result))" in POLICY
    assert "if (hostEqualsIgnoreCase(host, resolvedHost))" in POLICY
    assert "client.setCACert(rootCaPem);" in POLICY
    assert "NetworkClientSecure::connect(address, targetPort, hostname, _CA_cert, _cert, _private_key)" in APP
    assert "configureRedirects(http_, followRedirects && mfswitch::kFollowRedirects, HTTPC_STRICT_FOLLOW_REDIRECTS)" in APP
    assert "beginAtOriginalUrl(http_," in APP


def test_heartbeat_dns_begin_failure_uses_real_wifi_association_state():
    heartbeat = APP[APP.index("bool sendHeartbeat() {") : APP.index("static bool otaEvent(")]
    assert 'recordServerResult(false, WiFi.status() != WL_CONNECTED, -2, "HB-begin")' in heartbeat


def test_wdt_breadcrumb_names_request_class_without_persisting_url_or_payload():
    assert "enum class NetworkRequestKind" in APP
    assert "last_network_request" in APP
    assert "previous_boot_network_request" in APP
    assert 'NetworkRequestKind::CATALOG' in APP
    assert 'NetworkRequestKind::HEARTBEAT' in APP
    assert 'NetworkRequestKind::JSON_GET' in APP
    assert 'NetworkRequestKind::JSON_POST' in APP
    assert 'NetworkRequestKind::OTA_DOWNLOAD' in APP
    record = APP[APP.index("struct NetworkPhaseRecord") : APP.index("RTC_NOINIT_ATTR static NetworkPhaseRecord")]
    assert "request" in record
    assert "String" not in record and "url" not in record and "body" not in record
