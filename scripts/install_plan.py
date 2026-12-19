#!/usr/bin/env python3
"""Build the browser installer's install plans from release assets.

The page does not decide where bytes go: it reads one plan per device, generated
here from the same artifacts the release ships (partition table binary, app
images, data manifest, SHA256SUMS). That keeps a single source of truth for
offsets and digests, and it is why a schema mistake fails the site build instead
of producing a page that flashes the wrong address.

Layout key: sha256 of the canonical partition list (name/type/subtype/offset/
size, sorted by offset) as compact JSON. site/flash/format.js hashes the exact
same string, so a device's live table can be compared with the plan without
shipping the table itself.

The pack header fields mirror site/flash/format.js parsePackHeader(); the two
implementations are checked against each other by
scripts/tests/test_install_plan.py (Node reads the same fixtures).

    python3 scripts/install_plan.py --release-dir dist/cpyos/0.8.7 --out /tmp/plans
"""
from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import struct
import sys

FLASH_BYTES = 0x1000000
TABLE_ADDRESS = 0x8000
BOOT_APP0_ADDRESS = 0xE000
APP_DESC_MAGIC = 0xABCD5432

DEVICES = {
    'readpico': {'deviceName': '小纸 Pico', 'chipId': 9, 'chipName': 'ESP32-S3'},
    'plus': {'deviceName': 'Metalio E-INK4 Plus', 'chipId': 32, 'chipName': 'ESP32-S31'},
}


def fail(message: str) -> None:
    raise SystemExit(f'install plan: {message}')


def file_digests(path: pathlib.Path) -> tuple[str, str]:
    """(sha256, md5) in one read.

    MD5 is not a security choice here: the stub's flash_md5sum returns MD5 for a
    region, so pinning the file's MD5 lets an upgrade skip byte-identical regions
    without transferring them (and catches a newer PDF engine in the release).
    """
    sha = hashlib.sha256()
    md5 = hashlib.md5()
    with path.open('rb') as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b''):
            sha.update(chunk)
            md5.update(chunk)
    return sha.hexdigest(), md5.hexdigest()


def parse_partition_table(data: bytes) -> list[dict]:
    if len(data) < 32 * 4:
        fail('partition table is truncated')
    rows: list[dict] = []
    for at in range(0, min(len(data), 0xC00), 32):
        magic = struct.unpack_from('<H', data, at)[0]
        if magic == 0xEBEB:
            break
        if magic != 0x50AA:
            fail(f'partition table entry {len(rows) + 1} has magic 0x{magic:04x}')
        offset, size = struct.unpack_from('<II', data, at + 4)
        raw = data[at + 12:at + 28]
        name = raw.split(b'\0', 1)[0].split(b'\xff', 1)[0].decode('ascii', 'replace')
        if not name or size == 0:
            fail(f'partition table entry {len(rows) + 1} is unnamed or empty')
        rows.append({'name': name, 'type': data[at + 2], 'subtype': data[at + 3],
                     'offset': offset, 'size': size})
    if len(rows) < 4:
        fail('partition table has too few entries')
    for before, after in zip(rows, rows[1:]):
        if after['offset'] <= before['offset']:
            fail('partition table is not sorted by offset')
    return rows


def canonical_layout(rows: list[dict]) -> list[list]:
    return [[row['name'], row['type'], row['subtype'], row['offset'], row['size']]
            for row in sorted(rows, key=lambda row: row['offset'])]


def layout_key(rows: list[dict]) -> str:
    text = json.dumps(canonical_layout(rows), separators=(',', ':'))
    return hashlib.sha256(text.encode('utf-8')).hexdigest()


def app_description(blob: bytes) -> dict:
    if len(blob) < 0x20 + 80:
        fail('firmware image is too small to hold esp_app_desc')
    magic = struct.unpack_from('<I', blob, 0x20)[0]
    if magic != APP_DESC_MAGIC:
        fail(f'firmware has no esp_app_desc (magic 0x{magic:08x})')

    def text(at: int, count: int) -> str:
        raw = blob[at:at + count].split(b'\0', 1)[0]
        return raw.decode('ascii', 'replace')

    return {'version': text(0x30, 32), 'project': text(0x50, 32)}


