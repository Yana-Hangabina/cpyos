#!/usr/bin/env python3
"""SD recovery must park best-effort; only sleep may fail closed.

Field failure (2026-12-12): a plugin conversion hit sdmmc 0x107, the health
watchdog called recoverAfterWriteFailure(), parkOpenHandles() could not lseek()
the errored handles (EIO), the fail-closed gate returned false and the card
stayed unmounted until reboot -- same file converted fine after reboot. Every
read after that reported "not a MOBI/AZW3 file".

The sleep path still has to fail closed (never sleep with live descriptors).
"""

import re
import unittest
from pathlib import Path

HERE = Path(__file__).resolve()
ROOT = HERE.parents[3]
HAL = ROOT / "ports" / "metalio_plus" / "components" / "cpyos_ui" / "HalStorage.cpp"
HEADER = ROOT / "ports" / "metalio_plus" / "components" / "cpyos_ui" / "compat" / "HalStorage.h"


def body_of(text: str, signature: str) -> str:
    start = text.index(signature)
    depth = 0
    for i in range(start, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[start:i + 1]
    raise AssertionError(f"unterminated body for {signature}")


class SdRecoveryParkTest(unittest.TestCase):
    def setUp(self):
        self.text = HAL.read_text(encoding="utf-8")

    def test_recovery_uses_best_effort_park(self):
        recover = body_of(self.text, "bool HalStorage::recoverAfterWriteFailure()")
        self.assertEqual(recover.count("quiesceForRecovery()"), 2)
        self.assertNotIn("quiesceForLightSleep()", recover)

    def test_console_remount_uses_best_effort_park(self):
        plain = body_of(self.text, "extern \"C\" bool cpyos_sd_remount_plain_safe(void)")
        self.assertIn("quiesceForRecovery()", plain)
        self.assertNotIn("quiesceForLightSleep()", plain)

    def test_light_sleep_still_fails_closed(self):
        sleep = body_of(self.text, "bool HalStorage::quiesceForLightSleep()")
        self.assertRegex(sleep, r"if \(!parkOpenHandles\(\)\) \{\s*unparkOpenHandles\(\);\s*return false;")

    def test_recovery_ignores_park_verdict(self):
        recovery = body_of(self.text, "bool HalStorage::quiesceForRecovery()")
        self.assertIn("(void)parkOpenHandles();", recovery)

    def test_mutant_reverting_recovery_to_fail_closed_is_caught(self):
        mutant = self.text.replace("  (void)parkOpenHandles();\n",
                                   "  if (!parkOpenHandles()) return false;\n", 1)
        recovery = body_of(mutant, "bool HalStorage::quiesceForRecovery()")
        self.assertNotIn("(void)parkOpenHandles();", recovery,
                         "mutation must change the recovery body")

    def test_header_declares_recovery_park(self):
        header = HEADER.read_text(encoding="utf-8")
        self.assertIn("bool quiesceForRecovery();", header)


if __name__ == "__main__":
    unittest.main()
