"""Pin the engine-window check that turns "app grew, PDF broke" into a build error."""
from __future__ import annotations

import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))

import check_pdf_engine_window as check  # noqa: E402

# Measured on device 2026-11-28: esp_mmu_map handed out 0x42DB0000 and these
# symbol values reproduce it exactly.
DEVICE_SAMPLE = {
    "_instruction_reserved_start": 0x42000020,
    "_instruction_reserved_end": 0x423B786C,
    "_rodata_reserved_start": 0x3C3C0020,
    "_rodata_reserved_end": 0x3C5A694C,
}


class WindowTest(unittest.TestCase):
    def test_device_sample_reproduces_the_measured_window(self) -> None:
        s = DEVICE_SAMPLE
        self.assertEqual(
            check.window_from_reserves(s["_instruction_reserved_start"], s["_instruction_reserved_end"],
                                       s["_rodata_reserved_start"], s["_rodata_reserved_end"]),
            0x42DB0000,
        )

    def test_reserved_len_rounds_like_idf(self) -> None:
        self.assertEqual(check.reserved_len(0x42000020, 0x423B786C), 0x3C0000)
        self.assertEqual(check.reserved_len(0x3C3C0020, 0x3C5A694C), 0x1F0000)

    def test_one_page_growth_moves_the_window(self) -> None:
        s = DEVICE_SAMPLE
        moved = check.window_from_reserves(s["_instruction_reserved_start"], s["_instruction_reserved_end"] + 0x10000,
                                           s["_rodata_reserved_start"], s["_rodata_reserved_end"])
        self.assertEqual(moved, 0x42DC0000)
        self.assertNotEqual(moved, check.declared_window(check.HEADER))

    def test_header_flash_branch_is_parsed_not_sd(self) -> None:
        self.assertEqual(check.declared_window(check.HEADER), 0x42DB0000)

    def test_nm_parser(self) -> None:
        text = "42000020 A _instruction_reserved_start\n3c3c0020 A _rodata_reserved_start\ntext\n"
        parsed = check.symbols_from_nm(text)
        self.assertEqual(parsed["_instruction_reserved_start"], 0x42000020)
        self.assertEqual(parsed["_rodata_reserved_start"], 0x3C3C0020)

    def test_real_elf_if_present(self) -> None:
        elf = ROOT / ".pio/build/readpico_pdf_jjwxc/firmware.elf"
        if not elf.is_file():
            self.skipTest("no built readpico_pdf_jjwxc ELF")
        result = subprocess.run([sys.executable, str(ROOT / "scripts/check_pdf_engine_window.py"), "--elf", str(elf)],
                                capture_output=True, text=True)
        self.assertIn(result.returncode, (0, 1))
        if result.returncode:
            self.assertIn("kPdfModuleCodeVaddr", result.stderr)


if __name__ == "__main__":
    unittest.main()