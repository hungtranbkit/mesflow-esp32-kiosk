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
    assert "constexpr size_t kHeartbeatBodyCapacity = 1536;" in BUFFER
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
