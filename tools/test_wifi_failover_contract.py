from pathlib import Path


SOURCE = Path(__file__).resolve().parents[1] / "esp" / "mesflow_app.cpp"


def test_wifi_slots_are_loaded_and_saved_without_touching_auth_namespaces():
    source = SOURCE.read_text()
    load = source.split("bool loadDeviceConfig() {", 1)[1].split("// putString() returns", 1)[0]
    assert "wifiSlotKeys(k, sk, pk)" in load and "mfwifi::SLOT_COUNT" in load
    assert "mfwifi::migrateLegacy" in load and "mfwifi::freshDefaults" in load
    save = source.split("bool saveDeviceConfig() {", 1)[1].split("static bool validServerBase", 1)[0]
    assert 'begin("mesflow_cfg"' in save
    assert 'begin("mesflow"' not in save
    assert 'putString("token"' not in save
    assert "persistWifiSlot(prefs, k)" in save and "persistWifiMeta(prefs)" in save


def test_migration_writes_only_new_slot_keys_and_version_last():
    source = SOURCE.read_text()
    migrate = source.split("static void migrateWifiSlotsInNvs() {", 1)[1].split("\n}\n", 1)[0]
    assert "k = mfwifi::LEGACY_SLOT_COUNT" in migrate
    assert migrate.index("persistWifiSlot(p, k)") < migrate.index("persistWifiMeta(p)")
    for forbidden in (".clear()", "nvs_erase", "remove(", "saveDeviceConfig"):
        assert forbidden not in migrate
    meta = source.split("static bool persistWifiMeta(Preferences& p) {", 1)[1].split("\n}\n", 1)[0]
    assert meta.index('"wifi_prov"') < meta.index('"wifi_ver"')


def test_no_compiled_wifi_password_and_no_password_in_logs():
    source = SOURCE.read_text()
    assert 'char WIFI_PASSWORD[65]   = "";' in source
    assert 'getString("wifi_pass", "")' in source
    policy = (SOURCE.parent / "mesflow_wifi_failover_policy.h").read_text()
    assert "pass" not in policy.split("FACTORY_LABELS[FACTORY_LABEL_COUNT] = {", 1)[1].split("};", 1)[0].lower()
    for start, end in (('if (cmd.startsWith("wifi-set "))', 'if (cmd == "restart"'),
                       ("static void consolePrintStatus() {", "\n}\n"),
                       ("static bool setWifiSlotFromRequest(", "\n}\n"),
                       ("static bool setFactoryGroupPassword(", "\n}\n"),
                       ("static void handlePhoneKimexGroupSave() {", "\n}\n")):
        block = source.split(start, 1)[1].split(end, 1)[0]
        for line in block.splitlines():
            if "printf" in line or "println" in line:
                assert "Pass" not in line and "PASSWORD" not in line and "password" not in line, line
    page = source.split("static String setupPage() {", 1)[1].split("\n}\n", 1)[0]
    assert "wifiPassBuf" not in page and "WIFI_PASSWORD" not in page


def test_wifi_set_uses_existing_config_writer_and_never_clears_namespaces():
    source = SOURCE.read_text()
    command = source.split('if (cmd.startsWith("wifi-set "))', 1)[1].split('if (cmd == "restart"', 1)[0]
    assert "fallback_ssid" in command and "fallback2_ssid" in command
    assert "saveDeviceConfig()" in command
    assert "setWifiSlotFromRequest(" in command
    assert ".clear()" not in command
    assert 'clearNamespace("mesflow")' not in command
    assert command.index("One or more network values are too long") < command.index("copyConfigValue(wifiSsidBuf(1)")
    assert command.index("Server URL is not configured") < command.index("copyConfigValue(wifiSsidBuf(1)")


def test_selection_and_reconnect_cover_every_slot_and_skip_unprovisioned():
    source = SOURCE.read_text()
    assert "for (int8_t k = 0; k < 3" not in source
    assert "configured[3]" not in source and "target < 3" not in source
    assert 'static const char* wifiSlotSsid(int8_t i) { return wifiSlotUsable(i) ? wifiSsidBuf(i) : ""; }' in source
    assert "if (!wifiAnyUsable()) {" in source
    assert 'setupWeb.on("/api/config/slot", HTTP_POST, handlePhoneSlotSave);' in source


