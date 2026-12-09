/* 两台设备的串口命令能力表。命令必须与固件真源逐条对上，出处写在 source 字段。
 *
 * readpico（ESP32-S3，dev 树 src/main.cpp）
 *   分派器只接受 `CMD:` 前缀，其余输入静默丢弃（main.cpp:2519 `cmd = line.substring(4)`）。
 *   发布树另有一道运行时黑名单（repos/cpyos-public/src/main.cpp:2020-2028），
 *   拦 PUTFILE/CAT/LS/RM/MOVE/UNLOCK 与全部 *DEMO/bench 命令 —— 这里连表都不给。
 *
 * plus（ESP32-S31，ports/metalio_plus/main/shell_demo.cpp）
 *   裸词命令、无 `CMD:` 前缀；未知命令回显 `unknown command:`（shell_demo.cpp:3559）。
 */

export const PREFIX = { readpico: 'CMD:', plus: '' };

// 白名单只放只读诊断命令：它们不改设置、不写卡、不联网。
export const DEVICES = {
  readpico: {
    id: 'readpico',
    label: 'Read Pico（ESP32-S3）',
    prefix: PREFIX.readpico,
    // 探活：只读、离线、回显固定前缀，exp/qcmd.py:44 已用它当 ready 探针。
    probe: 'CMD:PUSHSTATS',
    probeSource: 'src/main.cpp:2551',
    commands: [
      { command: 'CMD:TASKS', label: '任务与持锁者', note: 'renderHolder/waiter/storageHolder/powerHolder/powerLocks', source: 'src/main.cpp:2520' },
      { command: 'CMD:HEAPINFO', label: '内部堆块图', note: '区分碎片化与"内存不够"', source: 'src/main.cpp:2746' },
      { command: 'CMD:NET', label: '无线状态', note: 'mode/status/cpu，不发网络请求', source: 'src/main.cpp:2709' },
      { command: 'CMD:BATT', label: '电池遥测', note: 'mv/soc/chg/usb', source: 'src/main.cpp:2352' },
      { command: 'CMD:NOSLEEP 1', label: '调试期不休眠', note: '保持 USB 不掉；离开前用 CMD:NOSLEEP 0', source: 'src/main.cpp:2593' },
    ],
  },
  plus: {
    id: 'plus',
    label: 'Metalio E-INK4 Plus（ESP32-S31）',
    prefix: PREFIX.plus,
    probe: 'info',
    probeSource: 'ports/metalio_plus/main/shell_demo.cpp:3063',
    commands: [
      { command: 'dmaheap', label: 'DMA 与堆余量', note: '内部/PSRAM 的 free 与 largest，含 512B–8KiB 探针', source: 'ports/metalio_plus/main/shell_demo.cpp:3065' },
      { command: 'batt', label: '电池遥测', note: '电压/电量/充电态', source: 'ports/metalio_plus/main/shell_demo.cpp:3085' },
      { command: 'slpinfo', label: '睡眠与唤醒原因', note: 'wake cause / powerHeld / usb', source: 'ports/metalio_plus/main/shell_demo.cpp:3194' },
      { command: 'sd', label: 'SD 卡状态', note: '挂载、容量与扇区参数', source: 'ports/metalio_plus/main/shell_demo.cpp:3091' },
      { command: 'rtc', label: 'RTC 时间', note: '板载 RTC 读数', source: 'ports/metalio_plus/main/shell_demo.cpp:3089' },
      { command: 'imu', label: '重力传感器', note: '可用性与翻页设置', source: 'ports/metalio_plus/main/shell_demo.cpp:3186' },
      { command: 'touch', label: '触摸与电源键', note: 'present/held/power', source: 'ports/metalio_plus/main/shell_demo.cpp:3189' },
    ],
  },
};

// 发版树黑名单（repos/cpyos-public/src/main.cpp:2020-2028）：任何一项都不许出现在表里。
export const BANNED = Object.freeze([
  'PUTFILE', 'CAT', 'LS', 'RM', 'MOVE', 'UNLOCK',
  'FONTDEMO', 'WIFIDEMO', 'STRESSCOMMENT', 'FAKECOMMENT', 'PURCHASEDEMO', 'CARDDEMO',
  'WAITDEMO', 'POPUPDEMO', 'CONFIRMDEMO', 'MESSAGEDEMO', 'AUTOSLEEPDEMO', 'HINTRESET',
  'MAKEPDF', 'PDFBIG', 'PDFFAILDEMO', 'PHOTODEMO', 'PDFMERGE',
]);

/**
 * 从首段日志猜型号。猜不出返回 null —— 页面让用户手选，不硬猜。
 * 判据一律取自真机日志（2026-12-09 浏览器会话 + 两台启动日志）：
 *   Plus：`I (62186786) PLUS: [hb] …`、`EpdTiming:`/`EpdStack:`、`PLUS: gray GL16`
 *   Read Pico：每 10 s 的 `[MEM] Free:/PSRAM:` 心跳、启动收尾的 `[BOOT] boot Nms:`
 * 共同出现的 `[ACT]`/`[PERF]`/`[UI] home dashboard` 不能用来区分。
 * S31 的 ROM 行是 esp32s31，S3 是 esp32s3，前者含后者，所以 s31 必须先判。
 */
export function detect(text) {
  const source = String(text ?? '');
  if (!source.trim()) return null;
  if (/esp32s31/i.test(source)) return 'plus';
  if (/esp32s3(?![0-9])/i.test(source)) return 'readpico';
  if (/PLUS: \[hb\]/.test(source)) return 'plus';
  if (/^\s*I \(\d+\) PLUS: /m.test(source)) return 'plus';
  if (/EpdTiming:|EpdStack:|PLUS: gray /m.test(source)) return 'plus';
  if (/^plus boot:/im.test(source)) return 'plus';
  if (/^dma free=/im.test(source)) return 'plus';
  if (/^(imu|slpinfo|rtc): /im.test(source)) return 'plus';
  if (/^touch: present=/im.test(source)) return 'plus';
  if (/Starting CrossPoint/i.test(source)) return 'readpico';
  if (/\[MEM\] (?:Free|PSRAM): /m.test(source)) return 'readpico';
  if (/\[BOOT\] boot \d+ms:/m.test(source)) return 'readpico';
  if (/^(PUSHSTATS|NET mode=|BATT valid=) /im.test(source)) return 'readpico';
  if (/^HEAPINFO internal free=/im.test(source)) return 'readpico';
  return null;
}

/** 只发白名单里的命令；返回 null 表示不在表里（页面据此不给按钮）。 */
export function findCommand(device, command) {
  const table = DEVICES[device];
  if (!table) return null;
  return table.commands.find((entry) => entry.command === command) ?? null;
}