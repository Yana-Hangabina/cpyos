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
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]
PENV = pathlib.Path.home() / '.platformio' / 'penv' / 'bin' / 'python'


# One tool, both boards. The Plus is an ESP32-S31: esptool needs the chip named (its
# chip-id read returns only a MAC) and its USB-Serial/JTAG link drops out mid-write at
# 921600 baud, which is why the default here is 230400 -- measured good for both app slots.
DEVICES = {
    'readpico': {'id': 2, 'name': 'ESP32-S3', 'esptool': 'auto', 'baud': 460800},
    'plus': {'id': 32, 'name': 'ESP32-S31', 'esptool': 'esp32s31', 'baud': 230400},
}


def esptool(port: str, baud: int, *args: str, chip: str = 'auto',
            after: str = 'hard_reset') -> subprocess.CompletedProcess:
    command = [str(PENV), '-m', 'esptool', '--chip', chip, '--port', port,
               '--baud', str(baud), '--before', 'default_reset', '--after', after, *args]
    return subprocess.run(command, capture_output=True, text=True)


def discover_port(explicit: str | None) -> str:
    if explicit:
        return explicit
    ports = sorted(pathlib.Path('/dev').glob('cu.usbmodem*'))
    if len(ports) != 1:
        raise SystemExit(f'expected exactly one /dev/cu.usbmodem* port, found {[p.name for p in ports]}')
    return str(ports[0])


def read_region(port: str, baud: int, address: int, size: int, label: str, chip: str = 'auto') -> bytes:
    with tempfile.TemporaryDirectory() as tmp:
        out = pathlib.Path(tmp) / 'region.bin'
        result = esptool(port, baud, 'read-flash', hex(address), str(size), str(out), chip=chip)
        if result.returncode != 0 or not out.is_file() or out.stat().st_size != size:
            tail = (result.stderr or result.stdout).strip().splitlines()
            raise SystemExit(f'{label}: cannot read {size} B at 0x{address:06x}: {tail[-1] if tail else "unknown"}')
        return out.read_bytes()


MIN_PIECE = 0x40000  # 256 KB -- see read_region_chunked


def try_read_chunk(port: str, address: int, size: int, chip: str, bauds) -> bytes | None:
    """One chunk, retried down a baud list, re-entering download mode before every try.

    `--no-stub` is the whole reason a backup of an app slot finishes. The stub flasher's
    bulk read dies on this board's USB-Serial/JTAG ("The chip stopped responding") at
    addresses that move between runs -- 512 KB failed at 0x210000 three times while the same
    size passed at 0x290000, then 256 KB failed at 0x250000 minutes after it passed there.
    The ROM's own reader took all 6 MB of app0 in one go (213 s, 235 kbit/s), and the few
    pieces the stub did return byte-match that read: the stub's failures are real failures,
    not silent corruption.
    """
    for attempt in range(len(bauds) * 2):
        with tempfile.TemporaryDirectory() as tmp:
            out = pathlib.Path(tmp) / 'chunk.bin'
            result = esptool(port, bauds[attempt % len(bauds)], '--no-stub', 'read-flash',
                             hex(address), str(size), str(out), chip=chip, after='no_reset')
            if result.returncode == 0 and out.is_file() and out.stat().st_size == size:
                return out.read_bytes()
        time.sleep(3)
    return None


def _read_span(port, address, size, chip, bauds, cache, label) -> bytes:
    """Read one span, halving it when the link refuses it rather than giving up on it."""
    cached = cache / f'{label}_{address:06x}_{size}.part' if cache else None
    if cached is not None and cached.is_file() and cached.stat().st_size == size:
        return cached.read_bytes()
    blob = try_read_chunk(port, address, size, chip, bauds)
    if blob is None:
        if size <= MIN_PIECE:
            raise SystemExit(f'{label}: cannot read {size} B at 0x{address:06x} even split to '
                             f'the {MIN_PIECE // 1024} KB floor -- the link is down, not noisy')
        print(f'  {label}: 0x{address:06x}+{size} B refused, splitting', flush=True)
        half = size // 2
        blob = _read_span(port, address, half, chip, bauds, cache, label) \
            + _read_span(port, address + half, size - half, chip, bauds, cache, label)
    if cached is not None:
        cache.mkdir(parents=True, exist_ok=True)
        cached.write_bytes(blob)
    return blob


