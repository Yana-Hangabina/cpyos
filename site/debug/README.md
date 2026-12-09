# 网页串口调试台（单页内，`#debug` 区块）

只读串口日志面板，挂在站点首页的 `#debug` 区（`site/index.html` 的「05 / CONSOLE」）。
不写设备、不刷机、不访问网络；日志不进服务器，也不落本地存储。

浏览器要求：桌面版 Chrome / Edge，HTTPS 或 localhost（Web Serial 的安全上下文）。
一次会话只打开一次串口，断开后手动重连；与刷写页共用一把 Web Lock（`site/serial-lock.js`）。

## 文件

| 文件 | 职责 |
|---|---|
| `panel.js` | `mountDebug(root)`：渲染两栏面板并接线（逻辑沿用独立页时期，DOM 改用站点既有 `.panel/.btn/.mono` 词汇） |
| `store.js` | `BoundedStore`：1 MiB + 5000 行双约束、单行 8192 截断、`[ISO] [source] ` 前缀、dropped 计数 |
| `redact.js` | `redactLog`：CRLF 归一 → 剥 ANSI/控制符 → 关键字/`@CPYOS`/`@PINKOS` 整行替换 → MAC 只留后 4 组 |
| `monitor.js` | `SerialMonitor`：`requestPort(0x303A)` → `open(115200, 65536)` → readable pump；不碰信号线与写通道 |
| `devices.js` | 两机能力表与 `detect()`（判据取自真机日志，见下） |
| `export.js` | 下载 `CPYOS-debug-<ISO>.log`；复制前再过一遍 `redactLog` |

## 归型判据（2026-12-09 浏览器实测）

- Plus：`I (…) PLUS: [hb] …`、`EpdTiming:`/`EpdStack:`、`PLUS: gray GL16`
- Read Pico：每 10 s 的 `[MEM] Free:/PSRAM:`、启动收尾的 `[BOOT] boot Nms:`
- **不能**用两台共有的 `[ACT]`/`[PERF]`/`[UI] home dashboard` 区分

## 测试

```bash
cd repos/crossmux
node --test site/debug/__tests__/*.test.mjs
```

Node 26 起 `node --test <目录>` 会把目录当模块路径，所以用 shell 展开的 glob。
`__tests__/guard.test.mjs` 是硬门禁：扫描 `monitor.js` 源码，禁止串表含刷写/复位/写通道 API 名；
变异自检：加一行 `// port.setSignals()` 必须变红。

## 导出与固件前提

导出/复制默认可用，但**只有刷入了含 `lib/Logging/RedactSecrets.h` 的镜像**之后，串口流才在
固件出口脱敏。旧镜像仍可能把 `loginpass=` / cookie 打在流里，此时页面这层 `redact.js` 是唯一防线。

## 已验证 / 未验证

- 已在 e4p（Chrome）验：打开串口不复位（uptime 连续）、日志流入、自动归型、`info`/`dmaheap` 回环；
  下载的 `.log` 抽查 0 条凭据。
- readpico 也已实测：打开不复位、归型为 Read Pico、`CMD:PUSHSTATS` 回环。
- 未验：复制按钮的剪贴板路径、小时级长会话的内存增长、移动端浏览器（不支持 Web Serial）。