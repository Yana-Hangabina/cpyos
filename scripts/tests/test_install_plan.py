#!/usr/bin/env python3
"""Install plans are generated from release assets, and the browser must agree.

Two things are checked here that no other suite can:

  * the plan is built from the artifacts the release actually ships (partition
    table, app images, pack list), not from restated constants;
  * site/flash/format.js derives the same layout key from the same partition
    table, and every part carries the MD5 the device will report for it -- the
    page compares those digests to decide what to rewrite, so a drift would make
    every device look "out of date" (or, worse, up to date).
"""
from __future__ import annotations

import hashlib
import json
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / 'scripts'
sys.path.insert(0, str(SCRIPTS))

import install_plan  # noqa: E402

READPICO_ROWS = [
    ('nvs', 1, 2, 0x9000, 0x5000),
    ('otadata', 1, 0, 0xE000, 0x2000),
    ('app0', 0, 16, 0x10000, 0x600000),
    ('app1', 0, 17, 0x610000, 0x600000),
    ('pdfmod', 1, 64, 0xC10000, 0x1E0000),
    ('spiffs', 1, 0x82, 0xDF0000, 0x200000),
    ('coredump', 1, 3, 0xFF0000, 0x10000),
]
PLUS_ROWS = [
    ('nvs', 1, 2, 0x9000, 0x5000),
    ('otadata', 1, 0, 0xE000, 0x2000),
    ('app0', 0, 16, 0x10000, 0x660000),
    ('app1', 0, 17, 0x670000, 0x660000),
    ('spiffs', 1, 0x82, 0xCD0000, 0x320000),
    ('coredump', 1, 3, 0xFF0000, 0x10000),
]
XIP_LAYOUT_KEY = '92cf8e8878b88599f6e4884efe250e91c7893a53bfb8c8c2e96f65b62fd6ce44'

PACK_SPECS = [
    ('pinyin', 'pinyin.dat', 0x000000, 'PYDB', {'total': 349500, 'crc': 0x12345678}),
    ('web', 'web_pack.dat', 0x056000, 'CWP1', {'entries': 6, 'total': 124263, 'schema': 0xDEADBEEFCAFEF00D}),
    ('hyphen', 'hyphen.dat', 0x090000, 'HYPN', {'total': 351756, 'entries': 11}),
    ('i18n', 'i18n_pack.dat', 0x0E6000, 'JILP', {'keys': 1886, 'content': 0x11223344, 'total': 354379}),
    ('emoji', 'emoji.dat', 0x13D000, 'EMJ1', {'ttf': 126512, 'crc': 0xAABBCCDD}),
    ('core', 'cjk_core_3500.dat', 0x15C000, 'CPFZ', {'raw': 971556, 'crc': 0x0BADF00D, 'packed': 642887, 'tier': '3500'}),
]


def partition_binary(rows) -> bytes:
    data = bytearray(b'\xff' * 0x1000)
    for index, (name, kind, subtype, offset, size) in enumerate(rows):
        at = index * 32
        struct.pack_into('<HBBII', data, at, 0x50AA, kind, subtype, offset, size)
        data[at + 12:at + 28] = b'\0' * 16
        data[at + 12:at + 12 + len(name)] = name.encode()
    end = len(rows) * 32
    data[end:end + 2] = b'\xeb\xeb'
    return bytes(data)


def pack_binary(magic: str, fields: dict, size: int) -> bytes:
    body = bytearray(size)
    body[0:4] = magic.encode()
    body[4] = 1
    if magic == 'PYDB':
        struct.pack_into('<II', body, 8, fields['total'], fields['crc'])
    elif magic == 'HYPN':
        struct.pack_into('<III', body, 8, fields['total'], 0, fields['entries'])
    elif magic == 'JILP':
        struct.pack_into('<I', body, 8, fields['keys'])
        struct.pack_into('<I', body, 32, fields['total'])
        struct.pack_into('<I', body, 36, fields['content'])
    elif magic == 'CWP1':
        struct.pack_into('<H', body, 6, fields['entries'])
        struct.pack_into('<I', body, 8, fields['total'])
        struct.pack_into('<Q', body, 18, fields['schema'])
    elif magic == 'EMJ1':
        struct.pack_into('<II', body, 8, fields['ttf'], fields['crc'])
    elif magic == 'CPFZ':
        struct.pack_into('<IIII', body, 8, fields['raw'], fields['crc'], fields['packed'], 0)
        body[20:28] = fields['tier'].encode().ljust(8, b'\0')
    return bytes(body)


def firmware_binary(version: str, project: str = 'cpyos') -> bytes:
    blob = bytearray(4096)
    struct.pack_into('<I', blob, 0x20, 0xABCD5432)
    blob[0x30:0x30 + len(version)] = version.encode()
    blob[0x50:0x50 + len(project)] = project.encode()
    return bytes(blob)