def read_region_chunked(port: str, baud: int, address: int, size: int, label: str,
                        chip: str = 'auto', chunk: int = 0x80000,
                        cache: pathlib.Path | None = None) -> bytes:
    """Backup-grade read of a whole partition.

    The reader is chunked and resumable because 12 MB of `read-flash` on a USB-Serial/JTAG
    link takes a while and a run that dies at 2 MB must not throw those 2 MB away; pieces are
    cached beside the backup and an address+size piece is only read once. Splitting a refused
    span is belt-and-braces -- with `--no-stub` (see try_read_chunk) nothing here has needed
    a split, but a link that refuses one size and answers another is exactly what the stub
    reader did, so the reader shrinks instead of concluding the device is dead.
    """
    bauds = tuple(dict.fromkeys((baud, min(baud, 230400), 115200)))
    data = bytearray()
    for at in range(0, size, chunk):
        piece = min(chunk, size - at)
        data += _read_span(port, address + at, piece, chip, bauds, cache, label)
        print(f'  backed up {label} 0x{address + at:06x}+{piece} B', flush=True)
    if len(data) != size:
        raise SystemExit(f'{label}: read {len(data)} of {size} B')
    # Every chunk above left the chip in the ROM (`no_reset`), and this board has no
    # BOOT/RESET button -- hand it back before returning, or a later failure would
    # strand the device in download mode with no way out but unplugging USB.
    esptool(port, bauds[-1], 'read-flash', hex(address), '32', '/dev/null',
            chip=chip, after='hard_reset')
    return bytes(data)


def bytes_equal(port: str, baud: int, address: int, blob: pathlib.Path, chip: str = 'auto') -> bool:
    result = esptool(port, baud, 'verify-flash', hex(address), str(blob), chip=chip)
    return result.returncode == 0