def read_sums(release_dir: pathlib.Path) -> dict[str, str]:
    sums = release_dir / 'SHA256SUMS'
    result: dict[str, str] = {}
    if not sums.is_file():
        return result
    for line in sums.read_text(encoding='utf-8').splitlines():
        fields = line.split()
        if len(fields) == 2:
            result[fields[1].lstrip('*')] = fields[0]
    return result


def read_data_rows(manifest: pathlib.Path) -> list[dict]:
    rows = []
    for line in manifest.read_text(encoding='utf-8').splitlines():
        if not line.startswith('data\t'):
            continue
        fields = line.split('\t')
        if len(fields) != 7:
            fail(f'malformed data manifest row: {line!r}')
        rows.append({'name': fields[1], 'address': int(fields[3], 0),
                     'size': int(fields[4]), 'sha256': fields[5],
                     'file': pathlib.Path(fields[6]).name})
    return rows


PACK_ROLES = (('pinyin', 'pinyin'), ('web_pack', 'web'), ('hyphen', 'hyphen'),
              ('i18n_pack', 'i18n'), ('emoji', 'emoji'), ('cjk_core', 'core'))


def role_for_asset(name: str) -> str:
    for prefix, role in PACK_ROLES:
        if name.startswith(prefix):
            return role
    fail(f'unknown data pack asset {name!r}; add it to PACK_ROLES in scripts/install_plan.py')


def read_pack_listing(release_dir: pathlib.Path, device: str, spiffs_base: int) -> list[dict]:
    """Packs a release ships, with absolute flash addresses.

    Read Pico publishes readpico-packs.txt (5 columns, partition-relative offset);
    Plus ships data_manifest_plus.txt (7 columns, absolute address). Both are read
    here so the plan never restates an offset that another generator owns.
    """
    plus_manifest = release_dir / 'data_manifest_plus.txt'
    if device == 'plus' and plus_manifest.is_file():
        return read_data_rows(plus_manifest)
    packs_text = release_dir / 'readpico-packs.txt'
    rows = []
    if packs_text.is_file():
        for line in packs_text.read_text(encoding='utf-8').splitlines():
            if not line or line.startswith('#'):
                continue
            fields = line.split()
            if len(fields) != 5:
                fail(f'readpico-packs.txt has a malformed line: {line!r}')
            name, offset, size, digest = fields[0], int(fields[1], 16), int(fields[2]), fields[3]
            rows.append({'name': role_for_asset(name), 'address': spiffs_base + offset,
                         'size': size, 'sha256': digest, 'file': name})
        if rows:
            return rows
    local = release_dir / 'data_manifest.txt'
    if local.is_file():
        return read_data_rows(local)
    fail(f'{device}: no readpico-packs.txt / data_manifest*.txt in the release directory; '
         'a plan without packs would silently skip every data blob')


class MissingDevice(Exception):
    """This release does not ship this device; a plan for it is simply absent."""


class Builder:
    def __init__(self, release_dir: pathlib.Path, version: str):
        self.release_dir = release_dir
        self.version = version
        self.sums = read_sums(release_dir)
        self.parts: list[dict] = []

    def part(self, role: str, path: pathlib.Path, offset: int, expect_sha256: str | None = None, **extra) -> dict:
        if not path.is_file():
            fail(f'{path.name} is missing from the release directory')
        size = path.stat().st_size
        sha, md5 = file_digests(path)
        if expect_sha256 is not None and expect_sha256 != sha:
            fail(f'{path.name} hashes to {sha[:12]}… but the pack list says {expect_sha256[:12]}…')
        if path.name in self.sums and self.sums[path.name] != sha:
            fail(f'{path.name} does not match SHA256SUMS')
        part = {'role': role, 'path': path.name, 'offset': offset, 'size': size,
                'sha256': sha, 'md5': md5, **extra}
        self.parts.append(part)
        return part

    def pack_part(self, row: dict) -> dict:
        path = self.release_dir / row['file']
        if not path.is_file():
            fail(f'data pack {row["file"]} is missing from the release directory')
        if path.stat().st_size != row['size']:
            fail(f'{row["file"]} is {path.stat().st_size} B but the pack list says {row["size"]} B')
        return self.part('pack', path, row['address'], name=row['name'],
                         expect_sha256=row['sha256'])


def spiffs_base(rows: list[dict]) -> int:
    for row in rows:
        if row['name'] == 'spiffs':
            return row['offset']
    fail('partition table has no spiffs partition')


