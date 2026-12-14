/* 网页串口调试台的单页面板。
 *
 * 逻辑与独立页时期相同（store / monitor / devices / export 四个模块不变），这里只负责
 * 把界面挂进首页的 #debug 区块，并复用站点既有的 .panel/.btn/.mono 视觉词汇。
 *
 * 边界（与方案一致）：只读；不碰 DTR/RTS；一次会话只 open 一次；不自动重连；
 * 唯一的写路径是「发送命令」里那两个白名单按钮。
 */
import { BoundedStore } from './store.js';
import { SerialMonitor } from './monitor.js';
import { DEVICES, detect } from './devices.js';
import { downloadLog, copyLog } from './export.js';
import { t } from '../flash/text.js';

const MARKUP = `
<div class="panel reveal">
  <h3 data-i18n="debug.panel.title">串口调试台</h3>
  <p data-i18n-html="debug.panel.intro">在浏览器里<strong>只读</strong>查看设备串口日志，方便把那一次故障留下来。不写设备、不刷机；日志不进任何服务器，也不落本地存储。</p>
  <p class="muted" data-i18n="debug.panel.muted">仅支持桌面版 Chrome / Edge，需通过 HTTPS 或 localhost 打开。每次会话只打开一次串口，断开后请手动重新连接。</p>
  <p class="warn" data-dbg="no-serial" hidden data-i18n="debug.panel.noSerial">当前浏览器不支持 Web Serial。请用桌面版 Chrome 或 Edge 打开本站。</p>

  <div class="debug-controls">
    <label class="mono"><span data-i18n="debug.device">设备</span>
      <select data-dbg="device">
        <option value="auto" data-i18n="debug.device.auto">自动识别</option>
        <option value="readpico">Read Pico</option>
        <option value="plus">Metalio E-INK4 Plus</option>
      </select>
    </label>
    <button data-dbg="connect" class="btn solid" type="button" data-i18n="debug.connect">连接设备</button>
    <button data-dbg="disconnect" class="btn" type="button" disabled data-i18n="debug.disconnect">断开</button>
  </div>

  <div class="debug-controls">
    <button data-dbg="pause" class="btn" type="button" aria-pressed="false" data-i18n="debug.pause">暂停显示</button>
    <button data-dbg="clear" class="btn" type="button" data-i18n="debug.clear">清空</button>
    <span class="debug-count mono" data-dbg="counter">0 行 · 0 KiB</span>
  </div>

  <p class="flash-status" data-dbg="status" role="status" aria-live="polite">未连接调试串口</p>
  <p class="muted" data-i18n-html="debug.sleep.note">设备休眠会断开 USB。抓日志前请在设备设置里关掉自动休眠；Read Pico 可先发一次
     <span class="mono">CMD:NOSLEEP 1</span>。</p>

  <details class="debug-send">
    <summary data-i18n="debug.send.summary">发送命令</summary>
    <p class="warn" data-i18n="debug.send.warn">这会向设备发送一条命令。这里只列只读诊断命令，没有自由输入框；发送的内容会写进右侧日志。</p>
    <p class="muted" data-dbg="send-device">尚未识别设备型号：连接后会自动识别，识别不出时请在上方手动选择。</p>
    <div class="debug-actions" data-dbg="commands"></div>
  </details>
</div>

<div class="panel reveal">
  <div class="debug-head">
    <h3 data-i18n="debug.log.title">串口日志</h3>
    <div class="debug-actions">
      <button data-dbg="download" class="btn" type="button" disabled data-i18n="debug.download">下载 .log</button>
      <button data-dbg="copy" class="btn" type="button" disabled data-i18n="debug.copy">复制</button>
    </div>
  </div>
  <pre class="debug-log" data-dbg="log" aria-live="polite"></pre>
</div>
`;

const PHASE = {
  idle: ['debug.status.idle', '未连接调试串口'],
  choosing: ['debug.status.choosing', '正在选择并连接设备…'],
  opening: ['debug.status.opening', '正在打开串口…'],
  connected: ['debug.status.connected', '正在接收设备日志'],
};

