#!/usr/bin/env python3
"""Send a file to the card over serial (CMD:PUTFILE), with a verify loop.

  exp/putfile_serial.py exp/fixtures/hard_scan_tiny.pdf /hard_scan_tiny.pdf

Why not the web server: the acceptance run happens with no user at the device,
and starting File Transfer needs a tap.  PUTFILE exists for exactly this bench.
Chunks stay small (256 B, 64 B on retry): a 512-byte burst once corrupted a
file mid-write on USB CDC, and the resulting bad cluster chain could not be
deleted (see AGENTS, the jjwxc cookie recovery).
"""
import argparse
import glob
import subprocess
import sys
import time

import serial

READY_TIMEOUT = 8.0
DONE_TIMEOUT = 20.0


def send_file(port, src_path, dest, chunk):
    data = open(src_path, "rb").read()
    port.write(("CMD:PUTFILE %s %d\n" % (dest, len(data))).encode())
    deadline = time.time() + READY_TIMEOUT
    port.timeout = 0.2
    ready = False
    while time.time() < deadline:
        line = port.readline().decode("utf-8", "replace").strip()
        if line.startswith("PUTFILE_READY"):
            ready = True
            break
        if "PUTFILE" in line and "usage" in line:
            print("device refused:", line)
            return False
    if not ready:
        print("no PUTFILE_READY (size cap is 2 MB)")
        return False

    sent = 0
    while sent < len(data):
        piece = data[sent:sent + chunk]
        port.write(piece)
        sent += len(piece)
        time.sleep(0.002)

    deadline = time.time() + DONE_TIMEOUT
    done = None
    while time.time() < deadline:
        line = port.readline().decode("utf-8", "replace").strip()
        if not line:
            continue
        if line.startswith("PUTFILE_DONE"):
            done = line.split(" ", 1)[1] if " " in line else ""
            break
        if line.startswith("PUTFILE") and "fail" in line:
            print("device:", line)
    if done is None:
        print("no PUTFILE_DONE")
        return False
    got, want = done.split("/")
    ok = int(got) == int(want) == len(data)
    print("PUTFILE %s -> %s (%d bytes in %d-byte chunks)" % (dest, done, len(data), chunk))
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src")
    ap.add_argument("dest")
    ap.add_argument("--port", default="")
    args = ap.parse_args()
    if subprocess.run(["pgrep", "-f", "esptool"], capture_output=True).returncode == 0:
        raise SystemExit("esptool is running; not touching the serial port")
    path = args.port or (glob.glob("/dev/cu.usbmodem*") or [None])[0]
    if not path:
        raise SystemExit("no usbmodem port")
    # write_timeout: on a wedged device the driver stops draining and a plain
    # blocking write would hang the whole acceptance run.
    port = serial.Serial(path, 115200, timeout=0.2, write_timeout=5)
    time.sleep(0.2)
    port.reset_input_buffer()
    ok = send_file(port, args.src, args.dest, 256)
    if not ok:
        print("retrying with 64-byte chunks")
        ok = send_file(port, args.src, args.dest, 64)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