def build_plan(device: str, release_dir: pathlib.Path, version: str,
               table_path: pathlib.Path, firmware_paths: dict[int, pathlib.Path],
               pack_rows: list[dict], bootloader: pathlib.Path | None = None,
               boot_app0: pathlib.Path | None = None) -> dict:
    table = table_path.read_bytes()
    rows = parse_partition_table(table)
    apps = [row for row in rows if row['type'] == 0]
    if len(apps) != len(firmware_paths):
        fail(f'{device}: table has {len(apps)} app slots but {len(firmware_paths)} images were given')
    slots = [{'index': index, 'offset': row['offset']} for index, row in enumerate(sorted(apps, key=lambda r: r['offset']))]
    by_name = {row['name']: row for row in rows}
    for required in ('nvs', 'otadata', 'spiffs'):
        if required not in by_name:
            fail(f'{device}: partition table has no {required}')
    if by_name['coredump']['offset'] + by_name['coredump']['size'] != FLASH_BYTES:
        fail(f'{device}: coredump does not end at 16 MB')

    target = app_description(firmware_paths[0].read_bytes())
    builder = Builder(release_dir, version)
    if bootloader is not None:
        builder.part('bootloader', bootloader, 0)
    builder.part('partition-table', table_path, TABLE_ADDRESS)
    if boot_app0 is not None:
        builder.part('boot-app0', boot_app0, BOOT_APP0_ADDRESS)
    for index, row in enumerate(sorted(apps, key=lambda r: r['offset'])):
        builder.part('app', firmware_paths[index], row['offset'], slot=index)
    if 'pdfmod' in by_name:
        engine = release_dir / 'readpico-pdfmod.bin'
        if engine.is_file():
            builder.part('pdf-engine', engine, by_name['pdfmod']['offset'])
    roles = {row['name'] for row in pack_rows}
    missing = [role for _prefix, role in PACK_ROLES if role not in roles]
    if missing:
        fail(f'{device}: the release carries no {", ".join(missing)} data pack; a plan without it '
             'would leave that blob stale on the device')
    for row in pack_rows:
        builder.pack_part(row)

    plan = {
        'schema': 1,
        'device': device,
        **DEVICES[device],
        'flashBytes': FLASH_BYTES,
        'version': version,
        'target': target,
        'tableAddress': TABLE_ADDRESS,
        'otadataAddress': by_name['otadata']['offset'],
        'nvs': {'offset': by_name['nvs']['offset'], 'size': by_name['nvs']['size']},
        'partitions': rows,
        'layoutKey': layout_key(rows),
        'slots': slots,
        'upgradeSlots': [slot['index'] for slot in slots],
        'parts': sorted(builder.parts, key=lambda part: part['offset']),
    }
    # Same hard rule the page applies: nothing may point outside the chip.
    for part in plan['parts']:
        if part['offset'] + part['size'] > FLASH_BYTES:
            fail(f'{part["path"]} does not fit in 16 MB')
    # And nothing may overflow the partition it is aimed at: an app image larger than
    # its slot would be programmed happily by esptool and fail to boot.
    slot_rows = sorted((row for row in rows if row['type'] == 0), key=lambda row: row['offset'])
    for part in plan['parts']:
        if part['role'] != 'app':
            continue
        row = slot_rows[part['slot']]
        if part['offset'] != row['offset']:
            fail(f'app part {part["path"]} is placed at 0x{part["offset"]:06x}, '
                 f'not the slot {part["slot"]} offset 0x{row["offset"]:06x}')
        if part['size'] > row['size']:
            fail(f'{part["path"]} is {part["size"]} B but app slot {part["slot"]} '
                 f'is {row["size"]} B')
    return plan


