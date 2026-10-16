# OTF (CFF) support host test

Regression for TF-card vector fonts with PostScript outlines.

## What it pins

The vendored FreeType amalgamation (`freeink-sdk/libs/font/FreeInkFont`) was
built truetype-only: `ftmodule.h` registered sfnt + truetype and the CFF driver
was neither vendored nor compiled, so a user's `.otf` on the SD card failed
`FT_New_Face` with `0x02` (unknown file format) even though
`SdCardFontRegistry` advertises the `.otf` extension. `FREEINK_FONT_ENABLE_CFF=1`
(vendored cff + psaux modules, readpico env) fixes that.

`run_otf_support_test.sh` compiles the same amalgamation the firmware compiles,
twice:

| build | fixture | expected |
|---|---|---|
| `FREEINK_FONT_ENABLE_CFF=1` | `cff_fixture.otf` (CFF outlines) | loads, glyphs rasterize with non-zero coverage |
| `FREEINK_FONT_ENABLE_CFF=1` | DejaVu Sans (TrueType outlines) | still loads — no tt regression |
| `FREEINK_FONT_ENABLE_CFF=0` | `cff_fixture.otf` | **rejected** (0x02) — the test goes red if rejection ever stops being real |
| `FREEINK_FONT_ENABLE_CFF=0` | DejaVu Sans | still loads |

No cmake/gtest; mirrors `src/*/run_*.sh`. Run from anywhere:

```sh
bash test/otf_support/run_otf_support_test.sh
```

## Fixture provenance

`cff_fixture.otf` (13,884 B, sfnt tag `OTTO`) is a 39-codepoint subset — ASCII
printable plus 永和九年你好世界 — of a locally installed macOS system font
(Hiragino Maru Gothic ProN W4), converted to CFF outlines with fontTools.
It exists solely as test data for the FreeType CFF parser and is not
redistributed as a usable font.
