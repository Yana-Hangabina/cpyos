/* 网页侧脱敏：串口日志在进入 store 之前、导出与复制之前各过一次。
 *
 * 规则形状取自仓库外 exp/redact_log.py 的教训（sid 字符集含 %，断言写得比规则窄
 * 会把含活会话的日志判成 clean）与 PinkOS 调试台的通用关键字整行替换：
 *   1. CRLF 归一
 *   2. 剥 ANSI CSI（ESP ROM / IDF 日志带色）
 *   3. 剥其余控制符（保留 \n，所以 \t 与 \r 的去留由此决定：\t 保留、\r 被 ANI/控制符带走）
 *   4. 含凭据关键字、或含自家控制帧前缀的行整行替换（不做局部掩码，局部掩码会漏）
 *   5. MAC 只留后 4 组
 *
 * 这里没有一个字符集类断言要写窄：关键字命中即整行消失，宁多杀不放过。
 */
const KEYWORDS = [
  'password',
  'passwd',
  '\\bpwd\\b',
  'token',
  'authorization',
  'cookie',
  'secret',
  'api[_-]?key',
  'signature',
  'loginpass',
  'loginname',
  'checkdevicecode',
  '\\bsid=',
  'authkey',
  'BEGIN [A-Z ]*PRIVATE KEY',
];

const FRAME_PREFIXES = ['@CPYOS', '@PINKOS'];

export const RULES = Object.freeze({
  ansi: /\x1b\[[0-?]*[ -/]*[@-~]/g,
  // \x09 (tab) 与 \x0a (LF) 不在范围内，其余 C0 与 DEL 全剥。
  control: /[\x00-\x08\x0b-\x1f\x7f]/g,
  keywords: Object.freeze(KEYWORDS.map((pattern) => String(pattern))),
  framePrefixes: Object.freeze(FRAME_PREFIXES.slice()),
  sensitive: new RegExp(`(${KEYWORDS.join('|')})`, 'i'),
  mac: /\b(?:[a-f\d]{2}[:-]){5}[a-f\d]{2}\b/gi,
  placeholder: '[敏感字段或设备控制帧已省略]',
});

/** MAC 打码：保留后 4 组（末 11 个字符），前缀固定成 2 组星号。 */
function maskMac(match) {
  return `**:**:${match.slice(-11).replaceAll('-', ':')}`;
}

export function redactLog(text) {
  const normalised = String(text ?? '').replace(/\r\n/g, '\n');
  return normalised
    .replace(RULES.ansi, '')
    .replace(RULES.control, '')
    .split('\n')
    .map((line) => {
      if (RULES.framePrefixes.some((prefix) => line.includes(prefix))) return RULES.placeholder;
      if (RULES.sensitive.test(line)) return RULES.placeholder;
      return line.replace(RULES.mac, maskMac);
    })
    .join('\n');
}