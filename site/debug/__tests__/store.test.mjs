import test from 'node:test';
import assert from 'node:assert/strict';

import { BoundedStore, MAX_LINE_CHARS, TRUNCATED_MARK } from '../store.js';

const now = () => new Date('2026-12-05T00:00:00.000Z');
const encoder = new TextEncoder();

function store(options = {}) {
  return new BoundedStore({ now, ...options });
}

test('每行带 ISO 时间戳与来源前缀', () => {
  const s = store();
  s.append('hello', 'device');
  assert.equal(s.snapshot(), '[2026-12-05T00:00:00.000Z] [device] hello\n');
});

test('一段文本里的多行各成一行，空行不入库', () => {
  const s = store();
  s.append('a\n\nb\n', 'monitor');
  assert.equal(s.stats().lines, 2);
  assert.match(s.snapshot(), /\[monitor\] a\n/);
  assert.match(s.snapshot(), /\[monitor\] b\n/);
});

test('行数上限：超过就 shift 最旧的一行并计数', () => {
  const s = store({ maxLines: 3 });
  for (let i = 0; i < 6; i += 1) s.append(`line-${i}`);
  assert.equal(s.stats().lines, 3);
  assert.equal(s.dropped, 3);
  const text = s.snapshot();
  assert.doesNotMatch(text, /line-0/);
  assert.match(text, /line-5/);
});

test('字节上限单独生效：bytes 不越界，最旧行被移出', () => {
  const s = store({ maxBytes: 200, maxLines: 5000 });
  for (let i = 0; i < 20; i += 1) s.append(`payload-${i}`);
  assert.ok(s.bytes <= 200, `bytes=${s.bytes}`);
  assert.ok(s.stats().lines < 20);
  assert.match(s.snapshot(), /payload-19/);
  assert.equal(s.bytes, s.lines.reduce((sum, line) => sum + line.size, 0));
});

test('双约束同时存在：任一超标即丢最旧，而不是两个独立的环', () => {
  const s = store({ maxBytes: 100000, maxLines: 2 });
  for (let i = 0; i < 5; i += 1) s.append(`x${i}`);
  assert.equal(s.stats().lines, 2);
  assert.equal(s.dropped, 3);
  const tight = store({ maxBytes: 120, maxLines: 5000 });
  for (let i = 0; i < 5; i += 1) tight.append(`y${i}`);
  assert.ok(tight.bytes <= 120, `bytes=${tight.bytes}`);
  assert.equal(tight.stats().lines, 3);
  assert.equal(tight.dropped, 2);
});

test('超长行在 8192 字符处截断并带标记', () => {
  const s = store();
  s.append('A'.repeat(MAX_LINE_CHARS + 700));
  const body = s.snapshot().replace('[2026-12-05T00:00:00.000Z] [device] ', '').replace(/\n$/, '');
  assert.equal(body, 'A'.repeat(MAX_LINE_CHARS) + TRUNCATED_MARK);
});

test('单行超过总预算直接记 dropped，不占用预算', () => {
  const s = store({ maxBytes: 80 });
  s.append('Z'.repeat(200));
  assert.equal(s.stats().lines, 0);
  assert.equal(s.bytes, 0);
  assert.equal(s.dropped, 1);
});

test('subscribe 通知 append/clear，取消订阅后不再通知', () => {
  const s = store();
  let calls = 0;
  const off = s.subscribe(() => { calls += 1; });
  s.append('a');
  s.clear();
  assert.equal(calls, 2);
  off();
  s.append('b');
  assert.equal(calls, 2);
  assert.equal(s.stats().bytes, encoder.encode(s.snapshot()).length);
});

test('clear 归零 lines/bytes/dropped', () => {
  const s = store({ maxLines: 1 });
  s.append('a');
  s.append('b');
  assert.ok(s.dropped > 0);
  s.clear();
  assert.deepEqual(s.stats(), { lines: 0, bytes: 0, kib: 0, dropped: 0 });
  assert.equal(s.snapshot(), '');
});

test('入 store 前已脱敏：敏感行不进缓冲，屏幕上也就看不到', () => {
  const s = store();
  s.append('loginpass=Sw0rdfish\nMEM free=96000\n');
  assert.doesNotMatch(s.snapshot(), /Sw0rdfish/);
  assert.match(s.snapshot(), /MEM free=96000/);
});

test('kib 是向上取整的字节计数，便于计数条显示', () => {
  const s = store();
  s.append('a');
  assert.equal(s.stats().kib, Math.ceil(s.stats().bytes / 1024));
});