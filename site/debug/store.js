/* 有界日志缓冲：1 MiB 与 5000 行双约束，任一超标就 shift 最旧的一行。
 *
 * 两道约束同时生效，不是"两个独立的环"：先按行 push，再在循环里同时检查字节与行数。
 * 每行入 store 前过一次 redactLog —— 屏幕就是第一个日志读者，事后脱敏模型在这里失效，
 * 所以敏感行根本不进缓冲（导出、复制、页面渲染因此都拿到同一份干净文本）。
 */
import { redactLog } from './redact.js';

export const MAX_BYTES = 1024 * 1024;
export const MAX_LINES = 5000;
export const MAX_LINE_CHARS = 8192;
export const TRUNCATED_MARK = ' [超长行已截断]';

const encoder = new TextEncoder();

export class BoundedStore {
  constructor({ maxBytes = MAX_BYTES, maxLines = MAX_LINES, now = () => new Date(), sanitize = redactLog } = {}) {
    this.maxBytes = maxBytes;
    this.maxLines = maxLines;
    this.now = now;
    this.sanitize = sanitize;
    this.lines = [];
    this.bytes = 0;
    this.dropped = 0;
    this.listeners = new Set();
  }

  /** 追加一段文本（可含多行）。source 进前缀：device | monitor | host。 */
  append(text, source = 'device') {
    const stamp = `[${this.now().toISOString()}] [${source}] `;
    const clean = this.sanitize(String(text ?? ''));
    for (let line of clean.split('\n')) {
      if (!line.trim()) continue;
      if (line.length > MAX_LINE_CHARS) line = line.slice(0, MAX_LINE_CHARS) + TRUNCATED_MARK;
      const entry = `${stamp}${line}\n`;
      const size = encoder.encode(entry).length;
      // 单行超过总预算：存进去会立刻被自己挤掉，直接记 dropped，免得 budget 抖动。
      if (size > this.maxBytes) {
        this.dropped += 1;
        continue;
      }
      this.lines.push({ text: entry, size });
      this.bytes += size;
      while (this.bytes > this.maxBytes || this.lines.length > this.maxLines) {
        const oldest = this.lines.shift();
        this.bytes -= oldest.size;
        this.dropped += 1;
      }
    }
    this.notify();
  }

  clear() {
    this.lines = [];
    this.bytes = 0;
    this.dropped = 0;
    this.notify();
  }

  snapshot() {
    return this.lines.map((line) => line.text).join('');
  }

  /** 返回取消订阅函数；重复调用无副作用。 */
  subscribe(listener) {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  notify() {
    for (const listener of this.listeners) listener(this);
  }

  /** 计数条用：行数、KiB 上限取整、被移出的旧行数。 */
  stats() {
    return { lines: this.lines.length, bytes: this.bytes, kib: Math.ceil(this.bytes / 1024), dropped: this.dropped };
  }
}