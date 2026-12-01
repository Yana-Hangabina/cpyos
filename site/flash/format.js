/* Pure byte parsing for the CPYOS web flasher.
 *
 * Everything here is dependency-free (WebCrypto only) and has no DOM/serial
 * access, so the Node tests under __tests__/ exercise the exact code the page
 * ships. The byte layouts are the ones the firmware reads at runtime:
 *
 *   partition table  32-byte entries at 0x8000, magic 0x50AA, terminator 0xEBEB
 *   otadata          2 x 4 KiB sectors of 32-byte records (seq/label/state/crc)
 *   esp_app_desc     96 bytes at slot+0x20, magic 0xABCD5432
 *   data packs       96-byte headers (PYDB/HYPN/JILP/CWP1/EMJ1/CPFZ)
 *
 * The otadata CRC convention was measured on real backups, not guessed: it is
 * the reflected CRC-32 of the 4 sequence bytes with initial value 0 and a final
 * xor of 0xFFFFFFFF (device/plus_full_backup.bin: seq=1 -> 0x4743989a).
 */

export const PARTITION_MAGIC = 0x50aa;
export const PARTITION_END = 0xebeb;
export const APP_DESC_MAGIC = 0xabcd5432;
export const APP_DESC_VERSION_OFFSET = 16;
export const APP_DESC_PROJECT_OFFSET = 48;
export const APP_DESC_SPAN = 96;

export const OTA_STATE = Object.freeze({
  NEW: 0,
  PENDING_VERIFY: 1,
  VALID: 2,
  INVALID: 3,
  ABORTED: 4,
  UNDEFINED: 0xffffffff,
});

export function u16(bytes, at) {
  return bytes[at] | (bytes[at + 1] << 8);
}

export function u32(bytes, at) {
  return (bytes[at] | (bytes[at + 1] << 8) | (bytes[at + 2] << 16) | (bytes[at + 3] << 24)) >>> 0;
}

export function hex32(value) {
  return `0x${(value >>> 0).toString(16).padStart(8, '0')}`;
}

/** Lower-case hex of a 64-bit little-endian value (web/manifest schema fields). */
export function hex64(bytes, at) {
  const low = u32(bytes, at);
  const high = u32(bytes, at + 4);
  return `${high.toString(16).padStart(8, '0')}${low.toString(16).padStart(8, '0')}`;
}

export function ascii(bytes, at, count) {
  // Fixed-width fields are NUL-padded on the device and 0xFF-padded on an erased
  // region; both end the text. Anything else outside printable ASCII is shown as
  // '?' so a garbage header is reported instead of silently truncated.
  let end = at;
  const limit = Math.min(bytes.length, at + count);
  while (end < limit && bytes[end] !== 0 && bytes[end] !== 0xff) end += 1;
  let text = '';
  for (let i = at; i < end; i += 1) {
    text += bytes[i] >= 0x20 && bytes[i] < 0x7f ? String.fromCharCode(bytes[i]) : '?';
  }
  return text;
}

export async function sha256Hex(bytes) {
  const digest = await globalThis.crypto.subtle.digest('SHA-256', bytes);
  return Array.from(new Uint8Array(digest), (b) => b.toString(16).padStart(2, '0')).join('');
}

export function base64(bytes) {
  let text = '';
  for (let i = 0; i < bytes.length; i += 1) text += String.fromCharCode(bytes[i]);
  return btoa(text);
}

export function fromBase64(text) {
  const raw = atob(text);
  const out = new Uint8Array(raw.length);
  for (let i = 0; i < raw.length; i += 1) out[i] = raw.charCodeAt(i);
  return out;
}

/** Reflected CRC-32, no final inversion (the esp_rom_crc32_le convention). */
export function crc32Reflected(bytes, crc = 0) {
  let value = crc >>> 0;
  for (let i = 0; i < bytes.length; i += 1) {
    value ^= bytes[i];
    for (let bit = 0; bit < 8; bit += 1) {
      value = (value >>> 1) ^ (value & 1 ? 0xedb88320 : 0);
    }
  }
  return value >>> 0;
}

export function otaCrc(record) {
  return (crc32Reflected(record.subarray(0, 4), 0) ^ 0xffffffff) >>> 0;
}

