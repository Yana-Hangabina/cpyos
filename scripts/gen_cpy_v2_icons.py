#!/usr/bin/env python3
"""Rasterize the Editorial v2 chrome SVGs (standing duck, swimming duck, tab
ripple, four tab icons) into 1-bpp freeink::Icon arrays.

The geometry is copied verbatim from cpy_os_ui.html (SVG.duckStanding,
SVG.duckSwimming, renderTabBar). Rendering goes through headless Chrome at the
device's pixel size so the stroke weights land where the mockup puts them; the
output header is checked in, this script only runs when the mock artwork
changes.

Usage:
  python3 scripts/gen_cpy_v2_icons.py            # writes the header
  python3 scripts/gen_cpy_v2_icons.py --check    # exit 1 if it would change
"""
import os
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "src", "components", "icons", "cpyV2ChromeIcons.h")
CHROME = "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"

DUCK_STAND = """
<svg width="{w}" height="{h}" viewBox="0 0 28 28" fill="none" xmlns="http://www.w3.org/2000/svg">
  <path d="M16.8 6.6C16.8 4.7 15.2 3.3 13.3 3.3C11.4 3.3 9.9 4.8 9.9 6.7C9.9 8.3 10.5 9.6 9.5 10.7C8.5 11.8 6.5 12 4.5 11.6C4.3 15.5 6.8 18.7 11.5 19.1C16.4 19.5 19.7 17.1 19.7 13.3C19.7 11.1 18.5 9.6 17 9L20.7 8L16.8 6.6Z" fill="#F4F3EE" stroke="#141414" stroke-width="1.65" stroke-linejoin="round"/>
  <circle cx="14.1" cy="6.4" r="1.05" fill="#141414"/>
  <path d="M9.6 14.1C11.4 15.1 13.8 15.1 15.4 13.7" stroke="#141414" stroke-width="1.25" stroke-linecap="round"/>
  <path d="M10.8 19.2V23.2M14.6 19.1V23.2M9.2 23.2H12.2M13.2 23.2H16.2" stroke="#141414" stroke-width="1.45" stroke-linecap="round"/>
</svg>"""

DUCK_SWIM = """
<svg width="{w}" height="{h}" viewBox="0 0 32 24" fill="none" xmlns="http://www.w3.org/2000/svg">
  <path d="M21 7C21 4.9 19.3 3.3 17.2 3.3C15.1 3.3 13.5 4.9 13.5 7C13.5 8.6 13.9 10.2 12.5 11.3C11 12.5 7.8 12.4 5.2 11.6C5.4 16.2 8.5 19.3 14.5 19.3C20.2 19.3 23.8 16.6 23.8 12.9C23.8 11 22.8 9.6 21.3 8.9L25.5 7.9L21 7Z" fill="#F4F3EE" stroke="#141414" stroke-width="1.75" stroke-linejoin="round"/>
  <circle cx="18.2" cy="6.6" r="1.1" fill="#141414"/>
  <path d="M11.2 14.4C13.4 15.6 16.4 15.6 18.4 14" stroke="#141414" stroke-width="1.3" stroke-linecap="round"/>
</svg>"""

RIPPLE = """
<svg width="{w}" height="{h}" viewBox="0 0 44 26" fill="none" xmlns="http://www.w3.org/2000/svg">
  <ellipse cx="22" cy="14" rx="19" ry="9" stroke="#141414" stroke-width="0.7" stroke-dasharray="2 2"/>
  <ellipse cx="22" cy="14" rx="14" ry="6.5" stroke="#141414" stroke-width="0.8"/>
  <ellipse cx="22" cy="14" rx="9" ry="4" stroke="#141414" stroke-width="0.9"/>
</svg>"""

TAB_GLYPHS = {
    "home": '<path d="M3 10.5 12 3l9 7.5V20a1 1 0 0 1-1 1h-5.5v-6.5h-5V21H4a1 1 0 0 1-1-1v-9.5Z"/>',
    "shelf": '<path d="M4 19.5v-15A2.5 2.5 0 0 1 6.5 2H20v20H6.5a2.5 2.5 0 0 1 0-5H20"/>',
    "search": '<circle cx="11" cy="11" r="7.5"/><path d="m20 20-4.2-4.2"/>',
    "me": '<circle cx="12" cy="8" r="4"/><path d="M4.5 20.5a7.5 7.5 0 0 1 15 0"/>',
}


def tab_svg(name, stroke, w, h):
    return f"""
<svg width="{w}" height="{h}" viewBox="0 0 24 24" fill="none" stroke="#141414"
     stroke-width="{stroke}" stroke-linecap="round" stroke-linejoin="round"
     xmlns="http://www.w3.org/2000/svg">{TAB_GLYPHS[name]}</svg>"""


