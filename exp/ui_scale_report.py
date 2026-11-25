#!/usr/bin/env python3
"""Summarize UI-scale screenshots: ink bbox + edge ink, to spot clipping/letterboxing.

Run after `ui_scale_shots.py` and `ui_scale_shots_png.py`:
    python3 exp/ui_scale_report.py [--dir artifacts/ui-scale]

For every *.png under the directory it prints the scale directory, the file, the
ink bounding box (device frame 684x1216 after the 270 degree rotation) and the
fraction of ink in the outer two pixels of each edge. A screen that lost content
to a viewport edge shows ink pinned to that edge; a screen that was letterboxed
by a wrong design spec leaves a large empty band.
"""
import argparse
import glob
import os

from PIL import Image

PANEL_W, PANEL_H = 684, 1216


def edge_fraction(ink, box, axis, side):
    x0, y0, x1, y1 = box
    cropped = ink.crop((x0, y0, x1, y1))
    w, h = cropped.size
    if w == 0 or h == 0:
        return 0.0
    if axis == "x":
        band = cropped.crop((0 if side == 0 else w - 2, 0, 2 if side == 0 else w, h))
    else:
        band = cropped.crop((0, 0 if side == 0 else h - 2, w, 2 if side == 0 else h))
    total = sum(1 for px in cropped.getdata() if px == 255)
    edge = sum(1 for px in band.getdata() if px == 255)
    return 0.0 if total == 0 else edge / total


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default=os.path.join(os.path.dirname(__file__), "..", "artifacts", "ui-scale"))
    args = ap.parse_args()
    files = sorted(glob.glob(os.path.join(args.dir, "**", "*.png"), recursive=True))
    if not files:
        print("no PNG under", args.dir)
        return
    for path in files:
        im = Image.open(path).convert("L")
        if im.size != (PANEL_W, PANEL_H):
            print("skip", path, im.size)
            continue
        mask = im.point(lambda v: 255 if v < 128 else 0)
        box = mask.getbbox()
        scale_dir = os.path.basename(os.path.dirname(path))
        if box is None:
            print(f"[{scale_dir}] {os.path.basename(path)}: blank")
            continue
        left = edge_fraction(mask, box, "x", 0)
        right = edge_fraction(mask, box, "x", 1)
        top = edge_fraction(mask, box, "y", 0)
        bottom = edge_fraction(mask, box, "y", 1)
        fill = (box[2] - box[0]) / PANEL_W, (box[3] - box[1]) / PANEL_H
        print(
            f"[{scale_dir}] {os.path.basename(path)}: bbox={box} fill={fill[0]:.2f}x{fill[1]:.2f} "
            f"edge L/R/T/B={left:.3f}/{right:.3f}/{top:.3f}/{bottom:.3f}"
        )


if __name__ == "__main__":
    main()
