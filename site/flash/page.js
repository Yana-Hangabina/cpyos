/* Page wiring for the CPYOS installer.
 *
 * All decisions live in plan.js/decide(); this file only renders what came back
 * and resolves the two user answers (go / don't go, clear settings or not).
 * The copy states the consequence of the detected state before anything is
 * written, because "will this keep my Wi-Fi and books?" is the only question a
 * user actually has at this point.
 */

import { cancel, run } from './browser.js?v=20261214-i18n';
import { actionLabel } from './plan.js';
import { t } from './text.js';

const $ = (id) => document.getElementById(id);

let pending = null;
let busy = false;

let lastCard = null;

const packLabel = (status) => ({
  match: t('flash.pack.match', '与发布一致'),
  write: t('flash.pack.write', '需要更新'),
  unknown: t('flash.pack.unknown', '无法读取'),
}[status] || '—');

function setStatus(text, kind = '') {
  const node = $('flash-status');
  if (!node) return;
  node.textContent = text;
  node.dataset.kind = kind;
}

function setProgress(percent, visible = true) {
  const node = $('flash-progress');
  if (!node) return;
  node.hidden = !visible;
  if (Number.isFinite(percent)) node.value = Math.max(0, Math.min(100, percent));
}

function log(text) {
  const node = $('flash-log');
  if (!node) return;
  node.textContent = `${node.textContent}${text}\n`.slice(-16000);
  node.scrollTop = node.scrollHeight;
}

function setBadge(text) {
  const node = $('fc-badge');
  if (node) node.textContent = text;
}

function resetCard() {
  const card = $('flash-card');
  if (card) card.hidden = true;
  for (const id of ['flash-go', 'flash-cancel', 'fc-clear-row', 'fc-warn']) {
    const node = $(id);
    if (node) node.hidden = true;
  }
  const clear = $('fc-clear');
  if (clear) clear.checked = false;
  setProgress(0, false);
}

function packSummary(decision, plan) {
  const total = plan.parts.filter((part) => part.role === 'pack').length;
  if (!total) return '—';
  if (decision.action === 'install') return t('flash.pack.allWrite', '{count} 个数据包将写入', { count: total });
  const counts = { match: 0, write: 0, unknown: 0 };
  for (const status of Object.values(decision.diff?.packs || {})) counts[status] = (counts[status] || 0) + 1;
  const parts = [];
  for (const status of ['match', 'write', 'unknown']) {
    if (counts[status]) {
      parts.push(t('flash.pack.item', '{count} 个{label}', { count: counts[status], label: packLabel(status) }));
    }
  }
  return t('flash.pack.detail', '{parts}（共 {total} 个）',
    { parts: parts.join(t('flash.pack.join', '，')), total });
}

function engineLabel(decision) {
  const status = decision.diff?.engine;
  if (!status || status === 'n/a') return t('flash.engine.na', '不适用');
  return packLabel(status);
}

function describeLayout(state, decision) {
  if (decision.action === 'blocked') return decision.reason.text;
  if (decision.reason.code === 'layout' && decision.action === 'upgrade') return t('flash.layout.same', '与发布一致');
  if (decision.reason.code === 'layout') return t('flash.layout.different', '与本版本不同');
  if (decision.reason.code === 'unread') return t('flash.layout.unread', '无法读取');
  return decision.reason.text;
}

function installedLabel(state) {
  const slots = state.slots || [];
  const active = state.otadata?.activeSlot ?? null;
  const chosen = active !== null ? slots.find((slot) => slot.index === active) : null;
  const desc = chosen?.desc?.valid ? chosen.desc : slots.find((slot) => slot.desc?.valid)?.desc;
  const unknown = t('flash.installed.unknown', '未识别');
  if (!desc?.valid) return unknown;
  return desc.version || unknown;
}

function showCard(payload) {
  lastCard = payload;
  const { chip, state, decision, plan } = payload;
  const card = $('flash-card');
  if (!card) return;
  card.hidden = false;
  card.dataset.action = decision.action;

  $('fc-title').textContent = `${chip.name}${chip.mac ? ` · ${chip.mac}` : ''} · ${Math.round((chip.flashBytes || 0) / 1024 / 1024)} MB`;
  setBadge(decision.action === 'install'
    ? t('flash.badge.install', '完整安装')
    : decision.action === 'upgrade' ? t('flash.badge.upgrade', '升级') : t('flash.badge.blocked', '无法继续'));
  $('fc-current').textContent = installedLabel(state);
  $('fc-target').textContent = `${plan.target?.version || plan.version}`;
  $('fc-layout').textContent = describeLayout(state, decision);
  $('fc-packs').textContent = packSummary(decision, plan);
  if ($('fc-engine')) $('fc-engine').textContent = engineLabel(decision);
  $('fc-plan').textContent = actionLabel(decision, plan);

  const warnList = $('fc-warn');
  if (warnList) {
    const items = [...(decision.warnings || [])];
    if (state.errors?.length) items.push(t('flash.readfail', '部分区域读取失败：{error}', { error: state.errors[0] }));
    warnList.replaceChildren(...items.map((text) => {
      const li = document.createElement('li');
      li.textContent = text;
      return li;
    }));
    warnList.hidden = items.length === 0;
  }

  // Offered for both actions: a wipe is the sane escape hatch for a device with
  // confused settings, and it is the only destructive option the flasher has.
  const clearRow = $('fc-clear-row');
  if (clearRow) clearRow.hidden = !(decision.clearNvsAvailable && decision.action !== 'blocked');
  const go = $('flash-go');
  const cancelButton = $('flash-cancel');
  if (decision.action === 'blocked') {
    if (go) go.hidden = true;
    if (cancelButton) cancelButton.hidden = true;
    return;
  }
  if (go) go.hidden = false;
  if (cancelButton) cancelButton.hidden = false;
}

