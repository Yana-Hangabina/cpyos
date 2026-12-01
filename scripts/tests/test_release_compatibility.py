#!/usr/bin/env python3
"""The release-compatibility gate must say FULL exactly when the layout moved.

A wrong verdict here is expensive in both directions: an OTA shipped over a moved
partition table writes at offsets the old device does not have, and a needless
full-install-only release loses the in-device update path for a cosmetic change.
"""
from __future__ import annotations

import contextlib
import io
import pathlib
import shutil
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts'))

import check_release_compatibility as gate  # noqa: E402
from scripts.tests.test_install_plan import (  # noqa: E402
    READPICO_ROWS,
    partition_binary,
    write_release,
)


class CompatibilityGate(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.tmp.name)
        self.previous = self.root / '0.8.7'
        self.previous.mkdir(parents=True)
        write_release(self.previous, 'readpico')

    def tearDown(self):
        self.tmp.cleanup()

    def run_gate(self, new_dir: pathlib.Path) -> tuple[int, str]:
        buffer = io.StringIO()
        with contextlib.redirect_stdout(buffer):
            code = gate.main(['--new', str(new_dir), '--previous', str(self.previous)])
        return code, buffer.getvalue()

    def test_an_unchanged_layout_allows_the_upgrade_manifests(self):
        new_dir = self.root / '0.8.8'
        shutil.copytree(self.previous, new_dir)
        (new_dir / 'manifest-upgrade.json').write_text('{}', encoding='utf-8')
        code, output = self.run_gate(new_dir)
        self.assertEqual(code, 0)
        self.assertIn('OTA', output)

    def test_a_moved_data_partition_forces_a_full_install(self):
        rows = [row if row[0] != 'spiffs' else (row[0], row[1], row[2], row[3] - 0x10000, row[4])
                for row in READPICO_ROWS]
        new_dir = self.root / '0.8.8'
        shutil.copytree(self.previous, new_dir)
        (new_dir / 'readpico-partitions.bin').write_bytes(partition_binary(rows))
        code, output = self.run_gate(new_dir)
        self.assertEqual(code, 0)
        self.assertIn('FULL INSTALL', output)
        self.assertIn('spiffs moved', output)

    def test_shipping_an_upgrade_manifest_over_a_moved_layout_fails(self):
        rows = [row if row[0] != 'app0' else (row[0], row[1], row[2], row[3], row[4] + 0x10000)
                for row in READPICO_ROWS]
        new_dir = self.root / '0.8.8'
        shutil.copytree(self.previous, new_dir)
        (new_dir / 'readpico-partitions.bin').write_bytes(partition_binary(rows))
        (new_dir / 'manifest-upgrade.json').write_text('{}', encoding='utf-8')
        (new_dir / 'manifest-app.json').write_text('{}', encoding='utf-8')
        code, output = self.run_gate(new_dir)
        self.assertEqual(code, 1)
        self.assertIn('manifest-upgrade.json', output)

    def test_a_mixed_release_directory_is_judged_per_device(self):
        # Two-device releases ship both tables in one directory. Taking "the first table
        # in here" made --device plus print the Read Pico layout and call it a verdict.
        plus_dir = self.root / 'plus-only'
        plus_dir.mkdir()
        write_release(plus_dir, 'plus')
        mixed = self.root / 'mixed'
        mixed.mkdir()
        for source in (self.previous, plus_dir):
            for blob in source.iterdir():
                if blob.is_file():
                    shutil.copy2(blob, mixed / blob.name)
        pico = gate.describe(mixed, 'readpico')
        e4p = gate.describe(mixed, 'plus')
        self.assertEqual(pico['table'], 'readpico-partitions.bin')
        self.assertIn('plus', e4p['table'])
        self.assertNotEqual(pico['layoutKey'], e4p['layoutKey'])
        self.assertNotEqual(pico['spiffs'], e4p['spiffs'])
        self.assertNotEqual(pico['slots'], e4p['slots'])

    def test_a_release_without_a_readable_table_is_refused(self):
        empty = self.root / 'empty'
        empty.mkdir()
        with self.assertRaises(SystemExit):
            self.run_gate(empty)

    def test_pack_addresses_are_part_of_the_comparison(self):
        new_dir = self.root / '0.8.8'
        shutil.copytree(self.previous, new_dir)
        packs = new_dir / 'readpico-packs.txt'
        lines = packs.read_text(encoding='utf-8').splitlines()
        fields = lines[3].split()
        fields[1] = f'0x{int(fields[1], 16) + 0x1000:06x}'
        lines[3] = ' '.join(fields)
        packs.write_text('\n'.join(lines) + '\n', encoding='utf-8')
        code, output = self.run_gate(new_dir)
        self.assertEqual(code, 0)
        self.assertIn('FULL INSTALL', output)
        self.assertIn('data pack', output)


if __name__ == '__main__':
    unittest.main()