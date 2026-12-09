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

const MARKUP = `
<div class="panel reveal">
  <h3>网页串口调试台</h3>
  <p>在浏览器里<strong>只读</strong>查看设备串口日志，方便把那一次故障留下来。不写设备、不刷机；
     日志不进任何服务器，也不落本地存储。</p>
  <p class="muted">仅支持桌面版 Chrome / Edge，需通过 HTTPS 或 localhost 打开。
     每次会话只打开一次串口，断开后请手动重新连接。</p>
  <p class="warn" data-dbg="no-serial" hidden>当前浏览器不支持 Web Serial。请用桌面版 Chrome 或 Edge 打开本站。</p>

  <div class="debug-controls">
    <label class="mono">设备
      <select data-dbg="device">
        <option value="auto">自动识别</option>
        <option value="readpico">Read Pico</option>
        <option value="plus">Metalio E-INK4 Plus</option>
      </select>
    </label>
    <button data-dbg="connect" class="btn solid" type="button">连接设备</button>
    <button data-dbg="disconnect" class="btn" type="button" disabled>断开</button>
  </div>

  <div class="debug-controls">
    <button data-dbg="pause" class="btn" type="button" aria-pressed="false">暂停显示</button>
    <button data-dbg="clear" class="btn" type="button">清空</button>
    <span class="debug-count mono" data-dbg="counter">0 行 · 0 KiB</span>
  </div>

  <p class="flash-status" data-dbg="status" role="status" aria-live="polite">未连接调试串口</p>
  <p class="muted">设备休眠会断开 USB。抓日志前请在设备设置里关掉自动休眠；Read Pico 可先发一次
     <span class="mono">CMD:NOSLEEP 1</span>。</p>

  <details class="debug-send">
    <summary>发送命令</summary>
    <p class="warn">这会向设备发送一条命令。这里只列只读诊断命令，没有自由输入框；发送的内容会写进右侧日志。</p>
    <p class="muted" data-dbg="send-device">尚未识别设备型号：连接后会自动识别，识别不出时请在上方手动选择。</p>
    <div class="debug-actions" data-dbg="commands"></div>
  </details>
</div>

<div class="panel reveal">
  <div class="debug-head">
    <h3>串口日志</h3>
    <div class="debug-actions">
      <button data-dbg="download" class="btn" type="button" disabled>下载 .log</button>
      <button data-dbg="copy" class="btn" type="button" disabled>复制</button>
    </div>
  </div>
  <pre class="debug-log" data-dbg="log" aria-live="polite"></pre>
</div>
`;

const MESSAGES = {
  idle: '未连接调试串口',
  choosing: '正在选择并连接设备…',
  opening: '正在打开串口…',
  connected: '正在接收设备日志',
};

export function mountDebug(root) {
  if (!root || root.dataset.mounted === '1') return;
  root.dataset.mounted = '1';
  root.innerHTML = MARKUP;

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

  const currentDevice = () => (manual !== 'auto' ? manual : detection);

  function render() {
    scheduled = false;
    if (!paused) {
      const atBottom = logView.scrollHeight - logView.clientHeight - logView.scrollTop < 50;
      logView.textContent = store.snapshot() || '连接设备后，串口输出会显示在这里。';
      if (atBottom) logView.scrollTop = logView.scrollHeight;
    }
    const stats = store.stats();
    counter.textContent = `${stats.lines} 行 · ${stats.kib} KiB` + (stats.dropped ? ` · 已移除 ${stats.dropped} 行` : '');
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
        status('正在连接设备，请完成串口选择后再操作。');
      } else if (error?.message === 'serial_locked_elsewhere') {
        status('另一个页面或标签页正在操作设备，请先断开它再连接。');
      } else if (error?.message === 'serial_port_busy') {
        status('本页的串口已被占用，请先断开。');
      } else if (phase === 'error' && error) {
        status(`串口连接中断或被占用，请关闭其他串口工具后重新连接（${error.message || error.name || '失败'}）。`);
      } else {
        status(MESSAGES[phase] ?? MESSAGES.idle);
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
      if (error?.name === 'NotFoundError') status('已取消选择，没有连接任何设备。');
      else if (error?.message === 'serial_locked_elsewhere') status('另一个页面或标签页正在操作设备，请先断开它再连接。');
      else if (error?.message === 'serial_port_busy') status('本页的串口已被占用，请先断开。');
      else status(`连接失败：${error?.message || error?.name || '未知原因'}。请关闭其他串口工具后重试。`);
    }
    scheduleRender();
  });

  disconnectButton.addEventListener('click', async () => {
    try {
      await monitor.stop();
    } catch (error) {
      if (error?.message === 'serial_connection_pending') status('正在连接设备，请完成串口选择后再操作。');
      else status('串口尚未释放，请拔插 USB 或刷新页面后重试。');
    }
    scheduleRender();
  });

  pauseButton.addEventListener('click', () => {
    paused = !paused;
    pauseButton.textContent = paused ? '继续显示' : '暂停显示';
    pauseButton.setAttribute('aria-pressed', String(paused));
    if (!paused) render();
  });

  $('clear').addEventListener('click', () => {
    store.clear();
    detection = null;
    logView.textContent = '连接设备后，串口输出会显示在这里。';
    render();
  });

  $('download').addEventListener('click', () => downloadLog(store.snapshot()));
  $('copy').addEventListener('click', async () => {
    try {
      await copyLog(store.snapshot());
      status('已复制脱敏后的日志。');
    } catch (error) {
      status('复制失败，请改用「下载 .log」。');
    }
  });

  async function sendCommand(command) {
    const port = monitor.port;
    if (!port || !port.writable) {
      status('请先连接设备，并保持串口可写。');
      return;
    }
    const writer = port.writable.getWriter();
    try {
      await writer.write(encoder.encode(`${command}\n`));
      store.append(`→ 已发送 ${command}`, 'host');
      status(`已发送 ${command}，回应会出现在日志里。`);
    } catch (error) {
      status(`发送失败：${error?.message || error?.name || '未知原因'}`);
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
    button.title = `${command} · 出处 ${hint}`;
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
        ? '尚未识别设备型号：收到第一段启动日志后会自动识别，也可以在上方手动选择。'
        : '尚未识别设备型号：连接后会自动识别，识别不出时请在上方手动选择。';
      return;
    }
    const table = DEVICES[kind];
    hint.textContent = `当前设备：${table.label}。命令前缀「${table.prefix || '无'}」，探活命令 ${table.probe}（${table.probeSource}）。`;
    host.append(commandButton(`探活 ${table.probe}`, table.probe, table.probeSource));
    for (const entry of table.commands) {
      const button = commandButton(entry.label, entry.command, entry.source);
      button.title = `${entry.command} · ${entry.note} · 出处 ${entry.source}`;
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
    status('当前环境不支持 Web Serial，无法连接设备。');
  }

  render();
}