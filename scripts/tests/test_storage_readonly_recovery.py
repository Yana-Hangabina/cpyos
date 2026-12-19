#!/usr/bin/env python3
"""Pin the Plus false-read-only escape (historical field shape).

The mount-time 4 KiB write test can label a healthy card read-only for the rest
of the boot; the field symptom was "card cannot be read or written" on a good
card.  Two rules must hold in the recovery path:

  1. only a write-protected verdict that came from that test is escapable -- a
     real EROFS/EACCES/ENOSPC card stays read-only;
  2. the escape remounts WITHOUT running the write test again, otherwise the
     same false verdict is re-armed on the spot.

Run: python3 -m unittest scripts.tests.test_storage_readonly_recovery -v
"""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]
BSP = ROOT / "ports/metalio_plus/components/cpyos_metalio_bsp/cpyos_sd.c"
UI = ROOT / "ports/metalio_plus/components/cpyos_ui/HalStorage.cpp"

ESCAPABLE = "bool cpyos_sd_readonly_is_escapable(void) { return s_sdWriteProtected && s_sdReadOnlyByTest; }"
RESTORE = "restoreAfterLightSleep(/*verifyWrites=*/false)"


def function_body(text: str, signature: str) -> str:
    start = text.index(signature)
    brace = text.index("{", start)
    depth = 0
    for pos in range(brace, len(text)):
        if text[pos] == "{":
            depth += 1
        elif text[pos] == "}":
            depth -= 1
            if depth == 0:
                return text[brace:pos + 1]
    raise AssertionError(f"unterminated function: {signature}")


def problems(bsp: str, ui: str):
    found = []
    try:
        escapable = function_body(bsp, "bool cpyos_sd_readonly_is_escapable(void)")
    except (ValueError, AssertionError):
        return ["cpyos_sd_readonly_is_escapable is gone; re-anchor this pin"]
    if "s_sdWriteProtected" not in escapable or "s_sdReadOnlyByTest" not in escapable:
        found.append("the escapable predicate no longer requires both the write-protected "
                     "flag and the mount-time write-test origin")
    try:
        recover = function_body(ui, "bool HalStorage::recoverAfterWriteFailure()")
    except (ValueError, AssertionError):
        return found + ["HalStorage::recoverAfterWriteFailure is gone; re-anchor this pin"]
    branch = recover.split("cpyos_sd_readonly_is_escapable()", 1)
    if len(branch) != 2:
        return found + ["the recovery path stopped asking whether the read-only verdict is escapable"]
    escape = branch[1].split("return true;", 1)[0]
    if "quiesceForRecovery()" not in escape:
        found.append("the escape no longer parks live handles before remounting")
    if RESTORE not in escape:
        found.append("the escape remounts with the write test enabled, re-arming the false verdict")
    if "cpyos_sd_is_mounted()" not in escape:
        found.append("the escape no longer checks that the remount actually mounted the card")
    return found


class StorageReadonlyRecoveryTest(unittest.TestCase):
    def test_false_readonly_escape_stays_narrow_and_plain(self):
        bsp = BSP.read_text(encoding="utf-8")
        ui = UI.read_text(encoding="utf-8")
        self.assertEqual([], problems(bsp, ui))

    def test_mutations_are_caught(self):
        bsp = BSP.read_text(encoding="utf-8")
        ui = UI.read_text(encoding="utf-8")
        self.assertIn(ESCAPABLE, bsp, "write-test origin check moved")
        self.assertIn(RESTORE, ui, "plain remount call moved")

        loose = bsp.replace(ESCAPABLE, ESCAPABLE.replace("s_sdWriteProtected && s_sdReadOnlyByTest",
                                                        "s_sdWriteProtected"))
        self.assertNotEqual(bsp, loose)
        self.assertTrue(problems(loose, ui), "widening the escape to every read-only card was not caught")

        rearm = ui.replace(RESTORE, RESTORE.replace("*/false", "*/true"))
        self.assertNotEqual(ui, rearm)
        self.assertTrue(problems(bsp, rearm), "re-running the write test inside the escape was not caught")


if __name__ == "__main__":
    unittest.main(verbosity=2)
