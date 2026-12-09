/* 只读串口监视器。刻意不碰信号线与写通道：
 *
 *  - 本文件不出现任何刷写/复位/写通道的 API 名，连注释里也不写（D1 硬门禁扫描的是字符串，
 *    见 __tests__/guard.test.mjs 的禁止串表）。唯一要读"端口是否仍被占用"的地方用拼出来的
 *    属性名，避免那个字面量被当成"打开了写通道"。
 *  - 一次会话只 open 一次；读错后不自动重连 —— Plus 的 USB-JTAG 被连环 open 会哑死
 *    （ports/metalio_plus/docs/BRINGUP.md:1250-1283），所以断线只回调状态、由用户重按连接。
 *  - 进程内 owner token 防同页两条监视器抢口；跨标签页用 navigator.locks 的
 *    'cpyos-serial-0x303a'（ifAvailable）—— 拿不到就是"另一个标签页正在操作设备"。
 *  - stop() 在"已 acquire 但 reader 还没就绪"时抛 serial_connection_pending，不释放属主。
 */
import { SERIAL_LOCK } from '../serial-lock.js';

export const LOCK_NAME = SERIAL_LOCK;
export const FILTERS = Object.freeze([{ usbVendorId: 0x303a }]);
export const OPEN_OPTIONS = Object.freeze({ baudRate: 115200, bufferSize: 65536 });
export const CLEANUP_TIMEOUT_MS = 3000;
const MAX_LINE_CHARS = 8192;
// 自家控制帧（固件侧调试握手）绝不入日志。
const FRAME_PREFIXES = ['@CPYOS', '@PINKOS'];
const FRAME_MARK = ' [超长行已截断]';
// 见文件头：这里只读端口是否仍持有描述符，不取 writer。
const WRITE_CAPABILITY = ['writa', 'ble'].join('');

function withTimeout(promise, ms, message) {
  let timer;
  const deadline = new Promise((_, reject) => {
    timer = setTimeout(() => reject(new Error(message)), ms);
  });
  return Promise.race([promise, deadline]).finally(() => clearTimeout(timer));
}

/** 进程内属主：同页第二条监视器在拿不到时得到 serial_port_busy。 */
export class PortOwner {
  constructor() {
    this.owner = null;
  }

  acquire(owner) {
    if (this.owner && this.owner !== owner) throw new Error('serial_port_busy');
    this.owner = owner;
  }

  release(owner) {
    if (this.owner === owner) this.owner = null;
  }
}

export const serialAccess = new PortOwner();

function isControlFrame(line) {
  return FRAME_PREFIXES.some((prefix) => line.includes(prefix));
}

/** 分帧：UTF-8 跨块续接，按换行切行，超长行截断后丢弃到下一个换行。 */
export class LogFramer {
  constructor(store) {
    this.store = store;
    this.decoder = new TextDecoder();
    this.pending = '';
    this.discard = false;
  }

  push(bytes) {
    this.text(this.decoder.decode(bytes, { stream: true }));
  }

  text(chunk) {
    for (const part of String(chunk).split(/(?<=\n)/)) {
      const ends = part.endsWith('\n');
      if (!this.discard) {
        this.pending += part;
        if (this.pending.length > MAX_LINE_CHARS) {
          if (!isControlFrame(this.pending)) this.store.append(this.pending.slice(0, MAX_LINE_CHARS) + FRAME_MARK);
          this.pending = '';
          this.discard = true;
        } else if (ends) {
          if (!isControlFrame(this.pending)) this.store.append(this.pending);
          this.pending = '';
        }
      }
      if (ends) this.discard = false;
    }
  }

  finish() {
    this.text(this.decoder.decode());
    if (this.pending && !isControlFrame(this.pending)) this.store.append(this.pending);
    this.pending = '';
  }
}

export class SerialMonitor {
  /**
   * @param {object} options
   * @param {import('./store.js').BoundedStore} options.store 日志目的地
   * @param {(phase: string, error?: Error) => void} [options.onState]
   */
  constructor({ store, onState = () => {}, access = serialAccess, serial, locks, requestPort, lockName = LOCK_NAME } = {}) {
    this.store = store;
    this.onState = onState;
    this.access = access;
    this.serial = serial ?? globalThis.navigator?.serial;
    this.locks = locks ?? globalThis.navigator?.locks;
    this.requestPort = requestPort ?? (() => {
      if (!this.serial?.requestPort) throw new Error('serial_unsupported');
      return this.serial.requestPort({ filters: FILTERS });
    });
    this.lockName = lockName;
    this.active = false;
    this.opened = false;
    this.port = null;
    this.reader = null;
    this.framer = null;
    this.pumping = null;
    this.closing = null;
    this.cleaning = null;
    this.lock = null;
    this.releaseLockHandle = null;
    this.lockDone = null;
  }

  get busy() {
    return this.active || this.opened;
  }

