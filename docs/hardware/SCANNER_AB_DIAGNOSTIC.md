# One-shot scanner A/B capture (#29)

This candidate compares the old **50 ms service-observed quiet-gap** reader with
current CR/LF + quiet-gap framing. It does not change normal scan acceptance or
dispatch either result. Dell owns integration and any separately authorized
M910 pilot; native/CI results do not demonstrate physical scanner success.

The old normalization reference is pinned to
[`ad37cba01cdce9797fa6aa54b87217eb9b36172b`](https://github.com/hungtranbkit/mesflow-esp32-kiosk/blob/ad37cba01cdce9797fa6aa54b87217eb9b36172b/esp/mesflow_app.cpp#L6330):
keep bytes >= 0x20 except DEL, then trim. This preserves ordinary UTF8 bytes;
it is not Unicode validation. The archived `.utf8` `source-delta.patch` and its
checksum were unavailable to this code lane. The reference label intentionally
does **not** claim exact provenance from that image. Both paths retain current
whole-frame overflow rejection instead of restoring old truncated dispatch.

Default builds have `MESFLOW_SCANNER_AB_DIAGNOSTIC=0`. The compile-only CI script
builds the opt-in path with `=1`, the verified GM65 UART1 profile and a distinct
compile-only identity; its temporary binary is deleted, never packaged. This
script is a compile check, not a pilot release builder.

In an explicitly enabled build, physical USB commands are:

- `scanner-ab arm confirm`: arm only in maintenance, READY, exact DEV server
  (`http[s]://dev.mesflow.net`, optional trailing slash), verified scanner profile,
  outside rest/safe/setup/other diagnostics, with empty UART/frame and no pending
  worker/session/operation/business/offline/telemetry/web/OTA work.
- `scanner-ab status`: numeric report only, including active/draining status.
- `scanner-ab clear`: erase the report; an active capture first enters tail drain.

Capture stops at the first serviced 50 ms quiet boundary, 30 seconds, 1024 bytes,
or revoked eligibility. Each foreground service reads at most 128 bytes. Abort,
timeout and limit discard partial comparison results. Successful numeric results
expire after another 30 seconds. All exits use a separate scalar-only discard
until FIFO empty + 50 ms quiet; continuous noise keeps this quarantine active
with bounded work, preventing a trailing identifier from reaching normal input.
Clear cannot bypass this boundary. Rearming requires it to finish.

No raw payload, identifier, hash, preview, Last Scan entry, business call, NVS
write, baud change or UART reattachment is produced by capture/drain. Only byte
counts, initial BOM presence and prefix-class masks survive. Status values:
NONE=0, COMPLETE=1, ABORTED=2, TIMEOUT=3, LIMIT=4. Kind mask: EMP=1, legacy OP=2,
OPID=4, OTHER=8. `*_prefix` counts recognized prefixes, **not valid IDs, UTF8
validation, successful lookups or business acceptance**.

Two complete scans in one quiet burst can appear as one concatenated old frame
and two current frames. This is why quiet-only framing is never enabled for live
dispatch. BOM rejection and embedded-CR/LF differences are hypotheses to test;
14-byte OTHER/UNKNOWN alone does not establish either cause. Existing saved/manual
baud behavior, duplicate suppression and UTF8 operation payloads remain intact.

Executable verification:

```sh
g++ -std=c++17 -Wall -Wextra -Werror -I esp tests/host/test_scanner_ab.cpp -o /tmp/scanner-ab-test
/tmp/scanner-ab-test
python3 -m unittest tools.test_scanner_ab_firmware tools.test_scanner_uart_firmware tools.test_usb_console_firmware -v
```

The actual firmware functions are extracted into native device/business doubles.
Tests cover default-off and enabled-but-unarmed behavior, 14-byte BOM/interior
CRLF, exact prefixes/UTF8, two scans, overflow, rest/revocation, deadline/wrap,
privacy of abort tails, maintenance rearm, pending-work gates and mutation
negatives. Business boundary calls in these tests are synthetic only.