def test_setup_cancel_resumes_with_configured_active_slot_without_rewriting_nvs():
    source = SOURCE.read_text()
    cancel = source.split("static void cancelSetupPortal() {", 1)[1].split("static void serviceSetupPortalInput()", 1)[0]
    assert "wifiStartStation(WIFI_SSID, WIFI_PASSWORD)" in cancel
    assert "saveDeviceConfig()" not in cancel


def test_operation_worker_guard_and_utf8_scanner_policy_remain_in_source():
    source = SOURCE.read_text()
    operation = source.split("if (isOperationQr(line.c_str()))", 1)[1]
    guard = operation.index('if (!rt.hasWorker || !rt.workerQr[0])')
    lookup = operation.index("lookupQr(line.c_str(), false)")
    assert guard < lookup
    assert '"WORKER_REQUIRED"' in operation[:lookup]
    assert '"mesflow_scanner_qr_policy.h"' in source
    assert "mfqr::isDataByte" in source
    # UTF-8 data bytes remain intact. Garbage-only ASCII ratios must no longer
    # rotate baud; UART recovery requires corroborated receive-error evidence.
    dispatch = source.split("void dispatchScannerFrame(const char* reason) {", 1)[1].split("void readScannerCommands()", 1)[0]
    assert "reattachScanner(" not in dispatch
    assert "noteScannerFrameGarbage" not in dispatch


def test_ready_network_indicator_repaints_only_on_idle_link_transition():
    source = SOURCE.read_text()
    record = source[source.index('void recordServerResult('):source.index('static void freeOfflineBuffers()')]
    assert 'const bool wasOnline = rt.online;' in record
    assert 'if (rt.online != wasOnline) readyNetworkRedrawNeeded = true;' in record
    loop = source[source.index('void loop() {'):]
    start = loop.index('if (readyNetworkRedrawNeeded)')
    end = loop.index('if (setupResumePending', start)
    redraw = loop[start:end]
    assert 'uiState == UiState::READY' in redraw
    assert '!hasPendingTransaction()' in redraw
    assert 'drawReady(0)' in redraw


def test_heartbeat_dns_begin_failure_uses_live_wifi_association_not_dns_result():
    source = SOURCE.read_text()
    heartbeat = source[source.index("bool sendHeartbeat() {"):source.index("static bool otaEvent(")]
    assert 'recordServerResult(false, WiFi.status() != WL_CONNECTED, -2, "HB-begin");' in heartbeat


def test_kimex_group_is_post_only_and_never_echoes_password():
    source = SOURCE.read_text()
    assert 'setupWeb.on("/api/config/kimex-group", HTTP_POST, handlePhoneKimexGroupSave);' in source
    handler = source.split("static void handlePhoneKimexGroupSave() {", 1)[1].split("\n}\n", 1)[0]
    assert 'response["password"]' not in handler and "setupWeb.arg(\"password\")" not in handler
    page = source.split("static String setupPage() {", 1)[1].split("\n}\n", 1)[0]
    assert "Cấu hình 4 WiFi Kimex" in page and "p.value=''" in page


def test_kimex_usb_command_is_usb_only_and_silent():
    source = SOURCE.read_text()
    remote = source.split("static String executeRemoteCommand(", 1)[1].split("\nstatic ", 1)[0]
    assert "wifi-kimex-set" not in remote and "wifi-set" not in remote
    command = source.split('if (cmd.startsWith("wifi-kimex-set ")) {', 1)[1].split('if (cmd.startsWith("wifi-set "))', 1)[0]
    assert "setFactoryGroupPassword(pw, error)" in command
    for line in command.splitlines():
        if "printf" in line or "println" in line:
            assert "pw" not in line.replace("[WIFI-KIMEX]", ""), line


