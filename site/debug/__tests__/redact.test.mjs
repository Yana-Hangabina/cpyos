import test from 'node:test';
import assert from 'node:assert/strict';

import { RULES, redactLog } from '../redact.js';

const scrub = [
  ['WAP 登录字段整行消失', 'POST /login loginpass=Sw0rdfish123&loginname=someone', ['Sw0rdfish123', 'someone']],
  ['sid 的字符集含 %，仍然整行替换', 'GET /wap?sid=abc%2Fdef%3D%3D%2Bhost HTTP/1.1', ['abc%2Fdef']],
  ['Cookie 头整行替换', 'Cookie: readerId=42; token=deadbeef', ['readerId=42', 'deadbeef']],
  ['Set-Cookie 也算 Cookie', 'Set-Cookie: SESSION=xyz; HttpOnly', ['SESSION=xyz']],
  ['authorization 头', 'Authorization: Bearer abc.def.ghi', ['Bearer']],
  ['checkdevicecode', 'POST checkdevicecode=123456', ['123456']],
  ['authkey', 'authkey=A1B2C3D4', ['A1B2C3D4']],
  ['私钥块', '-----BEGIN RSA PRIVATE KEY-----', ['RSA']],
  ['api_key 的三种写法', 'api_key=1 apikey=2 api-key=3', ['=1', '=2', '=3']],
  ['自家控制帧 @CPYOS 不入日志', '@CPYOS {"id":1,"cmd":"hello"}', ['"id"']],
  ['对照实现的控制帧 @PINKOS 同样剔除', '@PINKOS_INIT {"id":9}', ['"id"']],
];

test('scrub 向量：命中即整行替换，明细一个字节都不留', () => {
  for (const [name, line, secrets] of scrub) {
    const out = redactLog(`before\n${line}\nafter`);
    assert.equal(out.split('\n')[1], RULES.placeholder, name);
    for (const secret of secrets) assert.ok(!out.includes(secret), `${name} 仍含 ${secret}`);
    assert.match(out, /^before\n/, name);
    assert.match(out, /\nafter$/, name);
  }
});

const keep = [
  'MEM free=96000 largest=45000 psram=6160000',
  'PUSHSTATS page=12 sweep=0 band=3 clean=1',
  '[I18N] pack: 34 languages, 1890 keys',
  'imageName=https://img.example/a.png?w=100',
  'INFO Loading section 42 from book.bin',
  'dma free=51200 largest=45056 | internal free=96000 largest=45000',
];

test('keep 向量：普通行与 imageName URL 逐字节不变', () => {
  for (const line of keep) assert.equal(redactLog(line), line);
});

test('imageName 负向：它既不是 loginname 也不是 name 字段', () => {
  const line = 'fetch imageName=https://img.example/a.png';
  assert.equal(redactLog(line), line);
});

test('CRLF 归一为 LF', () => {
  assert.equal(redactLog('a\r\nb'), 'a\nb');
});

test('剥 ANSI CSI，保留正文', () => {
  assert.equal(redactLog('\x1b[32m[I18N] ok\x1b[0m'), '[I18N] ok');
});

test('剥控制符，但保留制表符与换行', () => {
  assert.equal(redactLog('a\x00b\x07c\td'), 'abc\td');
});

test('MAC 只留后 4 组', () => {
  assert.equal(redactLog('mac aa:bb:cc:dd:ee:ff'), 'mac **:**:cc:dd:ee:ff');
  assert.equal(redactLog('mac AA-BB-CC-DD-EE-FF'), 'mac **:**:CC:DD:EE:FF');
  // 没有 MAC 形状的行不受影响
  assert.equal(redactLog('mem 96:00:12'), 'mem 96:00:12');
});

test('关键字表覆盖 AGENTS 要求的全部项', () => {
  const required = [
    'password', 'passwd', '\\bpwd\\b', 'token', 'authorization', 'cookie', 'secret',
    'api[_-]?key', 'signature', 'loginpass', 'loginname', 'checkdevicecode',
    '\\bsid=', 'authkey', 'BEGIN [A-Z ]*PRIVATE KEY',
  ];
  for (const pattern of required) assert.ok(RULES.keywords.includes(pattern), pattern);
  for (const sample of ['password=x', 'PWD', 'token=1', 'cookie:', 'api-key=1', 'sid=1', 'loginpass=1']) {
    assert.ok(RULES.sensitive.test(sample), sample);
  }
});

test('脱敏是幂等的：导出/复制再跑一次不会继续改写', () => {
  const once = redactLog('loginpass=x\nmac aa:bb:cc:dd:ee:ff\nimageName=https://a/b.png');
  assert.equal(redactLog(once), once);
});