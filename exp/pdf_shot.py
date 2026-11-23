#!/usr/bin/env python3
"""Capture the panel as PNG: CMD:SCREENSHOT -> 1-bit framebuffer -> PIL.

Needs the PIO python for pyserial and the *system* python for PIL, so it runs in
two steps: `--raw out.bin` (PIO python) then `--png out.bin out.png` (system
python).  Written because the reader's cards are only verifiable by looking at
them, and the previous helper lived in a tree this worktree does not have.
"""
import sys

if len(sys.argv) == 3 and sys.argv[1] == "--raw":
    import glob, subprocess, time, serial
    # Never open the port while a flash is writing: that clash is what left the
    # device needing a power cycle (no reset button on this model).
    if subprocess.run(["pgrep", "-f", "esptool"], capture_output=True).returncode == 0:
        raise SystemExit("esptool is running; not touching the serial port")
    out = sys.argv[2]
    ser = serial.Serial(glob.glob("/dev/cu.usbmodem*")[0], 115200, timeout=2)
    time.sleep(0.3)
    ser.reset_input_buffer()
    ser.write(b"CMD:SCREENSHOT\n")
    # The header is a *line*: "SCREENSHOT_START:<bytes>\n".  Reading it byte by
    # byte stops the moment the colon-terminated prefix is in the buffer, which
    # is before the number arrives -- split() then has nothing to take.
    size = None
    deadline = time.time() + 10
    while time.time() < deadline:
        line = ser.readline()
        if b"SCREENSHOT_START:" in line:
            size = int(line.split(b"SCREENSHOT_START:")[1].strip())
            break
    if size is None:
        raise SystemExit("no SCREENSHOT_START header (is the device idle and the port free?)")
    data = b""
    while len(data) < size:
        chunk = ser.read(size - len(data))
        if not chunk:
            raise SystemExit(f"short frame: {len(data)} of {size} bytes")
        data += chunk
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