export function parsePartitionTable(bytes) {
  if (!bytes || bytes.length < 32 * 4) throw new Error('分区表不完整');
  const rows = [];
  for (let at = 0; at + 32 <= bytes.length && rows.length < 95; at += 32) {
    const magic = u16(bytes, at);
    if (magic === PARTITION_END) break;
    if (magic !== PARTITION_MAGIC) {
      throw new Error(`分区表第 ${rows.length + 1} 项损坏（magic ${hex32(magic)}）`);
    }
    const row = {
      name: ascii(bytes, at + 12, 16),
      type: bytes[at + 2],
      subtype: bytes[at + 3],
      offset: u32(bytes, at + 4),
      size: u32(bytes, at + 8),
    };
    if (!row.name) throw new Error(`分区表第 ${rows.length + 1} 项没有名字`);
    if (row.size === 0) throw new Error(`分区 ${row.name} 的大小为 0`);
    rows.push(row);
  }
  if (rows.length < 4) throw new Error('分区表项过少');
  for (let i = 1; i < rows.length; i += 1) {
    if (rows[i].offset <= rows[i - 1].offset) throw new Error('分区表顺序异常');
  }
  return rows;
}

/** The order-stable projection the layout key is hashed from (must match
 * scripts/install_plan.py byte for byte). */
export function canonicalLayout(rows) {
  return rows
    .slice()
    .sort((a, b) => a.offset - b.offset)
    .map((row) => [row.name, row.type, row.subtype, row.offset, row.size]);
}

export async function layoutKey(rows) {
  return sha256Hex(new TextEncoder().encode(JSON.stringify(canonicalLayout(rows))));
}

export function parseOtaData(bytes) {
  if (!bytes || bytes.length < 0x2000) throw new Error('启动记录不完整');
  const records = [];
  for (let sector = 0; sector < 2; sector += 1) {
    const at = sector * 0x1000;
    const record = bytes.subarray(at, at + 32);
    if (record.every((value) => value === 0xff)) continue;
    const seq = u32(record, 0);
    const state = u32(record, 24);
    const crc = u32(record, 28);
    const valid = seq > 0 && seq < 0xffffffff && crc === otaCrc(record);
    records.push({ sector, seq, state, valid });
  }
  const confirmed = records
    .filter((record) => record.valid && record.state === OTA_STATE.VALID)
    .sort((a, b) => b.seq - a.seq);
  return {
    records,
    activeSlot: confirmed.length ? (confirmed[0].seq - 1) % 2 : null,
    pending: records.some(
      (record) => record.state === OTA_STATE.NEW || record.state === OTA_STATE.PENDING_VERIFY,
    ),
  };
}

export function parseAppDesc(bytes) {
  if (!bytes || bytes.length < APP_DESC_SPAN) return { valid: false, version: '', project: '' };
  if (u32(bytes, 0) !== APP_DESC_MAGIC) return { valid: false, version: '', project: '' };
  return {
    valid: true,
    version: ascii(bytes, APP_DESC_VERSION_OFFSET, 32),
    project: ascii(bytes, APP_DESC_PROJECT_OFFSET, 32),
  };
}

// esp_app_desc.version in the field is whatever produced the image: a released build
// carries the git tag (`cpyos-0.8.7`), a local build the plan version plus a device
// label (`0.8.7-rp`) or a describe suffix (`0.8.6-7-gabc-dirty`). An optional leading
// project word is therefore part of the version, but three dotted numbers still have to
// be there -- `backup/dev-pre-reconcile-202611` must stay unparseable rather than turn
// into version 202611, because a wrong relation is worse than "unknown".
const VERSION = /^(?:[A-Za-z][A-Za-z0-9_-]*)?(\d+)\.(\d+)\.(\d+)/;

export function versionRelation(installed, target) {
  const a = VERSION.exec(installed || '');
  const b = VERSION.exec(target || '');
  if (!a || !b) return 'unknown';
  for (let i = 1; i <= 3; i += 1) {
    const left = Number(a[i]);
    const right = Number(b[i]);
    if (left !== right) return left < right ? 'older' : 'newer';
  }
  return 'same';
}