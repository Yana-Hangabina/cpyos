#!/usr/bin/env python3
"""Repro/gate for "connect Wi-Fi, then open a PDF": the sequence that used to reboot
the device, now expressed as an exit code instead of something a human must notice in
a log.

Two crash classes came out of this one sequence, and the point of keeping the driver
is that both stay dead:

  * ``xQueueSemaphoreTake queue.c:1709 (pxQueue)`` in tcpip_thread -- the module was
    zeroing the *app's* EXT_RAM_BSS_ATTR through a linker layout symbol, which only
    hurts once lwIP has written live state there.
  * ``ESP_ERROR_CHECK ... ESP_ERR_NO_MEM`` at phy_common.c:118
    (``phy_track_pll_init`` -> ``esp_timer_create``) -- modem-sleep PHY gating creating
    a timer on a depleted internal heap.

Usage:  python3 exp/pdf_wifi_repro.py [--rounds 2] [--pages 2] [--ssid-sub as]
                                     [--book /testcomplex.pdf]
A round fails if it crashed, rebooted, never opened the book, or reported that
modem sleep could not be turned off (the mitigation being absent is a failure, not
a warning -- the crash only needs one unlucky idle window to become real).

"""
from __future__ import annotations

import argparse
import glob
import re
import sys
import time

import serial

CRASH_RE = re.compile(
    r"Guru Meditation|assert failed|Stack canary|abort\(\) was called|"
    r"ESP_ERROR_CHECK failed|phy_track_pll_init|tls_mem_|heap_caps_free|"
    r"Invalid memory|Corrupting the heap")
BOOT_RE = re.compile(r"\[BOOT\] boot|Rebooting|Brownout detector")
OPEN_RE = re.compile(r"Entering activity: PdfReader")
CONNECT_RE = re.compile(r"WiFi mode ready|connected, ip=")


class Port:
    """Raw-termios serial pipe: pyserial's default DTR/RTS handling resets this chip."""

    def __init__(self, path: str) -> None:
        self.ser = serial.Serial(path, 115200, timeout=0.2)

    def send(self, line: str) -> None:
        self.ser.write((line + "\n").encode())
        self.ser.flush()

    def read(self, seconds: float) -> list[str]:
        out: list[str] = []
        end = time.time() + seconds
        while time.time() < end:
            raw = self.ser.readline()
            if raw:
                text = raw.decode("utf-8", "replace").rstrip("\r\n")
                if text:
                    out.append(text)
        return out