def build_readpico(release_dir: pathlib.Path, version: str, manifest_name: str = 'manifest-install.json') -> dict:
    manifest_path = release_dir / manifest_name
    if not manifest_path.is_file():
        raise MissingDevice(f'no {manifest_name} in the release directory')
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    parts = manifest.get('builds', [{}])[0].get('parts', [])
    by_offset = {int(part['offset']): part['path'] for part in parts}
    table_name = by_offset.get(TABLE_ADDRESS)
    if table_name is None:
        fail(f'{manifest_name} does not place a partition table at 0x8000')
    boot_name = by_offset.get(0)
    boot_app0_name = by_offset.get(BOOT_APP0_ADDRESS)
    if boot_name is None or boot_app0_name is None:
        fail(f'{manifest_name} is missing the bootloader or boot_app0 segment')
    table_path = release_dir / table_name
    rows = parse_partition_table(table_path.read_bytes())
    apps = sorted((row for row in rows if row['type'] == 0), key=lambda row: row['offset'])
    # A release publishes **one** firmware image and places it in app0 only
    # (manifest-install.json of every CPYOS release so far does exactly that). The
    # plan deliberately lists it for both slots: which slot boots is decided by
    # otadata, and writing only app0 is a silent no-op on a device whose active slot
    # is app1 -- esptool still prints "Hash of data verified.". AGENTS states the
    # same rule for manual flashing: two slots, same image.
    published = {name for name in (by_offset.get(row['offset']) for row in apps) if name}
    if not published:
        fail(f'{manifest_name} places firmware in no app slot at all')
    if len(published) > 1:
        fail(f'{manifest_name} places different firmware in different app slots '
             f'({", ".join(sorted(published))}); the plan cannot pick one')
    image = published.pop()
    firmware_paths: dict[int, pathlib.Path] = {}
    for index, row in enumerate(apps):
        firmware_paths[index] = release_dir / (by_offset.get(row['offset']) or image)
    return build_plan('readpico', release_dir, version, table_path, firmware_paths,
                      read_pack_listing(release_dir, 'readpico', spiffs_base(rows)),
                      bootloader=release_dir / boot_name,
                      boot_app0=release_dir / boot_app0_name)


def build_plus(release_dir: pathlib.Path, version: str) -> dict:
    table = next((path for path in release_dir.glob('cpyos-plus-*-partition-table.bin')), None)
    firmware = next((path for path in release_dir.glob('cpyos-plus-*.bin')
                     if 'partition-table' not in path.name and 'pdf' not in path.name
                     and 'factory' not in path.name), None)
    if table is None and firmware is None:
        raise MissingDevice('no E-INK4 Plus firmware in the release directory')
    if table is None:
        fail('cpyos-plus firmware is published without its partition table')
    if firmware is None:
        fail('cpyos-plus partition table is published without firmware')
    rows = parse_partition_table(table.read_bytes())
    apps = sorted((row for row in rows if row['type'] == 0), key=lambda row: row['offset'])
    firmware_paths = {index: firmware for index in range(len(apps))}
    # Plus publishes its packs with a plus- prefix (0.8.3 asset collision);
    # data_manifest_plus.txt already names the published files.
    return build_plan('plus', release_dir, version, table, firmware_paths,
                      read_pack_listing(release_dir, 'plus', spiffs_base(rows)))


def write_plans(release_dir: pathlib.Path, out_dir: pathlib.Path, version: str) -> dict[str, pathlib.Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    written: dict[str, pathlib.Path] = {}
    for device, build in (('readpico', build_readpico), ('plus', build_plus)):
        try:
            plan = build(release_dir, version)
        except MissingDevice as error:
            # A release without one device is normal (single-device releases).
            print(f'  no {device} install plan: {error}')
            continue
        try:
            from release_descriptor import DescriptorError, build_descriptor
            plan['releaseDescriptor'] = build_descriptor(release_dir, device, version, 'factory')
        except DescriptorError as error:
            # An app-only or partial release has no full-install descriptor; the plan
            # itself remains valid and the page keeps its existing validation.
            print(f'  {device} release descriptor not attached: {error}')
        target = out_dir / f'install-plan-{device}.json'
        target.write_text(json.dumps(plan, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
        print(f'  {device} install plan: {target.name} '
              f'({len(plan["parts"])} parts, layout {plan["layoutKey"][:12]}, '
              f'target {plan["target"]["version"]})')
        written[device] = target
    if not written:
        fail('no install plan could be built from this release directory')
    return written


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--release-dir', required=True)
    parser.add_argument('--out', required=True)
    parser.add_argument('--version', default=None, help='default: latest.json version')
    args = parser.parse_args(argv)
    release = pathlib.Path(args.release_dir)
    version = args.version
    if version is None:
        latest = release / 'latest.json'
        if not latest.is_file():
            fail('no latest.json; pass --version')
        version = json.loads(latest.read_text(encoding='utf-8')).get('version')
    if not version:
        fail('cannot determine the release version')
    write_plans(release, pathlib.Path(args.out), version)
    return 0


if __name__ == '__main__':
    sys.exit(main())