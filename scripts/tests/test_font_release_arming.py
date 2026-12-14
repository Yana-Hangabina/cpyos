#!/usr/bin/env python3
"""Gate: a font release for memory must go through font_reclaim (and arm restore).

The 0.8.4 field report had two halves: the network reclaim was never reverted
(fixed by arming), and five other screens released fonts by hand with no second
half at all, so Home stayed on the 1,526-codepoint subset after visiting them.

This pins the invariant at the source: outside the owner and the sites that
reload synchronously for their own reason, nobody calls
SdCardFontSystem::releaseLoadedFont()/releaseSdFamilies() directly.

Run: python3 -m unittest scripts.tests.test_font_release_arming -v
"""
import pathlib
import re
import unittest

REPO = pathlib.Path(__file__).resolve().parents[2]
PATTERN = re.compile(r'sdFontSystem\.(releaseLoadedFont|releaseSdFamilies)\s*\(')

# Who may release directly, and why.
ALLOWED = {
    'src/SdCardFontSystem.cpp': 'the owner',
    'src/FontReclaim.cpp': 'the wrapper itself',
    'src/NetworkStartup.cpp': 'prepare() releases and arms in the same function',
    'src/activities/reader/EpubReaderActivity.cpp': 'font-change reload: releases then rebuilds inline',
    'src/activities/settings/TextSettingsActivity.cpp': 'preview budget: releases/reloads per enter/exit',
    'src/activities/reader/PdfReaderActivity.cpp': 'MuPDF owns the memory while a document is open; onExit() reloads',
}


def offenders():
    found = []
    for path in sorted((REPO / 'src').rglob('*.cpp')):
        rel = str(path.relative_to(REPO))
        if rel in ALLOWED:
            continue
        for number, line in enumerate(path.read_text(encoding='utf-8', errors='ignore').splitlines(), 1):
            if PATTERN.search(line.split('//')[0]):
                found.append(f'{rel}:{number}: {line.strip()}')
    return found


class FontReleaseArmingTest(unittest.TestCase):
    def test_only_the_wrapper_and_reload_sites_release_directly(self):
        found = offenders()
        self.assertEqual(found, [],
                         'use font_reclaim::releaseForMemory() (arms the restore) instead:\n' + '\n'.join(found))

    def test_the_wrapper_arms(self):
        text = (REPO / 'src' / 'FontReclaim.cpp').read_text(encoding='utf-8')
        self.assertIn('NetworkStartup::rearmRenderMemoryRestore()', text)

    def test_result_dispatch_restores_before_the_handler_paints(self):
        # The reclaim is armed by the Wi-Fi sheet's onEnter; its result handler
        # paints in the same loop pass, before font_health::tick() runs. The
        # 0.8.8 field report: the update-check result page drew from the app0
        # UI subset (8pt labels, release-note characters as boxes).
        text = (REPO / 'src' / 'activities' / 'ActivityManager.cpp').read_text(encoding='utf-8')
        self.assertIsNone(result_dispatch_problem(text))

    def test_the_result_dispatch_check_can_fail(self):
        text = (REPO / 'src' / 'activities' / 'ActivityManager.cpp').read_text(encoding='utf-8')
        mutated = text.replace(RESTORE_BEFORE_HANDLER, DISPATCH_HEAD, 1)
        self.assertNotEqual(mutated, text, 'anchor missing; update it with the dispatch code')
        self.assertIsNotNone(result_dispatch_problem(mutated))

    def test_ota_restores_after_its_mid_handler_reclaim(self):
        # OtaUpdateActivity calls NetworkStartup::prepare() after the checking
        # paint and then runs TLS; the result paints follow in the same pass,
        # so it must restore right after checkForUpdate() returns.
        text = (REPO / 'src' / 'activities' / 'settings' / 'OtaUpdateActivity.cpp').read_text(encoding='utf-8')
        self.assertIsNone(ota_restore_problem(text))

    def test_the_ota_ordering_check_can_fail(self):
        text = (REPO / 'src' / 'activities' / 'settings' / 'OtaUpdateActivity.cpp').read_text(encoding='utf-8')
        mutated = text.replace(OTA_RESTORE, '  if (res != OtaUpdater::OK) {', 1)
        self.assertNotEqual(mutated, text, 'anchor missing; update it with the OTA handler code')
        self.assertIsNotNone(ota_restore_problem(mutated))


DISPATCH_HEAD = '        if (currentActivity->resultHandler) {'
RESTORE_BEFORE_HANDLER = ('        lock.unlock();  // restore and the handler may acquire their own lock\n'
                          '        font_health::restoreNow(renderer);\n'
                          + DISPATCH_HEAD)
OTA_RESTORE = ('  font_health::restoreNow(renderer);\n'
               '  if (res != OtaUpdater::OK) {')


def result_dispatch_problem(text):
    """The pop must restore reclaimed fonts before anything paints, handler or not.

    The restore deliberately sits before the resultHandler gate: the Wi-Fi
    sheet opened from Home carries no handler, yet the parent still paints in
    this pass. Gating the restore on the handler left that parent one repaint
    short of its CJK (0.8.8 field report), and a handler paints too, so the
    ordered block itself is the invariant.
    """
    if RESTORE_BEFORE_HANDLER not in text:
        if DISPATCH_HEAD not in text:
            return 'the result-handler dispatch is gone; re-anchor this check'
        return ('lock.unlock() + font_health::restoreNow(renderer) must precede '
                'the resultHandler gate')
    return None


def ota_restore_problem(text):
    """The OTA handler must restore between checkForUpdate() and its paints."""
    check = text.find('updater.checkForUpdate(selectedChannel)')
    if check < 0:
        return 'checkForUpdate call is gone; re-anchor this check'
    first_paint = text.find('state = State::Failed;', check)
    end = first_paint if first_paint > 0 else len(text)
    restore = text.find('font_health::restoreNow(renderer);', check, end)
    if restore < 0:
        return 'font_health::restoreNow(renderer) is missing after checkForUpdate() returns'
    return None


if __name__ == '__main__':
    unittest.main(verbosity=2)
