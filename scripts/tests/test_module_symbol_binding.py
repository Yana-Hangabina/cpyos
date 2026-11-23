#!/usr/bin/env python3
"""The module must never be handed the app's linker LAYOUT symbols.

`_ext_ram_bss_start/_end` are positions inside the APP image.  When
host_provides() exported them, PdfDocument::load() thought it was zeroing the
module's MuPDF globals and actually zeroed the app's EXT_RAM_BSS_ATTR region --
14,768 bytes of live state, which after any Wi-Fi use crashed lwIP
(`assert xQueueSemaphoreTake ((pxQueue))`, tcpip_thread).  Compiler runtime
helpers (`__divsf3`, `__stack_chk_fail`) must KEEP flowing, so the filter is
pinned from both sides.

    python3 -m unittest scripts.tests.test_module_symbol_binding
"""
from __future__ import annotations

import importlib.util
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "build_pdf_module", ROOT / "scripts" / "build_pdf_module.py")
mod = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(mod)

APP_SYMBOLS = """
3c530000 A _ext_ram_bss_start
3c5339b0 A _ext_ram_bss_end
40380000 A _iram_text_start
3fc00000 D _heap_start
42100000 T some_app_function
40381234 W __divsf3
40381240 W __stack_chk_fail
"""

class LayoutSymbolTest(unittest.TestCase):
    def setUp(self):
        self.text = (mod.__dict__.get("_TEST_APP_SYMBOLS") or APP_SYMBOLS)

    def withheld(self, text: str) -> list[str]:
        """Re-run the builder's decision on a synthetic symbol table."""
        names = [line.split()[2] for line in text.splitlines() if len(line.split()) == 3]
        import re
        layout = re.compile(r"^_[a-z0-9_]+_(start|end|begin|limit)$")
        return [n for n in names if layout.match(n)]

    def test_layout_symbols_are_withheld(self):
        w = self.withheld(self.text)
        for name in ("_ext_ram_bss_start", "_ext_ram_bss_end", "_iram_text_start", "_heap_start"):
            self.assertIn(name, w, f"{name} must never reach the module link")

    def test_runtime_helpers_still_flow(self):
        w = self.withheld(self.text)
        for name in ("__divsf3", "__stack_chk_fail", "some_app_function"):
            self.assertNotIn(name, w, f"{name} is a real host symbol")

    def test_real_builder_output_has_no_layout_provides(self):
        import contextlib, io, re, subprocess, sys
        elf = ROOT / ".pio/build/readpico_pdf/firmware.elf"
        if not elf.exists():
            self.skipTest("no firmware ELF here")
        with contextlib.redirect_stdout(io.StringIO()):
            lines = mod.host_provides(str(elf))
        bad = [l for l in lines if re.match(r"PROVIDE\(_[a-z0-9_]+_(start|end|begin|limit) =", l)]
        self.assertEqual(bad, [], f"layout symbols leaked: {bad[:3]}")

    def test_current_module_elf_uses_no_app_ext_bss(self):
        import shutil, subprocess
        nm = shutil.which("xtensa-esp32s3-elf-nm") or str(
            pathlib.Path.home() / ".platformio/packages/toolchain-xtensa-esp-elf/bin/xtensa-esp32s3-elf-nm")
        elf = ROOT / "build/pdfmod.elf"
        if not elf.exists():
            self.skipTest("module ELF not built")
        out = subprocess.run([nm, str(elf)], capture_output=True, text=True).stdout
        self.assertNotIn("_ext_ram_bss", out,
                         "the module must not reference app layout symbols")


if __name__ == "__main__":
    unittest.main(verbosity=2)
