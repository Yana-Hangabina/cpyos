import test from 'node:test';
import assert from 'node:assert/strict';

import { BoundedStore } from '../store.js';
import { LogFramer, PortOwner, SerialMonitor } from '../monitor.js';

const encoder = new TextEncoder();
const tick = (ms = 20) => new Promise((resolve) => setTimeout(resolve, ms));
const now = () => new Date('2026-12-05T00:00:00.000Z');

/** 假 Web Serial 口：记录每次调用，push() 往读流里塞字节。 */
function fakePort() {
  const calls = { open: 0, close: 0, cancel: 0, setSignals: 0, setDTR: 0, setRTS: 0, forget: 0 };
  let controller;
  const stream = new ReadableStream({
    start(c) {
      controller = c;
    },
    cancel() {
      calls.cancel += 1;
    },
  });
  return {
    calls,
    readable: stream,
    writable: null,
    async open(options) {
      calls.open += 1;
      calls.openOptions = options;
    },
    async close() {
      calls.close += 1;
    },
    setSignals() {
      calls.setSignals += 1;
    },
    setDTR() {
      calls.setDTR += 1;
    },
    setRTS() {
      calls.setRTS += 1;
    },
    forget() {
      calls.forget += 1;
    },
    push(text) {
      controller.enqueue(encoder.encode(text));
    },
    fail(error) {
      controller.error(error);
    },
  };
}

function rig({ port = fakePort(), locks, access = new PortOwner(), onState } = {}) {
  const store = new BoundedStore({ now });
  const requested = [];
  const monitor = new SerialMonitor({
    store,
    access,
    locks,
    onState,
    requestPort: async () => {
      requested.push(port);
      return port;
    },
  });
  return { store, port, monitor, access, requested };
}

test('connect 只 open 一次，参数固定 115200/65536，泵到日志里', async () => {
  const states = [];
  const { store, port, monitor } = rig({ onState: (phase) => states.push(phase) });
  await monitor.connect();
  assert.equal(port.calls.open, 1);
  assert.deepEqual(port.calls.openOptions, { baudRate: 115200, bufferSize: 65536 });
  assert.ok(states.includes('connected'));

  port.push('Starting CrossPoint version 0.8.8\n');
  port.push('MEM free=96000 largest=45000\n');
  await tick();
  assert.match(store.snapshot(), /Starting CrossPoint version 0\.8\.8/);
  assert.match(store.snapshot(), /\[device\] MEM free=96000/);
  await monitor.stop();
});

test('全程零 setSignals/setDTR/setRTS，也不 forget', async () => {
  const { port, monitor } = rig();
  await monitor.connect();
  port.push('boot\n');
  await tick(10);
  await monitor.stop();
  assert.equal(port.calls.setSignals + port.calls.setDTR + port.calls.setRTS, 0);
  assert.equal(port.calls.forget, 0);
});

test('stop 释放顺序：cancel → close，且可重复调用幂等', async () => {
  const { port, monitor } = rig();
  await monitor.connect();
  await Promise.all([monitor.stop(), monitor.stop()]);
  await monitor.stop();
  assert.equal(port.calls.cancel, 1);
  assert.equal(port.calls.close, 1);
});

test('已 acquire 但 reader 未就绪时 stop 抛 serial_connection_pending 且不释放属主', async () => {
  const port = fakePort();
  let release;
  const gate = new Promise((resolve) => { release = resolve; });
  const access = new PortOwner();
  const monitor = new SerialMonitor({
    store: new BoundedStore({ now }),
    access,
    requestPort: () => gate,
  });
  const connecting = monitor.connect();
  await assert.rejects(() => monitor.stop(), /serial_connection_pending/);
  assert.equal(access.owner, monitor, '属主必须留给正在连接的会话');
  release(port);
  await connecting;
  assert.equal(port.calls.open, 1);
  await monitor.stop();
  assert.equal(access.owner, null);
});

