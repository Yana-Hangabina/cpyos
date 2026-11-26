#!/usr/bin/env python3
"""Capture top-level UI surfaces at several uiScalePercent values.

Run with the PlatformIO python (pyserial, no PIL):
  CPYOS_SERIAL_PORT=/dev/cu.usbmodem1101 \
  ~/.platformio/penv/bin/python exp/ui_scale_shots.py [--scales 100,125]

Raw 1-bit proxy frames land in artifacts/ui-scale/<scale>/; convert with
exp/ui_scale_shots_png.py (system python + PIL).
"""
import os
import re
import time
import sys
import time

sys.path.insert(0, os.path.dirname(__file__))
import serial_port  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RAW_ROOT = os.path.join(ROOT, "artifacts", "ui-scale")
BOOK = os.environ.get("CPYOS_TEST_BOOK", "")


class Dev:
    def __init__(self):
        self.port = serial_port.find_s3_port()
        self.ser = serial_port.open_serial(self.port, baud=115200, timeout=0.25)
        time.sleep(1.0)
        self.ser.reset_input_buffer()

    def pump(self, seconds):
        end = time.time() + seconds
        lines = []
        while time.time() < end:
            line = self.ser.readline()
            if line:
                lines.append(line.decode("utf-8", "replace").rstrip())
        return lines

    def wait(self, pattern, timeout):
        rx = re.compile(pattern)
        end = time.time() + timeout
        while time.time() < end:
            line = self.ser.readline()
            if not line:
                continue
            text = line.decode("utf-8", "replace").rstrip()
            if rx.search(text):
                return text
        return None

    def send(self, text, wait=1.2):
        self.ser.write((text + "\n").encode())
        self.ser.flush()
        return self.pump(wait)

    def push(self, text, timeout=15.0, settle=1.5):
        self.ser.write((text + "\n").encode())
        self.ser.flush()
        self.wait(r"first frame|Page render:|Entering activity", timeout)
        time.sleep(settle)

    def shot(self, path):
        self.ser.reset_input_buffer()
        self.ser.write(b"CMD:SCREENSHOT\n")
        self.ser.flush()
        deadline = time.time() + 8
        size = None
        while time.time() < deadline:
            line = self.ser.readline()
            if line.startswith(b"SCREENSHOT_START:"):
                size = int(line.split(b":")[1])
                break
        if size is None:
            print(f"!! {path}: no SCREENSHOT_START")
            return False
        data = bytearray()
        while len(data) < size:
            chunk = self.ser.read(size - len(data))
            if not chunk:
                break
            data += chunk
        if len(data) != size:
            print(f"!! {path}: short read {len(data)}/{size}")
            return False
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
        print(f"   shot {os.path.relpath(path, ROOT)} ({size} B)")
        return True


def main():
    scales = [100, 125]
    if "--scales" in sys.argv:
        scales = [int(x) for x in sys.argv[sys.argv.index("--scales") + 1].split(",")]
    only = None
    if "--only" in sys.argv:
        only = sys.argv[sys.argv.index("--only") + 1].split(",")
    d = Dev()
    d.send("CMD:NOSLEEP 1", 0.8)
    steps = [
        ("01_home", ["CMD:HOME"]),
        ("02_my_settings", ["CMD:HOME", "CMD:MY"]),
        ("03_my_records", ["CMD:HOME", "CMD:MY", "CMD:TAB 0"]),
        ("04_my_tools", ["CMD:HOME", "CMD:MY", "CMD:TAB 1"]),
        ("05_my_settings_b", ["CMD:HOME", "CMD:MY", "CMD:TAB 2"]),
        ("06_find", ["CMD:HOME", "CMD:FIND"]),
        ("07_library", ["CMD:HOME", "CMD:LIBRARY"]),
        ("08_settings_display", ["CMD:HOME", "CMD:SETTINGS 0"]),
        ("09_settings_reader", ["CMD:HOME", "CMD:SETTINGS 1"]),
        ("10_settings_controls", ["CMD:HOME", "CMD:SETTINGS 2"]),
        ("11_settings_system", ["CMD:HOME", "CMD:SETTINGS 3"]),
        ("12_text_settings", ["CMD:HOME", "CMD:TEXT"]),
        ("13_keyboard", ["CMD:HOME", "CMD:KEYBOARD"]),
        ("14_2048", ["CMD:HOME", "CMD:2048"]),
        ("15_sokoban", ["CMD:HOME", "CMD:SOKOBAN"]),
        ("16_apps", ["CMD:HOME", "CMD:APPS"]),
        ("17_browser", ["CMD:HOME", "CMD:BFIXTURE"]),
        ("18_wifi", ["CMD:HOME", "CMD:WIFI"]),
        ("19_jjwxc", ["CMD:HOME", "CMD:JJWXC"]),
        ("20_standby", ["CMD:HOME", "CMD:STANDBY"]),
        ("23_stats", ["CMD:HOME", "CMD:STATS"]),
        ("24_plugins", ["CMD:HOME", "CMD:PLUGINS"]),
        ("25_appvis", ["CMD:HOME", "CMD:APPVIS"]),
    ]
    if BOOK:
        steps.append(("21_reader", ["CMD:HOME", "CMD:READ " + BOOK]))
        steps.append(("22_reader_panel", ["CMD:PANEL 1"]))

    try:
        for scale in scales:
            print(f"== scale {scale}%")
            d.send(f"CMD:UISCALE {scale}", 1.5)
            d.send("CMD:HOME", 1.5)
            outdir = os.path.join(RAW_ROOT, str(scale))
            os.makedirs(outdir, exist_ok=True)
            for name, commands in steps:
                if only and name not in only:
                    continue
                print(f"-- {name}")
                for cmd in commands[:-1]:
                    d.push(cmd)
                d.push(commands[-1], timeout=20.0)
                time.sleep(2.0)  # let the pushed activity paint its first frame
                d.shot(os.path.join(outdir, name + ".bin"))
                if name == "20_standby":
                    d.send("CMD:WAKE", 2.0)
            d.send("CMD:HOME", 1.0)
    finally:
        d.send("CMD:UISCALE 100", 1.0)
        d.send("CMD:NOSLEEP 0", 0.5)
        d.ser.close()


if __name__ == "__main__":
    main()
