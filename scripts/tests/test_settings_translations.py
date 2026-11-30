#!/usr/bin/env python3
"""Check explicit Chinese settings translations and six-size built-in glyph coverage."""

import importlib.util
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("gen_i18n", ROOT / "scripts/gen_i18n.py")
generator = importlib.util.module_from_spec(spec)
spec.loader.exec_module(generator)


class SettingsTranslationsTest(unittest.TestCase):
    def test_settings_and_glyph_coverage(self):
        english = generator.parse_yaml_file(str(ROOT / "lib/I18n/translations/english.yaml"))
        chinese = generator.parse_yaml_file(str(ROOT / "lib/I18n/translations/chinese.yaml"))
        sources = [ROOT / "src/SettingsList.h", ROOT / "src/HomeButtonSettings.h"]
        sources += list((ROOT / "src/activities/settings").glob("*.cpp"))
        sources += list((ROOT / "src/activities/settings").glob("*.h"))
        keys = set().union(*(set(re.findall(r"\bSTR_[A-Z0-9_]+\b", path.read_text())) for path in sources))
        self.assertFalse(keys - chinese.keys(), sorted(keys - chinese.keys()))
        # Theme names and the px/% labels are product names and units, not prose, so they
        # stay identical across languages -- with one deliberate exception: the CPY theme
        # is shown by its Chinese product name, not by the Latin acronym.
        for key in english:
            if key.startswith(("STR_THEME_", "STR_SPACING_")) and key != "STR_THEME_CPY":
                self.assertEqual(chinese[key], english[key], key)
        self.assertNotEqual(chinese["STR_THEME_CPY"], english["STR_THEME_CPY"],
                            "the CPY theme must stay the localized product name")
        self.assertTrue(re.search(r"[\u4e00-\u9fff]", chinese["STR_THEME_CPY"]),
                        "the CPY theme name is Chinese, not another acronym")
        # An explicit Chinese wording, not the English string: the English label dropped
        # its "Inx" prefix when the row moved under the Inx tab, and the Chinese one did
        # too, so pin the property (translated, about the tab bar) rather than one wording.
        self.assertNotEqual(chinese["STR_INX_TAB_POSITION"], english["STR_INX_TAB_POSITION"])
        self.assertIn("标签", chinese["STR_INX_TAB_POSITION"])

        cjk = lambda text: set(re.findall(r"[一-鿿]", text))
        required = cjk((ROOT / "lib/I18n/translations/chinese.yaml").read_text())
        required |= cjk((ROOT / "lib/EpdFont/scripts/cn_almanac_chars.txt").read_text())
        common = cjk((ROOT / "lib/EpdFont/scripts/chars_3500_common.txt").read_text()) | required
        for name, expected in (("cn_common_chars.txt", common), ("cn_i18n_chars.txt", required)):
            self.assertEqual(cjk((ROOT / "lib/EpdFont/scripts" / name).read_text()), expected, name)
        # What has to hold is that the UI can never show tofu, and the builtin faces are a
        # fallback *chain*, not six independent complete fonts: 8/10 share one table, 12 is
        # the GB2312 face, and 14/16/18 deliberately carry only the UI subset (see
        # lib/EpdFont/scripts/build-cn-builtin-fonts.sh: reader sizes rely on the SD/vector
        # face for book text). So a character missing from ONE tier is fine as long as a
        # smaller tier has it -- the renderer walks the chain. Pinning per-tier coverage
        # instead reported "missing" for characters the device draws every day.

        def coverage(*names) -> set[int]:
            found: set[int] = set()
            for name in names:
                header = (ROOT / "lib/EpdFont/builtinFonts" / name).read_text()
                intervals = re.search(r"Intervals\[\] = \{(.*?)\n\};", header, re.S).group(1)
                for first, last in re.findall(r"\{\s*(0x[0-9A-F]+),\s*(0x[0-9A-F]+),", intervals):
                    found.update(range(int(first, 16), int(last, 16) + 1))
            return found

        # 8/10 reference the shared table rather than embedding it.
        shared = coverage("notosans_cjk_common_intervals.h")
        small = shared | coverage("notosans_cjk_12.h")
        large = coverage("notosans_cjk_14.h", "notosans_cjk_16.h", "notosans_cjk_18.h")
        # 啰/瞭 are GBK-only: outside the 3500 frequency list's GB2312 table, so no builtin
        # face carries them; reader text for them comes from the vector core or a font pack.
        # The exception is an exact set on purpose -- a new gap must fail this test.
        known_gray = {ord("啰"), ord("瞭")}
        missing_common = {ord(char) for char in common} - small - large - known_gray
        self.assertFalse(missing_common, ("common tier", "".join(map(chr, sorted(missing_common)))))
        self.assertTrue({ord(char) for char in required} <= small | large,
                        "every UI character must be drawable by some builtin tier")


if __name__ == "__main__":
    unittest.main()
