/* 导出与复制。两者都再过一次 redactLog：store 里已经是脱敏后的文本，
 * 但这两条路径是日志离开页面的最后一道门（导出成本地文件、复制进剪贴板后再被粘贴到别处），
 * 所以不信任上游，重算一次（redactLog 对已脱敏文本是幂等的）。 */
import { redactLog } from './redact.js';

/** CPYOS-debug-2026-12-05T01-02-03-000Z.log（ISO 里的冒号换成连字符）。 */
export function logFileName(now = new Date()) {
  return `CPYOS-debug-${now.toISOString().replaceAll(':', '-')}.log`;
}

export function downloadLog(text, { doc = globalThis.document, url = globalThis.URL, now = new Date(), revokeDelayMs = 1000 } = {}) {
  const blob = new Blob([redactLog(String(text ?? ''))], { type: 'text/plain;charset=utf-8' });
  const href = url.createObjectURL(blob);
  const anchor = doc.createElement('a');
  anchor.href = href;
  anchor.download = logFileName(now);
  anchor.click();
  setTimeout(() => url.revokeObjectURL(href), revokeDelayMs);
  return anchor.download;
}

export async function copyLog(text, { clipboard = globalThis.navigator?.clipboard } = {}) {
  if (typeof clipboard?.writeText !== 'function') throw new Error('clipboard_unavailable');
  const clean = redactLog(String(text ?? ''));
  await clipboard.writeText(clean);
  return clean;
}