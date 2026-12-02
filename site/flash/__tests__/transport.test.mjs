import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

import { createTransport } from '../browser.js';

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