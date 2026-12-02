#!/usr/bin/env python3
"""The embedded home/font literals must stay stable; the file page lives in the pack."""

import importlib.util
import re
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
PORT = HERE.parent
SCRIPT = PORT / "scripts" / "gen_web_pages.py"
HTML = PORT.parents[1] / "src" / "network" / "html"
spec = importlib.util.spec_from_file_location("gen_web_pages", SCRIPT)
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)


class WebPagesTest(unittest.TestCase):
    def test_only_home_and_font_pages_are_embedded(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "web_pages.inc"
            sys.argv = ["gen_web_pages.py", "--out", str(out)]
            self.assertEqual(mod.main(), 0)
            text = out.read_text(encoding="utf-8")
            # FilesPage/JSZip are ~154 KB of gzip and come from web_pack.dat.
            self.assertNotIn("kFilesPage", text)
            self.assertNotIn("jszip", text.lower())
            for symbol in ("kFontsPageEn", "kFontsPageZh", "kHomePageEn", "kHomePageZh"):
                self.assertIn(f"{symbol}[]", text)
            self.assertNotIn("<!--#include", text)
            self.assertGreater(len(text), 20_000)

            def page(name: str) -> str:
                body = text.split(f"{name}[] = {{", 1)[1].split("};", 1)[0]
                return zlib.decompress(bytes(int(v) for v in re.findall(r"\d+", body)), 16 + zlib.MAX_WBITS).decode("utf-8")

            for name in ("kFontsPageEn", "kFontsPageZh", "kHomePageEn", "kHomePageZh"):
                self.assertTrue(page(name), name)

    def test_files_page_declares_the_plus_profile(self):
        """The pack is built from the shared page, so the profile must live there.

        The Plus server no longer expands the FilesPage itself; the 1216x684
        target would silently fall back to the X4 profile otherwise.
        """
        for language in ("en", "zh-CN"):
            text = (HTML / language / "FilesPage.html").read_text(encoding="utf-8")
            self.assertIn("PLUS: { width: 1216, height: 684", text, language)
            self.assertIn("cpyos_metalio_plus: 'PLUS'", text, language)

    def test_generation_is_deterministic(self):
        with tempfile.TemporaryDirectory() as tmp:
            first = Path(tmp) / "a.inc"
            second = Path(tmp) / "b.inc"
            for path in (first, second):
                sys.argv = ["gen_web_pages.py", "--out", str(path)]
                mod.main()
            self.assertEqual(first.read_bytes(), second.read_bytes())


if __name__ == "__main__":
    unittest.main()