from pathlib import Path
import subprocess
import tempfile

import pytest


ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "esp" / "mesflow_bounded_dns_policy.h"
HARNESS = ROOT / "tests" / "host" / "test_bounded_dns_policy.cpp"


def _build_and_run(header_text=None):
    with tempfile.TemporaryDirectory(prefix="mesflow-bounded-dns-") as temp:
        temp_path = Path(temp)
        include = temp_path / "include"
        include.mkdir()
        (include / HEADER.name).write_text(
            header_text if header_text is not None else HEADER.read_text(encoding="utf-8"),
            encoding="utf-8",
        )
        binary = temp_path / "bounded-dns-test"
        subprocess.run(
            [
                "g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(include),
                "-I", str(ROOT / "esp"), str(HARNESS), "-o", str(binary),
            ],
            check=True,
            capture_output=True,
            text=True,
        )
        return subprocess.run([str(binary)], capture_output=True, text=True, check=False)


def test_actual_bounded_resolver_and_transport_policy_executes_on_host():
    result = _build_and_run()
    assert result.returncode == 0, result.stdout + result.stderr


@pytest.mark.parametrize(
    ("name", "before", "after"),
    [
        (
            "accept-stale-sequence",
            "if (driver.resultSequence(result) == requestSequence)",
            "if (true)",
        ),
        (
            "unclamped-admission-wait",
            "if (admissionWaitMs > kMaxAdmissionWaitMs) admissionWaitMs = kMaxAdmissionWaitMs;",
            "",
        ),
        (
            "unbounded-busy-wait",
            "if (static_cast<uint32_t>(driver.nowMs() - admissionStartedAt) >= admissionWaitMs) {",
            "if (static_cast<uint32_t>(driver.nowMs() - admissionStartedAt) >= admissionWaitMs + 100000U) {",
        ),
        (
            "background-never-waits-for-busy-worker",
            "    driver.pauseMs(kAdmissionPollMs);\n",
            "    driver.markFailure();\n    return false;\n",
        ),
        (
            "accept-failed-dns-result",
            "if (!completed || !driver.resultSucceeded(result))",
            "if (!completed)",
        ),
        (
            "ignore-resolved-ip",
            "if (hostEqualsIgnoreCase(host, resolvedHost)) {",
            "if (false) {",
        ),
        (
            "drop-tls-hostname",
            "return connect(address, port, timeoutMs, host);",
            'return connect(address, port, timeoutMs, "");',
        ),
        (
            "drop-root-ca",
            "client.setCACert(rootCaPem);",
            'client.setCACert("");',
        ),
        (
            "replace-original-http-url",
            "return http.begin(client, originalUrl);",
            "return http.begin(client, Url{});",
        ),
        (
            "weaken-redirect-policy",
            "http.setFollowRedirects(strictMode);",
            "http.setFollowRedirects(static_cast<decltype(strictMode)>(0));",
        ),
    ],
)
def test_behavioral_mutations_are_caught(name, before, after):
    original = HEADER.read_text(encoding="utf-8")
    assert original.count(before) == 1, f"mutation target changed: {name}"
    result = _build_and_run(original.replace(before, after, 1))
    assert result.returncode != 0, f"executable resolver/transport test missed mutation: {name}"
