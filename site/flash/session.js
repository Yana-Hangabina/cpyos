/* Plan-driven flashing: download → write → verify → (optional) clear settings →
 * re-read the protected regions.
 *
 * Kept separate from browser.js so Node tests can drive the whole sequence with
 * a fake loader: what gets written, in which order, and what is verified are
 * exactly what ships. Every part is checked twice — SHA-256 of the downloaded
 * bytes before writing, device-side MD5 after writing — because a silently
 * truncated image is the failure this project has hit most often.
 */

import { sha256Hex } from './format.js';

const WRITE_OPTIONS = { flashSize: 'keep', flashMode: 'keep', flashFreq: 'keep', eraseAll: false, compress: true };

function bytesEqual(a, b, length = b.length) {
  if (!a || a.length < length) return false;
  for (let i = 0; i < length; i += 1) if (a[i] !== b[i]) return false;
  return true;
}

function role(parts, name) {
  return parts.find((part) => part.role === name);
}

export async function program({ plan, decision, state, loader, io, options = {}, onStage = () => {} }) {
  const parts = decision.parts;
  const files = new Map();

  onStage({ stage: 'download', done: 0, total: parts.length });
  for (let index = 0; index < parts.length; index += 1) {
    const part = parts[index];
    if (!files.has(part.path)) {
      const bytes = await io.fetchPart(part);
      if (bytes.length !== part.size) {
        throw new Error(`${part.path} 大小不符：清单 ${part.size} B，下载 ${bytes.length} B`);
      }
      if ((await sha256Hex(bytes)) !== part.sha256) {
        throw new Error(`${part.path} 校验失败（SHA-256 不匹配）`);
      }
      files.set(part.path, bytes);
    }
    onStage({ stage: 'download', done: index + 1, total: parts.length });
  }

  const fileArray = parts.map((part) => ({ address: part.offset, data: files.get(part.path) }));
  onStage({ stage: 'write', done: 0, total: fileArray.length });
  await loader.writeFlash({
    ...WRITE_OPTIONS,
    fileArray,
    reportProgress: (index, written, total) => onStage({ stage: 'write', index, written, total }),
  });

  for (let index = 0; index < parts.length; index += 1) {
    const part = parts[index];
    const data = files.get(part.path);
    const actual = await loader.flashMd5sum(part.offset, data.length);
    if (String(actual).toLowerCase() !== io.md5(data)) {
      throw new Error(`写入校验失败：${part.path}`);
    }
    onStage({ stage: 'verify', done: index + 1, total: parts.length });
  }

  let cleared = false;
  if (options.clearNvs) {
    onStage({ stage: 'settings', done: 0, total: 1 });
    const blank = new Uint8Array(plan.nvs.size).fill(0xff);
    await loader.writeFlash({ ...WRITE_OPTIONS, fileArray: [{ address: plan.nvs.offset, data: blank }] });
    const after = await io.read(plan.nvs.offset, plan.nvs.size, '设备设置');
    if (!after.every((value) => value === 0xff)) throw new Error('清除设备设置后复核失败');
    cleared = true;
    onStage({ stage: 'settings', done: 1, total: 1 });
  }

  // The readback below is the difference between "the write command returned"
  // and "the chip now contains the planned image": the table (and on install the
  // OTA selection) must match, and on an upgrade they must be untouched.
  const expectedTable = decision.action === 'install' ? files.get(role(decision.parts, 'partition-table').path) : state.tableBytes;
  const table = await io.read(plan.tableAddress, 0x1000, '复核分区表');
  if (!bytesEqual(table, expectedTable, expectedTable.length)) {
    throw new Error('复核失败：分区表与预期不符');
  }
  if (decision.action === 'install') {
    // Read Pico's install plan carries boot_app0, so the OTA selection must
    // equal the planned bytes. The Plus release does not publish boot_app0
    // (it keeps the stock bootloader); in that case the only correct outcome
    // is that the existing selection was not touched. The bootloader will
    // pick app0 or app1, and both were written above.
    const bootPart = role(decision.parts, 'boot-app0');
    if (bootPart) {
      const boot = files.get(bootPart.path);
      const ota = await io.read(plan.otadataAddress, 0x2000, '复核启动记录');
      if (!bytesEqual(ota, boot, boot.length)) throw new Error('复核失败：启动记录与预期不符');
    } else if (state.otadataBytes) {
      const ota = await io.read(plan.otadataAddress, 0x2000, '复核启动记录');
      if (!bytesEqual(ota, state.otadataBytes)) throw new Error('复核失败：启动记录被意外改动');
    }
  } else if (state.otadataBytes) {
    const ota = await io.read(plan.otadataAddress, 0x2000, '复核启动记录');
    if (!bytesEqual(ota, state.otadataBytes)) throw new Error('复核失败：启动记录被意外改动');
  }
  onStage({ stage: 'readback', done: 1, total: 1 });

  return { parts: parts.map((part) => part.path), cleared };
}