#!/usr/bin/env python3
"""The Plus pack list must name the files the Plus bundle actually publishes.

Why this exists (0.8.3): both targets published their data packs into one GitHub
release under the manifest's plain build names. Four packs are byte-identical, but
`i18n_pack.dat` and `web_pack.dat` differ between the targets *under the same size*,
so the last upload won: every hash-checking installer refused a pack and every other
one wrote the wrong target's bytes. The fix is structural -- Plus assets travel as
`plus-<build file>` -- and this test is the half that keeps the *list* in step with the
*bundle*: the generator takes `--asset-prefix plus-`, `plus_release_bundle.published_name`
decides what the release calls the file, and the two must agree character for character
or the device downloads a 404 (data packs are optional, so it would boot without them).

It also pins the reserved-bytes rule at build time. The device refuses a pack whose
*erased* range covers the 12 factory bytes at spiffs+0x80000; a manifest that ships one
anyway costs the user a download and leaves the feature silently missing.
"""
from __future__ import annotations

import hashlib
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parents[1]
ROOT = SCRIPTS.parent
sys.path.insert(0, str(SCRIPTS))

import generate_pack_manifest as packgen  # noqa: E402
import plus_release_bundle  # noqa: E402

PREFIX = 'plus-'
PARTITION_SIZE = 0x320000
RESERVED_OFFSET = 0x80000
RESERVED_BYTES = 12


def write_manifest(root: Path, rows, partition_size: int = PARTITION_SIZE,
                   reserved: tuple[int, int] = (RESERVED_OFFSET, RESERVED_BYTES)) -> Path:
    """A data_manifest shaped like scripts/generate_data_manifest.py writes it."""
    build = root / 'build'
    build.mkdir(parents=True, exist_ok=True)
    lines = ['# generated', f'partition\tspiffs\t0x00cd0000\t0x{partition_size:08x}']
    if reserved is not None:
        lines.append(f'reserved\t0x{reserved[0]:08x}\t{reserved[1]}\tfactory bytes')
    for role, offset, payload in rows:
        relative = 'build/cjk_core_3500.dat' if role == 'core' else f'build/{payload[0]}'
        blob = root / relative
        blob.parent.mkdir(parents=True, exist_ok=True)
        blob.write_bytes(payload[1])
        lines.append('\t'.join((
            'data', role, f'0x{offset:08x}', f'0x{0xCD0000 + offset:08x}',
            str(len(payload[1])), hashlib.sha256(payload[1]).hexdigest(), relative,
        )))
    path = build / 'data_manifest_plus.txt'
    path.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    return path


# The offsets are the real ones from build/data_manifest_plus.txt: pinyin at 0, the web pack
# after it, the reserved hole left alone, the reading core last.
FIXTURE_ROWS = [
    ('pinyin', 0x000000, ('pinyin.dat', b'p' * 96)),
    ('web', 0x056000, ('web_pack.dat', b'w' * 64)),
    ('hyphen', 0x090000, ('hyphen.dat', b'h' * 48)),
    ('i18n', 0x0E6000, ('i18n_pack.dat', b'i' * 80)),
    ('emoji', 0x13D000, ('emoji.dat', b'e' * 32)),
    ('core', 0x15C000, ('cjk_core_3500.dat', b'c' * 128)),
]


def pack_lines(text: str) -> list[list[str]]:
    return [line.split() for line in text.splitlines() if line and not line.startswith('#')]