def decide_from_device(plan, release, port, baud, device='readpico'):
    """Read the live device and run the *shipped* decide() over what it says."""
    spec = DEVICES[device]
    chip = spec['esptool']
    table = read_region(port, baud, plan['tableAddress'], 0x1000, '分区表', chip)
    otadata = read_region(port, baud, plan['otadataAddress'], 0x2000, '启动记录', chip)
    descs = {}
    for slot in plan['slots']:
        descs[str(slot['index'])] = read_region(
            port, baud, slot['offset'] + 0x20, 96, f'应用槽 {slot["index"]}', chip).hex()

    probes = [part for part in plan['parts'] if part['role'] in ('pack', 'pdf-engine')]
    hashes = {}
    for part in probes:
        blob = release / part['path']
        if not blob.is_file():
            raise SystemExit(f'{blob} is missing; the plan was built for another directory')
        equal = bytes_equal(port, baud, part['offset'], blob, chip)
        hashes[part['path']] = {'md5': part['md5'] if equal else '0' * 32, 'matches': equal}
        print(f'  {"same" if equal else "DIFF"}  {part["role"]:10s} {part["path"]}')

    payload = {
        'plan': plan,
        'table': table.hex(),
        'otadata': otadata.hex(),
        'descs': descs,
        'hashes': hashes,
        'chip': {'id': spec['id'], 'name': spec['name'], 'flashBytes': plan['flashBytes']},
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
  parts: decision.parts.map((part) => ({ role: part.role, slot: part.slot ?? null, name: part.name ?? null,
    path: part.path, offset: part.offset, size: part.size })),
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


def write_plan(release, parts, port, baud, chip='auto'):
    """One esptool invocation: it reads every image back and compares after programming."""
    args = ['write-flash']
    for part in parts:
        blob = release / part['path']
        if not blob.is_file():
            raise SystemExit(f'{blob} is missing; the plan was built for another directory')
        args += [hex(part['offset']), str(blob)]
    print(f'writing {len(parts)} region(s): ' + ', '.join(f'{part["role"]}@{hex(part["offset"])}' for part in parts))
    command = [str(PENV), '-m', 'esptool', '--chip', chip, '--port', port, '--baud', str(baud),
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


BANNER = re.compile(rb'Starting CrossPoint version (\S+)')
CORE = re.compile(r'(?:[A-Za-z][A-Za-z0-9_-]*)?(\d+\.\d+\.\d+)')


def banner_version(buf: bytearray) -> str | None:
    m = BANNER.search(bytes(buf))
    return m.group(1).decode('utf-8', 'replace') if m else None


def version_core(text: str | None) -> str | None:
    """The X.Y.Z a version string carries, ignoring project prefix and device suffix.

    The plan's target is `esp_app_desc.version` (`cpyos-0.8.8`) but the banner prints
    `CROSSPOINT_VERSION` (`0.8.8-rp`). Comparing those as substrings fails on a device that
    is provably running the release just written -- it would report an unwritten device.
    """
    m = CORE.match(text or '')
    return m.group(1) if m else None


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
                if banner_version(buf) and b'pack:' in buf:
                    break
    finally:
        handle.close()
    text = buf.decode('utf-8', 'replace')
    seen = banner_version(buf)
    lines = [l for l in text.splitlines()
             if any(m in l for m in BOOT_MARKERS) and not any(d in l.lower() for d in DENY_MARKERS)]
    return {
        'banner_version': seen,
        'want_version': want_version,
        'version_seen': version_core(seen) is not None
                        and version_core(seen) == version_core(want_version),
        # A device in standby answers nothing at all. Without this flag the caller cannot tell
        # "the boot is broken" from "nobody was listening", and the second one is far more
        # common here -- it would otherwise report a verified write as a failed device.
        'silence': not text.strip(),
        'pack_unusable': 'unusable' in text,
        'errors': [l for l in lines if '[ERR]' in l or 'fault' in l.lower()],
        'lines': lines[:22],
    }


def back_up(plan, port, baud, directory: pathlib.Path, chip: str = 'auto') -> list[str]:
    """Read the regions about to be touched before touching them.

    ports/metalio_plus/scripts/flash_metalio_plus.py refuses to write without a full backup
    for the same reason: this board has no BOOT or RESET button, so a write that goes wrong
    has to be recoverable from what the host kept. Read Pico's bootloader and partition table
    are not rewritten by an upgrade, so the app slots plus table and otadata are the whole
    blast radius.
    """
    directory.mkdir(parents=True, exist_ok=True)
    # A restore point must not be overwritten by the next run: after the first write the
    # device holds the *new* image, so re-running --backup into the same directory replaces
    # "what was on the device" with "what we just put there" -- and the directory name still
    # says pre-<version>. (That happened here; the original read survived only because an
    # earlier --no-stub read of the whole slot was still on disk.)
    stale = sorted(p.name for p in directory.glob('*.bin'))
    if stale:
        raise SystemExit(f'{directory} already holds a backup ({", ".join(stale)}); a second run '
                         f'would overwrite it with post-write content. Pass a new --backup DIR '
                         f'(or move the old one aside)')
    saved = []
    sizes = {row['offset']: row['size'] for row in plan['partitions'] if row['type'] == 0}
    regions = [(plan['tableAddress'], 0x1000, 'partitions'), (plan['otadataAddress'], 0x2000, 'otadata')]
    regions += [(slot['offset'], sizes[slot['offset']], f'app{slot["index"]}') for slot in plan['slots']]
    for address, size, label in regions:
        if size <= 0x2000:
            blob = read_region(port, baud, address, size, label, chip)
        else:
            blob = read_region_chunked(port, baud, address, size, label, chip,
                                       cache=directory / '.chunks')
        target = directory / f'{label}_{address:06x}.bin'
        target.write_bytes(blob)
        saved.append(f'{target.name} {len(blob)} B')
    # The assembled .bin files are the restore point; the pieces are only transport
    # bookkeeping and duplicating 12 MB inside a directory meant to be read as "what was
    # on this device" would mislead whoever has to use it in a hurry.
    shutil.rmtree(directory / '.chunks', ignore_errors=True)
    # A backup whose restore command lives only in someone's head is not a restore point,
    # and this board cannot be forced back into the ROM by hand.
    args = ' '.join(f'0x{address:06x} {directory / f"{label}_{address:06x}.bin"}'
                    for address, _size, label in regions)
    print(f'  restore: {PENV} -m esptool --chip {chip} --port <port> --baud <baud> '
          f'--before default_reset --after hard_reset write-flash {args}', flush=True)
    return saved


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plan', required=True)
    parser.add_argument('--release', required=True, help='directory the plan paths are relative to')
    parser.add_argument('--port', default=None)
    parser.add_argument('--device', choices=sorted(DEVICES), default='readpico',
                        help='which board the plan is for; sets the esptool chip and baud')
    parser.add_argument('--baud', type=int, default=None,
                        help='esptool baud (default 460800 for readpico, 230400 for plus)')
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
    spec = DEVICES[args.device]
    baud = args.baud or spec['baud']
    if plan['device'] != args.device:
        raise SystemExit(f'--plan is for {plan["device"]!r} but --device says {args.device!r}')
    print(f'port {port} · plan {plan["device"]} chip {spec["name"]} baud {baud} · target {plan["target"]["version"]}')

    verdict = decide_from_device(plan, release, port, baud, args.device)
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
    print('backup: ' + ', '.join(back_up(plan, port, baud, directory, spec['esptool'])))
    write_plan(release, verdict['parts'], port, baud, spec['esptool'])

    print('--- re-reading the device after the write ---')
    after = decide_from_device(plan, release, port, baud, args.device)
    # decide() always rewrites the app slots, so convergence is about the regions it
    # can skip: no pack or engine may still need a write, and both slots must now
    # carry the release's own esp_app_desc version.
    open_regions = [part for part in after['parts'] if part['role'] in ('pack', 'pdf-engine')]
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
        print(json.dumps({k: boot[k] for k in ('banner_version', 'want_version', 'version_seen',
                                               'silence', 'pack_unusable', 'errors')},
                         ensure_ascii=False, indent=2))
        for line in boot['lines']:
            print(f'  {line}')
        converged = boot['version_seen'] and not boot['pack_unusable'] and not boot['errors']
    if converged:
        print('PASS')
    elif boot is not None and boot.get('silence'):
        # Not a device verdict: the console answered nothing, so the boot was never observed.
        # The flash content *was* verified byte-for-byte above; conflating the two is how a
        # sleeping board gets reported as a bad release.
        print('INCONCLUSIVE: every region verified on the device, but the console stayed silent, '
              'so the boot itself was not observed. This board has no RESET button -- wake it '
              '(and disable auto-sleep) and re-run, or read the banner by hand after a power cycle.')
    else:
        print('FAIL: regions still differ, the version does not match the plan, '
              'or the boot log says otherwise')
    return 0 if converged else 1


if __name__ == '__main__':
    sys.exit(main())