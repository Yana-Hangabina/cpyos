/* Browser glue for the CPYOS installer: port, esptool session, plan, progress.
 *
 * The decision itself lives in plan.js and the write sequence in session.js;
 * this module only owns the parts that need a browser (Web Serial, esptool-js,
 * fetch) and must stay thin enough that the interesting logic is testable
 * without hardware.
 *
 * Order matters at two points:
 *  - requestPort() runs first, inside the click handler, so the chooser keeps
 *    the user gesture; the plan and images are fetched after that.
 *  - the device is identified before the plan is believed: if the two disagree
 *    (wrong device card, wrong cable) the session reconnects with the other
 *    flow rather than flashing anything.
 */

import SparkMD5 from '../vendor/plus-flasher/spark-md5-3.0.2.js';
import { ESPLoader, Transport } from '../vendor/plus-flasher/esptool-js-0.7.0.js';
import { S31Transport } from '../vendor/plus-flasher/s31-transport.js';
import * as s31 from './s31.js';
import { sha256Hex } from './format.js';
import { createReader } from './reader.js';
import { detect } from './detect.js';
import { decide, validatePlan } from './plan.js';
import { program } from './session.js?v=20261202-session';
import { t } from './text.js';

const FILTERS = [{ usbVendorId: 0x303a }];
// esptool-js IMAGE_CHIP_ID: S3 is 9, S31 is 32. 2 is ESP32-S2 and must never
// be read as a Pico -- that mix-up rejected every real S3 install.
export const DEVICE_BY_CHIP = { 9: 'readpico', 32: 'plus' };
export const KIND_BY_CHIP = { 9: 's3', 32: 's31' };

let cancelled = false;

export function cancel() {
  cancelled = true;
}

export function md5Hex(bytes) {
  return SparkMD5.ArrayBuffer.hash(bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength));
}

function securityFlags(info) {
  const flags = info?.parsedFlags || {};
  let bits = 0;
  for (let value = info?.flashCryptCnt ?? 0; value; value >>>= 1) bits += value & 1;
  return {
    secureBoot: Boolean(flags.SECURE_BOOT_EN || flags.SECURE_DOWNLOAD_ENABLE),
    encrypted: (bits & 1) === 1 || Boolean(flags.FLASH_ENCRYPTION_EN),
  };
}

const CONNECT_TIMEOUT_MS = 30000;
const KIND_LABEL = { s3: 'S3', s31: 'S31' };

function withTimeout(promise, ms, message) {
  let timer;
  const deadline = new Promise((_, reject) => {
    timer = setTimeout(() => reject(new Error(message)), ms);
  });
  return Promise.race([promise, deadline]).finally(() => clearTimeout(timer));
}

/**
 * Build the esptool-js transport for a Web Serial port.
 *
 * The stock `Transport` owns a Web Serial port, its SLIP reader and connect().
 * `WebUSBSerialPort` is the WebUSB/CH340 implementation: it has open/read/write
 * but no connect() or readLoop(), so passing it to ESPLoader fails at
 * `await this.transport.connect(...)` with "this.transport.connect is not a
 * function". The S31 keeps its own transport for the chattier ROM/stub.
 */
export function createTransport(port, kind) {
  return kind === 's31' ? new S31Transport(port) : new Transport(port, false, true);
}

/**
 * Resolve a plan URL against the page. run() uses new URL('.', planUrl) to make
 * the base for every part, and that constructor rejects a relative base.
 */
export function resolvePlanUrl(planUrl, baseHref = document.baseURI) {
  return new URL(planUrl, baseHref).toString();
}

async function openLoader(loader, kind) {
  const timeout = kind === 's31'
    ? t('flash.err.s31timeout', 'S31 下载握手超时。请关闭串口监视器或其它刷机页，拔掉 USB，按住 AI（BOOT）再插上，进入下载模式后重试。')
    : t('flash.err.s3timeout', 'S3 握手超时。请拔插 USB 后重试；Read Pico 没有按键下载模式。');
  try {
    await withTimeout(loader.main('usb_reset'), CONNECT_TIMEOUT_MS, timeout);
  } catch (error) {
    await disconnect(loader, null);
    throw error;
  }
}