function selectedDevice() {
  return document.querySelector('input[name="flash-device"]:checked')?.value === 'plus' ? 'plus' : 'readpico';
}

async function currentVersion() {
  try {
    const response = await fetch('./latest.json', { cache: 'no-cache' });
    if (response.ok) {
      const latest = await response.json();
      if (latest && latest.version) return latest.version;
    }
  } catch (error) {
    /* fall back to the rendered version */
  }
  return $('release-version')?.textContent?.trim() || '';
}

const ui = {
  stage({ text, fraction }) {
    if (text) setStatus(text);
    if (typeof fraction === 'number') setProgress(fraction * 100, true);
  },
  log,
  device(key) {
    const value = key === 'plus' ? 'plus' : 'pico';
    const radio = document.querySelector(`input[name="flash-device"][value="${value}"]`);
    if (radio && !radio.checked) {
      radio.checked = true;
      radio.dispatchEvent(new Event('change', { bubbles: true }));
    }
  },
  decision: async (payload) => showCard(payload),
  confirm: ({ decision, plan }) => new Promise((resolve) => {
    pending = resolve;
    const go = $('flash-go');
    if (go) {
      go.hidden = false;
      go.textContent = decision.action === 'install' ? t('install.fc.goInstall', '开始完整安装') : t('install.fc.go', '开始写入');
      go.focus();
    }
    const cancelButton = $('flash-cancel');
    if (cancelButton) cancelButton.hidden = false;
    setStatus(t('flash.status.identified', '已识别设备：{plan}', { plan: actionLabel(decision, plan) }));
  }),
  blocked(text) {
    setStatus(text, 'error');
  },
  cancelled() {
    pending = null;
    setStatus(t('flash.status.cancelled', '已取消，没有写入任何内容。'));
    setProgress(0, false);
  },
  done({ plan }) {
    setStatus(t('flash.status.done', '完成：设备已更新到 {version}，正在重启。', { version: plan.target?.version || plan.version }), 'ok');
    setProgress(100, true);
  },
  error(message) {
    pending = null;
    setStatus(t('flash.status.error', '刷机未完成：{message}', { message }), 'error');
  },
};

function bind() {
  const connect = $('flash-connect');
  if (!connect) return;
  if (!navigator.serial) {
    connect.disabled = true;
    const hint = $('flash-browser-hint');
    if (hint) hint.hidden = false;
    setStatus(t('flash.status.browser', '当前浏览器不支持 Web Serial。请用桌面版 Chrome 或 Edge。'), 'error');
    return;
  }

  connect.addEventListener('click', async () => {
    if (busy) return;
    busy = true;
    connect.disabled = true;
    resetCard();
    setStatus(t('flash.status.prepare', '准备连接…'));
    try {
      const version = await currentVersion();
      if (!version) throw new Error(t('flash.status.noVersion', '无法确定发布版本，请刷新页面后重试'));
      // Build absolute URLs here: browser.js turns the plan URL into the base
      // for the part downloads with new URL('.', planUrl), and that throws
      // "Invalid base URL" for a relative plan URL.
      const base = new URL(`./downloads/${version}/`, document.baseURI);
      await run({
        planUrls: {
          readpico: new URL('install-plan-readpico.json', base).href,
          plus: new URL('install-plan-plus.json', base).href,
        },
        preferred: selectedDevice(),
        ui,
      });
    } catch (error) {
      ui.error(error?.message || String(error));
    } finally {
      busy = false;
      connect.disabled = false;
      pending = null;
      for (const id of ['flash-go', 'flash-cancel']) {
        const node = $(id);
        if (node) node.hidden = true;
      }
    }
  });

  $('flash-go')?.addEventListener('click', () => {
    const resolve = pending;
    pending = null;
    if (!resolve) return;
    const go = $('flash-go');
    const cancelButton = $('flash-cancel');
    if (go) go.hidden = true;
    if (cancelButton) cancelButton.hidden = true;
    resolve({ go: true, clearNvs: Boolean($('fc-clear')?.checked) });
  });

  $('flash-cancel')?.addEventListener('click', () => {
    if (pending) {
      const resolve = pending;
      pending = null;
      resolve({ go: false });
    } else {
      cancel();
    }
    const go = $('flash-go');
    const cancelButton = $('flash-cancel');
    if (go) go.hidden = true;
    if (cancelButton) cancelButton.hidden = true;
  });
}

bind();
const idleText = () => {
  const idle = $('flash-status');
  if (idle && !idle.dataset.kind) idle.textContent = t('flash.status.idle', '尚未连接设备。');
};
idleText();
window.addEventListener('cpyos:langchange', () => {
  if (lastCard) showCard(lastCard);
  else idleText();
});
document.documentElement.dataset.flasher = 'ready';