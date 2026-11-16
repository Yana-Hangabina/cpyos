# Scalable CJK and UI-script font assets

See [`docs/engineering/font-tiers.md`](../../docs/engineering/font-tiers.md) for
the design and the 8pt analysis.

| File | Use |
|---|---|
| `CPYOSHanSansSC-UI.ttf` | Tier-0 UI subset: translations + hard-coded UI strings + calendar + all non-Han glyphs the source carried |
| `cpyos_han_sans.def` | CPFZ carrier linked into Read Pico / Plus app0 and kept in PSRAM (system UI never reads SD) |
| `CPYOSWorldScripts-UI.ttf` | Tier-0b non-CJK UI vocabulary (Vietnamese, Czech/Polish/Turkish, Hebrew, Arabic, …) |
| `cpyos_ui_ext.def` | CPFZ carrier for the UI-script supplement (~25 KB) |
| `chars_ui.txt` | UI coverage contract (1,416 UI codepoints) |
| `CPYOSHanSansSC-Regular-8105.ttf` | Full 8,105-character reading family; source of the C3 spiffs pack and `build/cjk_core.dat` |
| `chars_8105.txt` | Reading coverage contract (2013 通用规范汉字表) |
| `OFL.txt` | SIL Open Font License 1.1 notice |

`build/cjk_core.dat` (the compressed reading core written to the data partition)
and `build/system_font.dat` (the C3 spiffs wrapper) are generated, not committed.

## Coverage and licensing

* CJK font: [Noto Sans CJK SC Regular](https://github.com/notofonts/noto-cjk), SIL OFL 1.1.
* UI-script font: Noto Sans family (Latin/Greek/Cyrillic/Arabic/Hebrew/Vietnamese),
  SIL OFL 1.1.
* Reading charset: [通用规范汉字表](https://github.com/jaywcjlove/table-of-general-standard-chinese-characters)
  (MIT), unioned with GB2312, ASCII and common CJK/Latin punctuation. The family
  is renamed to `CPYOS Han Sans SC`; no Reserved Font Name is used.
* Characters outside these sets (most Ext-B/C/D ideographs, full non-CJK book
  text) still need a downloadable font-extra or a user-installed SD font.
* U+00B7 MIDDLE DOT, U+00AB/U+00BB and U+2039/U+203A GUILLEMETS, and U+2212
  MINUS are cmap-aliased into the UI subset. Without them bylines, navigation
  labels and every settings-picker chevron fell back to a different face.
* `chars_extra.txt` carries the Azerbaijani/Turkish letters (`Ə ə Ğ ğ İ ı Ş ş
  Ç ç Ö ö Ü ü`) that the Han subset lacks. They are merged into the full
  8,105 TTF from Noto Sans Regular with
  `python3 scripts/add_pack_codepoints.py --source lib/EpdFont/builtinFonts/source/NotoSans/NotoSans-Regular.ttf`;
  the UI subset then picks them up automatically.

## Regeneration

```bash
python3 scripts/build_ui_font_subset.py           # all UI assets + build/cjk_core.dat
python3 scripts/build_ui_font_subset.py --check   # verify committed assets
python3 scripts/generate_data_manifest.py         # core row + partition checks
python3 -m unittest scripts.tests.test_system_font_pack
```

The UI subset is derived from the committed 8,105 TTF (single design source),
so a UI glyph and the same glyph in a book have identical outlines. The
`--check` mode and the unit test fail when a new UI string introduces a
codepoint that neither the CJK face nor the UI-script face can draw.

The C3 pack still comes from `scripts/build_system_font_pack.py --font
assets/fonts/CPYOSHanSansSC-Regular-8105.ttf`.
