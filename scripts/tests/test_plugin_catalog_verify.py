"""Static ELF gates in scripts/verify_plugin_catalog.py.

The on-device loader resolves nothing and cannot grow a segment, so a package
that violates either property installs, reports "installed", and only fails when
a reader opens it. These tests build tiny ELF32 files and pin the four checks:
entry inside an executable PT_LOAD, memsz >= filesz, no named undefined dynamic
symbol, and only relocation types the arch loader implements.
"""
from __future__ import annotations

import pathlib
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from verify_plugin_catalog import check_elf  # noqa: E402
from verify_plugin_catalog import DEVICE_CATALOG_HEADER, DEVICE_CAP_RE, check_device_budget, parse_manifest  # noqa: E402

MACHINE_RISCV = 243
MACHINE_XTENSA = 94


def build_elf(*, machine: int = MACHINE_RISCV, entry: int = 0x1000, memsz: int = 0x200,
              symbol_shndx: int = 1, rela_type: int | None = None, rela_offset: int = 0x1000,
              rela_sym: int = 0, rela_link: int = 1, data_load_vaddr: int = 0x2000,
              phentsize: int = 32, shentsize: int = 40, sym_entsize: int = 16) -> bytes:
    """ELF32 LSB, one exec LOAD at 0x1000, one dynsym holding "foo"."""
    dynsym_off, dynstr_off, rela_off, shoff = 0x180, 0x1A0, 0x1B0, 0x200
    ident = b"\x7fELF" + bytes([1, 1, 1, 0]) + b"\0" * 8
    shnum = 4 if rela_type is not None else 3
    header = ident + struct.pack(
        "<HHIIIIIHHHHHH", 3, machine, 1, entry, 52, shoff, 0, 52, phentsize, 2, shentsize, shnum, 0)
    exec_load = struct.pack("<8I", 1, 0x100, 0x1000, 0x1000, 0x100, memsz, 5, 4)
    data_load = struct.pack("<8I", 1, 0x180, data_load_vaddr, data_load_vaddr, 0x10, 0x20, 6, 4)
    dynsym = struct.pack("<IIIBBH", 0, 0, 0, 0, 0, 0) + \
        struct.pack("<IIIBBH", 1, 0x1000, 0, 0x12, 0, symbol_shndx)
    dynstr = b"\0foo\0"
    shdr = lambda s_type, off, size, link, entsize: struct.pack(  # noqa: E731
        "<10I", 0, s_type, 0, 0, off, size, link, 0, 4, entsize)
    shdrs = shdr(0, 0, 0, 0, 0) + shdr(11, dynsym_off, 32, 2, sym_entsize) + shdr(3, dynstr_off, len(dynstr), 0, 0)
    if rela_type is not None:
        shdrs += shdr(4, rela_off, 12, rela_link, 12)
    image = bytearray(header + exec_load + data_load)
    image += b"\0" * (dynsym_off - len(image)) + dynsym + dynstr
    if rela_type is not None:
        image += b"\0" * (rela_off - len(image)) + \
            struct.pack("<IIi", rela_offset, (rela_sym << 8) | rela_type, 0)
    image += b"\0" * (shoff - len(image)) + shdrs
    return bytes(image)


