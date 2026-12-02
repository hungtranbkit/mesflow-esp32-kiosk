"""Pins the bounded HWCDC console init (USB stall fix)."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
APP = (ROOT / "esp/mesflow_app.cpp").read_text()
POLICY = (ROOT / "esp/mesflow_usb_console_tx_policy.h").read_text()
CORE_NOTE = "HWCDC.cpp max_consec_timeouts (3.3.11)"


def _production_setup() -> str:
    start = APP.index("bootResetReason = esp_reset_reason();")
    return APP[start:APP.index("NetworkPhaseRecord priorNetworkPhase{};", start)]


def test_production_setup_uses_bounded_console_on_hwcdc():
    body = _production_setup()
    assert "#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE" in body
    assert "mfconsole::beginBoundedConsole(Serial, 115200);" in body
    assert body.index("otaBootPrepare();") < body.index("beginBoundedConsole")


def test_policy_order_and_bounds():
    helper = POLICY[POLICY.index("void beginBoundedConsole"):]
    assert helper.index("setTxBufferSize(kTxBufferBytes)") < helper.index("begin(baud)") < helper.index("setTxTimeoutMs(kTxTimeoutMs)")
    assert "kTxTimeoutMs = 1;" in POLICY
    assert "worstCaseWriteBlockMs(kTxTimeoutMs) <= 20" in POLICY
    assert CORE_NOTE in POLICY


def test_no_other_console_timeout_overrides():
    assert APP.count("setTxTimeoutMs(") == 0  # only via the policy helper
    assert APP.count("beginBoundedConsole(") == 1


def test_console_flush_is_only_the_bounded_handoff_helper():
    helper_start = APP.index("static void consoleFlushForHandoff() {")
    helper = APP[helper_start:APP.index("\n}\n", helper_start)]
    assert "mfconsole::flushBounded(Serial);" in helper
    outside = APP[:helper_start] + APP[helper_start + len(helper):]
    assert "Serial.flush()" not in outside
    marker = APP.index('Serial.println("USB_CONFIG_APPLIED");')
    assert APP.index("consoleFlushForHandoff();", marker) < APP.index("ESP.restart();", marker)
    flush = POLICY[POLICY.index("void flushBounded"):]
    assert flush.index("setTxTimeoutMs(kFlushTimeoutMs)") < flush.index("flush()") < flush.index("setTxTimeoutMs(kTxTimeoutMs)")