def test_app_only_ota_never_writes_wifi_or_config_namespace():
    source = SOURCE.read_text()
    start = source.rindex("\n", 0, source.index("Update.begin(otaExpectedSize, U_FLASH)"))
    fn_start = source.rindex("\nbool ", 0, start) if "\nbool " in source[:start] else 0
    fn_start = max(fn_start, source.rindex("\nstatic ", 0, start))
    body = source[fn_start:source.index("\n}\n", start)]
    assert "U_SPIFFS" not in body
    for forbidden in ('"mesflow_cfg"', "wifi_ssid", "wifi_pass", "wifi_prov", ".clear()", "nvs_erase"):
        assert forbidden not in body


def test_group_write_credentials_before_mask_and_reports_rollback():
    # Review #77: never a provisioned bit over empty credentials after power loss.
    src = (Path(__file__).resolve().parents[1] / "esp/mesflow_app.cpp").read_text(encoding="utf-8")
    fn = src[src.index("static bool setFactoryGroupPassword("):]
    fn = fn[:fn.index("\nbool loadDeviceConfig()")]
    assert fn.index("ok = persistWifiSlot(p, target[i]);") < fn.index("ok = ok && persistWifiMeta(p);")
    assert "rollback incomplete" in fn and "rollbackOk = false" in fn


def test_slot_write_credentials_first_and_reports_rollback():
    src = (Path(__file__).resolve().parents[1] / "esp/mesflow_app.cpp").read_text(encoding="utf-8")
    fn = src[src.index("static bool setWifiSlotFromRequest("):]
    fn = fn[:fn.index("\n}\n")]
    assert "clearingBit ? (persistWifiMeta(p) && persistWifiSlot(p, k))" in fn
    assert ": (persistWifiSlot(p, k) && persistWifiMeta(p))" in fn
    assert "rollback incomplete" in fn and "rollbackOk = false" in fn



def test_reset_clears_mask_before_erasing_credentials():
    src = (Path(__file__).resolve().parents[1] / "esp/mesflow_app.cpp").read_text(encoding="utf-8")
    fn = src[src.index("static bool resetWifiSlotsToFactoryLabels() {"):]
    fn = fn[:fn.index("\n}\n")]
    assert fn.index("bool ok = persistWifiMeta(temp);") < fn.index("ok = persistWifiSlot(temp, k);")
    assert "return ok;" in fn



def test_slot_json_validated_before_narrowing():
    src = (Path(__file__).resolve().parents[1] / "esp/mesflow_app.cpp").read_text(encoding="utf-8")
    assert 'static_cast<int8_t>((doc["slot"]' not in src
    assert src.count('wifiSlotIndexFromJson(doc["slot"].as<JsonVariantConst>())') == 2
    assert 'v.is<long>() ? wifiSlotIndexFromJson(v.as<long>()) : -1' in src
    fn = src[src.index("static int8_t wifiSlotIndexFromJson(long slot) {"):]
    assert "slot >= 1 && slot <= mfwifi::SLOT_COUNT" in fn[:fn.index("\n}\n")]



def test_reset_failure_restores_ram():
    src = (Path(__file__).resolve().parents[1] / "esp/mesflow_app.cpp").read_text(encoding="utf-8")
    fn = src[src.index("static bool resetWifiSlotsToFactoryLabels() {"):]
    fn = fn[:fn.index("\n}\n")]
    assert fn.count("restoreRam();") == 2  # begin failure + write failure



def test_rollback_never_restores_bit_over_unrestored_credentials():
    src = (Path(__file__).resolve().parents[1] / "esp/mesflow_app.cpp").read_text(encoding="utf-8")
    assert "wifiProvisioned = static_cast<uint8_t>(oldMask & ~unrestored);" in src
    slot = src[src.index("static bool setWifiSlotFromRequest("):]
    slot = slot[:slot.index("\n}\n")]
    i = slot.index("if (opened && !persistWifiSlot(p, k)) {")
    assert "wifiProvisioned &= static_cast<uint8_t>(~(1u << k));" in slot[i:i + 200]
    assert slot.index("wifiProvisioned &= static_cast<uint8_t>(~(1u << k));") < slot.index("if (opened && !persistWifiMeta(p)) rollbackOk = false;")
