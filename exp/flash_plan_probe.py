#!/usr/bin/env python3
"""Hardware probe for the web flasher's install plan: read, and optionally write.

The browser path cannot be driven from a shell (Web Serial needs a human click),
so this tool verifies the part that can be: it reads the live partition table,
otadata, both app descriptions and byte-compares the data packs and PDF engine
against the plan, then runs the *shipped* site/flash/plan.js decide() over those
facts. By default nothing is written.

With --write it programs exactly the regions that same decide() asked for, which
is the strongest available evidence that the page will write the right bytes: the
plan, the parser and the decision are the shipped modules, not a reimplementation.
It refuses to run unless --confirm names the computed action, requires --backup so
the table, otadata and both app slots are read out first (this board has no BOOT or
RESET button, so a bad write must be recoverable from what the host kept), refuses any
region that covers the factory bytes at spiffs+0x80000, never writes the bootloader,
partition table or otadata during an upgrade, and never erases the chip. Afterwards it
re-reads the device, requires every region to match and both slots to carry the plan's
own version string, then watches one cold boot.

    python3 exp/flash_plan_probe.py --plan /tmp/plans/install-plan-readpico.json \
        --release dist/cpyos/0.8.8 [--port /dev/cu.usbmodem101] [--dry-run] \
        [--write --confirm upgrade --backup device/pre-0.8.8-readpico]

Exit status: 0 when the device was read and decide() returned a non-blocked action
whose layout matches the plan (with --write: and the device converged onto the
release); 1 otherwise.
"""
from __future__ import annotations

import argparse
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]
PENV = pathlib.Path.home() / '.platformio' / 'penv' / 'bin' / 'python'


def esptool(port: str, baud: int, *args: str) -> subprocess.CompletedProcess:
    command = [str(PENV), '-m', 'esptool', '--chip', 'auto', '--port', port,
               '--baud', str(baud), '--before', 'default_reset', '--after', 'hard_reset', *args]
    return subprocess.run(command, capture_output=True, text=True)


def discover_port(explicit: str | None) -> str:
    if explicit:
        return explicit
    ports = sorted(pathlib.Path('/dev').glob('cu.usbmodem*'))
    if len(ports) != 1:
        raise SystemExit(f'expected exactly one /dev/cu.usbmodem* port, found {[p.name for p in ports]}')
    return str(ports[0])


def read_region(port: str, baud: int, address: int, size: int, label: str) -> bytes:
    with tempfile.TemporaryDirectory() as tmp:
        out = pathlib.Path(tmp) / 'region.bin'
        result = esptool(port, baud, 'read-flash', hex(address), str(size), str(out))
        if result.returncode != 0 or not out.is_file() or out.stat().st_size != size:
            tail = (result.stderr or result.stdout).strip().splitlines()
            raise SystemExit(f'{label}: cannot read {size} B at 0x{address:06x}: {tail[-1] if tail else "unknown"}')
        return out.read_bytes()


def bytes_equal(port: str, baud: int, address: int, blob: pathlib.Path) -> bool:
    result = esptool(port, baud, 'verify-flash', hex(address), str(blob))
    return result.returncode == 0