def write_release(directory: pathlib.Path, device: str) -> dict:
    """A minimal but self-consistent release directory for one device."""
    rows = READPICO_ROWS if device == 'readpico' else PLUS_ROWS
    spiffs = next(row[3] for row in rows if row[0] == 'spiffs')
    table_name = 'readpico-partitions.bin' if device == 'readpico' else 'cpyos-plus-0.8.7-e4p-partition-table.bin'
    firmware_name = 'readpico-firmware.bin' if device == 'readpico' else 'cpyos-plus-0.8.7-e4p.bin'
    (directory / table_name).write_bytes(partition_binary(rows))
    (directory / firmware_name).write_bytes(firmware_binary('0.8.7-rp' if device == 'readpico' else '0.8.7-e4p'))
    prefix = '' if device == 'readpico' else 'plus-'
    lines = []
    files = {}
    for _role, name, offset, magic, fields in PACK_SPECS:
        published = prefix + name
        blob = pack_binary(magic, fields, 512)
        (directory / published).write_bytes(blob)
        files[published] = blob
        if device == 'readpico':
            digest = hashlib.sha256(blob).hexdigest()
            lines.append(f'{published} {offset:06x} {len(blob)} {digest} {len(blob)}')
    if device == 'readpico':
        (directory / 'readpico-packs.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8')
        (directory / 'readpico-bootloader.bin').write_bytes(b'\x11' * 64)
        (directory / 'readpico-boot_app0.bin').write_bytes(b'\x33' * 0x2000)
        (directory / 'readpico-pdfmod.bin').write_bytes(b'\x44' * 128)
        manifest = {
            'name': 'CPYOS 0.8.7',
            'version': '0.8.7',
            'builds': [{'chipFamily': 'ESP32-S3', 'parts': [
                {'path': 'readpico-bootloader.bin', 'offset': 0},
                {'path': table_name, 'offset': 0x8000},
                {'path': 'readpico-boot_app0.bin', 'offset': 0xE000},
                # The published shape: one firmware, placed in app0 only. app1 gets the
                # same image because which slot boots is otadata's decision.
                {'path': firmware_name, 'offset': 0x10000},
                {'path': 'readpico-pdfmod.bin', 'offset': 0xC10000},
            ]}],
        }
        (directory / 'manifest-install.json').write_text(json.dumps(manifest), encoding='utf-8')
    else:
        manifest_rows = []
        for role, name, offset, _magic, _fields in PACK_SPECS:
            published = prefix + name
            digest = hashlib.sha256(files[published]).hexdigest()
            manifest_rows.append(f'data\t{role}\t0x{offset:08x}\t0x{spiffs + offset:08x}\t'
                                 f'{len(files[published])}\t{digest}\tbuild/{published}')
        (directory / 'data_manifest_plus.txt').write_text('\n'.join(manifest_rows) + '\n', encoding='utf-8')
    (directory / 'latest.json').write_text(json.dumps({'version': '0.8.7'}), encoding='utf-8')
    return {'table': rows, 'spiffs': spiffs}


def run_node(script: str, payload: dict, testcase: unittest.TestCase,
             with_plan: bool = False) -> dict:
    node = shutil.which('node')
    if node is None:
        testcase.skipTest('node is not installed')
    program = (
        "const payload = JSON.parse(process.argv[1]);\n"
        "(async () => {\n"
        "  const fmt = await import(process.argv[2]);\n"
        + ("  const planjs = await import(process.argv[3]);\n" if with_plan else "")
        + f"{script}\n"
        "})().then((out) => process.stdout.write(JSON.stringify(out)))\n"
        "  .catch((error) => { console.error(error); process.exit(1); });\n"
    )
    argv = [node, '--input-type=module', '-e', program, json.dumps(payload),
            (ROOT / 'site/flash/format.js').as_uri()]
    if with_plan:
        argv.append((ROOT / 'site/flash/plan.js').as_uri())
    result = subprocess.run(argv, check=False, capture_output=True, text=True, cwd=str(ROOT))
    testcase.assertEqual(result.returncode, 0, result.stderr)
    return json.loads(result.stdout)