async function connectWithKind(port, kind, log) {
  const terminal = {
    clean() {},
    write: (text) => log(String(text).trimEnd()),
    writeLine: (text) => log(String(text).trimEnd()),
  };
  const transport = createTransport(port, kind);
  if (kind === 's31') {
    const stub = await s31.loadS31Stub(sha256Hex);
    const loader = new ESPLoader({
      transport,
      baudrate: 115200,
      romBaudrate: 115200,
      serialOptions: { bufferSize: 65536 },
      terminal,
    });
    const originalRunStub = loader.runStub.bind(loader);
    loader.runStub = async () => {
      // The user may have picked the Plus card but plugged in a Pico: let the
      // stock stub carry a non-S31 chip so the mismatch is detected afterwards
      // instead of failing somewhere inside the S31 ROM unlock.
      if (loader.chip?.IMAGE_CHIP_ID !== 32) return originalRunStub();
      await s31.prepareS31Download(loader);
      await s31.runS31Stub(loader, stub, log);
      return loader.chip;
    };
    await openLoader(loader, kind);
    loader.runStub = originalRunStub;
    return { loader, kind };
  }
  const loader = new ESPLoader({
    transport,
    baudrate: 921600,
    romBaudrate: 115200,
    serialOptions: { bufferSize: 65536 },
    terminal,
  });
  await openLoader(loader, kind);
  return { loader, kind };
}

async function disconnect(loader, port) {
  if (loader?.transport?.disconnect) {
    try {
      await loader.transport.disconnect();
    } catch (error) {
      /* the port may already be closed */
    }
  }
  try {
    if (port?.readable || port?.writable) await port.close();
  } catch (error) {
    /* already closed */
  }
}

async function connectAny(port, preferred, log) {
  const alternate = preferred === 's31' ? 's3' : 's31';
  try {
    return await connectWithKind(port, preferred, log);
  } catch (first) {
    // A failed first attempt leaves the transport unusable; close and try the
    // other flow once. The S31 ROM and the S3 USB-JTAG reset do not always
    // tolerate one another's traffic.
    log(t('flash.log.failWith', '按 {kind} 方式连接失败：{message}', { kind: KIND_LABEL[preferred], message: first.message }));
    await disconnect(null, port);
    try {
      return await connectWithKind(port, alternate, log);
    } catch (second) {
      // Never let the fallback's error hide why the first flow failed. The
      // user only sees one message, so it has to name both and the recovery.
      log(t('flash.log.failWith', '按 {kind} 方式连接失败：{message}', { kind: KIND_LABEL[alternate], message: second.message }));
      throw new Error(
        t('flash.log.failBoth', '连接设备失败。{kind1}：{message1}；{kind2}：{message2}。请确认设备已进入下载模式：拔掉 USB，按住 AI（BOOT）不放，再插上 USB，电脑出现串口后松手。', {
          kind1: KIND_LABEL[preferred], message1: first.message,
          kind2: KIND_LABEL[alternate], message2: second.message,
        }),
      );
    }
  }
}

async function fetchPlan(url) {
  const response = await fetch(url, { cache: 'no-store' });
  if (response.status === 404) {
    throw new Error(t('flash.err.noPlan', '这个版本没有网页安装清单（可能尚未生成），请下载完整安装包按文档手动刷写'));
  }
  if (!response.ok) throw new Error(t('flash.err.planHttp', '找不到安装清单（HTTP {status}）', { status: response.status }));
  return validatePlan(await response.json());
}

async function reset(loader, kind) {
  try {
    if (kind === 's31') await s31.resetS31(loader);
    else await loader.after('hard_reset');
  } catch (error) {
    /* the reset is best-effort; the port close below always runs */
  }
}

/**
 * @param {object} options
 * @param {{readpico?: string, plus?: string}} options.planUrls plan URLs; relative values are resolved against the page
 * @param {'readpico'|'plus'} options.preferred device card the user picked
 * @param {object} options.ui callbacks (see README "installer events")
 */
import { acquireSerialLock } from '../serial-lock.js';

