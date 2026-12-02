"""Check actual bitmap glyph pixels against the LCD header geometry."""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "esp/mesflow_app.cpp").read_text()
FONT = (ROOT / "esp/mesflow_vietnamese_font.h").read_text()
LAYOUT = (ROOT / "esp/mesflow_header_layout.h").read_text()


def text_region(comment):
    pattern = (r"\{\{(\d+),\s*(\d+),\s*(\d+),\s*(\d+)\},\s*"
               r"(\d+),\s*(\d+)\},\s*// " + re.escape(comment))
    return tuple(map(int, re.search(pattern, LAYOUT).groups()))


def font_data(size):
    bitmap = re.search(
        rf"MF_BITMAP_{size}\[\].*?=\s*\{{(.*?)\}};", FONT, re.S).group(1)
    bitmap = bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]+)", bitmap))
    table = re.search(
        rf"MF_GLYPHS_{size}\[\].*?=\s*\{{(.*?)\}};", FONT, re.S).group(1)
    glyphs = {}
    for row in re.findall(r"\{([^}]+)\}", table):
        cp, offset, width, height, advance, xoff, yoff = map(int, row.split(","))
        glyphs[cp] = (offset, width, height, advance, xoff, yoff)
    metrics = re.search(
        rf"MF_FONT_{size}\s*=\s*\{{MF_BITMAP_{size},\s*MF_GLYPHS_{size},\s*\d+,\s*(\d+),\s*(\d+)\s*\}};",
        FONT)
    return bitmap, glyphs, tuple(map(int, metrics.groups()))


def pixels(bitmap, glyph, x, baseline):
    offset, width, height, _, xoff, yoff = glyph
    for yy in range(height):
        for xx in range(width):
            bit = yy * width + xx
            if bitmap[offset + bit // 8] & (0x80 >> (bit % 8)):
                yield x + xoff + xx, baseline + yoff + yy


def test_vietnamese_name_glyphs_fit_above_id_without_top_clipping():
    # Exercise every real supported glyph at the shared bounded header size.
    # Name and ID occupy separate, executable-layout-backed rows.
    x, y, width, height, min_size, max_size = text_region("machine name")
    id_x, id_y, id_width, id_height, id_min, id_max = text_region("assigned ID")
    assert (min_size, max_size) == (1, 1) and height >= 16
    assert (id_min, id_max) == (1, 1) and id_height >= 16
    bitmap, glyphs, (ascent, line_height) = font_data(12)
    id_baseline = id_y + max(0, (id_height - line_height) // 2) + ascent
    id_top = min(yy for cp in "ID 02"
                 for _, yy in pixels(bitmap, glyphs[ord(cp)], id_x, id_baseline))
    baseline = y + max(0, (height - line_height) // 2) + ascent
    for cp, glyph in glyphs.items():
        ink = list(pixels(bitmap, glyph, x, baseline))
        if not ink:
            continue
        # Bitmap glyph bearings may paint one pixel above the logical row; the
        # renderer's bounded baseline still must keep every pixel on-screen.
        assert min(yy for _, yy in ink) >= 0, f"clipped screen: U+{cp:04X}"
        assert max(yy for _, yy in ink) < id_top, f"name/ID collision: U+{cp:04X}"
        assert max(xx for xx, _ in ink) < x + width, f"name overflow: U+{cp:04X}"
    assert id_x + id_width <= 240


def test_display_numbers_fit_in_header_without_clock_overlap():
    bitmap, glyphs, (ascent, _) = font_data(12)
    id_x, id_y, id_width, id_height, _, _ = text_region("assigned ID")
    clock_x, clock_y, clock_width, clock_height, _, _ = text_region("local clock")
    header_h = 36
    for text in ("ID --", "ID 01", "ID 02", "ID 100", "ID 2147483647"):
        x, ink = id_x, []
        for cp in text:
            glyph = glyphs[ord(cp)]
            ink.extend(pixels(bitmap, glyph, x,
                              id_y + max(0, (id_height - font_data(12)[2][1]) // 2) + ascent))
            x += glyph[3]
        assert min(xx for xx, _ in ink) >= id_x
        assert max(xx for xx, _ in ink) < id_x + id_width
        assert max(yy for _, yy in ink) < clock_y or min(yy for _, yy in ink) >= clock_y + clock_height
        assert max(yy for _, yy in ink) < header_h - 1  # retain separator