class PluginCatalogVerifyElfGate(unittest.TestCase):
    def check(self, image: bytes, arch: str = "riscv32") -> list[str]:
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "pkg.elf"
            path.write_bytes(image)
            errors: list[str] = []
            check_elf(path, arch, errors)
            return errors

    def test_well_formed_package_passes(self):
        self.assertEqual(self.check(build_elf()), [])

    def test_entry_outside_executable_segment_is_rejected(self):
        errors = self.check(build_elf(entry=0x9000))
        self.assertEqual(len(errors), 1)
        self.assertIn("entry 0x9000 is not inside an executable PT_LOAD", errors[0])

    def test_segment_that_cannot_hold_bss_is_rejected(self):
        errors = self.check(build_elf(memsz=0x80))
        self.assertEqual(len(errors), 1)
        self.assertIn("memsz 0x80 < filesz 0x100", errors[0])

    def test_named_undefined_symbol_is_rejected(self):
        errors = self.check(build_elf(symbol_shndx=0))
        self.assertEqual(len(errors), 1)
        self.assertIn("imports undefined symbol 'foo'", errors[0])

    def test_wrong_machine_is_rejected(self):
        errors = self.check(build_elf(machine=MACHINE_XTENSA))
        self.assertTrue(any("e_machine 94" in e for e in errors))

    def test_truncated_file_is_rejected(self):
        errors = self.check(build_elf()[:40])
        self.assertTrue(any("truncated" in e for e in errors))

    def test_implemented_relocation_types_pass(self):
        self.assertEqual(self.check(build_elf(rela_type=3), "riscv32"), [])
        self.assertEqual(self.check(build_elf(machine=MACHINE_XTENSA, rela_type=5), "xtensa"), [])

    def test_unimplemented_relocation_type_is_rejected(self):
        errors = self.check(build_elf(rela_type=18), "riscv32")  # R_RISCV_CALL
        self.assertEqual(len(errors), 1)
        self.assertIn("relocation type 18", errors[0])
        self.assertIn("riscv32 loader does not implement", errors[0])
        errors = self.check(build_elf(machine=MACHINE_XTENSA, rela_type=17), "xtensa")
        self.assertTrue(any("relocation type 17" in e for e in errors))

    def test_relocation_outside_loaded_memory_is_rejected(self):
        errors = self.check(build_elf(rela_type=3, rela_offset=0x9000), "riscv32")
        self.assertEqual(len(errors), 1)
        self.assertIn("patches 0x9000, which is not a word inside any PT_LOAD", errors[0])
        errors = self.check(build_elf(rela_type=3, rela_offset=0x1002), "riscv32")
        self.assertTrue(any("patches 0x1002" in e for e in errors))

    def test_relocation_symbol_index_beyond_table_is_rejected(self):
        errors = self.check(build_elf(rela_type=3, rela_sym=5), "riscv32")
        self.assertEqual(len(errors), 1)
        self.assertIn("references symbol 5, but its table holds 2", errors[0])

    def test_relocation_linking_to_non_symbol_table_is_rejected(self):
        errors = self.check(build_elf(rela_type=3, rela_link=2), "riscv32")
        self.assertEqual(len(errors), 1)
        self.assertIn("which is not a symbol table", errors[0])

    def test_overlapping_load_segments_are_rejected(self):
        errors = self.check(build_elf(data_load_vaddr=0x1050), "riscv32")
        self.assertEqual(len(errors), 1)
        self.assertIn("PT_LOAD segments overlap at 0x1050", errors[0])

    def test_wrong_program_header_entry_size_is_rejected(self):
        errors = self.check(build_elf(phentsize=56), "riscv32")
        self.assertTrue(any("e_phentsize 56, expected 32" in e for e in errors))

    def test_wrong_section_header_entry_size_is_rejected(self):
        errors = self.check(build_elf(shentsize=32), "riscv32")
        self.assertTrue(any("e_shentsize 32, expected 40" in e for e in errors))

    def test_symbol_table_with_wrong_entry_size_is_rejected(self):
        errors = self.check(build_elf(sym_entsize=24), "riscv32")
        self.assertEqual(len(errors), 1)
        self.assertIn("entry size 24, expected 16", errors[0])


class PluginCatalogDeviceBudget(unittest.TestCase):
    """The firmware parses the whole manifest before it downloads anything.

    A row count above kMaxCatalogEntries rejects the catalog outright, which
    surfaces as "catalog has too many entries" on the device.
    """

    def test_shipped_catalog_fits_the_device_cap(self):
        manifest = pathlib.Path(__file__).resolve().parents[2] / "site/plugins/manifest-v1.txt"
        rows = parse_manifest(manifest.read_text(encoding="utf-8"), [])
        self.assertTrue(rows)
        errors: list[str] = []
        check_device_budget(rows, errors)
        self.assertEqual(errors, [])

    def test_overflow_past_the_cap_is_rejected(self):
        cap = int(DEVICE_CAP_RE.search(DEVICE_CATALOG_HEADER.read_text(encoding="utf-8")).group(1))
        exact: list[str] = []
        check_device_budget([{"id": f"p{i}"} for i in range(cap)], exact)
        self.assertEqual(exact, [])
        errors: list[str] = []
        check_device_budget([{"id": f"p{i}"} for i in range(cap + 1)], errors)
        self.assertEqual(len(errors), 1)
        self.assertIn("kMaxCatalogEntries", errors[0])


if __name__ == "__main__":
    unittest.main()
