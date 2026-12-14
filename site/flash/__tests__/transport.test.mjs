import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

import { DEVICE_BY_CHIP, KIND_BY_CHIP, createTransport, resolvePlanUrl } from '../browser.js';

// Only the fields the transport constructors touch. Neither constructor opens
// the port or calls into navigator.*.
const PORT = {
  open: async () => {},
  close: async () => {},
  getInfo: () => ({}),
};

test('the S3 path uses the Web Serial transport, which has connect()/readLoop()', () => {
  const transport = createTransport(PORT, 's3');
  assert.equal(typeof transport.connect, 'function');
  assert.equal(typeof transport.readLoop, 'function');
});

test('the S31 path keeps its custom transport and the base connect()', () => {
  const transport = createTransport(PORT, 's31');
  assert.equal(typeof transport.connect, 'function');
  assert.equal(typeof transport.read, 'function');
});

test('browser.js never routes a Web Serial port into the WebUSB CH340 shim', () => {
  // WebUSBSerialPort is for WebUSB CH340, not navigator.serial ports. Using it
  // produced "this.transport.connect is not a function" for every S3 install
  // and masked the real S31 failure when the fallback ran.
  const source = readFileSync(new URL('../browser.js', import.meta.url), 'utf8');
  assert.doesNotMatch(source, /new\s+WebUSBSerialPort\s*\(/);
});

test('the chip table maps the S3 by its real id, not the S2 one', () => {
  // esptool-js: ESP32-S3 is IMAGE_CHIP_ID 9, ESP32-S2 is 2. Mapping 2 to the
  // Pico rejected every real S3 install with "不支持的芯片：ESP32-S3".
  assert.equal(DEVICE_BY_CHIP[9], 'readpico');
  assert.equal(KIND_BY_CHIP[9], 's3');
  assert.equal(DEVICE_BY_CHIP[32], 'plus');
  assert.equal(KIND_BY_CHIP[32], 's31');
  assert.equal(DEVICE_BY_CHIP[2], undefined);
  assert.equal(KIND_BY_CHIP[2], undefined);
});

test('a relative plan URL is made absolute before it is used as a base', () => {
  // new URL('.', planUrl) throws "Invalid base URL" when planUrl is relative.
  assert.equal(
    resolvePlanUrl('./downloads/0.8.8/install-plan-plus.json', 'https://example.com/cpyos/'),
    'https://example.com/cpyos/downloads/0.8.8/install-plan-plus.json',
  );
  assert.equal(
    resolvePlanUrl('downloads/0.8.8/install-plan-plus.json', 'https://example.com/cpyos/index.html'),
    'https://example.com/cpyos/downloads/0.8.8/install-plan-plus.json',
  );
});