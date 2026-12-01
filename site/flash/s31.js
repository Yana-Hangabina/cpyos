/* ESP32-S31 download-mode helpers.
 *
 * The S31 is not a supported esp-web-tools target, and its ROM needs the
 * Espressif RAM stub to accept flash writes at a usable speed. The sequence
 * below is the one that has been flashing this board since 0.8.0: unlock the
 * ROM, upload the official stub, run it, then hand over to the normal
 * esptool-js flow. Kept in its own module so both the installer and any future
 * bench page use one copy.
 */

export const S31_STUB_SHA256 = 'bccb338d09714d35283048936056adc2ba4d2172a694ad1f79a08ed04cc242ad';

export async function loadS31Stub(sha256Hex) {
  const response = await fetch(new URL('../../vendor/plus-flasher/esp32s31-stub.json', import.meta.url), {
    cache: 'no-store',
  });
  if (!response.ok) throw new Error(`S31 下载程序加载失败（HTTP ${response.status}）`);
  const bytes = new Uint8Array(await response.arrayBuffer());
  if ((await sha256Hex(bytes)) !== S31_STUB_SHA256) throw new Error('S31 下载程序校验失败');
  const stub = JSON.parse(new TextDecoder().decode(bytes));
  if (stub.text_start !== 788533248 || stub.data_start !== 788647352 || stub.entry !== 788538252) {
    throw new Error('S31 下载程序地址不符合预期');
  }
  const decode = (text) => Uint8Array.from(atob(text), (char) => char.charCodeAt(0));
  stub.text = decode(stub.text);
  stub.data = decode(stub.data);
  return stub;
}

export async function prepareS31Download(loader) {
  if (loader.chip?.CHIP_NAME !== 'ESP32-S31' || loader.chip.IMAGE_CHIP_ID !== 32) {
    throw new Error('不是 ESP32-S31 下载口');
  }
  if (loader.secureDownloadMode) throw new Error('设备处于安全下载模式，无法写入');
  if (loader.IS_STUB) return;
  await loader.writeReg(0x20801018, 0x50d83aa1);
  await loader.writeReg(0x20801000, 0);
  await loader.writeReg(0x20801018, 0);
  await loader.writeReg(0x20801020, 0x50d83aa1);
  const swd = await loader.readReg(0x2080101c);
  await loader.writeReg(0x2080101c, (swd | 0x40000) >>> 0);
  await loader.writeReg(0x20801020, 0);
}

export async function runS31Stub(loader, stub, log = () => {}) {
  if (loader.IS_STUB) return;
  const block = loader.ESP_RAM_BLOCK;
  for (const [address, bytes] of [[stub.text_start, stub.text], [stub.data_start, stub.data]]) {
    if (!bytes.length) continue;
    await loader.memBegin(bytes.length, Math.ceil(bytes.length / block), block, address);
    for (let at = 0, sequence = 0; at < bytes.length; at += block, sequence += 1) {
      await loader.memBlock(bytes.subarray(at, at + block), sequence);
    }
  }
  await loader.memFinish(stub.entry);
  const hello = await loader.transport.read(5000);
  if (!hello || hello.length !== 4 || hello[0] !== 79 || hello[1] !== 72 || hello[2] !== 65 || hello[3] !== 73) {
    throw new Error('S31 下载程序启动握手失败');
  }
  loader.IS_STUB = true;
  await loader.applyUsbFlashWriteSize();
  log('S31 官方下载程序已运行');
}

export async function prepareS31Flash(loader, size) {
  if (!loader.IS_STUB) throw new Error('需要 S31 下载程序');
  if (size !== 0x1000000) throw new Error(`需要 16 MB Flash，检测到 ${Math.round(size / 1024 / 1024)} MB`);
  const request = new Uint8Array(24);
  const view = new DataView(request.buffer);
  [0, size, 0x10000, 0x1000, 0x100, 0xffff].forEach((value, index) => view.setUint32(index * 4, value, true));
  await loader.checkCommand('set SPI params', 0x0b, request, undefined, undefined, 5000);
  loader.info?.('Flash parameters: 16 MB / 64 KiB block / 4 KiB sector');
}

export async function resetS31(loader) {
  await loader.writeReg(0x20801018, 0x50d83aa1);
  await loader.writeReg(0x20801004, 2000);
  await loader.writeReg(0x20801000, 0xd0000102);
  await loader.writeReg(0x20801018, 0);
}