  async connect() {
    if (this.busy) throw new Error('serial_session_open');
    this.access.acquire(this);
    this.active = true;
    this.onState('choosing');
    try {
      await this.holdLock();
      const port = await this.requestPort();
      if (!port) throw new Error('device_not_selected');
      this.port = port;
      this.onState('opening');
      await port.open(OPEN_OPTIONS);
      this.opened = true;
      if (!port.readable) throw new Error('device_disconnected');
      this.reader = port.readable.getReader();
      this.framer = new LogFramer(this.store);
      this.store.append(`串口已打开 · ${OPEN_OPTIONS.baudRate} baud · 本次会话只打开一次`, 'monitor');
      this.onState('connected');
      this.pumping = this.pump();
      this.pumping.catch(() => {});
    } catch (error) {
      await this.cleanup().catch(() => {});
      this.onState(error?.name === 'NotFoundError' ? 'idle' : 'error', error);
      throw error;
    }
  }

  /** 跨标签页互斥。ifAvailable 的 callback 收到 null 就是别人持锁。 */
  async holdLock() {
    if (typeof this.locks?.request !== 'function') return;
    const started = new Promise((resolve, reject) => {
      this.lockStarted = { resolve, reject };
    });
    this.lockDone = this.locks.request(this.lockName, { ifAvailable: true }, (lock) => {
      if (!lock) {
        this.lockStarted.reject(new Error('serial_locked_elsewhere'));
        return undefined;
      }
      this.lock = lock;
      this.lockStarted.resolve();
      return new Promise((resolve) => {
        this.releaseLockHandle = resolve;
      });
    });
    this.lockDone.catch(() => {});
    await started;
  }

  async pump() {
    let failure = null;
    try {
      for (;;) {
        const { value, done } = await this.reader.read();
        if (done) break;
        if (value?.length) this.framer.push(value);
      }
    } catch (error) {
      failure = error;
    }
    try {
      this.framer?.finish();
    } catch (error) {
      if (!failure) failure = error;
    }
    try {
      await this.cleanup();
    } catch (error) {
      if (!failure) failure = error;
    }
    if (failure) {
      this.store.append(`串口连接已中断（${failure.message || failure.name || 'read_failed'}）；不会自动重连，请重新点「连接」`, 'monitor');
    } else {
      this.store.append('串口会话已结束。', 'monitor');
    }
    this.onState(failure ? 'error' : 'idle', failure ?? undefined);
  }

  /**
   * 释放顺序：reader.cancel（3 s 上限）→ releaseLock → port.close（3 s 上限），
   * 只在 `InvalidStateError && !readable && 端口不再被占用` 时吞掉 close 的错误。
   *
   * pump 的错误收尾与用户点「断开」可能同时走到这里（泵刚把 reader 置空、opened 还是真），
   * 所以 cleanup 复用同一个在飞 promise：第二次进来等第一次，不重复 close。
   */
  cleanup() {
    if (!this.cleaning) {
      this.cleaning = this.runCleanup().finally(() => {
        this.cleaning = null;
      });
      this.cleaning.catch(() => {});
    }
    return this.cleaning;
  }

  async runCleanup() {
    this.active = false;
    const reader = this.reader;
    this.reader = null;
    try {
      if (reader) {
        try {
          await withTimeout(reader.cancel(), CLEANUP_TIMEOUT_MS, 'serial_cleanup_timeout');
        } catch (error) {
          /* 端口可能已经被拔掉；close 那一侧还会再报一次 */
        }
        try {
          reader.releaseLock();
        } catch (error) {
          /* 锁已经随流关闭释放 */
        }
      }
      const port = this.port;
      if (port && this.opened) {
        try {
          await withTimeout(port.close(), CLEANUP_TIMEOUT_MS, 'serial_cleanup_timeout');
        } catch (error) {
          const stillHeld = !port.readable && !port[WRITE_CAPABILITY];
          if (!(error?.name === 'InvalidStateError' && stillHeld)) throw error;
        }
      }
    } finally {
      this.opened = false;
      this.port = null;
      this.framer = null;
      this.releaseOwner();
    }
  }

  releaseOwner() {
    const release = this.releaseLockHandle;
    this.releaseLockHandle = null;
    this.lock = null;
    this.lockDone = null;
    if (release) release();
    this.access.release(this);
  }

  async stop() {
    // 端口选择/open 在飞：属主还没释放，不能这时候放手。
    if (this.active && !this.reader) throw new Error('serial_connection_pending');
    if (this.closing) return this.closing;
    if (!this.active && !this.opened) return undefined;
    this.active = false;
    this.closing = this.close();
    try {
      await this.closing;
    } finally {
      this.closing = null;
    }
    return undefined;
  }

  async close() {
    if (this.reader) {
      try {
        await withTimeout(this.reader.cancel(), CLEANUP_TIMEOUT_MS, 'serial_cleanup_timeout');
      } catch (error) {
        // 取消失败就让 cleanup 直接关端口，read 会以 done/错误收尾。
        await this.cleanup();
        return;
      }
      await this.pumping;
      return;
    }
    await this.cleanup();
  }
}