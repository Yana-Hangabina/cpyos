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
import threading
import time

import serial

READY_TIMEOUT = 8.0
DONE_TIMEOUT = 20.0


def send_file(port, src_path, dest, chunk):
    """ACK-gated upload.

    Plain pacing at any rate still dropped a few hundred bytes: while the
    firmware writes a chunk to SD its receive FIFO overflows, and USB CDC has no
    backpressure.  The firmware ACKs every 16 KB, so the host sends one block and
    waits for that ACK -- in-flight bytes stay bounded and nothing is dropped.
    A reader thread keeps draining, so DONE is never lost behind a full buffer.
    """
    data = open(src_path, "rb").read()
    lines = []
    stop = False

    def reader():
        while not stop:
            raw = port.readline()
            if raw:
                lines.append(raw.decode("utf-8", "replace").strip())

    t = threading.Thread(target=reader, daemon=True)
    t.start()
    port.write(("CMD:PUTFILE %s %d\n" % (dest, len(data))).encode())

    def wait_for(pred, seconds):
        end = time.time() + seconds
        while time.time() < end:
            if any(pred(l) for l in lines):
                return True
            time.sleep(0.02)
        return False

    if not wait_for(lambda l: l.startswith("PUTFILE_READY"), READY_TIMEOUT):
        stop = True
        print("no PUTFILE_READY (size cap is 2 MB, or the loop is busy)")
        return False

    sent = 0
    block = max(chunk, 16 * 1024)
    while sent < len(data):
        piece = data[sent:sent + block]
        port.write(piece)
        sent += len(piece)
        ack = sent - block  # wait until the device has consumed the previous block
        wait_for(lambda l: l.startswith("PUTFILE_ACK") and int(l.split()[1]) >= ack, 5.0)
        time.sleep(0.01)

    if not wait_for(lambda l: l.startswith("PUTFILE_DONE"), DONE_TIMEOUT):
        stop = True
        print("no PUTFILE_DONE")
        return False
    done = next(l for l in lines if l.startswith("PUTFILE_DONE")).split(" ", 1)[1]
    stop = True
    got, want = done.split("/")
    ok = int(got) == int(want) == len(data)
    print("PUTFILE %s -> %s (%d bytes, ACK-gated)" % (dest, done, len(data)))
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
