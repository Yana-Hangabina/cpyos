#!/usr/bin/env python3
"""Capture Metalio Plus UI screenshots over the bench console.

The Plus shell prints a monochrome BMP between SCREENSHOT_START:<bytes> and
SCREENSHOT_END. This script drives the console (uiscale + activity commands)
and saves artifacts/plus-ui-scale/<scale>/<name>.bmp for review.

    python3 exp/plus_ui_shots.py --port /dev/cu.usbmodem101 --scales 100,125
"""
import argparse
import importlib.util
import os
import sys
import time

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
PORT_PY = os.path.join(ROOT, "ports", "metalio_plus", "scripts", "plus_console_cmd.py")
OUT = os.path.join(ROOT, "artifacts", "plus-ui-scale")

spec = importlib.util.spec_from_file_location("plus_console_cmd", PORT_PY)
pc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pc)


def read_until(port, marker: bytes, timeout=8.0):
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        buf += port.drain(0.3)
        idx = buf.find(marker)
        if idx >= 0:
            return buf, idx
    return buf, -1


def screenshot(port, path):
    port.write(b"screenshot\n")
    buf, idx = read_until(port, b"SCREENSHOT_START:")
    if idx < 0:
        print("  !! no SCREENSHOT_START", buf[-120:])
        return False
    rest = buf[idx + len(b"SCREENSHOT_START:"):]
    nl = rest.find(b"\n")
    if nl < 0:
        rest += port.drain(1.0)
        nl = rest.find(b"\n")
    size = int(rest[:nl].strip())
    data = rest[nl + 1:]
    end = time.time() + 20.0
    while len(data) < size and time.time() < end:
        data += port.drain(0.5)
    if len(data) < size:
        print(f"  !! short screenshot {len(data)}/{size}")
        return False
    open(path, "wb").write(data[:size])
    read_until(port, b"SCREENSHOT_END", 2.0)
    print(f"  wrote {os.path.basename(path)} ({size} B)")
    return True


def drain_settle(port, seconds=1.2):
    port.drain(seconds)


def run_scale(port, scale, steps):
    port.write(f"uiscale {scale}\n".encode())
    print(port.drain(1.5).decode("utf-8", "replace").strip())
    outdir = os.path.join(OUT, str(scale))
    os.makedirs(outdir, exist_ok=True)
    for name, cmds in steps:
        for c in cmds:
            port.write(c.encode() + b"\n")
            drain_settle(port, 1.6)
        drain_settle(port, 0.6)
        screenshot(port, os.path.join(outdir, name + ".bmp"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--scales", default="100,125")
    args = ap.parse_args()
    port = pc.Port(args.port)
    port.drain(1.0)
    steps = [
        ("01_my_tools", ["my 1"]),
        ("02_my_records", ["my 0"]),
        ("03_my_settings", ["my 2"]),
        ("04_settings_display", ["settings 0"]),
        ("05_settings_reader", ["settings 1"]),
        ("06_settings_controls", ["settings 2"]),
        ("07_settings_system", ["settings 3"]),
        ("08_stats", ["stats"]),
        ("09_camera", ["camera"]),
        ("10_wifi", ["wifi"]),
        ("11_resources", ["resources"]),
        ("12_standby", ["standby"]),
    ]
    try:
        for scale in [int(s) for s in args.scales.split(",")]:
            print(f"== scale {scale}%")
            run_scale(port, scale, steps)
    finally:
        port.write(b"uiscale 100\n")
        drain_settle(port, 1.0)
        port.close()


if __name__ == "__main__":
    sys.exit(main())