test('读错只回调状态，不自动重连', async () => {
  const states = [];
  const { store, port, monitor, requested } = rig({ onState: (phase, error) => states.push([phase, error?.message]) });
  await monitor.connect();
  port.fail(new Error('device_disconnected'));
  await tick(30);
  assert.equal(requested.length, 1, '不得自动重新 requestPort');
  assert.equal(port.calls.close, 1);
  assert.ok(states.some(([phase, message]) => phase === 'error' && message === 'device_disconnected'));
  assert.match(store.snapshot(), /不会自动重连/);
  assert.equal(monitor.busy, false);
});

test('stop 后可以再开新会话（一次会话只 open 一次，不是永不再开）', async () => {
  const { monitor, port } = rig();
  await monitor.connect();
  await monitor.stop();
  await monitor.connect();
  assert.equal(port.calls.open, 2);
  await monitor.stop();
});

test('进程内属主冲突报 serial_port_busy，不碰第二个口', async () => {
  const access = new PortOwner();
  const first = rig({ access });
  const second = rig({ access });
  await first.monitor.connect();
  await assert.rejects(() => second.monitor.connect(), /serial_port_busy/);
  assert.equal(second.requested.length, 0);
  await first.monitor.stop();
  assert.equal(access.owner, null);
});

test('同一监视器重复 connect 报 serial_session_open', async () => {
  const { monitor } = rig();
  await monitor.connect();
  await assert.rejects(() => monitor.connect(), /serial_session_open/);
  await monitor.stop();
});

test('跨标签页锁：拿不到 ifAvailable 就报"另一个标签页正在操作设备"', async () => {
  const locks = {
    calls: [],
    request(name, options, callback) {
      this.calls.push({ name, options });
      return Promise.resolve(callback(null));
    },
  };
  const { monitor, requested } = rig({ locks });
  await assert.rejects(() => monitor.connect(), /serial_locked_elsewhere/);
  assert.equal(requested.length, 0, '拿不到锁就不许选口');
  assert.equal(locks.calls[0].name, 'cpyos-serial-0x303a');
  assert.equal(locks.calls[0].options.ifAvailable, true);
});

test('跨标签页锁：拿到后一直持到 stop 才还', async () => {
  const locks = {
    request(name, options, callback) {
      return Promise.resolve(callback({ name }));
    },
  };
  const { monitor, access } = rig({ locks });
  await monitor.connect();
  assert.equal(access.owner, monitor);
  await monitor.stop();
  assert.equal(access.owner, null);
});

test('读错与手动断开撞在一起时，端口只 close 一次', async () => {
  const { port, monitor, access } = rig();
  await monitor.connect();
  port.fail(new Error('boom'));
  await monitor.stop().catch(() => {});
  await tick(10);
  assert.equal(port.calls.close, 1);
  assert.equal(access.owner, null);
});

test('分帧器丢弃自家控制帧，并把跨块 UTF-8 拼回一行', () => {
  const store = new BoundedStore({ now });
  const framer = new LogFramer(store);
  const line = '中文日志 OK\n';
  const bytes = encoder.encode(line);
  framer.push(bytes.slice(0, 4));
  framer.push(bytes.slice(4));
  framer.push(encoder.encode('@CPYOS {"id":1}\n@PINKOS_INIT {"id":2}\n'));
  framer.finish();
  assert.match(store.snapshot(), /中文日志 OK/);
  assert.doesNotMatch(store.snapshot(), /@CPYOS/);
  assert.doesNotMatch(store.snapshot(), /@PINKOS/);
});

test('超长无换行数据截断成一行带标记，后续到换行为止不再入库', () => {
  const store = new BoundedStore({ now });
  const framer = new LogFramer(store);
  framer.push(encoder.encode('B'.repeat(9000)));
  framer.push(encoder.encode('tail-should-be-dropped\nnext\n'));
  framer.finish();
  const text = store.snapshot();
  assert.match(text, /\[超长行已截断\]/);
  assert.doesNotMatch(text, /tail-should-be-dropped/);
  assert.match(text, /next/);
});