def classify(lines: list[str]) -> dict[str, int]:
    counts = {"crash": 0, "boot": 0, "open": 0, "connect": 0, "phy": 0,
              "ps-enforced": 0, "ps-stuck": 0, "worker-wait": 0, "worker-wedged": 0}
    for line in lines:
        # Our own diagnostics name the same symbols as the failure they prevent;
        # counting them as crashes would make the harness fire on the message that
        # reports the mitigation working.
        if "[NET] modem sleep forced off" in line:
            counts["ps-enforced"] += 1
            continue
        if "[NET] cannot disable modem sleep" in line:
            counts["ps-stuck"] += 1
            continue
        # The wait rule (src/activities/reader/PdfJobWait.h) turns the old silent
        # hang into lines.  `waiting` is evidence the instrumentation works;
        # `wedged` is the reader actually losing a page, and it restarts -- which
        # the boot check would otherwise read as an unexplained reboot.
        if "pdf worker waiting:" in line:
            counts["worker-wait"] += 1
            continue
        if "pdf worker wedged:" in line:
            counts["worker-wedged"] += 1
            continue
        if CRASH_RE.search(line):
            counts["crash"] += 1
            if "phy_track_pll_init" in line or "phy_common.c" in line:
                counts["phy"] += 1
        if BOOT_RE.search(line):
            counts["boot"] += 1
        if OPEN_RE.search(line):
            counts["open"] += 1
        if CONNECT_RE.search(line):
            counts["connect"] += 1
    return counts


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--rounds", type=int, default=2)
    ap.add_argument("--pages", type=int, default=2)
    ap.add_argument("--ssid-sub", default="as")
    ap.add_argument("--book", default="/testcomplex.pdf")
    args = ap.parse_args()

    ports = sorted(glob.glob("/dev/cu.usbmodem*"))
    if not ports:
        print("no /dev/cu.usbmodem* found; plug the device in", file=sys.stderr)
        return 127
    port = Port(ports[0])
    # The round runner calls this straight after esptool's hard reset: for ~3 s
    # the device is still booting and commands are simply lost, which made the
    # first round fail with open=0 on an otherwise healthy device.
    for _ in range(25):
        port.send("CMD:NET")
        if any("NET" in line for line in port.read(1.0)):
            break
    failures = 0
    for round_index in range(args.rounds):
        print(f"=== round {round_index + 1}/{args.rounds} ===", flush=True)
        seen: list[str] = []
        port.send("CMD:HOME")
        seen += port.read(3.0)
        port.send(f"CMD:WIFICONNECT {args.ssid_sub}")
        lines = port.read(20.0)
        seen += lines
        if not CONNECT_RE.search("\n".join(lines)):
            print("  connect did not report success; the round still counts, the crash "
                  "was about what happens afterwards")
        port.send(f"CMD:PDF {args.book}")
        seen += port.read(12.0)
        port.send("CMD:WIFIPS")
        seen += port.read(2.5)
        for _ in range(args.pages):
            port.send("CMD:PDFNEXT")
            seen += port.read(6.0)
        port.send("CMD:HOME")
        seen += port.read(4.0)
        tally = classify(seen)
        # A boot line before the book ever opened is the post-flash power-on, not a
        # crash reboot.  The failure this harness hunts is "rebooted mid-session".
        opened_at = next((i for i, line in enumerate(seen) if OPEN_RE.search(line)), None)
        tally["boot"] = sum(1 for i, line in enumerate(seen)
                            if BOOT_RE.search(line) and opened_at is not None and i > opened_at)
        ps = re.compile(r"WIFIPS get=(\d+) ps=(\d+) none=(\d+) status=(\d+)")
        ps_state = None
        for line in seen:
            if (m := ps.search(line)):
                got, value, none_value, status = (int(g) for g in m.groups())
                # The reader now releases the radio completely on entry
                # (NetworkStartup::releaseRadioDeep), so by the time this probe
                # runs the driver is gone: esp_wifi_get_ps fails and the old
                # "ps must equal WIFI_PS_NONE" test read that as a failure.  A
                # deinitialised driver IS the healthiest outcome here -- there is
                # no PHY power gating to track -- so both shapes pass, and only
                # "driver up but ps still on" fails.
                radio_off = got != 0 or status == 254
                healthy = radio_off or value == none_value
                ps_state = (healthy, ("radio off (driver deinitialised)" if radio_off
                                      else f"get={got} ps={value} status={status}"))
        for key, value in tally.items():
            if value:
                print(f"  {key}={value}")
        if ps_state is None:
            print("  ps=none-not-observed (add CMD:WIFIPS to this build)")
        else:
            print(f"  modem sleep {'off' if ps_state[0] else 'STILL ON'} ({ps_state[1]})")
        bad_lines = [line for line in seen if CRASH_RE.search(line) or BOOT_RE.search(line)]
        for line in bad_lines[:6]:
            print(f"  ! {line}")
        if tally["worker-wedged"]:
            print(f"  ! the worker wedged {tally['worker-wedged']} time(s) and the reader restarted; "
                  f"this is the starvation case, not a harness artifact")
        if (tally["crash"] or tally["boot"] or tally["ps-stuck"] or tally["worker-wedged"]
                or not tally["open"]
                or ps_state is None or not ps_state[0]):
            failures += 1
            print(f"  round {round_index + 1}: FAIL "
                  f"(open={tally['open']}, crash={tally['crash']}, boot={tally['boot']}, "
                  f"ps-stuck={tally['ps-stuck']}, ps={ps_state})")
        else:
            print(f"  round {round_index + 1}: clean")
    print(f"\npdf+wifi repro: {args.rounds - failures}/{args.rounds} rounds clean")
    return failures


if __name__ == "__main__":
    raise SystemExit(main())
