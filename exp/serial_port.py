"""Locate the ESP32-S3 reader, never another device on a usbmodem node.

The Metalio Plus (ESP32-S31) can share /dev/cu.usbmodem*; sending CMD:* lines or
esptool writes to it would disturb whoever is working on that unit. "ESP32-S31"
contains "ESP32-S3", so require the model name to end after S3.
"""
import glob
import os
import subprocess
import sys


def _esptool_python():
    env = os.environ.get("PYTHON")
    if env:
        return env
    return os.path.expanduser("~/.platformio/penv/bin/python")


def is_s3_port(port):
    python = _esptool_python()
    try:
        done = subprocess.run(
            [python, "-m", "esptool", "--chip", "esp32s3", "--port", port,
             "--baud", "115200", "chip-id"],
            capture_output=True, text=True, timeout=30,
        )
    except Exception:
        return False
    text = done.stdout + done.stderr
    # The S3 has no chip id: a successful esp32s3 probe prints only the MAC. A
    # chip mismatch exits non-zero and names the other model (ESP32-S31).
    return done.returncode == 0 and "ESP32-S31" not in text


def find_s3_port():
    # A bench session can pin the node to avoid the probe reset each time it is
    # called (esptool chip-id resets the chip). Only use this once the port has
    # been verified as the S3 by a previous find_s3_port().
    pinned = os.environ.get("CPYOS_SERIAL_PORT")
    if pinned and os.path.exists(pinned):
        return pinned
    for port in sorted(glob.glob("/dev/cu.usbmodem*")):
        if is_s3_port(port):
            return port
    sys.exit("no ESP32-S3 reader found on /dev/cu.usbmodem* (S31/e4plus is not this target)")


def open_serial(port, baud=115200, timeout=1.0):
    """Open the USB-Serial/JTAG port leaving DTR/RTS deasserted.

    pyserial asserts both on open. On this board DTR pulls IO0 low and RTS pulls
    EN low, so opening the port while the device sits in its post-flash reset
    window latched it into the ROM downloader ("waiting for download"). Clearing
    both right after open makes the monitor a pure observer.
    """
    import serial

    # Two-step open: pyserial applies the stored line states inside open().
    # Clearing them *after* Serial(port) is too late -- that constructor already
    # opened and asserted DTR/RTS, and the ESP32-S3 ROM latches download mode on
    # that first assertion.  The device then sits at "waiting for download"
    # until a PMU power cycle (the reader has no reset button).
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = timeout
    ser.dtr = False
    ser.rts = False
    ser.open()
    return ser
