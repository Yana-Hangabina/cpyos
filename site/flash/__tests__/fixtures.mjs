/* Synthetic binaries for the flasher tests.
 *
 * These mirror the layouts in site/flash/format.js; the real-format cross-check
 * (including real release blobs) lives in scripts/tests/test_install_plan.py.
 */

import { crc32Reflected } from '../format.js';

export const READPICO_ROWS = [
  { name: 'nvs', type: 1, subtype: 2, offset: 0x9000, size: 0x5000 },
  { name: 'otadata', type: 1, subtype: 0, offset: 0xe000, size: 0x2000 },
  { name: 'app0', type: 0, subtype: 16, offset: 0x10000, size: 0x600000 },
  { name: 'app1', type: 0, subtype: 17, offset: 0x610000, size: 0x600000 },
  { name: 'pdfmod', type: 1, subtype: 64, offset: 0xc10000, size: 0x1e0000 },
  { name: 'spiffs', type: 1, subtype: 0x82, offset: 0xdf0000, size: 0x200000 },
  { name: 'coredump', type: 1, subtype: 3, offset: 0xff0000, size: 0x10000 },
];

export const XIP_LAYOUT_KEY = '92cf8e8878b88599f6e4884efe250e91c7893a53bfb8c8c2e96f65b62fd6ce44';

export const ENGINE_PATH = 'readpico-pdfmod.bin';

export function partitionTable(rows = READPICO_ROWS, { terminator = true } = {}) {
  const bytes = new Uint8Array(0x1000).fill(0xff);
  const view = new DataView(bytes.buffer);
  rows.forEach((row, index) => {
    const at = index * 32;
    view.setUint16(at, 0x50aa, true);
    bytes[at + 2] = row.type;
    bytes[at + 3] = row.subtype;
    view.setUint32(at + 4, row.offset, true);
    view.setUint32(at + 8, row.size, true);
    for (let i = 0; i < row.name.length && i < 16; i += 1) bytes[at + 12 + i] = row.name.charCodeAt(i);
    view.setUint32(at + 28, 0, true);
  });
  if (terminator) {
    const at = rows.length * 32;
    bytes[at] = 0xeb;
    bytes[at + 1] = 0xeb;
  }
  return bytes;
}

export function otaRecord(seq, state) {
  const record = new Uint8Array(32).fill(0xff);
  const view = new DataView(record.buffer);
  view.setUint32(0, seq, true);
  view.setUint32(24, state, true);
  view.setUint32(28, (crc32Reflected(record.subarray(0, 4), 0) ^ 0xffffffff) >>> 0, true);
  return record;
}

export function otaData(records) {
  const bytes = new Uint8Array(0x2000).fill(0xff);
  records.forEach((record, index) => bytes.set(record, index * 0x1000));
  return bytes;
}

export function appDesc(version, project = 'cpyos') {
  const bytes = new Uint8Array(96).fill(0xff);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, 0xabcd5432, true);
  for (let i = 0; i < version.length && i < 32; i += 1) bytes[16 + i] = version.charCodeAt(i);
  for (let i = 0; i < project.length && i < 32; i += 1) bytes[48 + i] = project.charCodeAt(i);
  return bytes;
}

/** Deterministic 32-hex digest per path, so tests can point at one part. */
export function digest(path, salt = 1) {
  let value = salt;
  for (let i = 0; i < path.length; i += 1) value = (value * 33 + path.charCodeAt(i)) >>> 0;
  return value.toString(16).padStart(8, '0').repeat(4);
}

export const PACKS = [
  { name: 'pinyin', file: 'pinyin.dat', offset: 0xdf0000 },
  { name: 'web', file: 'web_pack.dat', offset: 0xe46000 },
  { name: 'hyphen', file: 'hyphen.dat', offset: 0xe80000 },
  { name: 'i18n', file: 'i18n_pack.dat', offset: 0xed6000 },
  { name: 'emoji', file: 'emoji.dat', offset: 0xf2d000 },
  { name: 'core', file: 'cjk_core_3500.dat', offset: 0xf4c000 },
];

export function plan(overrides = {}) {
  const part = (role, path, offset, extra = {}) => ({
    role, path, offset, size: 4096,
    sha256: 'a'.repeat(64),
    md5: digest(path),
    ...extra,
  });
  const parts = [
    part('bootloader', 'readpico-bootloader.bin', 0, { size: 32 }),
    part('partition-table', 'readpico-partitions.bin', 0x8000, { size: 0x1000 }),
    part('boot-app0', 'readpico-boot_app0.bin', 0xe000, { size: 0x2000 }),
    part('app', 'readpico-firmware.bin', 0x10000, { slot: 0 }),
    // One image at both slots, exactly as scripts/install_plan.py builds it from a
    // published release: the release carries a single readpico-firmware.bin.
    part('app', 'readpico-firmware.bin', 0x610000, { slot: 1 }),
    part('pdf-engine', ENGINE_PATH, 0xc10000, { size: 0x4000 }),
    ...PACKS.map((pack) => part('pack', pack.file, pack.offset, { name: pack.name })),
  ];
  return {
    schema: 1,
    device: 'readpico',
    deviceName: '小纸 Pico',
    chipId: 2,
    chipName: 'ESP32-S3',
    flashBytes: 0x1000000,
    version: '0.8.7',
    target: { version: '0.8.7-rp', project: 'cpyos' },
    tableAddress: 0x8000,
    otadataAddress: 0xe000,
    nvs: { offset: 0x9000, size: 0x5000 },
    partitions: READPICO_ROWS,
    layoutKey: XIP_LAYOUT_KEY,
    slots: [{ index: 0, offset: 0x10000 }, { index: 1, offset: 0x610000 }],
    upgradeSlots: [0, 1],
    parts,
    ...overrides,
  };
}