"""Executable regression for the QR -> /api/lookup encoding path (PO6391 UTF-8).

Extracts the real ``urlEncode`` from esp/mesflow_app.cpp, compiles it on the
host, and checks that printed employee / legacy Unicode operation / OPID QR
payloads are percent-encoded byte-for-byte (RFC 3986 unreserved set kept) and
fit the firmware's fixed lookup and storage buffers.  Release & QA lane,
issue #34 / #37; test-only, no firmware behaviour change.
"""
from pathlib import Path
import re
import subprocess
import tempfile
from urllib.parse import quote, unquote_to_bytes

import unittest

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "esp" / "mesflow_app.cpp"

# Printed labels from the 2026-11-30 PO6391 incident (no personal data).
PO6391_OP01 = "WF|OP|6391 - NEWARK ARM CHAIR ( GHẾ CÓ TAY )-KM-967-232006L-01-OP01"
PO6391_OP02 = "WF|OP|6391 - NEWARK ARM CHAIR ( GHẾ CÓ TAY )-KM-967-232006L-01-OP02"
SAMPLES = [PO6391_OP01, PO6391_OP02, "WF|OP|6391 - GHẾ KHÔNG TAY", "WF|OPID|83001", "WF|EMP|NV001"]

HARNESS = r"""
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
%(fn)s
int main() {
  std::string line;
  while (std::getline(std::cin, line)) {
    char encoded[%(enc)d];
    urlEncode(line.c_str(), encoded, sizeof(encoded));
    std::cout << encoded << "\n";
  }
}
"""


def _source():
    return APP.read_text(encoding="utf-8")


def _extract_url_encode(text):
    m = re.search(r"^void urlEncode\(const char\* input, char\* output, size_t outputSize\) \{.*?^\}", text, re.S | re.M)
    assert m, "urlEncode definition not found in mesflow_app.cpp"
    return m.group(0)


def _lookup_buffer_size(text):
    m = re.search(r"bool lookupQr\(const char\* qr, bool expectingWorker\) \{.*?char encoded\[(\d+)\];.*?urlEncode\(qr, encoded, sizeof\(encoded\)\);", text, re.S)
    assert m, "lookupQr encoded buffer not found"
    return int(m.group(1))


def _run(fn_source, inputs, enc):
    with tempfile.TemporaryDirectory(prefix="mesflow-urlencode-") as tmp:
        src = Path(tmp) / "h.cpp"
        binary = Path(tmp) / "h"
        src.write_text(HARNESS % {"fn": fn_source, "enc": enc}, encoding="utf-8")
        subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(binary)],
                       check=True, capture_output=True, text=True)
        out = subprocess.run([str(binary)], input="\n".join(inputs) + "\n", capture_output=True,
                             text=True, check=True, encoding="utf-8")
        return out.stdout.splitlines()


def _expected(qr):
    return quote(qr.encode("utf-8"), safe="-_.~")


def test_actual_url_encode_preserves_utf8_bytes():
    text = _source()
    enc = _lookup_buffer_size(text)
    got = _run(_extract_url_encode(text), SAMPLES, enc)
    for qr, out in zip(SAMPLES, got):
        assert out == _expected(qr), qr
        assert unquote_to_bytes(out) == qr.encode("utf-8")
    # The damaged ASCII-only variant from the incident must not be what is sent.
    assert unquote_to_bytes(got[0]) != PO6391_OP01.encode("ascii", "replace")


# Known latent limit (QA 2026-12-02): lookupQr encoded[256] holds at most 85
# reserved bytes, while QR storage fields allow 95. Longest DEV QR on 2026-12-02
# was 74 bytes / 110 encoded chars, so no live payload is affected. Remove the
# expectedFailure when the buffer is enlarged or long QRs are rejected
# explicitly (an unexpected success fails the unittest run).
@unittest.expectedFailure
def test_worst_case_storage_sized_qr_fits_lookup_buffer():
    # A 95-byte (qr[96]) all-reserved payload should encode without truncation,
    # so a long legacy QR can never reach /api/lookup as a silent prefix.
    text = _source()
    enc = _lookup_buffer_size(text)
    got = _run(_extract_url_encode(text), ["|" * 95], enc)
    assert got[0] == "%7C" * 95


def test_current_dev_longest_qr_fits_lookup_buffer():
    # 2026-12-02 read-only DEV census: 1,273 operation+employee QRs, max 110
    # encoded chars. Keep a guard band of 2x below the 255-char capacity.
    enc = _lookup_buffer_size(_source())
    assert 110 * 2 < enc


def test_po6391_encoded_lengths_fit_with_margin():
    text = _source()
    enc = _lookup_buffer_size(text)
    for qr in (PO6391_OP01, PO6391_OP02):
        assert len(qr.encode("utf-8")) == 70
        assert len(_expected(qr)) < enc
        assert len(qr.encode("utf-8")) < 96  # CachedOperation / session qr[96]


def test_mutation_ascii_only_encoder_is_detected():
    # Negative control: dropping non-ASCII bytes (the pre-fix behaviour) fails.
    text = _source()
    fn = _extract_url_encode(text).replace(
        "uint8_t c = static_cast<uint8_t>(input[i]);",
        "uint8_t c = static_cast<uint8_t>(input[i]); if (c >= 0x80) continue;")
    got = _run(fn, [PO6391_OP01], _lookup_buffer_size(text))
    assert got[0] != _expected(PO6391_OP01)


class QrLookupUrlEncodingTest(unittest.TestCase):
    test_actual_url_encode_preserves_utf8_bytes = staticmethod(test_actual_url_encode_preserves_utf8_bytes)
    test_worst_case_storage_sized_qr_fits_lookup_buffer = staticmethod(test_worst_case_storage_sized_qr_fits_lookup_buffer)
    test_current_dev_longest_qr_fits_lookup_buffer = staticmethod(test_current_dev_longest_qr_fits_lookup_buffer)
    test_po6391_encoded_lengths_fit_with_margin = staticmethod(test_po6391_encoded_lengths_fit_with_margin)
    test_mutation_ascii_only_encoder_is_detected = staticmethod(test_mutation_ascii_only_encoder_is_detected)


if __name__ == "__main__":
    unittest.main()
