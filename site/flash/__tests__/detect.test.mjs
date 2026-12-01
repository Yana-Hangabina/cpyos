import test from 'node:test';
import assert from 'node:assert/strict';

import { detect } from '../detect.js';
import { ENGINE_PATH, PACKS, XIP_LAYOUT_KEY, appDesc, otaData, otaRecord, partitionTable, plan } from './fixtures.mjs';

function reader(map, calls = []) {
  return async (address, size, label) => {
    calls.push({ address, size, label });
    const data = map[address];
    if (data === undefined) throw new Error(`${label} 读取失败`);
    return data;
  };
}

const MODULE_PLAN = plan();
const DIFFABLE = MODULE_PLAN.parts.filter((part) => part.role === 'pack' || part.role === 'pdf-engine');

function hashMap(overrides = {}) {
  const map = {};
  for (const part of DIFFABLE) map[part.offset] = part.md5;
  return { ...map, ...overrides };
}

function deviceMap({ table = partitionTable(), ota = otaData([otaRecord(1, 2)]), desc0 = appDesc('0.8.6-rp'), desc1 = new Uint8Array(96), omitTable = false } = {}) {
  return {
    ...(omitTable ? {} : { 0x8000: table }),
    0xe000: ota,
    [0x10000 + 0x20]: desc0,
    [0x610000 + 0x20]: desc1,
  };
}

function io(map, hashValues = hashMap(), calls = [], hashCalls = []) {
  return {
    chip: { id: 2, name: 'ESP32-S3', flashBytes: 0x1000000 },
    security: { secureBoot: false, encrypted: false },
    read: reader(map, calls),
    hash: async (address, size) => {
      hashCalls.push({ address, size });
      const value = hashValues[address];
      if (value === undefined) throw new Error(`0x${address.toString(16)} 校验失败`);
      return value;
    },
  };
}

test('a matching device reports layout, active slot, firmware, packs and the engine', async () => {
  const state = await detect(MODULE_PLAN, io(deviceMap()));
  assert.deepEqual(state.errors, []);
  assert.equal(state.layoutKey, XIP_LAYOUT_KEY);
  assert.equal(state.otadata.activeSlot, 0);
  assert.equal(state.slots[0].desc.version, '0.8.6-rp');
  assert.equal(state.slots[1].desc.valid, false);
  assert.equal(Object.keys(state.hashes).length, DIFFABLE.length);
  assert.ok(Object.values(state.hashes).every((probe) => probe.matches === true));
  assert.ok(state.hashes[ENGINE_PATH], 'the engine is probed like any other region');
});

test('a differing region is reported as a write, not as an error', async () => {
  const values = hashMap({ [PACKS[3].offset]: '0'.repeat(32) });
  const state = await detect(MODULE_PLAN, io(deviceMap(), values));
  assert.equal(state.hashes[PACKS[3].file].matches, false);
  assert.ok(!state.hashes[PACKS[3].file].error);
});

test('a foreign layout is still reported but its digests are not trusted', async () => {
  const rows = MODULE_PLAN.partitions.map((row) => (row.name === 'spiffs' ? { ...row, size: 0x400000 } : row));
  const hashCalls = [];
  const state = await detect(MODULE_PLAN, io(deviceMap({ table: partitionTable(rows) }), hashMap(), [], hashCalls));
  assert.notEqual(state.layoutKey, XIP_LAYOUT_KEY);
  assert.deepEqual(state.hashes, {});
  assert.deepEqual(hashCalls, []);
});

test('an unreadable partition table downgrades to the install path with a reason', async () => {
  const state = await detect(MODULE_PLAN, io(deviceMap({ omitTable: true })));
  assert.equal(state.table, null);
  assert.ok(state.errors.some((text) => text.startsWith('分区表：')));
});

test('reads are retried once before a region is declared unreadable', async () => {
  let attempts = 0;
  const read = async (address, size, label) => {
    if (address === 0x8000 && attempts < 1) {
      attempts += 1;
      throw new Error('超时');
    }
    return deviceMap()[address];
  };
  const state = await detect(MODULE_PLAN, { chip: { id: 2 }, security: {}, read, hash: async () => '0'.repeat(32) });
  assert.equal(attempts, 1);
  assert.equal(state.layoutKey, XIP_LAYOUT_KEY);
  assert.deepEqual(state.errors, []);
});

test('a digest that keeps failing is recorded as unknown, not thrown', async () => {
  let hashes = 0;
  const failing = {
    chip: { id: 2 }, security: {},
    read: reader(deviceMap()),
    hash: async () => {
      hashes += 1;
      throw new Error('读取超时');
    },
  };
  const state = await detect(MODULE_PLAN, failing);
  assert.equal(state.hashes[PACKS[0].file].md5, null);
  assert.match(state.hashes[PACKS[0].file].error, /读取超时/);
  // Two attempts per region: one initial and one retry.
  assert.equal(hashes, DIFFABLE.length * 2);
});