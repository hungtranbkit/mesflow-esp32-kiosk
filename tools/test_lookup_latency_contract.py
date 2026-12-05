"""Contract: keys during the blocking employee lookup (mesflow_lookup_key_buffer.h wiring)."""
import re
from pathlib import Path

SOURCE = (Path(__file__).resolve().parents[1] / "esp/mesflow_app.cpp").read_text(encoding="utf-8")


def body(signature):
    start = SOURCE.index(signature)
    depth, i = 0, SOURCE.index("{", start)
    while True:
        depth += {"{": 1, "}": -1}.get(SOURCE[i], 0)
        i += 1
        if depth == 0:
            return SOURCE[start:i]


def test_capture_brackets_exactly_the_employee_lookup():
    seg = SOURCE[SOURCE.index("const uint32_t keyGeneration = ++lookupKeyGeneration;"):]
    seg = seg[:seg.index("if (!lookupOk) return;")]
    order = [seg.index(s) for s in ("beginLookupKeyCapture(keyGeneration)", "lookupQr(line.c_str(), true)",
                                     "endLookupKeyCapture(capturing)", "applyLookupKeys(keyGeneration, lookupOk)")]
    assert order == sorted(order)
    assert "[LOOKUP TIMING] employee lookup_ms=" in seg


def test_bus_is_handed_back_before_loop_touches_i2c_again():
    end = body("static void endLookupKeyCapture(bool capturing) {")
    assert "keypadSamplerStop = true;" in end and "xSemaphoreTake(keypadSamplerDone" in end
    # On a stuck sampler the bus is never shared: keypad disabled until re-probe.
    # a slow sampler is still joined before returning (shared keypad/touch bus)
    assert "keypadSamplerBroken = true;" in end and "xSemaphoreTake(keypadSamplerDone, portMAX_DELAY)" in end
    assert "return;" not in end[end.index("pdMS_TO_TICKS(2000)"):]
    begin = body("static bool beginLookupKeyCapture(uint32_t generation) {")
    assert "keypadTestActive" in begin and "keypadSamplerBroken" in begin


def test_replay_is_digits_only_through_normal_keypad_path():
    apply = body("static void applyLookupKeys(uint32_t generation, bool lookupOk) {")
    assert "uiState == UiState::INPUT_GOOD" in apply and "rt.activeSessionId != 0" in apply
    assert "handleKeypadKey(lookupKeys.digits[i])" in apply
    assert "'#'" not in apply.replace("'#' is never replayed", "")
    assert "lookupKeys.begin(0);" in apply   # exactly once
    assert "keypadBufferState = static_cast<uint8_t>(uiState);" in apply


def test_lookup_states_show_loading_immediately():
    draw = SOURCE[SOURCE.index("case UiState::LOOKUP_WORKER:\n      // Giữ"):]
    draw = draw[:draw.index("case UiState::OPERATION_OK:")]
    assert 'drawFooter("ĐANG KIỂM TRA THẺ...")' in draw and 'drawFooter("ĐANG KIỂM TRA MÃ...")' in draw