def decide_from_device(plan, release, port, baud):
    """Read the live device and run the *shipped* decide() over what it says."""
    table = read_region(port, baud, plan['tableAddress'], 0x1000, '分区表')
    otadata = read_region(port, baud, plan['otadataAddress'], 0x2000, '启动记录')
    descs = {}
    for slot in plan['slots']:
        descs[str(slot['index'])] = read_region(
            port, baud, slot['offset'] + 0x20, 96, f'应用槽 {slot["index"]}').hex()

    probes = [part for part in plan['parts'] if part['role'] in ('pack', 'pdf-engine')]
    hashes = {}
    for part in probes:
        blob = release / part['path']
        if not blob.is_file():
            raise SystemExit(f'{blob} is missing; the plan was built for another directory')
        equal = bytes_equal(port, baud, part['offset'], blob)
        hashes[part['path']] = {'md5': part['md5'] if equal else '0' * 32, 'matches': equal}
        print(f'  {"same" if equal else "DIFF"}  {part["role"]:10s} {part["path"]}')

    payload = {
        'plan': plan,
        'table': table.hex(),
        'otadata': otadata.hex(),
        'descs': descs,
        'hashes': hashes,
        'chip': {'id': 2, 'name': 'ESP32-S3', 'flashBytes': plan['flashBytes']},
    }
    script = '''
import { validatePlan, decide, actionLabel } from %(plan_js)s;
import { layoutKey, parseAppDesc, parseOtaData, parsePartitionTable } from %(format_js)s;
const payload = JSON.parse(process.argv[1]);
const bytes = (hex) => Uint8Array.from(Buffer.from(hex, 'hex'));
const plan = validatePlan(payload.plan);
const rows = parsePartitionTable(bytes(payload.table));
const state = {
  chip: payload.chip,
  security: { secureBoot: false, encrypted: false },
  errors: [],
  table: rows,
  layoutKey: await layoutKey(rows),
  otadata: parseOtaData(bytes(payload.otadata)),
  slots: plan.slots.map((slot) => ({ index: slot.index, desc: parseAppDesc(bytes(payload.descs[String(slot.index)])) })),
  hashes: payload.hashes,
};
const decision = decide(plan, state);
console.log(JSON.stringify({
  layoutMatches: state.layoutKey === plan.layoutKey,
  layoutKey: state.layoutKey,
  activeSlot: state.otadata.activeSlot,
  pending: state.otadata.pending,
  versions: state.slots.map((slot) => [slot.index, slot.desc.valid ? slot.desc.version : null]),
  action: decision.action,
  reason: decision.reason,
  slots: decision.slots,
  parts: decision.parts.map((part) => [part.role, part.slot ?? part.name ?? null, part.offset, part.path, part.size]),
  diff: decision.diff,
  warnings: decision.warnings,
  label: actionLabel(decision, plan),
}, null, 2));
''' % {
        'plan_js': json.dumps((ROOT / 'site' / 'flash' / 'plan.js').as_uri()),
        'format_js': json.dumps((ROOT / 'site' / 'flash' / 'format.js').as_uri()),
    }
    node = shutil.which('node')
    if node is None:
        raise SystemExit('node is required to run the shipped decision module')
    result = subprocess.run([node, '--input-type=module', '-e', script, json.dumps(payload)],
                            capture_output=True, text=True, cwd=str(ROOT))
    if result.returncode != 0:
        raise SystemExit(f'decision module failed: {result.stderr[-2000:]}')
    return json.loads(result.stdout)


def reserved_window(plan):
    """The 12 factory bytes at spiffs+0x80000 (AGENTS section: never overwrite)."""
    spiffs = next((row for row in plan['partitions'] if row['name'] == 'spiffs'), None)
    if spiffs is None:
        raise SystemExit('plan has no spiffs partition; refusing to write blind')
    start = spiffs['offset'] + 0x80000
    return start, start + 12


def assert_writable(plan, parts, action):
    """Every red line the browser session also enforces, checked before any write."""
    low, high = reserved_window(plan)
    forbidden = {'bootloader': '引导', 'partition-table': '分区表', 'boot-app0': 'otadata'}
    for part in parts:
        start, end = part['offset'], part['offset'] + part['size']
        if not (end <= low or start >= high):
            raise SystemExit(f'refusing to write {part["path"]}: 0x{start:06x}..0x{end:06x} '
                             f'covers the factory bytes at 0x{low:06x}')
        if part['role'] in ('pack', 'pdf-engine') and start % 0x1000:
            raise SystemExit(f'{part["path"]} starts at 0x{start:06x}, not sector-aligned')
        if action == 'upgrade' and part['role'] in forbidden:
            raise SystemExit(f'upgrade must not write {forbidden[part["role"]]} ({part["path"]})')


