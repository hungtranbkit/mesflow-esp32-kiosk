#!/usr/bin/env python3
"""Render the synthetic DEV test labels to one printable HTML page.

Uses the exact renderer of the MESFlow labels page (web/master_data.qr_image):
qrcode SvgPathImage, box_size=8, border=2, ERROR_CORRECT_M, payload encoded as
UTF-8 byte mode. The host has no qrcode module, so the script inlines the
label spec and runs inside the MESFlow app image with no network (it reads only
stdin and writes only stdout):

  python3 tools/acceptance/render_labels.py --emit-self | \
    docker run --rm -i --network none --entrypoint python \
      mesflow-app:dev-71.0.0.398-b7e1923 - > docs/acceptance/DEV_TEST_LABELS.html
"""
import html
import json
import sys
from pathlib import Path

SPEC = None  # replaced by --emit-self

GROUP_TITLE = {
    "employee": "Employee badges (synthetic DEV)",
    "legacy-unicode-op": "PO6391 legacy Unicode operation labels",
    "opid": "Canonical OPID labels",
    "invalid": "Negative / invalid labels (must NOT resolve)",
}


def render(spec):
    import io
    import qrcode
    import qrcode.image.svg

    cards = []
    for label in spec["labels"]:
        payload = label["payload"]
        img = qrcode.make(payload, image_factory=qrcode.image.svg.SvgPathImage, box_size=8,
                          border=2, error_correction=qrcode.constants.ERROR_CORRECT_M)
        buf = io.BytesIO()
        img.save(buf)
        svg = buf.getvalue().decode("utf-8")
        svg = svg[svg.index("<svg"):]
        expect = label.get("expect_result", "see checklist")
        cards.append(
            f'<div class="card {label["group"]}"><div class="qr">{svg}</div>'
            f'<div class="id">{html.escape(label["id"])}</div>'
            f'<div class="kind">{html.escape(label["expect_kind"])} · {label["expect_bytes"]} B · expect {html.escape(expect)}</div>'
            f'<div class="text">{html.escape(payload)}</div>'
            f'<div class="target">{html.escape(label["dev_target"])}</div></div>')
    groups = []
    for group, title in GROUP_TITLE.items():
        inner = "".join(c for c in cards if f'class="card {group}"' in c)
        groups.append(f"<h2>{html.escape(title)}</h2><div class=grid>{inner}</div>")
    return f"""<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><title>MESFlow M910 DEV test labels</title>
<style>
body{{font-family:system-ui,sans-serif;margin:12mm;color:#111}}
h1{{font-size:16pt;margin:0 0 2mm}} h2{{font-size:12pt;margin:6mm 0 2mm;break-after:avoid}}
.warn{{border:2px solid #b00;padding:2mm 3mm;font-size:10pt;margin-bottom:4mm}}
.grid{{display:grid;grid-template-columns:repeat(3,1fr);gap:4mm}}
.card{{border:1px solid #444;padding:3mm;break-inside:avoid;text-align:center}}
.card.invalid{{border:2px dashed #b00}}
.qr svg{{width:42mm;height:42mm}} .id{{font-size:18pt;font-weight:700}}
.kind{{font-size:9pt}} .text{{font-family:monospace;font-size:7.5pt;word-break:break-all;margin-top:1mm}}
.target{{font-size:8pt;color:#444}}
@media print{{body{{margin:8mm}}}}
</style></head><body>
<h1>MESFlow M910 DEV — synthetic scan test labels</h1>
<div class="warn"><b>DEV ONLY · NO PERSONAL DATA.</b> For kiosk M910 :39:6C on dev.mesflow.net. Never scan these on a production kiosk.
Print at 100% scale (no "fit to page"); keep each code ≥ 35 mm. Use with docs/PHYSICAL_ACCEPTANCE_M910_DEV.md.
Scanning an employee badge and then an operation label STARTS a DEV work session immediately.</div>
{''.join(groups)}
</body></html>
"""


def main():
    if "--emit-self" in sys.argv:
        here = Path(__file__).resolve().parent
        spec = json.loads((here / "dev_test_labels.json").read_text(encoding="utf-8"))
        src = Path(__file__).read_text(encoding="utf-8")
        sys.stdout.write(src.replace("SPEC = None  # replaced by --emit-self",
                                     "SPEC = " + repr(spec), 1))
        return
    spec = SPEC
    if spec is None:
        here = Path(__file__).resolve().parent
        spec = json.loads((here / "dev_test_labels.json").read_text(encoding="utf-8"))
    sys.stdout.write(render(spec))


if __name__ == "__main__":
    main()
