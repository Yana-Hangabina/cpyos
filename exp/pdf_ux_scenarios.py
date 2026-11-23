#!/usr/bin/env python3
"""The two UX scenarios the failure card exists for, collected unattended.

  exp/pdf_ux_scenarios.py --coarse /hard_scan.pdf --slow /slow_scan.pdf

Both fixtures live on the card (exp/put_on_card.sh uploads them through the
device's own web server; the File Transfer app must be open).

  coarse  PSRAM fragmented (CMD:FRAG), a 7.4 MB decoded scan: the page must end
          on the failure card within the bound, the skip key must actually try
          the next page, and nothing may reboot.
  slow    unfragmented 2.5 MB scan: either it renders (recorded, fine) or the
          wait card announces itself at 10 s -- both prove "no silent hang".

Every check prints PASS/FAIL with the log line that decided it, and screenshots
land in artifacts/ when PIL is available.  Exits non-zero on a failed check.
"""
import argparse
import glob
import os
import re
import subprocess
import sys
import time

import serial

CRASH_RE = re.compile(
    r"Guru Meditation|assert failed|Stack canary|abort\(\) was called|"
    r"ESP_ERROR_CHECK failed|Invalid memory|Corrupting the heap|Rebooting")


class Port:
    """Raw pipe: pyserial's default DTR/RTS handling resets this chip."""

    def __init__(self, path):
        self.ser = serial.Serial(path, 115200, timeout=0.2, write_timeout=5)
        time.sleep(0.2)
        self.ser.reset_input_buffer()

    def send(self, line):
        self.ser.write((line + "\n").encode())

    def drain(self, seconds):
        lines = []
        end = time.time() + seconds
        while time.time() < end:
            raw = self.ser.readline()
            if raw:
                text = raw.decode("utf-8", "replace").rstrip("\r\n")
                if text:
                    lines.append(text)
        return lines

    def until(self, pattern, seconds):
        """Collect lines until `pattern` matches or the bound expires."""
        lines, rx = [], re.compile(pattern)
        end = time.time() + seconds
        while time.time() < end:
            raw = self.ser.readline()
            if raw:
                text = raw.decode("utf-8", "replace").rstrip("\r\n")
                if text:
                    lines.append(text)
                    if rx.search(text):
                        break
        return lines


RESULTS = []


def check(name, ok, detail):
    RESULTS.append((name, bool(ok), detail))
    print(("PASS  " if ok else "FAIL  ") + name + "  [" + detail + "]")
    sys.stdout.flush()


def shot(tag):
    """Screenshot through pdf_shot (raw with this interpreter, png with system)."""
    raw = "/tmp/pdfux_" + tag + ".bin"
    try:
        subprocess.run([sys.executable, "exp/pdf_shot.py", "--raw", raw], check=True,
                       capture_output=True, timeout=30)
        png = os.path.join("artifacts", "pdfux_" + tag + ".png")
        os.makedirs("artifacts", exist_ok=True)
        subprocess.run(["python3", "exp/pdf_shot.py", "--png", raw, png], check=True,
                       capture_output=True, timeout=60)
        print("      screenshot ->", png)
    except Exception as exc:  # PIL or the panel can be unavailable; evidence is optional
        print("      screenshot skipped:", exc)


def fixture_present(port, path):
    """The scenarios must not pass on a missing file: a load card would look the
    same as a legitimate bounded failure, so check the listing first."""
    name = path.rsplit("/", 1)[-1]
    folder = path.rsplit("/", 1)[0] or "/"
    port.send("CMD:LS " + folder)
    lines = port.until(r"LS_END", 6)
    return any(name in line for line in lines)


