import test from 'node:test';
import assert from 'node:assert/strict';

import {
  layoutKey,
  otaCrc,
  parseAppDesc,
  parseOtaData,
  parsePartitionTable,
  versionRelation,
} from '../format.js';
import { READPICO_ROWS, XIP_LAYOUT_KEY, appDesc, otaData, otaRecord, partitionTable } from './fixtures.mjs';

test('partition table parses into the canonical rows', async () => {
  const rows = parsePartitionTable(partitionTable());
  assert.equal(rows.length, READPICO_ROWS.length);
  assert.deepEqual(rows[2], { name: 'app0', type: 0, subtype: 16, offset: 0x10000, size: 0x600000 });
  assert.equal(await layoutKey(rows), XIP_LAYOUT_KEY);
});

test('layout key ignores row order but not sizes', async () => {
  const rows = parsePartitionTable(partitionTable());
  assert.equal(await layoutKey([...rows].reverse()), XIP_LAYOUT_KEY);
  const grown = READPICO_ROWS.map((row) => (row.name === 'pdfmod' ? { ...row, size: row.size + 0x10000 } : row));
  assert.notEqual(await layoutKey(parsePartitionTable(partitionTable(grown))), XIP_LAYOUT_KEY);
});

test('a damaged or empty partition table is rejected', () => {
  const broken = partitionTable();
  broken[0] = 0;
  assert.throws(() => parsePartitionTable(broken), /损坏|不完整/);
  assert.throws(() => parsePartitionTable(new Uint8Array(4)), /不完整/);
  assert.throws(() => parsePartitionTable(partitionTable(READPICO_ROWS.slice(0, 3), { terminator: false })), /过少|损坏/);
});

test('otadata follows the measured CRC convention and picks the active slot', () => {
  const record = otaRecord(1, 2);
  assert.equal(otaCrc(record), 0x4743989a); // device/plus_full_backup.bin, sector 0
  const state = parseOtaData(otaData([record]));
  assert.equal(state.activeSlot, 0);
  assert.equal(state.pending, false);
  assert.equal(state.records.length, 1);

  assert.equal(parseOtaData(otaData([otaRecord(4, 2)])).activeSlot, 1);
  assert.equal(parseOtaData(otaData([otaRecord(4, 0), otaRecord(4, 2)])).pending, true);
  assert.equal(parseOtaData(otaData([])).activeSlot, null);

  const corrupt = otaRecord(1, 2);
  corrupt[28] ^= 0xff;
  assert.equal(parseOtaData(otaData([corrupt])).activeSlot, null);
});

test('app description exposes version and project', () => {
  const desc = parseAppDesc(appDesc('0.8.7-rp', 'cpyos'));
  assert.deepEqual(desc, { valid: true, version: '0.8.7-rp', project: 'cpyos' });
  assert.equal(parseAppDesc(new Uint8Array(96)).valid, false);
});

test('version relation compares the numeric version, with or without a project prefix', () => {
  assert.equal(versionRelation('0.8.6-rp', '0.8.7-rp'), 'older');
  assert.equal(versionRelation('0.8.7-rp', '0.8.7'), 'same');
  assert.equal(versionRelation('0.9.0-rp', '0.8.7-rp'), 'newer');
  // A released image names itself with the git tag: scripts/install_plan.py reads
  // `cpyos-0.8.7` out of the asset this project actually shipped, so a leading project
  // word is part of the version rather than something to refuse.
  assert.equal(versionRelation('cpyos-0.8.7', '0.8.7-rp'), 'same');
  assert.equal(versionRelation('cpyos-0.8.7', 'cpyos-0.8.8'), 'older');
  // Strings that merely contain digits stay unparseable: treating a branch name as a
  // version would invent a downgrade warning out of nothing.
  assert.equal(versionRelation('backup/dev-pre-reconcile-202611', '0.8.8-rp'), 'unknown');
  assert.equal(versionRelation('202611', '0.8.8-rp'), 'unknown');
  assert.equal(versionRelation('', '0.8.7-rp'), 'unknown');
});