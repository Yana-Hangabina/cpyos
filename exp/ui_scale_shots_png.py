#!/usr/bin/env python3
"""Convert exp/ui_scale_shots.py raw frames to PNG (system python + PIL)."""
import glob
import os

from PIL import Image

BASE = os.path.join(os.path.dirname(__file__), "..", "artifacts", "ui-scale")


def main():
    files = sorted(glob.glob(os.path.join(BASE, "**", "*.bin"), recursive=True))
    for path in files:
        name = os.path.splitext(path)[0]
        data = open(path, "rb").read()
        if len(data) != 1216 * 684 // 8:
            print("skip", path, len(data))
            continue
        im = Image.frombytes("1", (1216, 684), data).convert("L").rotate(270, expand=True)
        im.save(name + ".png")
        print("wrote", name + ".png")


if __name__ == "__main__":
    main()