def write_plan(release, parts, port, baud):
    """One esptool invocation: it reads every image back and compares after programming."""
    args = ['write-flash']
    for part in parts:
        blob = release / part['path']
        if not blob.is_file():
            raise SystemExit(f'{blob} is missing; the plan was built for another directory')
        args += [hex(part['offset']), str(blob)]
    print(f'writing {len(parts)} region(s): ' + ', '.join(f'{part["role"]}@{hex(part["offset"])}' for part in parts))
    command = [str(PENV), '-m', 'esptool', '--chip', 'auto', '--port', port, '--baud', str(baud),
               '--before', 'default_reset', '--after', 'hard_reset', *args]
    done = subprocess.run(command, capture_output=True, text=True)
    sys.stdout.write('\n'.join(done.stdout.splitlines()[-14:]) + '\n')
    if done.returncode != 0:
        sys.stderr.write((done.stderr or '')[-2000:] + '\n')
        raise SystemExit('esptool write failed; nothing further was written')
    # esptool prints this once per region it programmed and read back. Fewer lines
    # than regions means a region went unverified, which is not a pass.
    verified = done.stdout.count('Hash of data verified')
    if verified < len(parts):
        raise SystemExit(f'esptool verified {verified} of {len(parts)} regions')
    return done


# Markers that prove the boot is healthy. Lines matching DENY are never printed:
# the boot log carries network configuration, and this tool's output gets pasted into
# issue reports and shared logs.
BOOT_MARKERS = ('Starting CrossPoint', 'version', 'pack:', '[BOOT]', '[CORE]', '[SFP]',
                'unusable', 'language', 'HEAPINFO', '[ERR]', 'fault', 'reboot', 'boot:')
DENY_MARKERS = ('ssid', 'password', 'pass=', 'loginpass', 'cookie', 'sid=', 'token')


def boot_check(port: str, want_version: str, seconds: int = 25) -> dict:
    """Read the boot banner once and report what the device says about itself."""
    sys.path.insert(0, str(ROOT / 'exp'))
    from serial_port import open_serial  # two-step open: plain serial.Serial wedges the port
    handle = open_serial(port, baud=115200, timeout=0.2)
    buf = bytearray()
    deadline = time.time() + seconds
    try:
        while time.time() < deadline:
            line = handle.readline()
            if line:
                buf += line
                if want_version.encode() in buf and b'pack:' in buf:
                    break
    finally:
        handle.close()
    text = buf.decode('utf-8', 'replace')
    lines = [l for l in text.splitlines()
             if any(m in l for m in BOOT_MARKERS) and not any(d in l.lower() for d in DENY_MARKERS)]
    return {
        'version_seen': want_version in text,
        'pack_unusable': 'unusable' in text,
        'errors': [l for l in lines if '[ERR]' in l or 'fault' in l.lower()],
        'lines': lines[:22],
    }


