"""Pin the Plus data-partition layout derived from the firmware headers.

The manifest generator reads the same constants, but it only runs when data
blobs are built.  This test fails as soon as a header moves an offset past the
partition or into another blob, independent of any build output.
"""
from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
CSV = ROOT / "ports/metalio_plus/partitions_plus_ota.csv"

import sys  # noqa: E402

for _path in (ROOT / "scripts", ROOT / "ports/metalio_plus/scripts"):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

# The offsets live in the owner headers and are parsed in exactly one place
# (flash_metalio_plus.PACK_OFFSET_HEADERS); this suite must not keep a second
# copy of the role->(header, constant) table. The shipped core tier comes from
# the generator, so "which carrier" is a policy fact, not a literal here.
import flash_metalio_plus as flash  # noqa: E402
import generate_data_manifest  # noqa: E402

PACKS = ("web", "hyphen", "i18n", "emoji", "core")


def spiffs() -> tuple[int, int]:
    return flash.parse_partitions(CSV)["spiffs"]


class DataLayoutTest(unittest.TestCase):
    def test_offsets_are_ordered_and_inside_the_partition(self) -> None:
        base, size = spiffs()
        self.assertEqual(base, 0xCD0000, "the Plus dual-OTA table moved; update this test")
        seen = [("pinyin", 0)]
        for name in PACKS:
            seen.append((name, flash.pack_offset(name, base) - base))
        for (prev, a), (name, b) in zip(seen, seen[1:]):
            self.assertLess(a, b, "%s (0x%x) must follow %s (0x%x)" % (name, b, prev, a))
            self.assertLess(b, size, "%s (0x%x) is outside the 0x%x partition" % (name, b, size))

    def test_the_plus_partition_keeps_room_for_the_widest_core(self) -> None:
        # Capacity floor, not the shipped tier: what actually ships is
        # generate_data_manifest.CORE_TIER_POLICY (today 3,500). This test only
        # guards headroom so a future table edit cannot silently remove the
        # option of carrying the 8,105 face without anyone noticing.
        import zlib

        raw = (ROOT / "assets/fonts/CPYOSHanSansSC-Regular-8105.ttf").read_bytes()
        packer = zlib.compressobj(9, zlib.DEFLATED, -15)
        carrier = 32 + len(packer.compress(raw) + packer.flush())
        base, size = spiffs()
        core_off = flash.pack_offset("core", base) - base
        self.assertLessEqual(
            core_off + carrier, size,
            "the Plus data partition no longer holds an 8,105-glyph reading core "
            "(needs 0x%x bytes at partition+0x%x, partition is 0x%x)" % (carrier, core_off, size))

    def test_reserved_factory_bytes_are_untouched(self) -> None:
        # pinyin ends well before the 0x80000 hole; hyphen starts after it.
        base, size = spiffs()
        reserved = 0x80000
        self.assertLess(flash.pack_offset("web", base) - base, reserved)
        self.assertGreater(flash.pack_offset("hyphen", base) - base, reserved)
        self.assertLess(reserved, size)


class ManifestDrivenAddressesTest(unittest.TestCase):
    """Plus packaging/flasher must read addresses from the manifest, not remember them.

    package_metalio_plus.py used to print pinyin 0xCD0000 / i18n 0xDD0000 / emoji
    0xE30000 / core 0xE50000 as literals, and three of those were wrong once the i18n
    pack and the core tier moved -- a user following the bundle notes would write packs
    where nothing reads them, which is the same silent failure as flashing the wrong
    partition map. These tests need build artifacts, so they skip on a bare checkout.
    """

    MANIFEST = ROOT / "build/data_manifest_plus.txt"

    def setUp(self) -> None:
        if not self.MANIFEST.is_file():
            self.skipTest("no build/data_manifest_plus.txt; run scripts/generate_data_manifest.py")
        import sys

        for path in (ROOT / "scripts", ROOT / "ports/metalio_plus/scripts"):
            if str(path) not in sys.path:
                sys.path.insert(0, str(path))
        import data_manifest
        import flash_metalio_plus
        import package_metalio_plus

        self.dm = data_manifest
        self.flash = flash_metalio_plus
        self.pack = package_metalio_plus
        self.rows = package_metalio_plus.manifest_rows(ROOT)

    def test_addresses_match_the_headers(self) -> None:
        base, _size = spiffs()
        for name in PACKS:
            row = next((r for r in self.rows if r["name"] == name), None)
            self.assertIsNotNone(row, f"manifest has no {name} row")
            want = flash.pack_offset(name, base)
            self.assertEqual(int(row["address"]), want,
                             "%s: manifest says 0x%X, headers say 0x%X"
                             % (name, int(row["address"]), want))

    def test_core_resolves_to_the_tiered_carrier(self) -> None:
        core = self.dm.blob(ROOT, self.MANIFEST, "core")
        self.assertIsNotNone(core, "manifest names no readable core blob")
        expected = "cjk_core_%s.dat" % generate_data_manifest.CORE_TIER_POLICY
        self.assertEqual(core.name, expected,
                         "the shipped core must follow CORE_TIER_POLICY; a different "
                         "carrier here means the manifest and the policy disagree")
        self.assertEqual(self.flash.core_blob(None), core)

    def test_pack_address_refuses_a_mismatched_blob(self) -> None:
        # Negative control: a *valid* CPFZ carrier of the wrong content must be refused
        # by the size/sha cross-check, not by a header sniff. Built here so the test does
        # not depend on which tiers happen to be in build/.
        import struct
        import tempfile
        import zlib

        raw = b"\x5a" * 4096
        packer = zlib.compressobj(9, zlib.DEFLATED, -15)
        packed = packer.compress(raw) + packer.flush()
        header = b"CPFZ" + struct.pack("<HHIII", 1, 32, len(raw), zlib.crc32(raw), len(packed))
        with tempfile.TemporaryDirectory() as tmp:
            other = Path(tmp) / "cjk_core_other.dat"
            other.write_bytes(header + bytes(12) + packed)
            with self.assertRaises(SystemExit):
                self.pack.pack_address(self.rows, other, "core")

    def test_no_hardcoded_pack_addresses_remain(self) -> None:
        text = (ROOT / "ports/metalio_plus/scripts/package_metalio_plus.py").read_text(encoding="utf-8")
        for stale in ("flash at 0xDD0000", "flash at 0xE30000", "flash at 0xE50000",
                      "flash at 0xCD0000", "flash at 0xD60000"):
            self.assertNotIn(stale, text, "%s came back; addresses come from the manifest" % stale)

    def test_flash_chunked_reads_the_manifest(self) -> None:
        # The chunked writer carried five pack addresses as literals and three went
        # stale; it now asks build/data_manifest_plus.txt. Forbid every pack address,
        # including the currently-correct ones, so a future "quick fix" cannot pin them.
        text = (ROOT / "ports/metalio_plus/scripts/flash_chunked.py").read_text(encoding="utf-8")
        self.assertIn("data_manifest_plus.txt", text)
        for stale in ("0xCD0000", "0xD26000", "0xD60000", "0xDB6000",
                      "0xE0D000", "0xE2C000", "0xDD0000", "0xE30000", "0xE50000"):
            self.assertNotIn(stale, text,
                             "%s is a data-pack address; take it from the manifest" % stale)


if __name__ == "__main__":
    unittest.main()