export async function run({ planUrls, preferred = 'readpico', ui }) {
  if (!navigator.serial) throw new Error(t('flash.err.noSerial', '当前浏览器不支持 Web Serial，请用桌面版 Chrome 或 Edge 打开本页。'));
  cancelled = false;
  const log = (text) => ui.log?.(text);
  const stage = (phase, text, fraction) => ui.stage?.({ phase, text, fraction });

  let releaseLock = () => {};
  let port = null;
  let loader = null;
  let kind = preferred === 'plus' ? 's31' : 's3';
  let connected = false;
  let finished = false;
  try {
    // Same lock as site/debug: the debug console must not hold the port while an
    // install runs, and vice versa. Acquired before the chooser so two tabs cannot
    // both prompt and then race for the device.
    releaseLock = await acquireSerialLock();
    stage('select', t('flash.stage.select', '请选择设备串口…'), 0);
    port = await navigator.serial.requestPort({ filters: FILTERS });

    stage('connect', t('flash.stage.connect', '正在连接并识别芯片…'), 0.05);
    ({ loader, kind } = await connectAny(port, kind, log));
    connected = true;
    let chip = {
      id: loader.chip?.IMAGE_CHIP_ID,
      name: loader.chip?.CHIP_NAME || t('flash.unknownChip', '未知芯片'),
    };
    const expectedKind = KIND_BY_CHIP[chip.id];
    if (!expectedKind) throw new Error(t('flash.unsupportedChip', '不支持的芯片：{name}', { name: chip.name }));
    if (expectedKind !== kind) {
      log(t('flash.switchKind', '检测到 {name}，改用对应的连接方式', { name: chip.name }));
      await disconnect(loader, port);
      ({ loader, kind } = await connectAny(port, expectedKind, log));
      chip = { id: loader.chip?.IMAGE_CHIP_ID, name: loader.chip?.CHIP_NAME || t('flash.unknownChip', '未知芯片') };
    }

    const deviceKey = DEVICE_BY_CHIP[chip.id];
    ui.device?.(deviceKey);

    const security = await loader.getSecurityInfo().catch(() => null);
    const flashLabel = await loader.detectFlashSize();
    const detected = loader.flashSizeBytes(flashLabel);
    const flashBytes = detected > 0 ? detected : 0;  // -1 = unknown, not "0 MB"
    const mac = await loader.chip.readMac(loader).catch(() => '');
    chip.flashBytes = flashBytes;
    chip.mac = mac;
    log(`${chip.name} · ${mac || t('flash.unknownMac', 'MAC 未知')} · ${Math.round(flashBytes / 1024 / 1024)} MB Flash`);

    const planHref = planUrls[deviceKey];
    if (!planHref) throw new Error(t('flash.err.noPlanDevice', '这个版本没有该设备的网页安装清单，请下载完整包按文档手动刷写。'));
    const planUrl = resolvePlanUrl(planHref);
    stage('plan', t('flash.stage.plan', '正在读取安装清单…'), 0.1);
    const plan = await fetchPlan(planUrl);

    if (kind === 's31') await s31.prepareS31Flash(loader, flashBytes);

    const read = createReader(loader, md5Hex);
    // flashMd5sum is computed on the device and returns 16 bytes: the cheapest
    // exact way to ask "is this region already the release bytes?".
    const hash = async (address, size) => String(await loader.flashMd5sum(address, size)).toLowerCase();
    stage('inspect', t('flash.stage.inspect', '正在识别设备上的固件、数据包与 PDF 引擎…'), 0.15);
    const state = await detect(plan, { read, hash, chip, security: securityFlags(security) });
    const decision = decide(plan, state);
    await ui.decision?.({ chip, state, decision, plan });
    if (decision.action === 'blocked') {
      ui.blocked?.(decision.reason.text);
      return;
    }
    if (cancelled) {
      ui.cancelled?.();
      return;
    }
    const answer = await ui.confirm?.({ decision, plan });
    if (!answer?.go) {
      ui.cancelled?.();
      return;
    }
    if (cancelled) {
      ui.cancelled?.();
      return;
    }

    const base = new URL('.', planUrl).toString();
    const fetchPart = async (part) => {
      const response = await fetch(new URL(part.path, base), { cache: 'no-store' });
      if (!response.ok) throw new Error(t('flash.err.download', '下载 {path} 失败（HTTP {status}）', { path: part.path, status: response.status }));
      return new Uint8Array(await response.arrayBuffer());
    };

    const totalParts = decision.parts.length;
    stage('download', t('flash.stage.downloadTotal', '正在下载 {count} 个安装分段…', { count: totalParts }), 0.2);
    const result = await program({
      plan,
      decision,
      state,
      loader,
      io: { read, md5: md5Hex, fetchPart },
      options: { clearNvs: Boolean(answer.clearNvs) },
      onStage: (event) => {
        if (event.stage === 'download') {
          stage('download', t('flash.stage.download', '正在下载安装包 {done}/{total}', { done: event.done, total: event.total }), 0.2 + (0.2 * event.done) / event.total);
        } else if (event.stage === 'write') {
          const share = totalParts ? (event.index + event.written / event.total) / totalParts : 0;
          stage('write', t('flash.stage.write', '正在写入，请保持 USB 连接…'), 0.4 + 0.4 * Math.min(1, share));
        } else if (event.stage === 'verify') {
          stage('verify', t('flash.stage.verify', '正在复核写入 {done}/{total}', { done: event.done, total: event.total }), 0.8 + (0.1 * event.done) / event.total);
        } else if (event.stage === 'settings') {
          stage('settings', t('flash.stage.settings', '正在清除设备设置…'), 0.92);
        } else if (event.stage === 'readback') {
          stage('readback', t('flash.stage.readback', '正在复核分区与启动记录…'), 0.96);
        }
      },
    });

    stage('restart', t('flash.stage.restart', '刷写完成，正在重启设备…'), 0.99);
    await reset(loader, kind);
    finished = true;
    ui.done?.({ plan, decision, result });
  } catch (error) {
    const message = error?.name === 'NotFoundError' ? t('flash.status.cancelled', '已取消，没有写入任何内容。') : error?.message || String(error);
    ui.error?.(message);
  } finally {
    if (connected && !finished) await reset(loader, kind);
    await disconnect(loader, port);
    releaseLock();
  }
}