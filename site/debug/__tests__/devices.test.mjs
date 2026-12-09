import test from 'node:test';
import assert from 'node:assert/strict';

import { BANNED, DEVICES, detect, findCommand, PREFIX } from '../devices.js';

const devices = Object.values(DEVICES);

test('readpico 每条命令都带 CMD: 前缀', () => {
  for (const entry of DEVICES.readpico.commands) assert.ok(entry.command.startsWith(PREFIX.readpico), entry.command);
  assert.ok(DEVICES.readpico.probe.startsWith(PREFIX.readpico));
  assert.equal(PREFIX.readpico, 'CMD:');
});

test('plus 每条命令都不带前缀', () => {
  for (const entry of DEVICES.plus.commands) {
    assert.ok(!entry.command.startsWith('CMD:'), entry.command);
    assert.equal(entry.command, entry.command.trim());
    assert.doesNotMatch(entry.command, /\s/, entry.command);
  }
  assert.equal(PREFIX.plus, '');
  assert.equal(DEVICES.plus.probe, 'info');
});

test('探活命令与固件真源一致', () => {
  assert.equal(DEVICES.readpico.probe, 'CMD:PUSHSTATS');
  assert.equal(DEVICES.readpico.probeSource, 'src/main.cpp:2551');
  assert.equal(DEVICES.plus.probe, 'info');
  assert.equal(DEVICES.plus.probeSource, 'ports/metalio_plus/main/shell_demo.cpp:3063');
});

test('发版树黑名单命令一条都不在表里', () => {
  for (const device of devices) {
    for (const entry of device.commands) {
      const tokens = entry.command.replace(/^CMD:/, '').split(/\s+/).map((token) => token.toUpperCase());
      for (const banned of BANNED) {
        assert.ok(!tokens.includes(banned), `${entry.command} 撞上黑名单 ${banned}`);
        assert.ok(!entry.command.toUpperCase().includes(`${banned}DEMO`), entry.command);
      }
      assert.ok(!/DEMO$/.test(tokens[0]), entry.command);
    }
  }
  // PUTFILE/CAT/LS/RM/MOVE/UNLOCK 与任何 *DEMO 都不许出现
  const flat = devices.flatMap((device) => device.commands.map((entry) => entry.command.toUpperCase()));
  for (const banned of ['PUTFILE', 'CAT ', 'LS', 'RM ', 'MOVE', 'UNLOCK']) {
    assert.ok(flat.every((command) => !command.includes(banned)), banned);
  }
});

test('每条命令都注明固件出处', () => {
  for (const device of devices) {
    for (const entry of device.commands) {
      assert.ok(entry.label, entry.command);
      assert.ok(entry.note, entry.command);
      assert.match(entry.source, /\.(cpp|h):\d+/, entry.command);
    }
  }
});

test('detect 先从 ROM 行分辨 S31 与 S3（s31 含 s3 子串）', () => {
  assert.equal(detect('ESP-ROM:esp32s31-20231208\n'), 'plus');
  assert.equal(detect('ESP-ROM:esp32s3-20210327\n'), 'readpico');
});

test('detect 用启动横幅与命令回应兜底', () => {
  assert.equal(detect('plus boot: reset=1 wake=0\n'), 'plus');
  assert.equal(detect('Starting CrossPoint version 0.8.8\n'), 'readpico');
  assert.equal(detect('PUSHSTATS page=12 sweep=0\n'), 'readpico');
  assert.equal(detect('HEAPINFO internal free=96000 largest=45000 psram=6160000\n'), 'readpico');
  assert.equal(detect('dma free=51200 largest=45056\n'), 'plus');
  assert.equal(detect('imu: available (motion page turn 0)\n'), 'plus');
  assert.equal(detect('touch: present=1 held=0ms power=0\n'), 'plus');
});

test('detect 认得出 2026-12-09 浏览器会话里的真机行', () => {
  // e4p：周期心跳、EPD 计时、灰阶提交（均为真机原文）
  assert.equal(detect('I (62186786) PLUS: [hb] 62185 s alive=6214 int_free=79747 psram=9093184\n'), 'plus');
  assert.equal(detect('I (62192464) EpdTiming: phase cadence us: avg=14518 min=14507 max=14640 frames=48 completed=48 cycle=696ms\n'), 'plus');
  assert.equal(detect('I (62192475) PLUS: gray GL16 863ms\n'), 'plus');
  // Read Pico：10 s 内存心跳与启动收尾
  assert.equal(detect('[9986] [INF] [MEM] Free: 101960 bytes, Total: 327680 bytes, Min Free: 30000 bytes, MaxAlloc: 45056 bytes, RenderStkMin: 2000 bytes\n'), 'readpico');
  assert.equal(detect('[5607] [INF] [BOOT] boot 5607ms: boot 54 board 596 sd 644 stores 1125 panel 3807 splash 3915 frame 5607\n'), 'readpico');
  // 两台共有的行不能单独下结论（这条正是首版 detect 漏判的原因）
  assert.equal(detect('[62192552] [INF] [UI] home dashboard: standard content=674x1027 first=318\n'), null);
  assert.equal(detect('[62189665] [DBG] [ACT] Entering activity: My\n'), null);
});

test('猜不出型号返回 null，页面让用户手选', () => {
  assert.equal(detect(''), null);
  assert.equal(detect('   '), null);
  assert.equal(detect('some unrelated line\n'), null);
  assert.equal(detect('CCCC'), null);
});

test('findCommand 只认表里的命令', () => {
  assert.ok(findCommand('readpico', 'CMD:TASKS'));
  assert.equal(findCommand('readpico', 'CMD:PUTFILE /x'), null);
  assert.ok(findCommand('plus', 'dmaheap'));
  assert.equal(findCommand('plus', 'flash /sd/fw.bin'), null);
  assert.equal(findCommand('unknown', 'info'), null);
});