#!/usr/bin/env python3
"""Build a scanned-page PDF that the reader cannot render in a starved heap.

Why this exists: the "big page grinds for minutes" report could only be
reproduced by downloading a 1.86 MB engine image first, so the failure card was
never exercised on device.  A page that is ONE large photo forces MuPDF to
decode the source image (~10 MB for 2400x3100 grey) before it can draw anything
at all, which is deterministic: with `CMD:FRAG` holding a few MB, the decode
cannot fit at full resolution.  Note what that does NOT mean: MuPDF downsamples
the image to fit fz_set_image_budget() on the later rungs, so a starved heap
often still produces a COARSE page.  The fixture therefore cannot promise a
failure card -- the acceptance asserts a bounded verdict (card or coarse page)
and no crash; CMD:PDFFAILDEMO is what forces the card deterministically.

  python3 exp/make_hard_scan_pdf.py exp/fixtures/hard_scan.pdf
"""
import os
import random
import sys

import fitz  # PyMuPDF; also used to validate the file it just wrote
from PIL import Image


def flat_image(width: int, height: int) -> Image.Image:
    """A page whose FILE is tiny but whose DECODE is the full pixmap.

    The failure condition is the decoded size, not the bytes on the card: a
    smooth gradient compresses to a few tens of KB yet still decodes to
    width*height bytes, so the fixture fits PUTFILE's 2 MB serial cap.  Kept
    non-uniform so the decoder cannot shortcut a single flat block.
    """
    img = Image.new("L", (width, height))
    px = img.load()
    for y in range(height):
        base = 60 + (y * 120) // height
        for x in range(width):
            px[x, y] = base
    return img


def page_image(width: int, height: int, seed: int) -> Image.Image:
    """A photo-like grey page: gradients plus structured noise.

    Uniform noise compresses badly; Pure white would be trivial.  The mixture
    keeps each page several hundred KB after JPEG and, more importantly, keeps
    the decoded pixmap at the full page size (no flat areas for a decoder to
    shortcut).
    """
    rnd = random.Random(seed)
    img = Image.new("L", (width, height))
    px = img.load()
    for y in range(height):
        base = 40 + (y * 160) // height
        for x in range(0, width, 3):
            v = base + rnd.randint(-18, 18)
            px[x, y] = max(0, min(255, v))
            if x + 1 < width:
                px[x + 1, y] = px[x, y]
            if x + 2 < width:
                px[x + 2, y] = px[x, y]
    return img


def main() -> int:
    out = sys.argv[1] if len(sys.argv) > 1 else "exp/fixtures/hard_scan.pdf"
    pages = int(sys.argv[2]) if len(sys.argv) > 2 else 6
    # A second size exists on purpose: 2400x3100 cannot be decoded in a starved
    # heap at full resolution (that is the starved fixture), while 1400x1800 *can* -- it just
    # takes long enough that the wait card's elapsed seconds are the thing being
    # tested.  One generator, two scenarios, both deterministic.
    mode = sys.argv[3] if len(sys.argv) > 3 else ""
    width, height = (1400, 1800) if mode == "slow" else (2400, 3100)
    tiny = mode == "tiny"
    if mode == "text":
        # The acceptance matrix opens a named book and checks reflow, selection
        # and page turns; those fixtures used to come from an old bench session.
        # A deterministic Latin-text book replaces that hidden dependency (no
        # font file needed: PyMuPDF's built-in Helvetica).
        doc = fitz.open()
        # CJK when the bundled font is available: the reader's reflow path is
        # CJK-oriented, so a Latin-only book can leave the selection rows with
        # nothing to select and produce a red that says nothing about the code.
        cjk_font = os.path.join(os.path.dirname(__file__), "..", "assets", "fonts",
                                "CPYOSHanSansSC-Regular-8105.ttf")
        have_cjk = os.path.isfile(cjk_font)
        para = ("夜色沿着街道缓缓铺开，旧书店的灯还亮着。有人推门进来，带着雨水的凉意。"
                if have_cjk else ("The quick brown fox jumps over the lazy dog. " * 9).strip())
        for index in range(max(pages, 1)):
            page = doc.new_page(width=420, height=595)
            if have_cjk:
                page.insert_font(fontname="cpyos", fontfile=cjk_font)
            y = 56
            page.insert_text((40, y), f"Chapter {index + 1}", fontsize=16,
                             fontname="cpyos" if have_cjk else "helv")
            y += 30
            for line in range(20):
                page.insert_text((40, y), f"{line + 1:02d} {para}", fontsize=10,
                                 fontname="cpyos" if have_cjk else "helv")
                y += 24
        try:
            doc.subset_fonts()   # 1.7 MB -> well under PUTFILE's 2 MB cap
        except Exception as exc:  # older PyMuPDF: keep the full embed and say so
            print("subset_fonts unavailable:", exc)
        doc.save(out, deflate=True)
        doc.close()
        print(f"wrote {out}: text book, {max(pages, 1)} pages, {os.path.getsize(out)} bytes")
        return 0
    if tiny:
        width, height = 2400, 3100  # must still be un-decodable when PSRAM is starved
    doc = fitz.open()
    for index in range(pages):
        img = flat_image(width, height) if tiny else page_image(width, height, seed=index + 1)
        tmp = f"/tmp/hard_scan_{index}.jpg"
        img.save(tmp, "JPEG", quality=30 if tiny else 72)
        page = doc.new_page(width=width / 3.0, height=height / 3.0)
        page.insert_image(page.rect, filename=tmp)
        print(f"page {index + 1}: {width}x{height} jpeg inserted")
    doc.save(out, deflate=True)
    doc.close()

    check = fitz.open(out)
    print(f"wrote {out}: {check.page_count} pages")
    if check.page_count != pages:
        return 1
    page = check[0]
    print(f"  page 1 rect {page.rect.width:.0f}x{page.rect.height:.0f}; "
          f"images={len(page.get_images(full=True))}; text chars={len(page.get_text())}")
    # Rendering here proves MuPDF can decode it; the device fails on the *size*
    # of that decode, not on the file being malformed.
    pix = page.get_pixmap(dpi=72, colorspace=fitz.csGRAY)
    print(f"  host render at 72 dpi: {pix.width}x{pix.height} = {len(pix.samples)} bytes")
    check.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