class ReadPicoPlan(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self.tmp.name)
        write_release(self.dir, 'readpico')
        self.plans = install_plan.write_plans(self.dir, self.dir / 'plans', '0.8.7')
        self.plan = json.loads((self.dir / 'plans' / 'install-plan-readpico.json').read_text())

    def tearDown(self):
        self.tmp.cleanup()

    def test_only_readpico_is_built(self):
        self.assertEqual(set(self.plans), {'readpico'})

    def test_the_readpico_plan_names_the_s3_by_its_real_chip_id(self):
        # esptool-js and the ROM loader both report ESP32-S3 as IMAGE_CHIP_ID 9.
        # 2 is the ESP32-S2, and the page refuses any chip the plan disagrees with.
        self.assertEqual(self.plan['chipId'], 9)
        self.assertEqual(self.plan['chipName'], 'ESP32-S3')

    def test_layout_key_is_the_canonical_hash(self):
        self.assertEqual(self.plan['layoutKey'], XIP_LAYOUT_KEY)
        self.assertEqual([row['name'] for row in self.plan['partitions']][:3], ['nvs', 'otadata', 'app0'])

    def test_parts_cover_boot_table_apps_engine_and_six_packs(self):
        roles = [part['role'] for part in self.plan['parts']]
        self.assertEqual(roles.count('app'), 2)
        self.assertEqual(roles.count('pack'), 6)
        for role in ('bootloader', 'partition-table', 'boot-app0', 'pdf-engine'):
            self.assertIn(role, roles)
        offsets = [part['offset'] for part in self.plan['parts']]
        self.assertEqual(offsets, sorted(offsets))

    def test_pack_addresses_are_partition_offsets_plus_the_spiffs_base(self):
        spiffs = 0xDF0000
        packs = {part['name']: part for part in self.plan['parts'] if part['role'] == 'pack'}
        self.assertEqual(packs['i18n']['offset'], spiffs + 0x0E6000)
        self.assertEqual(packs['core']['offset'], spiffs + 0x15C000)
        for part in packs.values():
            self.assertRegex(part['md5'], r'^[0-9a-f]{32}$')

    def test_every_part_pins_the_md5_the_device_will_report(self):
        for part in self.plan['parts']:
            blob = (self.dir / part['path']).read_bytes()
            self.assertEqual(part['md5'], hashlib.md5(blob).hexdigest(), part['path'])
            self.assertEqual(part['sha256'], hashlib.sha256(blob).hexdigest(), part['path'])

    def test_target_version_comes_from_the_app_description(self):
        self.assertEqual(self.plan['target']['version'], '0.8.7-rp')
        self.assertEqual(self.plan['target']['project'], 'cpyos')
        self.assertEqual(self.plan['upgradeSlots'], [0, 1])

    def test_js_derives_the_same_layout_key_and_the_page_accepts_the_plan(self):
        out = run_node(
            "const plan = payload.plan;\n"
            "return { key: await fmt.layoutKey(plan.partitions), target: plan.target.version };",
            {'plan': self.plan}, self)
        self.assertEqual(out['key'], self.plan['layoutKey'])
        self.assertEqual(out['target'], '0.8.7-rp')
        # The name of this check used to be a claim it never tested: only after
        # validatePlan() runs is the generated file something the installer can use.
        # 0.8.8's generator produced a plan whose two app slots share one file, and the
        # page rejected it as a duplicate path -- every device would have failed to flash.
        accepted = run_node(
            "planjs.validatePlan(payload.plan);\n"
            "return { parts: payload.plan.parts.length };",
            {'plan': self.plan}, self, with_plan=True)
        self.assertEqual(accepted['parts'], len(self.plan['parts']))

    def test_both_app_slots_get_the_released_image(self):
        apps = [part for part in self.plan['parts'] if part['role'] == 'app']
        self.assertEqual([part['path'] for part in apps], ['readpico-firmware.bin'] * 2)
        self.assertEqual([part['offset'] for part in apps], [0x10000, 0x610000])
        self.assertEqual({part['md5'] for part in apps}, {apps[0]['md5']})

    def test_two_different_images_in_the_two_slots_are_refused(self):
        (self.dir / 'readpico-app1.bin').write_bytes(firmware_binary('0.8.7-other'))
        manifest = json.loads((self.dir / 'manifest-install.json').read_text())
        manifest['builds'][0]['parts'].append({'path': 'readpico-app1.bin', 'offset': 0x610000})
        (self.dir / 'manifest-install.json').write_text(json.dumps(manifest), encoding='utf-8')
        with self.assertRaises(SystemExit) as caught:
            install_plan.build_readpico(self.dir, '0.8.7')
        self.assertIn('different firmware', str(caught.exception))

    def test_an_image_larger_than_its_slot_is_refused(self):
        # esptool programs an oversized image without complaint; the device just fails
        # to boot, so the generator has to be the one that says no.
        (self.dir / 'readpico-firmware.bin').write_bytes(
            firmware_binary('0.8.7-rp') + bytes(0x600001 - 4096))
        with self.assertRaises(SystemExit) as caught:
            install_plan.build_readpico(self.dir, '0.8.7')
        self.assertIn('but app slot 0 is', str(caught.exception))

