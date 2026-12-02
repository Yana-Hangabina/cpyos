#!/usr/bin/env python3
"""The XIP PDF engine is linked at the app image's first free IROM window.

That window is a property of the app image, not of taste.  ESP-MMU advances the
flash linear region's free head by the *linker-reserved* IROM and DROM ranges
(`_instruction_reserved_*`, `_rodata_reserved_*`, each rounded up to a 64 KiB
page — see IDF esp_mmu_map.c: s_reserve_irom_region / s_reserve_drom_region),
and the PSRAM static mapping sits in the same linear accounting.  Measured on
device 2026-11-28: 0x42000000 + 0x3C0000 + 0x1F0000 + 8 MiB = 0x42DB0000, and
esp_mmu_map handed out exactly that.

When the app grows, those reserved ranges grow, the window moves, and an engine
linked for the old window stops loading.  On 2026-11-28 that surfaced as "memory
error" on a device after an app-only flash.  Run this after building the app and
before flashing it: a moved window becomes an error naming the new address, the
constant to update and the engine rebuild command.

Usage:
  python3 scripts/check_pdf_engine_window.py --elf .pio/build/<env>/firmware.elf
Exit: 0 = window matches kPdfModuleCodeVaddr; 1 = moved (or ELF/header unreadable).
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
HEADER = REPO / "src" / "pdf" / "PdfModuleApi.h"
TOOL = Path.home() / ".platformio" / "packages" / "toolchain-xtensa-esp-elf" / "bin" / "xtensa-esp32s3-elf-nm"

IROM_LOW = 0x42000000
PAGE = 0x10000
# Read Pico is N16R8: 8 MiB PSRAM, mapped in the same linear accounting as the
# flash windows (the term that made the arithmetic match the device sample).
DEFAULT_PSRAM_BYTES = 8 * 1024 * 1024


def align_up(value: int, alignment: int = PAGE) -> int:
    return (value + alignment - 1) & ~(alignment - 1)


def reserved_len(start: int, end: int, page: int = PAGE) -> int:
    """IDF's s_reserve_* rounding: length plus the start's misalignment."""
    return align_up((end - start) + (start - (start & ~(page - 1))), page)


def window_from_reserves(irom_start: int, irom_end: int, drom_start: int, drom_end: int,
                         psram_bytes: int = DEFAULT_PSRAM_BYTES) -> int:
    return (IROM_LOW + reserved_len(irom_start, irom_end) + reserved_len(drom_start, drom_end) + psram_bytes)


def symbols_from_nm(text: str) -> dict[str, int]:
    out: dict[str, int] = {}
    for line in text.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[2].startswith("_"):
            try:
                out[parts[2]] = int(parts[0], 16)
            except ValueError:
                pass
    return out


def declared_window(header: Path) -> int:
    text = header.read_text(encoding="utf-8")
    flash = text.split("#if defined(CROSSPOINT_PDF_XIP_SD)", 1)
    body = flash[1] if len(flash) > 1 else text
    body = body.split("#else", 1)[1] if "#else" in body else body
    match = re.search(r"kPdfModuleCodeVaddr\s*=\s*(0x[0-9A-Fa-f]+)", body)
    if not match:
        raise SystemExit(f"cannot find kPdfModuleCodeVaddr in {header}")
    return int(match.group(1), 16)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--elf", required=True)
    ap.add_argument("--header", default=str(HEADER))
    ap.add_argument("--psram-bytes", type=lambda v: int(v, 0), default=DEFAULT_PSRAM_BYTES)
    args = ap.parse_args()
    text = subprocess.run([str(TOOL), args.elf], check=True, text=True, capture_output=True).stdout
    syms = symbols_from_nm(text)
    need = ("_instruction_reserved_start", "_instruction_reserved_end", "_rodata_reserved_start", "_rodata_reserved_end")
    missing = [name for name in need if name not in syms]
    if missing:
        print(f"error: ELF lacks linker symbols {missing}", file=sys.stderr)
        return 1
    window = window_from_reserves(syms[need[0]], syms[need[1]], syms[need[2]], syms[need[3]], args.psram_bytes)
    declared = declared_window(Path(args.header))
    if window == declared:
        print(f"pdf engine window ok: app image frees 0x{window:08X}")
        return 0
    print(f"error: app image now frees 0x{window:08X} but kPdfModuleCodeVaddr is 0x{declared:08X}", file=sys.stderr)
    print(f"       set kPdfModuleCodeVaddr = 0x{window:08X} in {args.header}, recompute", file=sys.stderr)
    print("       kPdfModuleLayoutKey, then: python3 scripts/build_pdf_module.py --firmware-elf "
          f"{args.elf} --layout flash", file=sys.stderr)
    print("       and flash the app together with the rebuilt engine (pdfmod).", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())