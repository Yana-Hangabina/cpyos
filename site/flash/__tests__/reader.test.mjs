import test from 'node:test';
import assert from 'node:assert/strict';

import { createReader } from '../reader.js';

const HEX = '0123456789abcdef';

function md5Stub(bytes) {
  const value = (bytes.length * 131 + (bytes[0] || 0)) >>> 0;
  return value.toString(16).padStart(8, '0').repeat(4);
}

function hexToBytes(text) {
  const out = new Uint8Array(text.length / 2);
  for (let i = 0; i < out.length; i += 1) out[i] = parseInt(text.slice(i * 2, i * 2 + 2), 16);
  return out;
}

function transportFor(data, { chunk = 512, digest = true, badDigest = false } = {}) {
  const frames = [];
  for (let at = 0; at < data.length; at += chunk) frames.push(data.slice(at, at + chunk));
  if (digest) {
    const text = md5Stub(data);
    const bytes = hexToBytes(badDigest ? text.replace(/^./, (c) => (c === '0' ? '1' : '0')) : text);
    frames.push(bytes);
  }
  const acks = [];
  return {
    acks,
    async read() {
      return frames.length ? frames.shift() : null;
    },
    async write(bytes) {
      acks.push(bytes[0] | (bytes[1] << 8) | (bytes[2] << 16) | (bytes[3] << 24));
    },
  };
}

function loaderWith(transport) {
  return {
    ESP_READ_FLASH: 210,
    async checkCommand() {
      return 0;
    },
    transport,
  };
}

test('a bounded read reassembles 512-byte frames, acks each and accepts the digest', async () => {
  const data = new Uint8Array(1200).map((_, index) => index & 0xff);
  const transport = transportFor(data);
  const read = createReader(loaderWith(transport), md5Stub);
  const out = await read(0x8000, data.length, '分区表');
  assert.deepEqual([...out], [...data]);
  assert.deepEqual(transport.acks, [512, 1024, 1200]);
});

test('empty SLIP frames are skipped instead of being taken as data', async () => {
  const data = new Uint8Array(700).map((_, index) => index & 0xff);
  const transport = transportFor(data);
  const original = transport.read.bind(transport);
  let empties = 2;
  transport.read = async () => {
    if (empties > 0) {
      empties -= 1;
      return new Uint8Array(0);
    }
    return original();
  };
  const out = await createReader(loaderWith(transport), md5Stub)(0x8000, data.length, '读取');
  assert.deepEqual([...out], [...data]);
});

test('a short frame aborts the read', async () => {
  const data = new Uint8Array(1200);
  const transport = transportFor(data);
  const frames = [];
  const read = transport.read.bind(transport);
  let served = 0;
  transport.read = async () => {
    served += 1;
    const frame = await read();
    if (served === 2 && frame) return frame.slice(0, 100);
    return frame;
  };
  await assert.rejects(createReader(loaderWith(transport), md5Stub)(0x8000, data.length, '读取'), /长度异常/);
});

test('a digest mismatch is an error, not a warning', async () => {
  const data = new Uint8Array(600);
  await assert.rejects(
    createReader(loaderWith(transportFor(data, { badDigest: true })), md5Stub)(0x8000, data.length, '读取'),
    /校验失败/,
  );
});

test('a refused read reports the stub status', async () => {
  const loader = { ESP_READ_FLASH: 210, async checkCommand() { return 7; }, transport: {} };
  await assert.rejects(createReader(loader, md5Stub)(0x8000, 512, '读取'), /状态 7/);
});

test('timeouts surface with the region label', async () => {
  const loader = {
    ESP_READ_FLASH: 210,
    async checkCommand() { return 0; },
    transport: { async read() { return null; }, async write() {} },
  };
  await assert.rejects(createReader(loader, md5Stub)(0x8000, 512, '分区表'), /分区表：/);
});