export function mountDebug(root) {
  if (!root || root.dataset.mounted === '1') return;
  root.dataset.mounted = '1';
  root.innerHTML = MARKUP;
  if (window.CPYOS_I18N) window.CPYOS_I18N.apply(root);
  // This module runs after main.js has already collected .reveal nodes, so the
  // observer never sees these; without the class they would stay invisible.
  root.querySelectorAll('.reveal').forEach((node) => node.classList.add('on'));

  const $ = (name) => root.querySelector(`[data-dbg="${name}"]`);
  const logView = $('log');
  const statusLine = $('status');
  const counter = $('counter');
  const connectButton = $('connect');
  const disconnectButton = $('disconnect');
  const pauseButton = $('pause');
  const encoder = new TextEncoder();

  const store = new BoundedStore();
  let paused = false;
  let scheduled = false;
  let detection = null;
  let manual = 'auto';

  const emptyText = () => t('debug.log.empty', '连接设备后，串口输出会显示在这里。');
  const currentDevice = () => (manual !== 'auto' ? manual : detection);

  function updatePauseLabel() {
    pauseButton.textContent = paused ? t('debug.resume', '继续显示') : t('debug.pause', '暂停显示');
    pauseButton.setAttribute('aria-pressed', String(paused));
  }

  function render() {
    scheduled = false;
    if (!paused) {
      const atBottom = logView.scrollHeight - logView.clientHeight - logView.scrollTop < 50;
      logView.textContent = store.snapshot() || emptyText();
      if (atBottom) logView.scrollTop = logView.scrollHeight;
    }
    const stats = store.stats();
    let summary = t('debug.counter', '{lines} 行 · {kib} KiB', { lines: stats.lines, kib: stats.kib });
    if (stats.dropped) summary += t('debug.dropped', ' · 已移除 {count} 行', { count: stats.dropped });
    counter.textContent = summary;
    const empty = stats.bytes === 0;
    $('download').disabled = empty;
    $('copy').disabled = empty;
    connectButton.disabled = monitor.busy || !canUseSerial;
    disconnectButton.disabled = !monitor.busy;
    renderCommands();
  }

  function scheduleRender() {
    if (scheduled) return;
    scheduled = true;
    setTimeout(render, 100);
  }

  function status(text) {
    statusLine.textContent = text;
  }

  const monitor = new SerialMonitor({
    store,
    onState: (phase, error) => {
      if (error?.message === 'serial_connection_pending') {
        status(t('debug.status.pending', '正在连接设备，请完成串口选择后再操作。'));
      } else if (error?.message === 'serial_locked_elsewhere') {
        status(t('debug.status.locked', '另一个页面或标签页正在操作设备，请先断开它再连接。'));
      } else if (error?.message === 'serial_port_busy') {
        status(t('debug.status.busy', '本页的串口已被占用，请先断开。'));
      } else if (phase === 'error' && error) {
        status(t('debug.status.broken', '串口连接中断或被占用，请关闭其他串口工具后重新连接（{error}）。',
          { error: error.message || error.name || 'failed' }));
      } else {
        const entry = PHASE[phase];
        status(entry ? t(entry[0], entry[1]) : t(PHASE.idle[0], PHASE.idle[1]));
      }
      scheduleRender();
    },
  });

  store.subscribe(() => {
    if (!detection && manual === 'auto') {
      const snapshot = store.snapshot();
      detection = detect(snapshot.slice(-4096));
      if (detection) renderCommands();
    }
    scheduleRender();
  });

  connectButton.addEventListener('click', async () => {
    detection = null;
    try {
      await monitor.connect();
    } catch (error) {
      if (error?.name === 'NotFoundError') status(t('debug.status.cancelled', '已取消选择，没有连接任何设备。'));
      else if (error?.message === 'serial_locked_elsewhere') status(t('debug.status.locked', '另一个页面或标签页正在操作设备，请先断开它再连接。'));
      else if (error?.message === 'serial_port_busy') status(t('debug.status.busy', '本页的串口已被占用，请先断开。'));
      else {
        status(t('debug.status.connectFail', '连接失败：{error}。请关闭其他串口工具后重试。',
          { error: error?.message || error?.name || 'unknown' }));
      }
    }
    scheduleRender();
  });

  disconnectButton.addEventListener('click', async () => {
    try {
      await monitor.stop();
    } catch (error) {
      if (error?.message === 'serial_connection_pending') status(t('debug.status.pending', '正在连接设备，请完成串口选择后再操作。'));
      else status(t('debug.status.releaseFail', '串口尚未释放，请拔插 USB 或刷新页面后重试。'));
    }
    scheduleRender();
  });

  pauseButton.addEventListener('click', () => {
    paused = !paused;
    updatePauseLabel();
    if (!paused) render();
  });

  $('clear').addEventListener('click', () => {
    store.clear();
    detection = null;
    logView.textContent = emptyText();
    render();
  });

  $('download').addEventListener('click', () => downloadLog(store.snapshot()));
  $('copy').addEventListener('click', async () => {
    try {
      await copyLog(store.snapshot());
      status(t('debug.status.copied', '已复制脱敏后的日志。'));
    } catch (error) {
      status(t('debug.status.copyFail', '复制失败，请改用「下载 .log」。'));
    }
  });

  async function sendCommand(command) {
    const port = monitor.port;
    if (!port || !port.writable) {
      status(t('debug.status.notReady', '请先连接设备，并保持串口可写。'));
      return;
    }
    const writer = port.writable.getWriter();
    try {
      await writer.write(encoder.encode(`${command}\n`));
      store.append(t('debug.log.sent', '→ 已发送 {command}', { command }), 'host');
      status(t('debug.status.sent', '已发送 {command}，回应会出现在日志里。', { command }));
    } catch (error) {
      status(t('debug.status.sendFail', '发送失败：{error}', { error: error?.message || error?.name || 'unknown' }));
    } finally {
      try {
        writer.releaseLock();
      } catch (error) {
        /* 端口可能已断开 */
      }
    }
  }

  function commandButton(label, command, hint) {
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'btn';
    button.textContent = label;
    button.title = t('debug.cmdTitle', '{command} · 出处 {source}', { command, source: hint });
    button.addEventListener('click', () => sendCommand(command));
    return button;
  }

  function renderCommands() {
    const host = $('commands');
    const hint = $('send-device');
    const kind = currentDevice();
    host.textContent = '';
    if (!kind) {
      hint.textContent = monitor.busy
        ? t('debug.send.hintBusy', '尚未识别设备型号：收到第一段启动日志后会自动识别，也可以在上方手动选择。')
        : t('debug.send.hint', '尚未识别设备型号：连接后会自动识别，识别不出时请在上方手动选择。');
      return;
    }
    const table = DEVICES[kind];
    hint.textContent = t('debug.send.current', '当前设备：{label}。命令前缀「{prefix}」，探活命令 {probe}（{source}）。', {
      label: table.label,
      prefix: table.prefix || t('debug.send.none', '无'),
      probe: table.probe,
      source: table.probeSource,
    });
    host.append(commandButton(t('debug.probe', '探活 {probe}', { probe: table.probe }), table.probe, table.probeSource));
    for (const entry of table.commands) {
      const button = commandButton(entry.label, entry.command, entry.source);
      button.title = `${entry.command} · ${entry.note} · ${entry.source}`;
      host.append(button);
    }
  }

  $('device').addEventListener('change', (event) => {
    manual = event.target.value;
    renderCommands();
  });

  const canUseSerial = 'serial' in navigator && isSecureContext;
  if (!canUseSerial) {
    $('no-serial').hidden = false;
    status(t('debug.env.noSerial', '当前环境不支持 Web Serial，无法连接设备。'));
  }

  window.addEventListener('cpyos:langchange', () => {
    updatePauseLabel();
    render();
    if (!monitor.busy) {
      const entry = PHASE.idle;
      if (!store.snapshot() || statusLine.textContent === '未连接调试串口') status(t(entry[0], entry[1]));
    }
  });

  updatePauseLabel();
  render();
}
