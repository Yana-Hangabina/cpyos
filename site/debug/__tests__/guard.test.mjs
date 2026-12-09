/* D1 硬门禁：monitor.js 只能读。
 * 这些字符串一旦出现在源码里（哪怕在注释里），就说明有人把刷写/复位路径或写通道带进来了。
 * 只读监视器把 port 交回 ROM 下载模式、或往设备写字节，都会让"打开日志"变成"刷机"。 */
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

import { FILTERS, LOCK_NAME, OPEN_OPTIONS, SerialMonitor } from '../monitor.js';

const SOURCE = readFileSync(new URL('../monitor.js', import.meta.url), 'utf8');

const FORBIDDEN = ['loader.main', 'ESPLoader', 'setSignals', 'setDTR', 'setRTS', 'writable', 'port.write(', 'writer.write('];

test('monitor.js 不出现任何刷写/复位/写通道标记', () => {
  for (const token of FORBIDDEN) {
    assert.ok(!SOURCE.includes(token), `monitor.js 命中了禁止串：${token}`);
  }
});

test('monitor.js 用的是只读路径：requestPort → open → readable.getReader', () => {
  assert.match(SOURCE, /requestPort\(/);
  assert.match(SOURCE, /\.open\(/);
  assert.match(SOURCE, /\.readable\.getReader\(\)/);
  assert.match(SOURCE, /\.read\(\)/);
});

test('串口参数与 AGENTS 记录的实测值一致', () => {
  assert.deepEqual(FILTERS, [{ usbVendorId: 0x303a }]);
  assert.deepEqual(OPEN_OPTIONS, { baudRate: 115200, bufferSize: 65536 });
  assert.equal(LOCK_NAME, 'cpyos-serial-0x303a');
});

test('清理由 reader 取消开始，且不自动重连', () => {
  assert.match(SOURCE, /cancel\(\)/);
  assert.match(SOURCE, /releaseLock\(\)/);
  assert.doesNotMatch(SOURCE, /reconnect/i);
  assert.equal(typeof SerialMonitor.prototype.stop, 'function');
});