# name -> (width, height, svg template, threshold luma below which a pixel is ink)
ICONS = [
    ("cpy2_duck_stand_35", 35, 35, DUCK_STAND, 160),
    ("cpy2_duck_swim_39x29", 39, 29, DUCK_SWIM, 160),
    ("cpy2_tab_ripple_81x48", 81, 48, RIPPLE, 200),
    ("cpy2_tab_home_35", 35, 35, tab_svg("home", "1.45", 35, 35), 170),
    ("cpy2_tab_home_active_35", 35, 35, tab_svg("home", "2.2", 35, 35), 170),
    ("cpy2_tab_shelf_35", 35, 35, tab_svg("shelf", "1.45", 35, 35), 170),
    ("cpy2_tab_shelf_active_35", 35, 35, tab_svg("shelf", "2.2", 35, 35), 170),
    ("cpy2_tab_search_35", 35, 35, tab_svg("search", "1.45", 35, 35), 170),
    ("cpy2_tab_search_active_35", 35, 35, tab_svg("search", "2.2", 35, 35), 170),
    ("cpy2_tab_me_35", 35, 35, tab_svg("me", "1.45", 35, 35), 170),
    ("cpy2_tab_me_active_35", 35, 35, tab_svg("me", "2.2", 35, 35), 170),
]


def render_png(svg, w, h, path):
    html = (
        "<!doctype html><html><head><style>html,body{margin:0;padding:0;background:#fff}"
        "svg{display:block}</style></head><body>" + svg + "</body></html>"
    )
    with tempfile.NamedTemporaryFile("w", suffix=".html", delete=False, encoding="utf-8") as f:
        f.write(html)
        html_path = f.name
    try:
        subprocess.run(
            [CHROME, "--headless=new", "--disable-gpu", "--hide-scrollbars", "--force-device-scale-factor=1",
             f"--window-size={w},{h}", f"--screenshot={path}", f"file://{html_path}"],
            check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    finally:
        os.unlink(html_path)


def read_bmp(path):
    data = open(path, "rb").read()
    if data[:2] != b"BM":
        raise SystemExit(f"{path}: not a BMP")
    pix_off = struct.unpack_from("<I", data, 10)[0]
    header = struct.unpack_from("<IiiHH", data, 14)
    width, height = header[1], header[2]
    bpp = struct.unpack_from("<H", data, 28)[0]
    if bpp not in (24, 32):
        raise SystemExit(f"{path}: unsupported bpp {bpp}")
    stride = ((width * bpp + 31) // 32) * 4
    flip = height > 0
    height = abs(height)
    rows = []
    for y in range(height):
        src_row = (height - 1 - y) if flip else y
        base = pix_off + src_row * stride
        row = []
        step = bpp // 8
        for x in range(width):
            b, g, r = data[base + x * step], data[base + x * step + 1], data[base + x * step + 2]
            row.append((r * 299 + g * 587 + b * 114) // 1000)
        rows.append(row)
    return width, height, rows


def pack(width, height, rows, threshold):
    stride = (width + 7) // 8
    out = bytearray(b"\xff" * (stride * height))
    mass_y = 0
    mass_n = 0
    for y, row in enumerate(rows):
        for x, luma in enumerate(row):
            if luma < threshold:
                out[y * stride + (x >> 3)] &= ~(0x80 >> (x & 7))
                mass_y += y
                mass_n += 1
    optical = (mass_y // mass_n) if mass_n else height // 2
    return stride, bytes(out), optical, mass_n


def main():
    check = "--check" in sys.argv
    tmp = tempfile.mkdtemp(prefix="cpyv2icons_")
    parts = [
        "#pragma once\n\n",
        "// Generated by scripts/gen_cpy_v2_icons.py from the Editorial Paper & Ink\n",
        "// v2 mockup (cpy_os_ui.html). 1-bpp rows, MSB-first, bit 0 = ink.\n",
        '#include "Icon.h"\n\n',
    ]
    for name, w, h, svg_tpl, threshold in ICONS:
        png = os.path.join(tmp, name + ".png")
        bmp = os.path.join(tmp, name + ".bmp")
        render_png(svg_tpl.format(w=w, h=h), w, h, png)
        subprocess.run(["sips", "-s", "format", "bmp", png, "--out", bmp],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        width, height, rows = read_bmp(bmp)
        if (width, height) != (w, h):
            raise SystemExit(f"{name}: rendered {width}x{height}, expected {w}x{h}")
        stride, bits, optical, ink = pack(width, height, rows, threshold)
        if ink == 0:
            raise SystemExit(f"{name}: empty raster")
        parts.append(f"// {name}: {w}x{h}, {ink} ink px, optical center row {optical}\n")
        parts.append(f"static const uint8_t {name}_bits[] = {{\n")
        for i in range(0, len(bits), stride):
            row = ", ".join(f"0x{b:02X}" for b in bits[i:i + stride])
            parts.append(f"    {row},\n")
        parts.append("};\n")
        parts.append("inline const freeink::Icon " + name +
                     f" = {{{w}, {h}, {optical}, {name}_bits}};\n\n")
    text = "".join(parts).rstrip("\n") + "\n"
    old = open(OUT, encoding="utf-8").read() if os.path.exists(OUT) else None
    if check:
        if old != text:
            print(f"{OUT} is stale; run scripts/gen_cpy_v2_icons.py")
            return 1
        print(f"{OUT} is up to date")
        return 0
    with open(OUT, "w", encoding="utf-8") as f:
        f.write(text)
    print(f"wrote {OUT} ({len(text)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
