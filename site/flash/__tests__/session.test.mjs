import test from 'node:test';
import assert from 'node:assert/strict';

import { sha256Hex } from '../format.js';
import { program } from '../session.js';
import { XIP_LAYOUT_KEY, appDesc, otaData, otaRecord } from './fixtures.mjs';

const md5 = () => 'x';

async function dataSet() {
  const entries = {
    'readpico-bootloader.bin': new Uint8Array(8).fill(0x11),
    'readpico-partitions.bin': new Uint8Array(0x1000).fill(0x22),
    'readpico-boot_app0.bin': new Uint8Array(0x2000).fill(0x33),
    'readpico-firmware.bin': new Uint8Array(64).fill(0x44),
    'readpico-app1.bin': new Uint8Array(64).fill(0x44),
    'i18n_pack.dat': new Uint8Array(16).fill(0x55),
  };
  const shas = {};
  for (const [name, bytes] of Object.entries(entries)) shas[name] = await sha256Hex(bytes);
  return { entries, shas };
}

async function makePlan(entries, shas) {
  const part = (role, path, offset, extra = {}) => ({
    role, path, offset, size: entries[path].length, sha256: shas[path], ...extra,
  });
  return {
    schema: 1,
    device: 'readpico',
    chipId: 2,
    flashBytes: 0x1000000,
    tableAddress: 0x8000,
    otadataAddress: 0xe000,
    nvs: { offset: 0x9000, size: 0x1000 },
    layoutKey: XIP_LAYOUT_KEY,
    target: { version: '0.8.7-rp' },
    parts: [
      part('bootloader', 'readpico-bootloader.bin', 0),
      part('partition-table', 'readpico-partitions.bin', 0x8000),
      part('boot-app0', 'readpico-boot_app0.bin', 0xe000),
      part('app', 'readpico-firmware.bin', 0x10000, { slot: 0 }),
      part('app', 'readpico-app1.bin', 0x610000, { slot: 1 }),
      part('pack', 'i18n_pack.dat', 0xed6000, { name: 'i18n', header: { magic: 'JILP' } }),
    ],
    slots: [{ index: 0, offset: 0x10000 }, { index: 1, offset: 0x610000 }],
    upgradeSlots: [0, 1],
  };
}

function fakeDevice(baseline) {
  const store = new Map(baseline);
  const writes = [];
  const loader = {
    writes,
    async writeFlash({ fileArray }) {
      writes.push(fileArray.map((file) => ({ address: file.address, length: file.data.length })));
      for (const file of fileArray) store.set(file.address, file.data);
    },
    async flashMd5sum() {
      return 'x';
    },
  };
  const io = {
    md5,
    fetchPart: async (part) => part.source,
    async read(address, size) {
      const data = store.get(address);
      if (!data) throw new Error(`no data at 0x${address.toString(16)}`);
      return data.slice(0, size);
    },
  };
  return { loader, io, store, writes };
}

const decision = (parts, action) => ({ action, parts, slots: [0, 1], packs: {}, nvs: 'keep' });

test('an upgrade writes the app slots in ascending order and re-reads the table', async () => {
  const { entries, shas } = await dataSet();
  const plan = await makePlan(entries, shas);
  const table = entries['readpico-partitions.bin'];
  const ota = otaData([otaRecord(1, 2)]);
  const device = fakeDevice([[0x8000, table], [0xe000, ota]]);
  const parts = plan.parts
    .filter((part) => part.role === 'app' || part.path === 'i18n_pack.dat')
    .map((part) => ({ ...part, source: entries[part.path] }));
  const stages = [];
  const result = await program({
    plan,
    decision: decision(parts, 'upgrade'),
    state: { tableBytes: table, otadataBytes: ota },
    loader: device.loader,
    io: device.io,
    onStage: (event) => stages.push(event.stage),
  });
  assert.deepEqual(device.writes[0].map((file) => file.address), [0x10000, 0x610000, 0xed6000]);
  assert.deepEqual(result.parts, ['readpico-firmware.bin', 'readpico-app1.bin', 'i18n_pack.dat']);
  assert.ok(stages.includes('verify'));
  assert.ok(stages.includes('readback'));
  assert.equal(result.cleared, false);
});

test('an install writes bootloader, table and boot_app0 before the apps', async () => {
  const { entries, shas } = await dataSet();
  const plan = await makePlan(entries, shas);
  const device = fakeDevice([[0x8000, new Uint8Array(0x1000)], [0xe000, new Uint8Array(0x2000)]]);
  const parts = plan.parts.map((part) => ({ ...part, source: entries[part.path] }));
  const result = await program({
    plan,
    decision: decision(parts, 'install'),
    state: { tableBytes: null, otadataBytes: null },
    loader: device.loader,
    io: device.io,
  });
  assert.deepEqual(device.writes[0].map((file) => file.address), [0, 0x8000, 0xe000, 0x10000, 0x610000, 0xed6000]);
  assert.equal(result.cleared, false);
});

