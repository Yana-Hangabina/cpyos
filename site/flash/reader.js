/* Bounded, verified flash reads over the esptool stub.
 *
 * The stock esptool-js readFlash() asks for a 4 KiB packet with a 1024-frame
 * window and returns as soon as it has the bytes, leaving the trailing MD5
 * frame in the transport buffer. On the ESP32-S31 the ROM/stub is chatty enough
 * that this loses track (measured on this project: a second 32 KiB read stalls).
 * This reader owns the whole exchange instead:
 *
 *   one 512-byte frame in flight, acknowledge its cumulative length, and compare
 *   the stub's final 16-byte MD5 digest with the local digest before returning.
 *
 * A mismatch is an error, not a warning: callers retry twice and then treat the
 * region as unknown, which turns into the conservative install path.
 */

const CHUNK = 512;
const FRAME_TIMEOUT_MS = 5000;
const EMPTY_FRAMES = 8;

function u32le(value) {
  return new Uint8Array([value & 0xff, (value >>> 8) & 0xff, (value >>> 16) & 0xff, (value >>> 24) & 0xff]);
}

async function nextFrame(loader, timeoutMs, stage) {
  for (let tries = 0; tries < EMPTY_FRAMES; tries += 1) {
    let frame;
    try {
      frame = await loader.transport.read(timeoutMs);
    } catch (error) {
      throw new Error(`${stage}：${error.message}`);
    }
    if (frame === null || frame === undefined) {
      throw new Error(`${stage}：设备 ${timeoutMs} ms 内没有返回数据`);
    }
    if (frame instanceof Uint8Array && frame.length === 0) continue;
    return frame;
  }
  throw new Error(`${stage}：收到过多空数据帧`);
}

/**
 * @param loader an ESPLoader with a running stub
 * @param md5 (bytes) => hex string, injected so the Node tests do not need one
 */
export function createReader(loader, md5) {
  return async function read(address, size, label = '读取') {
    if (!Number.isInteger(address) || !Number.isInteger(size) || size <= 0) {
      throw new Error(`${label}：范围无效`);
    }
    const budget = Math.max(15000, Math.ceil(size / 65536) * 1000);
    const deadline = Date.now() + budget;
    const request = new Uint8Array(16);
    const view = new DataView(request.buffer);
    view.setUint32(0, address, true);
    view.setUint32(4, size, true);
    view.setUint32(8, CHUNK, true);
    view.setUint32(12, 1, true);
    const status = await loader.checkCommand('read flash', loader.ESP_READ_FLASH, request, undefined, undefined, 5000);
    if (status !== 0) throw new Error(`${label}：设备拒绝读取（状态 ${status}）`);

    const out = new Uint8Array(size);
    let received = 0;
    while (received < size) {
      if (Date.now() > deadline) throw new Error(`${label}：读取超时（${received}/${size} 字节）`);
      const want = Math.min(CHUNK, size - received);
      const frame = await nextFrame(loader, FRAME_TIMEOUT_MS, label);
      if (frame.length !== want) {
        throw new Error(`${label}：数据包长度异常（期望 ${want}B，收到 ${frame.length}B）`);
      }
      out.set(frame, received);
      received += want;
      await loader.transport.write(u32le(received));
    }

    // The stub always closes a read with the MD5 of the whole range; consuming it
    // here is also what keeps the next command's frame aligned.
    const digest = await nextFrame(loader, FRAME_TIMEOUT_MS, label);
    if (digest.length !== 16) throw new Error(`${label}：缺少结束校验包`);
    const expected = md5(out);
    const actual = Array.from(digest, (byte) => byte.toString(16).padStart(2, '0')).join('');
    if (actual !== expected) throw new Error(`${label}：读回校验失败`);
    return out;
  };
}