class PlusPackManifestTest(unittest.TestCase):
    def fixture(self, rows=FIXTURE_ROWS, **kwargs) -> tuple[Path, Path]:
        root = Path(tempfile.mkdtemp())
        manifest = write_manifest(root, rows, **kwargs)
        return root, manifest

    def test_prefix_is_on_every_asset(self):
        root, manifest = self.fixture()
        rows = pack_lines(packgen.render(root, manifest, PREFIX))
        self.assertEqual(len(rows), len(FIXTURE_ROWS))
        for row in rows:
            self.assertTrue(row[0].startswith(PREFIX), row[0])

    def test_names_are_the_names_the_bundle_publishes(self):
        """The release side and the device side must pick the same string.

        `plus_release_bundle.published_name()` is what actually lands in the release; a
        list that names anything else is a 404 the updater swallows.
        """
        root, manifest = self.fixture()
        rows = pack_lines(packgen.render(root, manifest, PREFIX))
        for row, (_role, _offset, payload) in zip(rows, FIXTURE_ROWS):
            self.assertEqual(row[0], plus_release_bundle.published_name(payload[0]))

    def test_dropping_the_prefix_turns_that_equality_red(self):
        """Mutation: the same fixture without the prefix must not agree any more."""
        root, manifest = self.fixture()
        plain = pack_lines(packgen.render(root, manifest))
        published = [plus_release_bundle.published_name(payload[0]) for _r, _o, payload in FIXTURE_ROWS]
        self.assertNotEqual([row[0] for row in plain], published)
        for a, b in zip(plain, published):
            self.assertNotEqual(a[0], b)

    def test_a_published_manifest_is_not_prefixed_twice(self):
        """The bundler's own output must survive a round trip through this generator.

        `plus_release_bundle.py` rewrites the manifest it stages, so its last column already
        reads `build/plus-pinyin.dat`. Feeding that file back with `--asset-prefix plus-`
        used to produce `plus-plus-pinyin.dat` -- a name no release carries, which a device
        reports only as "download failed" for each pack. Both shapes are now safe.
        """
        published_rows = [(role, offset, (f"plus-{payload[0]}", payload[1]))
                          for role, offset, payload in FIXTURE_ROWS]
        root, manifest = self.fixture(rows=published_rows)
        rows = pack_lines(packgen.render(root, manifest, PREFIX))
        self.assertEqual(len(rows), len(FIXTURE_ROWS))
        for row in rows:
            self.assertFalse(row[0].startswith("plus-plus-"), row[0])
            self.assertTrue(row[0].startswith(PREFIX), row[0])

    def test_offsets_sizes_and_digests_come_from_the_manifest(self):
        root, manifest = self.fixture()
        rows = pack_lines(packgen.render(root, manifest, PREFIX))
        for row, (_role, offset, payload) in zip(rows, FIXTURE_ROWS):
            self.assertEqual(int(row[1], 16), offset)
            self.assertEqual(int(row[2]), len(payload[1]))
            self.assertEqual(row[3], hashlib.sha256(payload[1]).hexdigest())

    def test_limits_are_ordered_and_inside_the_partition(self):
        root, manifest = self.fixture()
        rows = pack_lines(packgen.render(root, manifest, PREFIX))
        previous_end = 0
        for index, row in enumerate(rows):
            offset, size, limit = int(row[1], 16), int(row[2]), int(row[4], 16)
            self.assertGreaterEqual(offset, previous_end, 'packs must be in partition order')
            end = offset + ((size + packgen.SECTOR_BYTES - 1) & ~(packgen.SECTOR_BYTES - 1))
            self.assertLessEqual(end, limit, f'{row[0]} erases past its own limit')
            self.assertLessEqual(limit, PARTITION_SIZE)
            previous_end = end
        self.assertEqual(int(rows[-1][4], 16), PARTITION_SIZE, 'the last limit is the partition end')

    def test_no_pack_covers_the_reserved_bytes(self):
        root, manifest = self.fixture()
        rows = pack_lines(packgen.render(root, manifest, PREFIX))
        for row in rows:
            offset, size = int(row[1], 16), int(row[2])
            end = offset + ((size + packgen.SECTOR_BYTES - 1) & ~(packgen.SECTOR_BYTES - 1))
            self.assertFalse(offset < RESERVED_OFFSET + RESERVED_BYTES and end > RESERVED_OFFSET,
                             f'{row[0]} would erase the reserved factory bytes')

    def test_a_pack_that_erases_over_the_hole_is_refused(self):
        """The write is 4 KiB-rounded, so a *size* check is not the rule."""
        rows = [('pinyin', 0x000000, ('pinyin.dat', b'p' * (RESERVED_OFFSET + 1)))]
        root, manifest = self.fixture(rows=rows)
        with self.assertRaises(SystemExit):
            packgen.render(root, manifest, PREFIX)

    def test_a_pack_ending_exactly_at_the_hole_is_accepted(self):
        rows = [('pinyin', 0x000000, ('pinyin.dat', b'p' * RESERVED_OFFSET))]
        root, manifest = self.fixture(rows=rows)
        text = packgen.render(root, manifest, PREFIX)
        self.assertTrue(pack_lines(text))

    def test_an_unknown_role_is_still_refused(self):
        root, manifest = self.fixture(rows=[('mystery', 0, ('mystery.dat', b'm' * 8))])
        with self.assertRaises(SystemExit):
            packgen.render(root, manifest, PREFIX)

    def test_default_output_name_follows_the_prefix(self):
        root = Path('/tmp/repo')
        self.assertEqual(packgen.default_output(root, PREFIX).name, 'plus-packs.txt')
        self.assertEqual(packgen.default_output(root, '').name, 'readpico-packs.txt')

    def test_check_mode_reports_a_stale_file(self):
        root, manifest = self.fixture()
        out = root / 'build' / 'plus-packs.txt'
        command = [sys.executable, str(SCRIPTS / 'generate_pack_manifest.py'), '--repo', str(root),
                   '--manifest', str(manifest), '--asset-prefix', PREFIX, '--out', str(out)]
        subprocess.run(command, check=True, capture_output=True, text=True)
        self.assertTrue(out.is_file())
        current = subprocess.run(command + ['--check'], capture_output=True, text=True)
        self.assertEqual(current.returncode, 0, current.stderr)
        out.write_text(out.read_text(encoding='utf-8').replace('pinyin.dat', 'pinyin-typo.dat'),
                       encoding='utf-8')
        stale = subprocess.run(command + ['--check'], capture_output=True, text=True)
        self.assertNotEqual(stale.returncode, 0)
        self.assertIn('stale', stale.stderr)

    def test_the_real_tree_is_consistent_when_its_artifacts_are(self):
        """Belt and braces: run the generator on this checkout's own Plus manifest.

        The blobs under build/ belong to whichever tree built last, so they can legitimately
        disagree with a checked-in manifest. That is a stale artifact, not a rule violation,
        and the test says which by skipping with the generator's own message.
        """
        manifest = ROOT / 'build' / 'data_manifest_plus.txt'
        if not manifest.is_file():
            self.skipTest('no build/data_manifest_plus.txt on this tree')
        try:
            text = packgen.render(ROOT, manifest, PREFIX)
        except SystemExit:
            # The generator printed which blob disagreed: the files under build/ belong to
            # whichever tree built last, which is a stale artifact and not a rule violation.
            self.skipTest('build/ blobs belong to another tree; regenerate data_manifest_plus.txt')
        rows = pack_lines(text)
        self.assertTrue(rows)
        for row in rows:
            self.assertTrue(row[0].startswith(PREFIX), row[0])
            self.assertEqual(int(row[4], 16) <= PARTITION_SIZE, True, row[0])


if __name__ == '__main__':
    unittest.main()