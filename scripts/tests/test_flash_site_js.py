#!/usr/bin/env python3
"""The web flasher's own suites, run from the Python test tree.

Two kinds of checks:

  * the Node suite under site/flash/__tests__ drives the real modules with
    synthetic devices and a fake loader -- the decision table and the write
    sequence have no other executable spec;
  * the page wiring is asserted structurally: the installer must point at
    flash/page.js, and the site must not quietly fall back to esp-web-tools
    (whose "unknown firmware" path erases the chip when a manifest says so).
"""
from __future__ import annotations

import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class NodeSuite(unittest.TestCase):
    def test_flasher_modules_pass(self):
        node = shutil.which('node')
        if node is None:
            self.skipTest('node is not installed')
        tests = sorted((ROOT / 'site' / 'flash' / '__tests__').glob('*.test.mjs'))
        self.assertTrue(tests, 'the flasher test suite is missing')
        result = subprocess.run([node, '--test', *map(str, tests)], cwd=str(ROOT),
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, (result.stdout + result.stderr)[-4000:])

    def test_page_modules_parse(self):
        node = shutil.which('node')
        if node is None:
            self.skipTest('node is not installed')
        with tempfile.TemporaryDirectory() as tmp:
            for source in sorted((ROOT / 'site' / 'flash').glob('*.js')):
                copy = pathlib.Path(tmp) / (source.stem + '.mjs')
                copy.write_bytes(source.read_bytes())
                result = subprocess.run([node, '--check', str(copy)], capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, f'{source.name}: {result.stderr}')


class PageWiring(unittest.TestCase):
    def setUp(self):
        self.html = (ROOT / 'site' / 'index.html').read_text(encoding='utf-8')

    def test_the_page_uses_our_installer(self):
        self.assertIn('flash/page.js', self.html)
        self.assertIn('id="flash-connect"', self.html)
        self.assertIn('id="flash-card"', self.html)

    def test_esp_web_tools_is_gone_from_the_site(self):
        self.assertNotIn('esp-web-install-button', self.html)
        self.assertNotIn('vendor/esp-web-tools', self.html)
        self.assertFalse((ROOT / 'site' / 'plus-flasher.js').exists(),
                         'plus-flasher.js was replaced by site/flash/browser.js')

    def test_every_element_the_script_touches_exists(self):
        page = (ROOT / 'site' / 'flash' / 'page.js').read_text(encoding='utf-8')
        ids = set(re.findall(r"\$\('([a-z0-9-]+)'\)", page))
        self.assertGreater(len(ids), 10, 'page.js stopped using the DOM helpers?')
        for name in sorted(ids):
            self.assertIn(f'id="{name}"', self.html, f'#{name} is used by page.js but absent from index.html')

    def test_the_plan_urls_match_what_the_site_build_writes(self):
        # scripts/install_plan.write_plans() writes install-plan-<device>.json
        page = (ROOT / 'site' / 'flash' / 'page.js').read_text(encoding='utf-8')
        self.assertIn('install-plan-readpico.json', page)
        self.assertIn('install-plan-plus.json', page)

    def test_plus_first_install_warning_names_the_market_failure(self):
        # The vendor market writes one app image at 0x10000. On the stock 5 MB
        # slot layout that overwrites both app-slot headers; the page must tell
        # the user to use the full install before they retry the market package.
        self.assertIn('首次安装不要用无名/CloudZao', self.html)
        self.assertIn('0x10000', self.html)
        self.assertIn('AI 键就是', self.html)


if __name__ == '__main__':
    unittest.main()