class PlusPlan(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self.tmp.name)
        write_release(self.dir, 'plus')
        # The market's factory image also matches cpyos-plus-*.bin. It sorts
        # before the app, so a glob without the exclusion would describe the
        # plan from the factory prefix instead of the app.
        factory = bytearray(0x10000 + 4096)
        struct.pack_into('<I', factory, 0x10020, 0xABCD5432)
        factory[0x10030:0x10030 + 5] = b'9.9.9'
        (self.dir / 'cpyos-plus-0.8.7-e4p-factory.bin').write_bytes(factory)
        install_plan.write_plans(self.dir, self.dir / 'plans', '0.8.7')
        self.plan = json.loads((self.dir / 'plans' / 'install-plan-plus.json').read_text())

    def tearDown(self):
        self.tmp.cleanup()

    def test_plus_plan_has_no_bootloader_and_two_app_slots(self):
        roles = [part['role'] for part in self.plan['parts']]
        self.assertNotIn('bootloader', roles)
        self.assertEqual(roles.count('app'), 2)
        apps = [part for part in self.plan['parts'] if part['role'] == 'app']
        self.assertEqual([part['offset'] for part in apps], [0x10000, 0x670000])
        self.assertEqual(self.plan['chipId'], 32)
        self.assertEqual(self.plan['target']['version'], '0.8.7-e4p')

    def test_plus_packs_use_the_published_prefixed_names(self):
        packs = [part for part in self.plan['parts'] if part['role'] == 'pack']
        self.assertTrue(all(part['path'].startswith('plus-') for part in packs), [p['path'] for p in packs])

    def test_page_accepts_the_plus_plan_and_ignores_the_factory_asset(self):
        accepted = run_node(
            "planjs.validatePlan(payload.plan);\n"
            "return { parts: payload.plan.parts.length };",
            {'plan': self.plan}, self, with_plan=True)
        self.assertEqual(accepted['parts'], len(self.plan['parts']))
        apps = [part['path'] for part in self.plan['parts'] if part['role'] == 'app']
        self.assertEqual(apps, ['cpyos-plus-0.8.7-e4p.bin'] * 2)


class RealBlobs(unittest.TestCase):
    """Hash the blobs this checkout actually built, when they exist.

    The synthetic fixtures keep CI hermetic; this case is what notices that a
    digest is computed differently for real data (it skips on a clean clone).
    """

    def test_real_pack_md5_matches_the_python_digest(self):
        names = ['pinyin.dat', 'web_pack.dat', 'hyphen.dat', 'i18n_pack.dat',
                 'emoji.dat', 'cjk_core_3500.dat']
        for name in names:
            path = ROOT / 'build' / name
            if not path.is_file():
                self.skipTest(f'{path} is not built in this checkout')
            sha, md5 = install_plan.file_digests(path)
            blob = path.read_bytes()
            self.assertEqual(sha, hashlib.sha256(blob).hexdigest(), name)
            self.assertEqual(md5, hashlib.md5(blob).hexdigest(), name)


class MissingPieces(unittest.TestCase):
    def test_a_release_without_any_device_fails_the_site_build(self):
        # A site whose flasher 404s for every device is a broken site, so an
        # empty release directory must stop the build, not publish an empty page.
        with tempfile.TemporaryDirectory() as tmp:
            directory = pathlib.Path(tmp)
            (directory / 'latest.json').write_text('{"version": "0.8.7"}', encoding='utf-8')
            with self.assertRaises(SystemExit):
                install_plan.write_plans(directory, directory / 'plans', '0.8.7')

    def test_a_pack_list_that_disagrees_with_the_files_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = pathlib.Path(tmp)
            write_release(directory, 'readpico')
            packs = directory / 'readpico-packs.txt'
            lines = packs.read_text(encoding='utf-8').splitlines()
            fields = lines[0].split()
            fields[3] = '0' * 64
            lines[0] = ' '.join(fields)
            packs.write_text('\n'.join(lines) + '\n', encoding='utf-8')
            with self.assertRaises(SystemExit):
                install_plan.build_readpico(directory, '0.8.7')

    def test_a_release_without_a_pack_list_is_refused_not_silently_packless(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = pathlib.Path(tmp)
            write_release(directory, 'readpico')
            (directory / 'readpico-packs.txt').unlink()
            with self.assertRaises(SystemExit):
                install_plan.build_readpico(directory, '0.8.7')

    def test_unknown_pack_assets_stop_the_plan(self):
        self.assertEqual(install_plan.role_for_asset('i18n_pack.dat'), 'i18n')
        self.assertEqual(install_plan.role_for_asset('cjk_core_3500.dat'), 'core')
        with self.assertRaises(SystemExit):
            install_plan.role_for_asset('mystery_pack.dat')


if __name__ == '__main__':
    unittest.main()