test('clearing settings writes 0xFF to NVS and proves it by reading back', async () => {
  const { entries, shas } = await dataSet();
  const plan = await makePlan(entries, shas);
  const device = fakeDevice([[0x8000, entries['readpico-partitions.bin']], [0xe000, new Uint8Array(0x2000)], [0x9000, new Uint8Array(0x1000).fill(1)]]);
  const parts = plan.parts.map((part) => ({ ...part, source: entries[part.path] }));
  const result = await program({
    plan,
    decision: decision(parts, 'install'),
    state: { tableBytes: null, otadataBytes: null },
    loader: device.loader,
    io: device.io,
    options: { clearNvs: true },
  });
  assert.equal(result.cleared, true);
  const nvsWrite = device.writes.find((files) => files.some((file) => file.address === 0x9000));
  assert.ok(nvsWrite, 'NVS was written');
  assert.equal(nvsWrite[0].length, 0x1000);
  assert.ok(device.store.get(0x9000).every((value) => value === 0xff));
});

test('a digest mismatch on download aborts before any write', async () => {
  const { entries, shas } = await dataSet();
  const plan = await makePlan(entries, shas);
  const device = fakeDevice([]);
  const parts = [{ ...plan.parts[3], source: new Uint8Array(64).fill(0x99) }];
  await assert.rejects(
    program({
      plan,
      decision: decision(parts, 'upgrade'),
      state: { tableBytes: null },
      loader: device.loader,
      io: device.io,
    }),
    /SHA-256/,
  );
  assert.equal(device.writes.length, 0);
});

test('a device-side MD5 mismatch fails the write stage', async () => {
  const { entries, shas } = await dataSet();
  const plan = await makePlan(entries, shas);
  const device = fakeDevice([]);
  device.loader.flashMd5sum = async () => 'y'.repeat(32);
  const parts = [{ ...plan.parts[3], source: entries['readpico-firmware.bin'] }];
  await assert.rejects(
    program({
      plan,
      decision: decision(parts, 'upgrade'),
      state: { tableBytes: null },
      loader: device.loader,
      io: device.io,
    }),
    /写入校验失败/,
  );
});

test('a table that did not change to the expected bytes fails the readback', async () => {
  const { entries, shas } = await dataSet();
  const plan = await makePlan(entries, shas);
  const device = fakeDevice([[0x8000, new Uint8Array(0x1000)]]);
  const parts = plan.parts
    .filter((part) => part.role === 'app' || part.role === 'partition-table' || part.role === 'boot-app0' || part.role === 'bootloader')
    .map((part) => ({ ...part, source: entries[part.path] }));
  // The store is not updated by writeFlash for the table address here, so the
  // readback sees the old (all-zero) table and must refuse.
  const realWrite = device.loader.writeFlash;
  device.loader.writeFlash = async (args) => {
    await realWrite({ fileArray: args.fileArray.filter((file) => file.address !== 0x8000) });
  };
  await assert.rejects(
    program({
      plan,
      decision: decision(parts, 'install'),
      state: { tableBytes: null },
      loader: device.loader,
      io: device.io,
    }),
    /分区表与预期不符/,
  );
});
test('an install without boot_app0 leaves the stock OTA selection untouched', async () => {
  const { entries, shas } = await dataSet();
  const plan = await makePlan(entries, shas);
  const ota = otaData([otaRecord(1, 0)]);
  const device = fakeDevice([[0x8000, new Uint8Array(0x1000)], [0xe000, ota]]);
  // The Plus release publishes the partition table and both app slots but no
  // bootloader/boot_app0; the stock bootloader and its selection stay in place.
  const parts = plan.parts
    .filter((part) => part.role !== 'bootloader' && part.role !== 'boot-app0')
    .map((part) => ({ ...part, source: entries[part.path] }));
  const result = await program({
    plan,
    decision: decision(parts, 'install'),
    state: { tableBytes: null, otadataBytes: ota },
    loader: device.loader,
    io: device.io,
  });
  assert.deepEqual(device.writes[0].map((file) => file.address), [0x8000, 0x10000, 0x610000, 0xed6000]);
  assert.equal(result.cleared, false);
  assert.deepEqual(device.store.get(0xe000), ota);
});

test('an install without boot_app0 refuses an unexpected OTA change', async () => {
  const { entries, shas } = await dataSet();
  const plan = await makePlan(entries, shas);
  const ota = otaData([otaRecord(1, 0)]);
  const changed = otaData([otaRecord(2, 1)]);
  const device = fakeDevice([[0x8000, new Uint8Array(0x1000)], [0xe000, ota]]);
  const realWrite = device.loader.writeFlash;
  device.loader.writeFlash = async (args) => {
    await realWrite(args);
    device.store.set(0xe000, changed);
  };
  const parts = plan.parts
    .filter((part) => part.role !== 'bootloader' && part.role !== 'boot-app0')
    .map((part) => ({ ...part, source: entries[part.path] }));
  await assert.rejects(
    program({
      plan,
      decision: decision(parts, 'install'),
      state: { tableBytes: null, otadataBytes: ota },
      loader: device.loader,
      io: device.io,
    }),
    /启动记录被意外改动/,
  );
});