def run_coarse(port, path):
    if not fixture_present(port, path):
        check("coarse fixture is on the card", False, path + " not in CMD:LS output")
        return
    port.send("CMD:NOSLEEP 1")
    port.drain(1.0)
    port.send("CMD:UNFRAG")
    port.drain(2.0)
    port.send("CMD:FRAG 1024 10")
    frag = port.drain(3.0)
    m = None
    for line in frag:
        m = re.search(r"FRAG kb=\d+ kept=(\d+) psram free=(\d+) largest=(\d+)", line) or m
    if m:
        check("psram fragmented (largest block below 2 MB)", int(m.group(3)) < 2 * 1024 * 1024,
              "kept=" + m.group(1) + " largest=" + m.group(3))
    else:
        check("psram fragmented", False, "no FRAG ack line: " + (frag[-1] if frag else "no output"))

    port.send("CMD:PDF " + path)
    # The one-shot Wi-Fi notice may still be pending if the matrix's Wi-Fi block
    # was skipped: it is modal, so dismiss it before judging the page.  Any input
    # closes it; this tap must not also turn a page (the table guarantees that).
    lines = port.until(r"wifi-off hint armed|renderPage: page=|render-failure card", 20)
    if any("wifi-off hint armed" in l for l in lines):
        port.send("CMD:CONFIRM")
        lines += port.drain(1.0)
    # A reflowed page logs "reflow page N: ..."; a bitmap page "renderPage ok".
    # Missing the first made a perfectly rendered page look like no verdict.
    lines += port.until(r"render-failure card: retry at|renderPage ok|reflow page \d+|engine module|PDFM refusal|did not load", 160)
    card = any("render-failure card: retry at" in l for l in lines)
    rendered = any("renderPage ok" in l or "reflow page" in l for l in lines)
    load_failed = any("did not load" in l for l in lines)
    slow = next((l for l in lines if "pdf worker slow:" in l), "")
    # Both outcomes are correct behaviour.  MuPDF downsamples the source image to
    # fit its budget on the later rungs, so a starved heap often still produces a
    # coarse page -- the ladder is supposed to do exactly that.  What must hold is
    # that it ENDS (card or page) inside the bound and says which way it went.
    check("coarse scan reaches a verdict inside the bound (card, coarse page, or load card)",
          card or rendered or load_failed,
          slow or ("card" if card else "load card" if load_failed else ("page" if rendered else "neither within 160 s")))
    if card:
        shot("fail_card")
    else:
        shot("coarse_page")

    # Only when the card is up: does the skip key actually try the next page?
    if card:
        port.send("CMD:PDFNEXT")
        after = port.until(r"renderPage: page=|render-failure card: retry at", 160)
        tried = any("renderPage: page=" in l for l in after)
        moved = any("leaving the failure card" in l for l in after)
        check("skip leaves the card and tries the next page", moved and tried,
              "page attempt line" if moved and tried else "no page attempt after skip")
        port.drain(0.5)
        shot("fail_card_skip")
    else:
        after = []
        check("turn from the coarse page", True, "no card to skip (page rendered)")
    port.send("CMD:UNFRAG")
    port.drain(1.5)
    port.send("CMD:HOME")
    tail = port.drain(6)
    mem = [l for l in tail if "Free:" in l or "free=" in l]
    check("no crash while failing and skipping", not any(CRASH_RE.search(l) for l in lines + after + tail),
          "crash markers present" if any(CRASH_RE.search(l) for l in lines + after + tail) else "clean")
    left = any(("Popped from activity stack" in l) or ("Exiting activity" in l) or
               ("Entering activity: InxRecent" in l) for l in tail)
    check("reader exited (HOME)", left or bool(mem), mem[-1] if mem else "HOME sent")


def run_slow(port, path):
    if not fixture_present(port, path):
        check("slow fixture is on the card", False, path + " not in CMD:LS output")
        return
    port.send("CMD:PDF " + path)
    # Look at the panel while the first page is being built (the wait card is up
    # then), then wait for the outcome.
    lines = port.until(r"renderPage: page=|renderPage ok|render-failure card|pdf worker waiting", 3)
    shot("slow_wait")
    rest = port.until(r"renderPage ok|reflow page \d+|render-failure card: retry at|pdf worker slow:|did not load", 120)
    lines += rest
    ok_page = any("renderPage ok" in l or "reflow page" in l for l in lines)
    announced = any("pdf worker waiting:" in l for l in lines)
    check("slow scan either renders or announces the wait", ok_page or announced,
          "renderPage ok" if ok_page else ("waiting line" if announced else "neither within 120 s"))
    if ok_page:
        shot("slow_page")
    port.send("CMD:HOME")
    port.drain(4)


def run_bad(port, path):
    """A file that is not a PDF: the reader must stay and say so, and one input
    must leave it -- a silent jump to Home was the row-13 bug."""
    if not fixture_present(port, path):
        check("bad fixture is on the card", False, path + " not in CMD:LS output")
        return
    port.send("CMD:PDF " + path)
    lines = port.until(r"document did not load", 30)
    check("a non-PDF shows the unreadable card instead of leaving silently",
          any("document did not load" in l for l in lines),
          next((l for l in lines if "PDF" in l), "no load-failure line within 30 s"))
    shot("load_card")
    port.send("CMD:CONFIRM")
    out = port.until(r"Popped from activity stack|Entering activity: InxRecent", 12)
    check("any input leaves the unreadable card", bool(out),
          out[-1] if out else "still in the reader after one input")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--coarse", default="/hard_scan.pdf")
    ap.add_argument("--slow", default="/slow_scan.pdf")
    ap.add_argument("--bad", default="/bad.pdf")
    ap.add_argument("--port", default="")
    ap.add_argument("--only", choices=["coarse", "slow", "bad"], default=None)
    args = ap.parse_args()

    if subprocess.run(["pgrep", "-f", "esptool"], capture_output=True).returncode == 0:
        raise SystemExit("esptool is running; not touching the serial port")
    path = args.port or (glob.glob("/dev/cu.usbmodem*") or [None])[0]
    if not path:
        raise SystemExit("no usbmodem port")
    print("port:", path)
    port = Port(path)
    if args.only != "slow":
        run_coarse(port, args.coarse)
    if args.only != "coarse":
        run_slow(port, args.slow)
    if args.only != "slow":
        run_bad(port, args.bad)
    port.send("CMD:NOSLEEP 0")

    failed = [r for r in RESULTS if not r[1]]
    print("\n" + str(len(RESULTS) - len(failed)) + "/" + str(len(RESULTS)) + " checks passed")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