def back_up(plan, port, baud, directory: pathlib.Path) -> list[str]:
    """Read the regions about to be touched before touching them.

    ports/metalio_plus/scripts/flash_metalio_plus.py refuses to write without a full backup
    for the same reason: this board has no BOOT or RESET button, so a write that goes wrong
    has to be recoverable from what the host kept. Read Pico's bootloader and partition table
    are not rewritten by an upgrade, so the app slots plus table and otadata are the whole
    blast radius.
    """
    directory.mkdir(parents=True, exist_ok=True)
    saved = []
    sizes = {row['offset']: row['size'] for row in plan['partitions'] if row['type'] == 0}
    regions = [(plan['tableAddress'], 0x1000, 'partitions'), (plan['otadataAddress'], 0x2000, 'otadata')]
    regions += [(slot['offset'], sizes[slot['offset']], f'app{slot["index"]}') for slot in plan['slots']]
    for address, size, label in regions:
        blob = read_region(port, baud, address, size, label)
        target = directory / f'{label}_{address:06x}.bin'
        target.write_bytes(blob)
        saved.append(f'{target.name} {len(blob)} B')
    return saved


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plan', required=True)
    parser.add_argument('--release', required=True, help='directory the plan paths are relative to')
    parser.add_argument('--port', default=None)
    parser.add_argument('--baud', type=int, default=460800)
    parser.add_argument('--write', action='store_true',
                        help='write the regions decide() asked for (requires --confirm)')
    parser.add_argument('--confirm', choices=('upgrade', 'install'),
                        help='the action this run is authorised to perform')
    parser.add_argument('--dry-run', action='store_true', help='with --write: print the plan, write nothing')
    parser.add_argument('--boot-seconds', type=int, default=25,
                        help='how long to watch the boot banner after writing (0 skips the boot check)')
    parser.add_argument('--backup', default=None,
                        help='with --write: read the partition table, otadata and both app '
                             'slots into this directory first (required for a real write)')
    args = parser.parse_args(argv)

    plan = json.loads(pathlib.Path(args.plan).read_text(encoding='utf-8'))
    release = pathlib.Path(args.release)
    port = discover_port(args.port)
    print(f'port {port} · plan {plan["device"]} target {plan["target"]["version"]}')

    verdict = decide_from_device(plan, release, port, args.baud)
    print(json.dumps(verdict, ensure_ascii=False, indent=2))
    ok = verdict['layoutMatches'] and verdict['action'] != 'blocked'
    if not args.write:
        print('PASS' if ok else 'FAIL')
        return 0 if ok else 1

    if args.confirm != verdict['action']:
        raise SystemExit(f'--confirm {args.confirm} does not match the computed action '
                         f'{verdict["action"]!r}; refusing to write')
    assert_writable(plan, verdict['parts'], verdict['action'])
    if args.dry_run:
        print('dry run: would write ' + ', '.join(f'{p["path"]}@{hex(p["offset"])}' for p in verdict['parts']))
        return 0
    if not args.backup:
        raise SystemExit('--write needs --backup DIR: the table, otadata and both app slots are '
                         'read into DIR first, because this board cannot be forced into the ROM '
                         'by a button if a write goes wrong')
    directory = pathlib.Path(args.backup)
    print('backup: ' + ', '.join(back_up(plan, port, args.baud, directory)))
    write_plan(release, verdict['parts'], port, args.baud)

    print('--- re-reading the device after the write ---')
    after = decide_from_device(plan, release, port, args.baud)
    # decide() always rewrites the app slots, so convergence is about the regions it
    # can skip: no pack or engine may still need a write, and both slots must now
    # carry the release's own esp_app_desc version.
    open_regions = [part for part in after['parts'] if part[0] in ('pack', 'pdf-engine')]
    diffs = list(after['diff']['packs'].values()) + [after['diff']['engine']]
    versions_ok = all(value == plan['target']['version'] for _, value in after['versions'] if value)
    print(json.dumps({'action': after['action'], 'open_regions': open_regions, 'diff': after['diff'],
                      'versions': after['versions'], 'warnings': after['warnings']},
                     ensure_ascii=False, indent=2))
    converged = (after['action'] == 'upgrade' and not open_regions
                 and all(value == 'match' for value in diffs if value != 'n/a') and versions_ok)
    boot = None
    if converged and args.boot_seconds:
        # esptool verified the bytes; only the device can say whether it boots on them
        # and whether the packs it now reads are accepted. Opening the port resets it,
        # which is the point: this reads the banner from a cold start.
        print('--- watching the boot log ---')
        boot = boot_check(port, plan['target']['version'], args.boot_seconds)
        print(json.dumps({k: boot[k] for k in ('version_seen', 'pack_unusable', 'errors')},
                         ensure_ascii=False, indent=2))
        for line in boot['lines']:
            print(f'  {line}')
        converged = boot['version_seen'] and not boot['pack_unusable'] and not boot['errors']
    print('PASS' if converged else 'FAIL: regions still differ, the version does not match the plan, '
                                   'or the boot log says otherwise')
    return 0 if converged else 1


if __name__ == '__main__':
    sys.exit(main())