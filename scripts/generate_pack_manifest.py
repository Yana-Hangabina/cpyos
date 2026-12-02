#!/usr/bin/env python3
"""Build the flat data-pack manifest consumed by device OTA.

Input:  a generated data manifest (`build/data_manifest.txt` by default)
Output: `build/readpico-packs.txt` (or `build/<prefix>packs.txt` with --asset-prefix)

One line per blob, in partition order:

    <asset> <partition offset> <size> <sha256> <limit>

`limit` is the next blob's partition offset, or the partition end for the last
one. The device refuses an erase that would run past it, so a corrupt manifest
cannot make the OTA write over the next pack. The OTA updater derives each
asset URL from the release manifest URL; no mirror is baked into this file.

Two targets, one generator
--------------------------
The Metalio Plus publishes its blobs as `plus-<build file>` (0.8.3 shipped both
targets' packs under one name -- same size, different bytes, last upload won), so
it runs this script with `--asset-prefix plus-` and `--manifest
build/data_manifest_plus.txt`:

    python3 scripts/generate_pack_manifest.py \\
        --manifest build/data_manifest_plus.txt --asset-prefix plus- --out build/plus-packs.txt

The asset name must be what the bundle actually carries, which is
`plus_release_bundle.published_name(...)`; scripts/tests/test_plus_packs_manifest.py
asserts the two agree. Read Pico keeps the plain names and the plain manifest, so
its behaviour is unchanged.

Usage:
  python3 scripts/generate_pack_manifest.py [--repo DIR] [--manifest FILE]
      [--asset-prefix PREFIX] [--out FILE] [--check]
"""

from __future__ import annotations

import argparse
import hashlib
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

# The name a device asks for is the file name the bundle actually copies.  The core
# carrier is built per tier (cjk_core_3500.dat / cjk_core_8105.dat); an alias here while
# the bundle shipped the tiered file made every device fetch a name that does not exist,
# which the updater silently skips because data packs are optional.  Roles are still
# validated so a renamed role cannot slip in unnoticed.
ASSET_ROLES = ('pinyin', 'web', 'hyphen', 'i18n', 'emoji', 'core')

# Erase granularity of the data partition. A pack whose size ends mid-sector still erases
# to the next boundary, so the reserved bytes have to be checked against the *erased*
# range, not the written one -- the same rounding
# src/network/PartitionPackPlan.h applies on the device.
SECTOR_BYTES = 4096


def fail(message: str) -> None:
    print(f'error: {message}', file=sys.stderr)
    raise SystemExit(1)


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b''):
            digest.update(chunk)
    return digest.hexdigest()


def erase_end(offset: int, size: int) -> int:
    return offset + ((size + SECTOR_BYTES - 1) & ~(SECTOR_BYTES - 1))


def published_asset(build_name: str, asset_prefix: str) -> str:
    """The asset name, prefixed exactly once.

    Two manifests reach this function: the build one (bare names, `build/i18n_pack.dat`) and
    the bundler's published one (already `build/plus-i18n_pack.dat`). Prefixing the second
    again names assets nobody published, and a device reports that only as "download failed"
    per pack -- which is why the prefix rule lives here instead of in each caller.
    """
    name = Path(build_name).name
    if asset_prefix and name.startswith(asset_prefix):
        return name
    return asset_prefix + name


def render(repo: Path, manifest: Path | None = None, asset_prefix: str = '') -> str:
    """The pack list for `manifest` (default build/data_manifest.txt) with optional prefix."""
    manifest = manifest or (repo / 'build' / 'data_manifest.txt')
    manifest = Path(manifest)
    if not manifest.is_file():
        fail(f'no {manifest}; run scripts/generate_data_manifest.py first')
    partition_size = None
    reserved = None
    rows = []
    for line in manifest.read_text(encoding='utf-8').splitlines():
        if not line or line.startswith('#'):
            continue
        fields = line.split('\t')
        if fields[0] == 'partition' and fields[1] == 'spiffs':
            partition_size = int(fields[3], 0)
        elif fields[0] == 'reserved':
            # <offset> <bytes> <explanation>: the factory bytes no tool may write.
            reserved = (int(fields[1], 0), int(fields[2], 0))
        elif fields[0] == 'data' and len(fields) == 7:
            _kind, name, offset, _address, size, digest, relative = fields
            blob = repo / relative
            if not blob.is_file():
                fail(f'{relative} is missing')
            if blob.stat().st_size != int(size) or sha256_file(blob) != digest:
                fail(f'{relative} no longer matches {manifest.name}')
            if name not in ASSET_ROLES:
                fail(f'unknown data pack role {name!r}')
            rows.append({
                'asset': published_asset(Path(relative).name, asset_prefix),
                'offset': int(offset, 0),
                'size': int(size, 0),
                'sha256': digest,
            })
    if partition_size is None:
        fail(f'{manifest.name} has no spiffs partition row')
    if not rows:
        fail(f'{manifest.name} has no data rows')
    rows.sort(key=lambda row: row['offset'])
    lines = ['# CPYOS data packs v1', '# asset offset size sha256 limit']
    for index, row in enumerate(rows):
        limit = rows[index + 1]['offset'] if index + 1 < len(rows) else partition_size
        if row['offset'] + row['size'] > partition_size or limit < row['offset'] + row['size']:
            fail(f'{row["asset"]} does not fit before its limit')
        if reserved is not None:
            hole, hole_bytes = reserved
            end = erase_end(row['offset'], row['size'])
            if row['offset'] < hole + hole_bytes and end > hole:
                # The device refuses this pack, so shipping it would cost the user a
                # download and leave the feature silently missing. Refuse at build time.
                fail(f'{row["asset"]} erases 0x{row["offset"]:06x}..0x{end:06x}, which covers '
                     f'the {hole_bytes} reserved factory bytes at 0x{hole:06x}')
        lines.append(
            f'{row["asset"]} 0x{row["offset"]:06x} {row["size"]} {row["sha256"]} 0x{limit:06x}'
        )
    return '\n'.join(lines) + '\n'


def default_output(repo: Path, asset_prefix: str) -> Path:
    name = f'{asset_prefix}packs.txt' if asset_prefix else 'readpico-packs.txt'
    return repo / 'build' / name


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--repo', default=str(Path(__file__).resolve().parent.parent))
    parser.add_argument('--manifest', help='default: build/data_manifest.txt')
    parser.add_argument('--asset-prefix', default='',
                        help='prepended to every asset name (the Plus publishes plus-<file>)')
    parser.add_argument('--out', help='default: build/readpico-packs.txt, or build/<prefix>packs.txt')
    parser.add_argument('--check', action='store_true', help='only verify the output is current')
    args = parser.parse_args()
    repo = Path(args.repo)
    text = render(repo, args.manifest, args.asset_prefix)
    out = Path(args.out) if args.out else default_output(repo, args.asset_prefix)
    if args.check:
        if not out.is_file() or out.read_text(encoding='utf-8') != text:
            fail(f'{out} is stale; re-run without --check')
        print(f'{out} is current')
        return
    os.makedirs(out.parent, exist_ok=True)
    out.write_text(text, encoding='utf-8')
    print(f'{out}: {len(text.splitlines()) - 2} pack(s)')


if __name__ == '__main__':
    main()