"""Gate: no bench script may open the USB-Serial/JTAG port by accident.

pyserial asserts DTR and RTS inside ``Serial(port, ...)``. On this board DTR pulls IO0
low and RTS pulls EN low, and the ESP32-S3 ROM latches download mode on that first
assertion. The device then sits at "waiting for download": the port enumerates, nothing
answers, and the only recovery is a physical power cycle (the reader has no reset
button). ``exp/serial_port.open_serial()`` exists precisely for this -- it constructs an
unbound ``Serial()``, clears both lines, and only then opens.

This has been rediscovered by writing a fresh scenario script with
``serial.Serial(find_port(), 115200, timeout=0.2)``: the one-line form reads naturally and
makes the bench deaf for the rest of the session. A comment in a helper cannot prevent
that; this can.

Rules, applied to every ``exp/*.py`` except the helper itself:

  * ``Serial(...)`` with any argument opens the port on construction and is refused;
  * the bare ``Serial()`` form is accepted only when the file clears both lines before
    ``.open()`` (the two-step open the Plus scripts use).

The scripts live in the outer repository (``cpyos/exp``), not in this firmware tree, so the
scan looks there and skips cleanly when that directory does not exist (the public tree has
no ``exp/``).

Run from the firmware repository root::

    python3 -m unittest scripts.tests.test_serial_open_discipline -v
"""

import re
import unittest
from pathlib import Path

# .../repos/crossmux-<name>/scripts/tests -> .../ (the outer cpyos checkout):
# 0=scripts/tests, 1=scripts, 2=the tree, 3=repos, 4=cpyos.
OUTER = Path(__file__).resolve().parents[4]
EXP = OUTER / "exp"
HELPER = "serial_port.py"

# `Serial(` followed by something other than `)` -- a call that opens immediately.
OPENS_ON_CONSTRUCTION = re.compile(r"serial\.Serial\(\s*[^)\s]")


def _code(line):
    return line.split("#", 1)[0]


def violations_in_source(text):
    for number, line in enumerate(text.splitlines(), start=1):
        if OPENS_ON_CONSTRUCTION.search(_code(line)):
            return [number]
    if any("serial.Serial()" in _code(line) for line in text.splitlines()):
        # The bare form is only safe with the two-step open, in this order.
        dtr = text.find(".dtr = False")
        rts = text.find(".rts = False")
        opened = text.find(".open()")
        if dtr < 0 or rts < 0 or opened < 0 or not (dtr < opened and rts < opened):
            return [0]
    return []


def scan(directory):
    """(offenders, files_seen) for one directory."""
    offenders = []
    seen = 0
    for path in sorted(Path(directory).glob("*.py")):
        if path.name == HELPER:
            continue
        seen += 1
        for number in violations_in_source(path.read_text(encoding="utf-8", errors="replace")):
            offenders.append("%s:%d" % (path.name, number) if number else "%s:bare-open" % path.name)
    return offenders, seen


class SerialOpenDiscipline(unittest.TestCase):
    def test_shipped_scripts_open_safely(self):
        if not EXP.is_dir():
            self.skipTest("no outer exp/ directory in this checkout")
        offenders, seen = scan(EXP)
        self.assertGreaterEqual(seen, 10, "the scan looked at %d scripts; the bench has many more" % seen)
        self.assertEqual(
            [], offenders, "these would latch the bench into ROM download mode: " + ", ".join(offenders)
        )

    # --- the scanner must be able to fail ------------------------------------------------

    def test_construction_with_a_port_is_refused(self):
        self.assertTrue(violations_in_source('ser = serial.Serial("/dev/cu.usbmodem101", 115200)\n'))

    def test_bare_construction_without_line_clearing_is_refused(self):
        self.assertTrue(violations_in_source('dev = serial.Serial()\ndev.port = "/dev/x"\ndev.open()\n'))

    def test_lines_cleared_after_open_are_refused(self):
        text = "dev = serial.Serial()\ndev.open()\ndev.dtr = False\ndev.rts = False\n"
        self.assertTrue(violations_in_source(text))

    def test_the_two_step_open_is_accepted(self):
        text = "dev = serial.Serial()\ndev.port = port\ndev.dtr = False\ndev.rts = False\ndev.open()\n"
        self.assertEqual([], violations_in_source(text))

    def test_the_helper_call_is_accepted(self):
        self.assertEqual([], violations_in_source("ser = open_serial(find_port(), 115200, timeout=0.2)\n"))

    def test_a_commented_out_open_is_not_a_violation(self):
        self.assertEqual([], violations_in_source("# ser = serial.Serial(port, 115200)\n"))


if __name__ == "__main__":
    unittest.main()