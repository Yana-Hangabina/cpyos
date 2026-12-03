# Native plugin catalog

The device checks the rolling asset-only release

```
https://github.com/Yana-Hangabina/cpyos/releases/download/plugin-catalog/manifest-v1.txt
```

by default. `site/plugins/**` is deliberately excluded from the release-tree
sync, so Pages never carried these assets; the `plugin-catalog` release is
updated in place instead. Put a card file at
`/.crosspoint/plugins/catalog.txt` to use a local catalog without changing
firmware; it has the same format.

```
PEXT1
id	name	version	api	arch	size	sha256	url	description
2048	2048	1.0.0	1	riscv32	2808	<sha256>	https://…/2048-riscv32.elf	CPYOS native plugin
2048	2048	1.0.0	1	xtensa	2668	<sha256>	https://…/2048-xtensa.elf	CPYOS native plugin
```

Generate `site/plugins/manifest-v1.txt` from the packaged ELFs:

```bash
python3 scripts/build_plugin_catalog.py --out site/plugins/manifest-v1.txt \
  --base-url https://github.com/Yana-Hangabina/cpyos/releases/download/plugin-catalog \
  --artifact 2048:2048:1.1.0:riscv32:site/plugins/2048-riscv32.elf \
  --artifact 2048:2048:1.1.0:xtensa:site/plugins/2048-xtensa.elf \
  --artifact sokoban:Sokoban:1.0.0:riscv32:site/plugins/sokoban-riscv32.elf \
  --artifact sokoban:Sokoban:1.0.0:xtensa:site/plugins/sokoban-xtensa.elf \
  --artifact gomoku:Gomoku:1.0.0:riscv32:site/plugins/gomoku-riscv32.elf \
  --artifact gomoku:Gomoku:1.0.0:xtensa:site/plugins/gomoku-xtensa.elf \
  --artifact minesweeper:Minesweeper:1.0.0:riscv32:site/plugins/minesweeper-riscv32.elf \
  --artifact minesweeper:Minesweeper:1.0.0:xtensa:site/plugins/minesweeper-xtensa.elf \
  --artifact sudoku:Sudoku:1.0.0:riscv32:site/plugins/sudoku-riscv32.elf \
  --artifact sudoku:Sudoku:1.0.0:xtensa:site/plugins/sudoku-xtensa.elf \
  --artifact chinese-chess:Chinese\ Chess:1.0.0:riscv32:site/plugins/chinese-chess-riscv32.elf \
  --artifact chinese-chess:Chinese\ Chess:1.0.0:xtensa:site/plugins/chinese-chess-xtensa.elf \
  --artifact "mobi:MOBI 转换:1.0.0:riscv32:site/plugins/mobi-riscv32.elf:converter:.mobi,.azw,.prc:epub:convert.source,convert.output" \
  --artifact "mobi:MOBI 转换:1.0.0:xtensa:site/plugins/mobi-xtensa.elf:converter:.mobi,.azw,.prc:epub:convert.source,convert.output" \
  --artifact "azw3:AZW3 转换:1.0.0:riscv32:site/plugins/azw3-riscv32.elf:converter:.azw3:epub:convert.source,convert.output" \
  --artifact "azw3:AZW3 转换:1.0.0:xtensa:site/plugins/azw3-xtensa.elf:converter:.azw3:epub:convert.source,convert.output" \
  --artifact "fb2:FB2 转换:1.0.0:riscv32:site/plugins/fb2-riscv32.elf:converter:.fb2:epub:convert.source,convert.output" \
  --artifact "fb2:FB2 转换:1.0.0:xtensa:site/plugins/fb2-xtensa.elf:converter:.fb2:epub:convert.source,convert.output"
```

Converter rows use `api=2` and the four trailing columns
(`converter`, extensions, `epub`, required capabilities). Do **not** publish
them to a catalog consumed by a firmware that predates converter support: the
old host scans `api` and rejects the row, but the package is still useless
there. Publish the converter rows together with the first release whose
`CPYOS_PLUGIN_API_VERSION`-compatible host accepts `api=2` (the branch that
adds `ConvertedBooks`); this README and the release gate below are that
checklist.

The manifest and every ELF are checked against the device's contract before
publication. Always run the remote pass after uploading:

```bash
python3 scripts/verify_plugin_catalog.py --remote \
  --require-ids 2048,sokoban,gomoku,minesweeper,sudoku,chinese-chess,mobi,azw3,fb2
```

The two firmware release workflows run the same remote check as a gate, so a
release whose catalog does not carry the converter packages fails before the
tag is considered good. Update the catalog first (this section), then release.

It parses the PEXT1 rows, requires both architectures per id, compares the local
and remote size/SHA-256, and checks each file is a 32-bit little-endian ELF for
its row's architecture.

## Publishing (rolling tag)

The tag is **not** a firmware release. `plugin-catalog` matches neither
`cpyos-X.Y.Z` nor `cpyos-plus-*`, so it triggers no release workflow. Still pass
`--latest=false`: GitHub picks `latest` by publish time, and Read Pico's OTA
entrypoint is `releases/latest/download/readpico-ota.json`.

```bash
gh release create plugin-catalog --repo Yana-Hangabina/cpyos \
  --title "CPYOS native plugin catalog (rolling)" \
  --notes-file plugins/catalog/NOTES.md --latest=false \
  site/plugins/manifest-v1.txt site/plugins/*.elf

# GitHub's --latest=false is not enough on its own (0.8.7/0.8.8 experience):
gh release edit cpyos-0.8.8 --repo Yana-Hangabina/cpyos --latest
```

Then re-check the device entrypoints
(`releases/latest/download/readpico-ota.json` and `readpico-packs.txt`) and run
the outer repository's `exp/verify_release_assets.py`, which asserts both.

When packages change, regenerate the manifest, re-upload the changed assets to
the same tag (`gh release upload plugin-catalog … --clobber`), and re-run the
remote verifier. The installer replaces an existing package only after size and
SHA-256 pass; a malformed catalog or package is rejected without touching the
installed copy. `file://` URLs are accepted for local catalog testing.