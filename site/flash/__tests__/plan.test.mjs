import test from 'node:test';
import assert from 'node:assert/strict';

import { decide, validatePlan } from '../plan.js';
import { ENGINE_PATH, PACKS, XIP_LAYOUT_KEY, digest, plan } from './fixtures.mjs';

const good = () => validatePlan(plan());

function hashFor(part, matches = true) {
  return { md5: matches ? part.md5 : digest(part.path, 7), matches };
}

function matchingState(overrides = {}) {
  const validated = good();
  const diffables = validated.parts.filter((part) => part.role === 'pack' || part.role === 'pdf-engine');
  return {
    chip: { id: 9, name: 'ESP32-S3', flashBytes: 0x1000000 },
    security: { secureBoot: false, encrypted: false },
    errors: [],
    table: validated.partitions,
    layoutKey: XIP_LAYOUT_KEY,
    otadata: { activeSlot: 0, pending: false },
    slots: [
      { index: 0, desc: { valid: true, version: '0.8.6-rp', project: 'cpyos' } },
      { index: 1, desc: { valid: false, version: '', project: '' } },
    ],
    hashes: Object.fromEntries(diffables.map((part) => [part.path, hashFor(part)])),
    ...overrides,
  };
}

test('plan validation rejects the shapes that would flash the wrong place', () => {
  assert.throws(() => validatePlan({ ...plan(), schema: 2 }), /schema/);
  assert.throws(() => validatePlan({ ...plan(), layoutKey: 'short' }), /layoutKey/);
  assert.throws(() => validatePlan({ ...plan(), slots: [] }), /slots/);
  const noSlot = plan();
  noSlot.parts = noSlot.parts.filter((part) => part.role !== 'app' || part.slot !== 1);
  assert.throws(() => validatePlan(noSlot), /槽 1/);
  const noDigest = plan();
  noDigest.parts = noDigest.parts.map((part) => (part.role === 'pack' ? { ...part, md5: undefined } : part));
  assert.throws(() => validatePlan(noDigest), /md5/);
  const outside = plan();
  outside.parts = outside.parts.map((part) => (part.role === 'pack' ? { ...part, offset: 0x1000000 } : part));
  assert.throws(() => validatePlan(outside), /超出|16 MB/);
  const badSlot = plan();
  badSlot.slots = [{ index: 0, offset: 0x1000000 }, badSlot.slots[1]];
  assert.throws(() => validatePlan(badSlot), /槽 0 超出/);
});

test('one image at two slots is the published shape; a shared address is not', () => {
  // scripts/install_plan.py places the release's single firmware in both app slots,
  // so the validator must not treat a repeated path as a mistake...
  const shared = good();
  const apps = shared.parts.filter((part) => part.role === 'app');
  assert.equal(apps.length, 2);
  assert.equal(new Set(apps.map((part) => part.path)).size, 1);
  assert.deepEqual(apps.map((part) => part.offset), [0x10000, 0x610000]);
  // ...but two different files aiming at one address, or two regions running into each
  // other, would have the later write destroy the earlier one.
  const collided = plan();
  collided.parts = collided.parts.map((part) => (part.role === 'pdf-engine'
    ? { ...part, offset: 0x10000 } : part));
  assert.throws(() => validatePlan(collided), /同时占用/);
  const overlapped = plan();
  overlapped.parts = overlapped.parts.map((part) => (part.role === 'boot-app0'
    ? { ...part, size: 0x3000 } : part));
  assert.throws(() => validatePlan(overlapped), /重叠/);
});

test('release descriptor must agree with the plan and be a factory install', () => {
  const withDescriptor = (overrides = {}) => {
    const base = plan();
    base.releaseDescriptor = {
      schemaVersion: 1, product: 'cpyos', boardId: base.device, chipId: base.chipId,
      layoutKey: base.layoutKey, artifactKind: 'factory', sha256: 'a'.repeat(64), ...overrides,
    };
    return base;
  };
  assert.doesNotThrow(() => validatePlan(withDescriptor()));
  assert.throws(() => validatePlan(withDescriptor({ artifactKind: 'ota-app' })), /artifactKind/);
  assert.throws(() => validatePlan(withDescriptor({ boardId: 'plus' })), /boardId/);
  assert.throws(() => validatePlan(withDescriptor({ layoutKey: 'b'.repeat(64) })), /layoutKey/);
});

test('same layout and identical bytes is an upgrade that only rewrites the app slots', () => {
  const decision = decide(good(), matchingState());
  assert.equal(decision.action, 'upgrade');
  assert.equal(decision.reason.code, 'layout');
  const roles = decision.parts.map((part) => part.role).sort();
  assert.deepEqual(roles, ['app', 'app']);
  assert.deepEqual(decision.slots, [0, 1]);
  assert.equal(decision.version.installed, '0.8.6-rp');
  assert.equal(decision.version.relation, 'older');
  assert.ok(decision.parts.every((part) => part.offset === 0x10000 || part.offset === 0x610000));
  assert.equal(decision.diff.engine, 'match');
});

