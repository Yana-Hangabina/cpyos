#!/usr/bin/env python3
"""Decide whether a new release may ship an OTA path, or only a full install.

This is the machine form of docs/project-management.md section 8. It compares
what actually changed in the *layout* between two releases, because the release
builder cannot: a new tag is allowed to look identical to the last one while the
partition table, the data offsets or the slot sizes silently moved.

    python3 scripts/check_release_compatibility.py \
        --new dist/cpyos/0.8.8 --previous dist/cpyos/0.8.7

Verdicts:
  OTA    every slot offset/size, the spiffs base and every data-pack address
         are unchanged -> manifest-upgrade.json / manifest-app.json are allowed.
  FULL   something moved -> the release must be built with --full-install-only.

Exit status is 1 when a release carries an upgrade manifest while the layout
moved (the exact failure this gate exists to prevent), or when the comparison
inputs cannot be read. Version strings are deliberately ignored: 0.8.2 changed
only the version and 0.8.4/0.8.5 only the packaging, so comparing versions says
nothing about compatibility.
"""
from __future__ import annotations

import argparse
import json
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import install_plan  # noqa: E402

UPGRADE_MANIFESTS = ('manifest-upgrade.json', 'manifest-app.json')


def fail(message: str) -> 'SystemExit':
    raise SystemExit(f'release compatibility: {message}')


def find_table(release_dir: pathlib.Path, device: str) -> pathlib.Path:
    """The partition table belonging to *this* device.

    A release directory for a two-device version holds both tables, and the two layouts
    are unrelated (Read Pico 92cf8e88…, Plus 13efa8c7…), so "find any table in here"
    silently reports the other device's layout and calls it a verdict.
    """
    if device == 'plus':
        candidates = sorted(path for path in release_dir.glob('cpyos-plus*partition-table*.bin')
                            if 'pdf' not in path.name)
        if len(candidates) != 1:
            fail(f'plus: expected one cpyos-plus*partition-table*.bin in {release_dir}, '
                 f'found {[p.name for p in candidates]}')
        return candidates[0]
    manifest = release_dir / 'manifest-install.json'
    if manifest.is_file():
        parts = json.loads(manifest.read_text(encoding='utf-8'))['builds'][0]['parts']
        for part in parts:
            if int(part['offset']) == install_plan.TABLE_ADDRESS:
                path = release_dir / part['path']
                if not path.is_file():
                    fail(f'{manifest.name} names {part["path"]}, which is not in {release_dir}')
                return path
    tables = [path for path in sorted(release_dir.glob('*partition-table*.bin'))
              + sorted(release_dir.glob('*partitions*.bin'))
              if 'pdf' not in path.name and 'plus' not in path.name]
    if len(tables) != 1:
        fail(f'readpico: cannot identify one partition table in {release_dir} '
             f'(found {[p.name for p in tables]})')
    return tables[0]


def describe(release_dir: pathlib.Path, device: str) -> dict:
    if not release_dir.is_dir():
        fail(f'{release_dir} is not a directory')
    table = find_table(release_dir, device)
    rows = install_plan.parse_partition_table(table.read_bytes())
    slots = sorted((row for row in rows if row['type'] == 0), key=lambda row: row['offset'])
    spiffs = next((row for row in rows if row['name'] == 'spiffs'), None)
    if spiffs is None:
        fail(f'{table.name} has no spiffs partition')
    packs = {row['name']: row['address'] for row in
             install_plan.read_pack_listing(release_dir, device, spiffs['offset'])}
    return {
        'device': device,
        'table': table.name,
        'layoutKey': install_plan.layout_key(rows),
        'rows': rows,
        'slots': [(row['offset'], row['size']) for row in slots],
        'spiffs': (spiffs['offset'], spiffs['size']),
        'packs': packs,
    }


def compare(new: dict, previous: dict) -> list[str]:
    reasons: list[str] = []
    if new['layoutKey'] != previous['layoutKey']:
        reasons.append('partition table changed (layout key differs)')
    if new['slots'] != previous['slots']:
        reasons.append(f"app slots moved or resized: {previous['slots']} -> {new['slots']}")
    if new['spiffs'] != previous['spiffs']:
        reasons.append(f"spiffs moved or resized: {previous['spiffs']} -> {new['spiffs']}")
    for role in sorted(set(new['packs']) | set(previous['packs'])):
        before = previous['packs'].get(role)
        after = new['packs'].get(role)
        if before != after:
            reasons.append(f'data pack {role} moved: 0x{before:06x} -> 0x{after:06x}'
                           if before is not None and after is not None else
                           f'data pack {role} is new or gone')
    return reasons


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--new', required=True, help='release directory of the version being published')
    parser.add_argument('--previous', required=True, help='release directory of the last published version')
    parser.add_argument('--device', choices=('readpico', 'plus'), default='readpico')
    parser.add_argument('--quiet', action='store_true')
    args = parser.parse_args(argv)

    new_dir = pathlib.Path(args.new)
    previous_dir = pathlib.Path(args.previous)
    new = describe(new_dir, args.device)
    previous = describe(previous_dir, args.device)
    reasons = compare(new, previous)

    if not args.quiet:
        print(f"previous: {previous_dir} [{args.device}] table={previous['table']} "
              f"layout {previous['layoutKey'][:12]} "
              f"slots {previous['slots']} spiffs {previous['spiffs']}")
        print(f"new:      {new_dir} [{args.device}] table={new['table']} "
              f"layout {new['layoutKey'][:12]} "
              f"slots {new['slots']} spiffs {new['spiffs']}")

    ships_upgrade = [name for name in UPGRADE_MANIFESTS if (new_dir / name).is_file()]

    if not reasons:
        print('verdict: OTA -- layout unchanged; upgrade manifests are allowed')
        return 0

    print('verdict: FULL INSTALL -- ' + '; '.join(reasons))
    print('action: rebuild this release with --full-install-only, or regenerate it '
          'after confirming the migration is intentional')
    if ships_upgrade:
        print('ERROR: this release carries ' + ', '.join(ships_upgrade)
              + ' while the layout moved; an old device would flash at offsets it does not have')
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())