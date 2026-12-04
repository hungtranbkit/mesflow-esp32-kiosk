from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
APP = (ROOT / "esp/mesflow_app.cpp").read_text(encoding="utf-8")
BUFFER = (ROOT / "esp/mesflow_http_buffer.h").read_text(encoding="utf-8")


def test_build_paths_do_not_mask_loop_stack_pressure_with_a_larger_stack():
    scripts = (
        "scripts/build-ota-release.sh",
        "scripts/build.sh",
        "scripts/build-ota.sh",
        "scripts/flash.sh",
        "scripts/auto-flash.sh",
    )
    for relative in scripts:
        source = (ROOT / relative).read_text(encoding="utf-8")
        assert "ARDUINO_LOOP_STACK_SIZE=" not in source, (
            f"{relative} must use the core stack size; HTTP scratch belongs in bounded heap"
        )


def test_http_payload_scratch_uses_bounded_checked_internal_heap():
    assert "constexpr size_t kPostUrlCapacity = 384;" in BUFFER
    assert "constexpr size_t kPostBodyCapacity = 2048;" in BUFFER
    assert "constexpr size_t kHeartbeatUrlCapacity = 256;" in BUFFER
    assert "constexpr size_t kHeartbeatBodyCapacity = 2560;" in BUFFER
    assert "MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT" in BUFFER
    assert "char body[2048]" not in APP
    assert "char body[1536]" not in APP
    assert "http.POST(reinterpret_cast<uint8_t*>(body), bodyLen)" in APP
    assert "http.POST(reinterpret_cast<uint8_t*>(body), len)" in APP
    assert "static_cast<size_t>(urlLength) >= mfhttp::kPostUrlCapacity" in APP
    assert "static_cast<size_t>(urlLength) >= mfhttp::kHeartbeatUrlCapacity" in APP
    assert "uxTaskGetStackHighWaterMark(nullptr)" in APP


def test_http_buffer_exhaustion_fails_before_any_ack():
    sync = APP[APP.index("bool syncOneOfflineEvent()") : APP.index("bool convertPendingTransactionToOfflineQueue()")]
    assert "if(!posted)" in sync
    assert sync.index("if(!posted)") < sync.index("appendAck(e.eventId)")
    assert "request buffer unavailable" in APP


def test_offline_sync_post_uses_heap_scratch_and_preserves_reset_protection():
    sync = APP[APP.index("bool syncOneOfflineEvent()") : APP.index("bool convertPendingTransactionToOfflineQueue()")]
    post_start = APP.index("bool httpPostJson(const char* path,\n                  DynamicJsonDocument& request")
    post = APP[post_start : APP.index("void urlEncode(", post_start)]

    # The 2026-11-29 field build kept 384 B URL + 2048 B body arrays on
    # loopTask's stack, then made another String copy before TLS/HTTP.
    # Offline sync must continue through the checked shared heap buffer.
    assert "httpPostJson(OFFLINE_SYNC_PATH,req,resp,true,true)" in sync
    assert "mfhttp::InternalBuffer requestBuffer(mfhttp::kPostUrlCapacity + mfhttp::kPostBodyCapacity)" in post
    assert "char url[384]" not in post
    assert "char body[2048]" not in post
    assert "String payload(body)" not in post
    assert "http.POST(reinterpret_cast<uint8_t*>(body), bodyLen)" in post
    assert "MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT" in BUFFER

    # Keep the failure path fail-closed and retain ESP-IDF reset diagnostics.
    assert sync.index("if(!posted)") < sync.index("appendAck(e.eventId)")
    assert "wdtConfig.timeout_ms = 40000" in APP
    assert "esp_task_wdt_add(NULL)" in APP
    assert "uxTaskGetStackHighWaterMark(nullptr)" in APP
