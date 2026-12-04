"""Firmware wiring contract for the catalog TASK-WDT fix (#46 / #30).

The host test tests/host/test_catalog_transfer_policy.cpp proves the copy
policy; these checks pin that refreshCatalogFromMes() actually uses it and that
the watchdog itself is NOT disabled or blanket-extended.
"""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text()
POLICY = (ROOT / "esp/mesflow_catalog_transfer_policy.h").read_text()


def _refresh_body() -> str:
    # #50: the single job body; runs on the background task or (sync fallback) loopTask.
    start = SOURCE.index("static void runCatalogJob(")
    end = SOURCE.index("static mfcatjob::Owner catalogJobOwner;", start)
    return SOURCE[start:end]


def test_catalog_body_no_longer_uses_blocking_write_to_stream():
    body = _refresh_body()
    assert "http.writeToStream(" not in body
    assert "mfcatalog::copyBody(" in body
    assert "catalogKick(in);" in body
    sync = SOURCE[SOURCE.index("static bool refreshCatalogFromMes(String& message"):SOURCE.index("static void catalogJobTask(")]
    assert "feedCatalogProgressWatchdog" in sync


def test_catalog_request_bounds_fit_one_watchdog_period():
    body = _refresh_body()
    assert "mfcatalog::kConnectTimeoutMs, mfcatalog::kHeaderTimeoutMs" in body
    assert "net.begin(url, 15000, 35000" not in body
    assert "kConnectTimeoutMs) + kTlsHandshakeMaxMs + kHeaderTimeoutMs < kWatchdogTimeoutMs" in POLICY
    assert "kTlsHandshakeMaxMs = 10000" in POLICY
    assert "kIdleStallMs < kWatchdogTimeoutMs" in POLICY


def test_catalog_parses_from_psram_copy_with_file_fallback():
    body = _refresh_body()
    psram = body.index("MALLOC_CAP_SPIRAM")
    parse_mem = body.index("deserializeJson(doc, static_cast<const char*>(body), bodyRead")
    parse_file = body.index("deserializeJson(doc, input, DeserializationOption::Filter(filter))")
    # last free = after the parse (earlier ones are error-path cleanups)
    free = body.rindex("if (body) heap_caps_free(body);")
    assert psram < parse_mem < parse_file < free


def test_watchdog_feed_is_progress_gated_and_not_blanket():
    helper = SOURCE[SOURCE.index("static inline void feedCatalogProgressWatchdog()"):]
    helper = helper[:helper.index("}") + 1]
    assert "if (mainTaskWdtReady) esp_task_wdt_reset();" in helper
    # The WDT configuration is unchanged: 40 s, panic on trigger, still subscribed.
    assert "wdtConfig.timeout_ms = 40000;" in SOURCE
    assert "wdtConfig.trigger_panic = true;" in SOURCE
    assert "esp_task_wdt_delete" not in SOURCE
    assert re.search(r"kWatchdogTimeoutMs\s*=\s*40000", POLICY)
    # The copy loop only kicks after a successful write.
    loop = POLICY[POLICY.index("const int got = src.read("):POLICY.index("if (!src.connected())")]
    assert loop.index("written += n;") < loop.index("kick();")


def test_catalog_copy_scratch_is_checked_heap_not_loop_stack():
    body = _refresh_body()
    assert "uint8_t copyBuffer[" not in body
    get = body.index("int status = http.GET();")
    alloc = body.index("heap_caps_malloc(mfcatalog::kCopyBufferBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)")
    check = body.index("if (!copyBuffer) {", alloc)
    copy = body.index("mfcatalog::copyBody(", alloc)
    free = body.index("heap_caps_free(copyBuffer);", copy)
    assert get < alloc < check < copy < free
