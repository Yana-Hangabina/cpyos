#!/usr/bin/env python3
"""Capture the panel as PNG: CMD:SCREENSHOT -> 1-bit framebuffer -> PIL.

Needs the PIO python for pyserial and the *system* python for PIL, so it runs in
two steps: `--raw out.bin` (PIO python) then `--png out.bin out.png` (system
python).  Written because the reader's cards are only verifiable by looking at
them, and the previous helper lived in a tree this worktree does not have.
"""
import sys

if len(sys.argv) == 3 and sys.argv[1] == "--raw":
    import glob, serial
    out = sys.argv[2]
    ser = serial.Serial(glob.glob("/dev/cu.usbmodem*")[0], 115200, timeout=3)
    ser.write(b"CMD:SCREENSHOT\n")
    header = b""
    while b"SCREENSHOT_START:" not in header:
        header += ser.read(1)
    size = int(header.split(b"SCREENSHOT_START:")[1].split()[0])
    data = ser.read(size)
    while len(data) < size:
        data += ser.read(size - len(data))
    open(out, "wb").write(data)
    print(f"wrote {out} ({len(data)} bytes)")
elif len(sys.argv) == 4 and sys.argv[1] == "--png":
    from PIL import Image
    data = open(sys.argv[2], "rb").read()
    row = 152
    h, w = len(data) // row, row * 8
    img = Image.frombytes("1", (w, h), data)
    img = img.convert("L").point(lambda p: 255 if p else 0)
    img.rotate(-90, expand=True).save(sys.argv[3])
    print(f"wrote {sys.argv[3]} ({w}x{h})")
else:
    raise SystemExit("usage: pdf_shot.py --raw out.bin | --png in.bin out.png")
