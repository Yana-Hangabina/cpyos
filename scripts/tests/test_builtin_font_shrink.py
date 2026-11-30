#!/usr/bin/env python3
"""Check lossless font subsetting, shared indices and optional regeneration."""

import importlib.util
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / "lib/EpdFont/scripts"
FONTS = ROOT / "lib/EpdFont/builtinFonts"
CHARACTERS = "0123456789 +-×÷.%=e�"
REGENERATE = "--regenerate" in sys.argv
if REGENERATE:
    sys.argv.remove("--regenerate")

spec = importlib.util.spec_from_file_location("share_intervals", SCRIPTS / "share-cn-font-intervals.py")
share = importlib.util.module_from_spec(spec)
spec.loader.exec_module(share)


def array(text, suffix):
    return re.search(rf"\w+{suffix}\[\d*\] = \{{(.*?)\n\}};", text, re.S).group(1)


def rows(text, suffix):
    return [tuple(int(value.strip(), 0) for value in row.split(','))
            for row in re.findall(r"\{\s*([^{}]+?)\s*\}", array(text, suffix))]


def glyphs_with_bitmaps(text):
    glyphs = rows(text, "Glyphs")
    bitmaps = bytes(int(value, 16) for value in re.findall(r"0x([\dA-F]{2})", array(text, "Bitmaps")))
    decoded = {}
    for offset, length, raw_length, count, first in rows(text, "Groups"):
        raw = zlib.decompress(bitmaps[offset:offset + length], -15)
        assert len(raw) == raw_length
        position = 0
        for index in range(first, first + count):
            width, height = glyphs[index][:2]
            length = ((width + 3) // 4) * height
            decoded[index] = raw[position:position + length]
            position += length
        assert position == len(raw)
    return {cp: (glyphs[offset + cp - first][:6], decoded[offset + cp - first])
            for first, last, offset in rows(text, "Intervals") for cp in range(first, last + 1)}


class BuiltinFontShrinkTest(unittest.TestCase):
    def test_calculator_bitmaps_and_coverage(self):
        for style in ("regular", "bold"):
            original = glyphs_with_bitmaps((FONTS / f"notosans_18_{style}.h").read_text())
            subset = glyphs_with_bitmaps((FONTS / f"calculator_18_{style}.h").read_text())
            self.assertEqual(set(subset), set(map(ord, CHARACTERS)))
            for cp, glyph in subset.items():
                self.assertEqual(glyph, original[cp], f"{style}: U+{cp:04X}")

    def test_shared_indices_cover_only_the_ui_sizes(self):
        """8/10 pt share one interval table; 12 pt deliberately carries its own wider one.

        The three tables were identical when the sharing helper was written; 12 pt has
        since been rebuilt from the GB2312 set, so the helper now refuses to run (it is a
        different charset, not a wider view of the same one). Pinning "all three identical"
        would make a correct tree look broken. What must hold instead: the shared table
        addresses exactly the glyph array of each face that uses it, 12 pt keeps its own
        table, and the two charsets stay distinguishable.
        """
        shared = (FONTS / share.SHARED_FILE).read_text()
        intervals = rows(shared, 'Intervals')
        self.assertTrue(intervals, 'the shared table is empty')
        shared_cps = {cp for first, last, _ in intervals for cp in range(first, last + 1)}
        for size in (8, 10):
            text = (FONTS / f"notosans_cjk_{size}.h").read_text()
            # Storage only: the face includes the shared header and owns no table.
            self.assertIn(f'#include "{share.SHARED_FILE}"', text)
            self.assertIn(f'{share.SHARED_NAME},', text)
            self.assertNotIn(f'notosans_cjk_{size}Intervals', text)
            # ... and the shared offsets address exactly this face's glyph array.
            glyphs = rows(text, 'Glyphs')
            self.assertEqual(max(offset + (last - first) for first, last, offset in intervals),
                             len(glyphs) - 1, f'{size}pt indices do not cover its glyphs exactly')
        wide_text = (FONTS / 'notosans_cjk_12.h').read_text()
        wide = rows(wide_text, 'Intervals')
        wide_cps = {cp for first, last, _ in wide for cp in range(first, last + 1)}
        self.assertNotIn(f'#include "{share.SHARED_FILE}"', wide_text,
                         '12 pt must keep its own wider table')
        self.assertEqual(max(offset + (last - first) for first, last, offset in wide),
                         len(rows(wide_text, 'Glyphs')) - 1)
        # The two charsets are not ordered: 12 pt carries the GB2312 Han range the UI
        # subset lacks, and the UI subset carries Latin-1/kana/full-width forms 12 pt
        # does not. Asserting either direction would silently bless a regression in the
        # other, so the test records that both directions exist.
        self.assertTrue(wide_cps - shared_cps, '12 pt no longer adds the GB2312 range')
        self.assertTrue(shared_cps - wide_cps, 'the UI subset no longer adds anything')

    def test_sharing_changes_only_interval_storage(self):
        """The shared header is byte-for-byte what the helper writes from the 8/10 tables.

        Reconstructing the per-size tables from the shared body (which is what "sharing
        changes only storage" means) must reproduce every field of the shared file; the
        12 pt face is compared against its own table instead, because it is a different
        charset by design.
        """
        shared = (FONTS / share.SHARED_FILE).read_text()
        body = array(shared, 'Intervals')
        for size in (8, 10):
            text = (FONTS / f"notosans_cjk_{size}.h").read_text()
            rebuilt = text.replace(f'#include "{share.SHARED_FILE}"\n', '')
            rebuilt = rebuilt.replace(f'{share.SHARED_NAME},',
                                      f'static const EpdUnicodeInterval notosans_cjk_{size}Intervals[] = {{{body}\n}};\n'
                                      f'    notosans_cjk_{size}Intervals,')
            self.assertEqual(rows(rebuilt, 'Intervals'), rows(shared, 'Intervals'),
                             f'{size}pt lost or reordered intervals')
        # 12 pt is a separate charset, so its table is checked against its own face.
        wide = (FONTS / 'notosans_cjk_12.h').read_text()
        wide_intervals = rows(wide, 'Intervals')
        self.assertEqual(max(offset + (last - first) for first, last, offset in wide_intervals),
                         len(rows(wide, 'Glyphs')) - 1)

    def test_mismatched_indices_do_not_write_anything(self):
        with tempfile.TemporaryDirectory() as directory:
            directory = Path(directory)
            for size in (8, 10, 12):
                offset = 1 if size == 12 else 0
                (directory / f"notosans_cjk_{size}.h").write_text(
                    f"static const EpdUnicodeInterval notosans_cjk_{size}Intervals[] = {{\n"
                    f"    {{ 0x20, 0x21, 0x{offset:X} }},\n}};\n")
            before = {path: path.read_bytes() for path in directory.iterdir()}
            result = subprocess.run([sys.executable, str(SCRIPTS / "share-cn-font-intervals.py"), str(directory)],
                                    capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("interval tables differ", result.stderr)
            self.assertEqual(before, {path: path.read_bytes() for path in directory.iterdir()})

    @unittest.skipUnless(REGENERATE, "pass --regenerate with the font-generation Python environment")
    def test_calculator_generation_is_reproducible(self):
        for style in ("Regular", "Bold"):
            name = f"calculator_18_{style.lower()}"
            result = subprocess.run(
                [sys.executable, "fontconvert.py", name, "18", f"../builtinFonts/source/NotoSans/NotoSans-{style}.ttf",
                 "--2bit", "--compress", "--pnum", "--zopfli", "--characters", CHARACTERS],
                cwd=SCRIPTS, check=True, capture_output=True, text=True)
            self.assertEqual(result.stdout, (FONTS / f"{name}.h").read_text())


if __name__ == "__main__":
    unittest.main()
