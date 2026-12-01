#!/usr/bin/env python3
"""Read-only hardware probe for the web flasher's install plan.

The browser path cannot be driven from a shell (Web Serial needs a human click),
so this tool verifies the part that can be: it reads the live partition table,
otadata, both app descriptions and byte-compares the data packs and PDF engine
against the plan, then runs the *shipped* site/flash/plan.js decide() over those
facts. Nothing is written.

    python3 exp/flash_plan_probe.py --plan /tmp/cpyos_dev_rel_plan.json \
        --release /tmp/cpyos_dev_rel [--port /dev/cu.usbmodem101]

Exit status: 0 when the device was read and decide() returned a non-blocked
action whose layout matches the plan; 1 otherwise.
"""
from __future__ import annotations

import argparse
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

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


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plan', required=True)
    parser.add_argument('--release', required=True, help='directory the plan paths are relative to')
    parser.add_argument('--port', default=None)
    parser.add_argument('--baud', type=int, default=460800)
    args = parser.parse_args(argv)

    plan = json.loads(pathlib.Path(args.plan).read_text(encoding='utf-8'))
    release = pathlib.Path(args.release)
    port = discover_port(args.port)
    print(f'port {port} · plan {plan["device"]} target {plan["target"]["version"]}')

    table = read_region(port, args.baud, plan['tableAddress'], 0x1000, '分区表')
    otadata = read_region(port, args.baud, plan['otadataAddress'], 0x2000, '启动记录')
    descs = {}
    for slot in plan['slots']:
        descs[str(slot['index'])] = read_region(
            port, args.baud, slot['offset'] + 0x20, 96, f'应用槽 {slot["index"]}').hex()

    probes = [part for part in plan['parts'] if part['role'] in ('pack', 'pdf-engine')]
    hashes = {}
    for part in probes:
        blob = release / part['path']
        if not blob.is_file():
            raise SystemExit(f'{blob} is missing; the plan was built for another directory')
        equal = bytes_equal(port, args.baud, part['offset'], blob)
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
  parts: decision.parts.map((part) => [part.role, part.slot ?? part.name ?? null, part.offset]),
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
    print(result.stdout)
    verdict = json.loads(result.stdout)
    ok = verdict['layoutMatches'] and verdict['action'] != 'blocked'
    print('PASS' if ok else 'FAIL')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())