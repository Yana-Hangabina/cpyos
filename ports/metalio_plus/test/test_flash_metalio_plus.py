#!/usr/bin/env python3
"""Host tests for the Plus flash planner (no serial port is touched).

Every offset asserted here is *derived*, never remembered:

* the app slot and the data partition come from the partition CSV the planner
  parses (``flash.parse_partitions``);
* each pack address comes from the owner header the planner reads
  (``flash.pack_offset`` -> WebPackFormat.h / HyphenationStore.h / I18nPack.h /
  EmojiPackFormat.h / SystemCoreFont.h) -- the firmware loader reads the very
  same constants at runtime;
* when ``build/data_manifest_plus.txt`` exists (it is generated and
  git-ignored), the same addresses are cross-checked against it through
  ``flash_plus_data.parse_manifest``, i.e. against the artifact the installer
  actually consumes.

That is why this file survived the 2026-11-25 pack re-layout: it does not hold
a third copy of the numbers.
"""

import argparse
import importlib.util
import struct
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
SCRIPT = HERE.parent / "scripts" / "flash_metalio_plus.py"
spec = importlib.util.spec_from_file_location("flash_plus", SCRIPT)
flash = importlib.util.module_from_spec(spec)
spec.loader.exec_module(flash)

PLUS_DATA_SCRIPT = HERE.parent / "scripts" / "flash_plus_data.py"
data_spec = importlib.util.spec_from_file_location("flash_plus_data", PLUS_DATA_SCRIPT)
plus_data = importlib.util.module_from_spec(data_spec)
data_spec.loader.exec_module(plus_data)
PLUS_MANIFEST = REPO / "build" / "data_manifest_plus.txt"


def make_table(path: Path, csv=flash.PORT_PARTITIONS_CSV):
    rows = flash.parse_partition_rows(csv)
    blob = b"".join(
        struct.pack("<HBBII16sI", 0x50AA, 0, 0, row["offset"], row["size"],
                    row["name"].encode(), 0)
        for row in rows)
    path.write_bytes(blob)


def make_image(path: Path, project="cpyos_metalio_plus", version="0.0.0-untested", size=0x100):
    data = bytearray(size)
    struct.pack_into("<I", data, flash.APP_DESC_OFFSET, flash.APP_DESC_MAGIC)
    data[0x30:0x50] = version.encode()[:0x20].ljust(0x20, b"\0")
    data[0x50:0x70] = project.encode()[:0x20].ljust(0x20, b"\0")
    path.write_bytes(data)


class FlashPlanTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        self.fw = self.dir / "app.bin"
        self.pinyin = self.dir / "pinyin.dat"
        self.hyphen = self.dir / "hyphen.dat"
        self.i18n = self.dir / "i18n.dat"
        self.emoji = self.dir / "emoji.dat"
        self.web = self.dir / "web.dat"
        self.core = self.dir / "core.dat"
        self.table = self.dir / "partition-table.bin"
        make_image(self.fw)
        self.pinyin.write_bytes(b"PYDB" + b"\0" * 96)
        self.hyphen.write_bytes(b"HYPN" + b"\0" * 96)
        self.i18n.write_bytes(b"JILP" + b"\0" * 96)
        self.emoji.write_bytes(b"EMJ1" + b"\0" * 96)
        self.web.write_bytes(b"CWP1" + b"\0" * 96)
        self.core.write_bytes(b"CPFZ" + b"\0" * 96)
        make_table(self.table)

    def tearDown(self):
        self.tmp.cleanup()

    def args(self, **kwargs):
        values = dict(firmware=self.fw, pinyin=self.pinyin, hyphen=self.hyphen,
                      i18n=self.i18n, emoji=self.emoji, web=self.web, core=self.core, no_data=False,
                      layout="port", full_install=True, with_data=False, slot="both",
                      partition_table=self.table)
        values.update(kwargs)
        return argparse.Namespace(**values)

    def assert_pack_layout(self, segments, parts, labels):
        """Shared relation checks for the pack half of a plan.

        ``segments`` is the tail returned by build_plan (packs only), ``parts``
        the parsed CSV of the layout, ``labels`` the layout's pack order.
        """
        base, size = parts["spiffs"]
        end = base + size
        offsets = [offset for offset, _ in segments]
        self.assertEqual(offsets, [flash.pack_offset(label, base) for label in labels],
                         "pack addresses must come from the owner headers")
        self.assertEqual(offsets, sorted(offsets), "packs are written low to high")
        self.assertEqual(len(set(offsets)), len(offsets), "two packs share an address")
        self.assertEqual(offsets[0], base, "pinyin is the first sector of the partition")
        for (offset, path), label in zip(segments, labels):
            self.assertTrue(path.is_file(), label)
            self.assertLess(offset, end, "%s starts past the data partition" % label)
            self.assertLessEqual(offset + path.stat().st_size, end, "%s leaves spiffs" % label)
        for (a_off, a_path), (b_off, _) in zip(segments, segments[1:]):
            self.assertLessEqual(a_off + a_path.stat().st_size, b_off,
                                 "packs overlap (0x%X vs 0x%X)" % (a_off, b_off))
        reserved = base + flash.SPIFFS_RESERVED  # 12 factory bytes of unknown purpose
        for offset, path in segments:
            self.assertFalse(offset < reserved + 12 and offset + path.stat().st_size > reserved,
                             "a pack would overwrite the reserved factory bytes")

    def test_segments_use_the_port_offsets(self):
        parts = flash.parse_partitions(flash.PORT_PARTITIONS_CSV)
        app_off, app_size = parts["ota_0"]
        base, _size = parts["spiffs"]
        segments, version = flash.build_plan(self.args())
        self.assertEqual(version, "0.0.0-untested")
        self.assertEqual(segments[0], (flash.PARTITION_TABLE_OFFSET, self.table))
        self.assertEqual(segments[1], (app_off, self.fw))
        self.assertLessEqual(app_off + app_size, base, "the app slot runs into spiffs")
        self.assert_pack_layout(segments[2:], parts, flash.PORT_PACKS)
        self.assertEqual([path for _, path in segments[2:]],
                         [self.pinyin, self.hyphen, self.i18n, self.emoji, self.core])

    def test_no_data_keeps_the_table_and_app(self):
        parts = flash.parse_partitions(flash.PORT_PARTITIONS_CSV)
        segments, _ = flash.build_plan(self.args(no_data=True))
        self.assertEqual(segments, [(flash.PARTITION_TABLE_OFFSET, self.table),
                                    (parts["ota_0"][0], self.fw)])

    def test_vendor_layout_uses_the_stock_slots(self):
        parts = flash.parse_partitions(flash.VENDOR_PARTITIONS_CSV)
        segments, version = flash.build_plan(
            self.args(layout="vendor", full_install=False, no_data=True))
        self.assertEqual(version, "0.0.0-untested")
        self.assertEqual(segments, [(parts["ota_0"][0], self.fw), (parts["ota_1"][0], self.fw)])

    def test_vendor_layout_can_use_one_slot(self):
        parts = flash.parse_partitions(flash.VENDOR_PARTITIONS_CSV)
        segments, _ = flash.build_plan(
            self.args(layout="vendor", full_install=False, no_data=True, slot="ota_1"))
        self.assertEqual(segments, [(parts["ota_1"][0], self.fw)])

    def test_vendor_layout_refuses_the_full_shell(self):
        slot = flash.parse_partitions(flash.VENDOR_PARTITIONS_CSV)["ota_0"][1]
        make_image(self.fw, size=slot + 1)
        with self.assertRaises(SystemExit) as ctx:
            flash.build_plan(self.args(layout="vendor", full_install=False, no_data=True))
        self.assertIn("5 MiB", str(ctx.exception))

    def test_vendor_layout_refuses_data_packs(self):
        with self.assertRaises(SystemExit) as ctx:
            flash.build_plan(self.args(layout="vendor", full_install=False, no_data=False))
        self.assertIn("data packs", str(ctx.exception))

    def test_port_ota_plan_writes_both_slots_and_all_packs(self):
        parts = flash.parse_partitions(flash.PORT_OTA_PARTITIONS_CSV)
        base, _size = parts["spiffs"]
        make_table(self.table, flash.PORT_OTA_PARTITIONS_CSV)
        segments, version = flash.build_plan(self.args(layout="port-ota"))
        self.assertEqual(version, "0.0.0-untested")
        self.assertEqual(segments[0], (flash.PARTITION_TABLE_OFFSET, self.table))
        self.assertEqual(segments[1:3], [(parts["app0"][0], self.fw), (parts["app1"][0], self.fw)])
        for name in ("app0", "app1"):
            offset, slot = parts[name]
            self.assertLessEqual(offset + slot, base, "%s runs into the data partition" % name)
        self.assert_pack_layout(segments[3:], parts, flash.PORT_OTA_PACKS)
        self.assertEqual([path for _, path in segments[3:]],
                         [self.pinyin, self.web, self.hyphen, self.i18n, self.emoji, self.core])

    @unittest.skipUnless(
        PLUS_MANIFEST.is_file(),
        "build/data_manifest_plus.txt is generated and git-ignored; "
        "run scripts/generate_data_manifest.py --partitions "
        "ports/metalio_plus/partitions_plus_ota.csv --out build/data_manifest_plus.txt")
    def test_port_ota_packs_agree_with_the_generated_manifest(self):
        """The installer's manifest and the planner must name the same addresses.

        Two independent readers of the same headers: this test fails when a
        header moves and only one side was regenerated.
        """
        base, size, rows = plus_data.parse_manifest(str(PLUS_MANIFEST))
        parts = flash.parse_partitions(flash.PORT_OTA_PARTITIONS_CSV)
        self.assertEqual((base, size), parts["spiffs"],
                         "the manifest describes another partition table")
        addresses = {row["name"]: row["address"] for row in rows}
        self.assertEqual(sorted(addresses), sorted(flash.PORT_OTA_PACKS),
                         "the manifest does not describe every pack")
        for label in flash.PORT_OTA_PACKS:
            self.assertEqual(addresses[label], flash.pack_offset(label, base),
                             "%s: manifest and owner header disagree" % label)

    def test_port_ota_app_only_writes_both_slots(self):
        parts = flash.parse_partitions(flash.PORT_OTA_PARTITIONS_CSV)
        segments, _ = flash.build_plan(self.args(layout="port-ota", full_install=False))
        self.assertEqual(segments, [(parts["app0"][0], self.fw), (parts["app1"][0], self.fw)])

    def test_port_ota_with_data_appends_the_packs(self):
        parts = flash.parse_partitions(flash.PORT_OTA_PARTITIONS_CSV)
        segments, _ = flash.build_plan(
            self.args(layout="port-ota", full_install=False, with_data=True))
        self.assertEqual(segments[:2], [(parts["app0"][0], self.fw), (parts["app1"][0], self.fw)])
        self.assertNotIn(flash.PARTITION_TABLE_OFFSET, [offset for offset, _ in segments])
        self.assert_pack_layout(segments[2:], parts, flash.PORT_OTA_PACKS)
        self.assertEqual([path for _, path in segments[2:]],
                         [self.pinyin, self.web, self.hyphen, self.i18n, self.emoji, self.core])

    def test_with_data_is_port_ota_only(self):
        with self.assertRaises(SystemExit) as ctx:
            flash.build_plan(self.args(layout="vendor", full_install=False, no_data=True,
                                       with_data=True))
        self.assertIn("--with-data", str(ctx.exception))

    def test_port_ota_refuses_an_oversized_image(self):
        slot = flash.parse_partitions(flash.PORT_OTA_PARTITIONS_CSV)["app0"][1]
        make_image(self.fw, size=slot + 1)
        make_table(self.table, flash.PORT_OTA_PARTITIONS_CSV)
        with self.assertRaises(SystemExit) as ctx:
            flash.build_plan(self.args(layout="port-ota"))
        self.assertIn("OTA slot", str(ctx.exception))

    def test_port_layout_refuses_a_stale_partition_table(self):
        make_table(self.table, flash.VENDOR_PARTITIONS_CSV)
        with self.assertRaises(SystemExit) as ctx:
            flash.build_plan(self.args())
        self.assertIn("does not match partitions.csv", str(ctx.exception))

    def test_port_layout_requires_an_explicit_full_install(self):
        with self.assertRaises(SystemExit) as ctx:
            flash.build_plan(self.args(full_install=False))
        self.assertIn("--full-install", str(ctx.exception))

    def test_read_pico_image_is_refused(self):
        make_image(self.fw, project="crossmux")
        with self.assertRaises(SystemExit) as ctx:
            flash.build_plan(self.args())
        self.assertIn("cpyos_metalio_plus", str(ctx.exception))

    def test_missing_untested_label_is_refused(self):
        make_image(self.fw, version="1.2.3")
        with self.assertRaises(SystemExit) as ctx:
            flash.build_plan(self.args())
        self.assertIn("untested", str(ctx.exception))

    def test_oversized_app_is_refused(self):
        parts = flash.parse_partitions(flash.PORT_DIR / "partitions.csv")
        slot = parts["ota_0"][1]
        make_image(self.fw, size=slot + 1)
        with self.assertRaises(SystemExit) as ctx:
            flash.build_plan(self.args())
        self.assertIn("exceeds", str(ctx.exception))

    def test_pack_overlap_is_refused(self):
        base, size = flash.parse_partitions(flash.PORT_PARTITIONS_CSV)["spiffs"]
        i18n = flash.pack_offset("i18n", base)
        emoji = flash.pack_offset("emoji", base)
        with self.assertRaises(SystemExit) as ctx:
            flash.check_ranges([("i18n", i18n, emoji - i18n + 16), ("emoji", emoji, 0x100)],
                               base, size)
        self.assertIn("overlap", str(ctx.exception))

    def test_reserved_gap_is_protected(self):
        base, size = flash.parse_partitions(flash.PORT_PARTITIONS_CSV)["spiffs"]
        with self.assertRaises(SystemExit) as ctx:
            flash.check_ranges([("bad", base + flash.SPIFFS_RESERVED - 8, 32)], base, size)
        self.assertIn("reserved", str(ctx.exception))

    def test_pack_outside_spiffs_is_refused(self):
        base, size = flash.parse_partitions(flash.PORT_PARTITIONS_CSV)["spiffs"]
        with self.assertRaises(SystemExit):
            flash.check_ranges([("tail", base + size - 8, 16)], base, size)

    def test_reuse_backup_accepts_a_full_image(self):
        img = self.dir / "factory-16m.bin"
        img.write_bytes(b"\0" * flash.IMAGE_SIZE)
        self.assertEqual(len(flash.check_reuse_backup(img)), 64)

    def test_reuse_backup_rejects_a_short_image(self):
        img = self.dir / "short.bin"
        img.write_bytes(b"\0" * 1024)
        with self.assertRaises(SystemExit):
            flash.check_reuse_backup(img)

    def test_verify_success_accepts_both_esptool_wordings(self):
        self.assertTrue(flash.verify_success("Hash of data verified."))
        self.assertTrue(flash.verify_success("Verification successful (digest matched)."))
        self.assertFalse(flash.verify_success("Verification failed"))

    def test_stock_partition_sizes_are_parsed(self):
        parts = flash.parse_partitions(flash.VENDOR_PARTITIONS_CSV)
        self.assertEqual(parts["ota_0"], (0x80000, 5 * 1024 * 1024))
        self.assertEqual(parts["ota_1"], (0x580000, 5 * 1024 * 1024))
        self.assertEqual(parts["model"], (0x10000, 400 * 1024))

    def test_partition_table_binary_roundtrip(self):
        rows = flash.parse_partition_rows(flash.VENDOR_PARTITIONS_CSV)
        blob = b"".join(
            struct.pack("<HBBII16sI", 0x50AA, 0, 0, row["offset"], row["size"],
                        row["name"].encode(), 0)
            for row in rows)
        actual = flash.read_partition_table_binary(blob)
        self.assertEqual([r["name"] for r in actual], [r["name"] for r in rows])
        self.assertTrue(flash.tables_match(rows, actual))
        actual[0]["offset"] += 1
        self.assertFalse(flash.tables_match(rows, actual))


if __name__ == "__main__":
    unittest.main()