test('a stale data pack is rewritten even when the layout matches', () => {
  const state = matchingState();
  state.hashes[PACKS[3].file] = { md5: digest('old-i18n'), matches: false };
  const decision = decide(good(), state);
  assert.equal(decision.action, 'upgrade');
  assert.deepEqual(decision.parts.filter((part) => part.role === 'pack').map((part) => part.name), ['i18n']);
  assert.equal(decision.diff.packs.i18n, 'write');
  assert.equal(decision.diff.packs.core, 'match');
});

test('a newer PDF engine shipped with the release is written on upgrade', () => {
  const state = matchingState();
  state.hashes[ENGINE_PATH] = { md5: digest('old-engine'), matches: false };
  const decision = decide(good(), state);
  assert.equal(decision.action, 'upgrade');
  assert.deepEqual(decision.parts.filter((part) => part.role === 'pdf-engine').map((part) => part.path), [ENGINE_PATH]);
  assert.equal(decision.diff.engine, 'write');
  // ...but an identical engine is left alone.
  assert.equal(decide(good(), matchingState()).diff.engine, 'match');
  assert.ok(!decide(good(), matchingState()).parts.some((part) => part.role === 'pdf-engine'));
});

test('an unreadable digest is rewritten rather than assumed current', () => {
  const state = matchingState();
  state.hashes[PACKS[4].file] = { md5: null, error: '读取失败' };
  state.hashes[ENGINE_PATH] = { md5: null, error: '读取失败' };
  const decision = decide(good(), state);
  assert.deepEqual(decision.parts.filter((part) => part.role === 'pack').map((part) => part.name), ['emoji']);
  assert.equal(decision.diff.packs.emoji, 'unknown');
  assert.equal(decision.diff.engine, 'unknown');
  assert.ok(decision.parts.some((part) => part.role === 'pdf-engine'));
});

test('a different layout is a full install that keeps settings by default', () => {
  const state = matchingState({ layoutKey: 'f'.repeat(64) });
  const decision = decide(good(), state);
  assert.equal(decision.action, 'install');
  assert.equal(decision.reason.code, 'layout');
  const roles = decision.parts.map((part) => part.role);
  for (const role of ['bootloader', 'partition-table', 'boot-app0', 'app', 'pdf-engine', 'pack']) {
    assert.ok(roles.includes(role), role);
  }
  assert.equal(decision.nvs, 'keep');
  assert.equal(decision.clearNvsAvailable, true);
  assert.equal(decision.diff.engine, 'write');
  const offsets = decision.parts.map((part) => part.offset);
  assert.deepEqual(offsets, [...offsets].sort((a, b) => a - b));
});

test('an unreadable table is treated as a full install', () => {
  const decision = decide(good(), matchingState({ table: null, layoutKey: null, errors: ['分区表：读取超时'] }));
  assert.equal(decision.action, 'install');
  assert.equal(decision.reason.code, 'unread');
});

test('wrong chip, secure boot and a small flash are refused', () => {
  assert.equal(decide(good(), matchingState({ chip: { id: 32, name: 'ESP32-S31', flashBytes: 0x1000000 } })).action, 'blocked');
  assert.equal(decide(good(), matchingState({ security: { secureBoot: true } })).action, 'blocked');
  assert.equal(decide(good(), matchingState({ security: { encrypted: true } })).action, 'blocked');
  assert.equal(decide(good(), matchingState({ chip: { id: 9, name: 'ESP32-S3', flashBytes: 0x400000 } })).action, 'blocked');
  // An unreadable flash size (0) must not be treated as "too small".
  assert.equal(decide(good(), matchingState({ chip: { id: 9, name: 'ESP32-S3', flashBytes: 0 } })).action, 'upgrade');
});

test('version relations turn into warnings without blocking', () => {
  const newer = matchingState();
  newer.slots = [
    { index: 0, desc: { valid: true, version: '0.9.0-rp', project: 'cpyos' } },
    newer.slots[1],
  ];
  assert.ok(decide(good(), newer).warnings.some((text) => text.includes('降级')));
  const same = matchingState();
  same.slots = [{ index: 0, desc: { valid: true, version: '0.8.7-rp', project: 'cpyos' } }, same.slots[1]];
  assert.ok(decide(good(), same).warnings.some((text) => text.includes('重新写入')));
  const pending = matchingState({ otadata: { activeSlot: 0, pending: true } });
  assert.ok(decide(good(), pending).warnings.some((text) => text.includes('上次更新')));
});