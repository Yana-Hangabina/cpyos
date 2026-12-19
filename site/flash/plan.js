/* Install-plan validation and the upgrade/install decision.
 *
 * The plan is published next to the release by scripts/install_plan.py; it is
 * the only place that says where every part belongs and what the data packs
 * should look like. decide() turns (plan, detected device state) into one of
 * three actions, and deliberately has no third option:
 *
 *   upgrade  layout matches, write the planned app slots and only the packs
 *            whose headers differ; settings, book library and partitions stay.
 *   install  layout differs (older CPYOS layout, stock firmware) or the state
 *            could not be read: write bootloader/table/boot_app0/slots/packs.
 *            Settings are kept unless the user ticks the box; there is no
 *            reason to wipe them for a table change.
 *   blocked  wrong chip, wrong flash size, secure boot or encrypted flash.
 *
 * A chip erase is intentionally not part of the model: it would destroy the 12
 * factory bytes at spiffs+0x80000 that this project has never written (AGENTS
 * section 5), and a full install already produces a clean, bootable device.
 */

import { versionRelation } from './format.js';
import { t } from './text.js';

const HEX64 = /^[0-9a-f]{64}$/;
const HEX32 = /^[0-9a-f]{32}$/;
const ROLES = new Set(['bootloader', 'partition-table', 'boot-app0', 'app', 'pdf-engine', 'pack']);

function fail(message) {
  throw new Error(`安装清单无效：${message}`);
}

function integer(value, name, min = 0) {
  if (!Number.isInteger(value) || value < min) fail(`${name} 不是有效整数`);
  return value;
}

export function validatePlan(raw) {
  if (!raw || typeof raw !== 'object') fail('不是 JSON 对象');
  if (raw.schema !== 1) fail(`不支持的 schema ${raw.schema}`);
  if (typeof raw.device !== 'string' || !raw.device) fail('缺少 device');
  if (typeof raw.chipName !== 'string') fail('缺少 chipName');
  integer(raw.chipId, 'chipId', 1);
  integer(raw.flashBytes, 'flashBytes', 0x400000);
  integer(raw.tableAddress, 'tableAddress');
  integer(raw.otadataAddress, 'otadataAddress');
  if (!raw.nvs || typeof raw.nvs !== 'object') fail('缺少 nvs');
  integer(raw.nvs.offset, 'nvs.offset');
  integer(raw.nvs.size, 'nvs.size', 0x1000);
  if (typeof raw.layoutKey !== 'string' || !HEX64.test(raw.layoutKey)) fail('layoutKey 不是 sha256');
  if (raw.releaseDescriptor !== undefined) {
    const descriptor = raw.releaseDescriptor;
    if (!descriptor || typeof descriptor !== 'object') fail('releaseDescriptor 不是对象');
    if (descriptor.schemaVersion !== 1) fail(`不支持的 releaseDescriptor schema ${descriptor.schemaVersion}`);
    if (descriptor.product !== 'cpyos') fail('releaseDescriptor product 不是 cpyos');
    if (descriptor.boardId !== raw.device) fail('releaseDescriptor boardId 与设备不一致');
    if (descriptor.chipId !== raw.chipId) fail('releaseDescriptor chipId 与设备不一致');
    if (descriptor.layoutKey !== raw.layoutKey) fail('releaseDescriptor layoutKey 与分区表不一致');
    if (descriptor.artifactKind !== 'factory') {
      fail(`releaseDescriptor artifactKind ${descriptor.artifactKind} 不能用于网页完整安装`);
    }
    if (typeof descriptor.sha256 !== 'string' || !HEX64.test(descriptor.sha256)) {
      fail('releaseDescriptor 缺少 sha256');
    }
  }
  if (!Array.isArray(raw.partitions) || raw.partitions.length < 4) fail('partitions 不完整');
  for (const row of raw.partitions) {
    if (typeof row.name !== 'string' || !row.name) fail('partition 缺少名字');
    integer(row.type, 'partition.type');
    integer(row.subtype, 'partition.subtype');
    integer(row.offset, 'partition.offset');
    integer(row.size, 'partition.size', 1);
  }
  if (!Array.isArray(raw.slots) || !raw.slots.length) fail('slots 为空');
  const within = (offset, size) => offset + size <= raw.flashBytes;
  if (!within(raw.tableAddress, 0x1000)) fail('tableAddress 超出 Flash');
  if (!within(raw.otadataAddress, 0x2000)) fail('otadataAddress 超出 Flash');
  if (!within(raw.nvs.offset, raw.nvs.size)) fail('nvs 超出 Flash');
  for (const slot of raw.slots) {
    integer(slot.index, 'slot.index');
    integer(slot.offset, 'slot.offset');
    // 96-byte esp_app_desc at slot + 0x20
    if (!within(slot.offset + 0x20, 96)) fail(`槽 ${slot.index} 超出 Flash`);
  }
  const upgradeSlots = raw.upgradeSlots ?? raw.slots.map((slot) => slot.index);
  if (!Array.isArray(upgradeSlots) || !upgradeSlots.length) fail('upgradeSlots 为空');
  for (const index of upgradeSlots) {
    if (!raw.slots.some((slot) => slot.index === index)) fail(`upgradeSlots 引用了不存在的槽 ${index}`);
  }
  if (!Array.isArray(raw.parts) || !raw.parts.length) fail('parts 为空');
  // The destination is what must be unique, not the file. A release publishes one
  // firmware image and the plan aims it at both app slots (which slot boots depends on
  // otadata, so writing only app0 is a silent no-op on a device running from app1) --
  // rejecting a repeated path used to reject every real plan.
  const seen = new Set();
  const addresses = new Map();
  for (const part of raw.parts) {
    if (!ROLES.has(part.role)) fail(`未知的 part role ${part.role}`);
    if (typeof part.path !== 'string' || !part.path) fail('part 缺少 path');
    integer(part.offset, 'part.offset');
    integer(part.size, 'part.size', 1);
    const key = `${part.offset}:${part.path}`;
    if (seen.has(key)) fail(`part ${part.path} 在 0x${part.offset.toString(16)} 重复`);
    const other = addresses.get(part.offset);
    if (other !== undefined && other !== part.path) {
      fail(`0x${part.offset.toString(16)} 被 ${other} 与 ${part.path} 同时占用`);
    }
    seen.add(key);
    addresses.set(part.offset, part.path);
    if (part.offset + part.size > raw.flashBytes) fail(`${part.path} 超出 16 MB Flash`);
    if (typeof part.sha256 !== 'string' || !HEX64.test(part.sha256)) fail(`part ${part.path} 缺少 sha256`);
    // The device reports MD5 (flash_md5sum); the plan pins the same digest so an
    // upgrade can skip byte-identical regions without reading them.
    if (typeof part.md5 !== 'string' || !HEX32.test(part.md5)) fail(`part ${part.path} 缺少 md5`);
    if (part.role === 'app' && !raw.slots.some((slot) => slot.index === part.slot)) {
      fail(`app part ${part.path} 的 slot 不在 slots 里`);
    }
    if (part.role === 'pack' && (typeof part.name !== 'string' || !part.name)) fail('pack 缺少 name');
  }
  for (const slot of raw.slots) {
    if (!raw.parts.some((part) => part.role === 'app' && part.slot === slot.index)) {
      fail(`槽 ${slot.index} 没有对应的 app part`);
    }
  }
  // Two planned writes must not run into each other: the session programs the list in
  // order and a later region silently overwrites the tail of an earlier one.
  const spans = raw.parts.map((part) => [part.offset, part.offset + part.size, part.path]).sort((a, b) => a[0] - b[0]);
  for (let i = 1; i < spans.length; i += 1) {
    if (spans[i][0] < spans[i - 1][1]) {
      fail(`${spans[i - 1][2]} 与 ${spans[i][2]} 的写入区间重叠`);
    }
  }
  return { ...raw, upgradeSlots };
}

function byOffset(a, b) {
  return a.offset - b.offset;
}

function blocked(code, text) {
  return { action: 'blocked', reason: { code, text }, parts: [], slots: [], warnings: [] };
}

/**
 * @param {object} plan validated plan
 * @param {object} state from detect.js: {chip, security, table, layoutKey,
 *   otadata, slots:[{index,desc}], packs:{name:{matches,actual}}, errors:[]}
 */
export function decide(plan, state) {
  const chip = state.chip || {};
  if (Number(chip.id) !== Number(plan.chipId)) {
    return blocked(
      'chip',
      t('flash.blocked.chip', '检测到 {chip}，这份安装包是给 {planChip} 的',
        { chip: chip.name || t('flash.unknownChip', '未知芯片'), planChip: plan.chipName }),
    );
  }
  const security = state.security || {};
  if (security.secureBoot || security.encrypted) {
    return blocked('secure', t('flash.blocked.secure', '设备启用了安全启动或 Flash 加密，网页无法更新'));
  }
  if (chip.flashBytes > 0 && chip.flashBytes < plan.flashBytes) {
    return blocked('flash', t('flash.blocked.flash', '设备只有 {mb} MB Flash，安装包需要 16 MB',
      { mb: Math.round(chip.flashBytes / 1024 / 1024) }));
  }

  const warnings = [];
  const detected = state.slots || [];
  const active = state.otadata?.activeSlot ?? null;
  const activeDesc = active !== null ? detected.find((slot) => slot.index === active)?.desc : null;
  const installed = activeDesc?.valid ? activeDesc.version : detected.find((slot) => slot.desc?.valid)?.desc?.version || '';
  const relation = versionRelation(installed, plan.target?.version || plan.version);
  const version = { installed, target: plan.target?.version || plan.version, relation };
  if (relation === 'newer') warnings.push(t('flash.warn.downgrade', '设备当前版本 {installed} 比安装包新，将降级', { installed }));
  if (relation === 'same') warnings.push(t('flash.warn.same', '设备已是这个版本，将重新写入'));
  if (state.otadata?.pending) warnings.push(t('flash.warn.pending', '设备上次更新未完成，写入后请先让它正常开机一次'));

  const layoutMatches = Boolean(state.table) && state.layoutKey === plan.layoutKey;
  const slots = layoutMatches ? plan.upgradeSlots : plan.slots.map((slot) => slot.index);

  let action;
  let reason;
  if (!layoutMatches) {
    action = 'install';
    reason = state.table
      ? { code: 'layout', text: t('flash.reason.layoutDiff', '设备分区布局与本版本不同（旧版 CPYOS 或原厂固件），需要完整安装') }
      : { code: 'unread', text: state.errors?.length
          ? t('flash.reason.unreadError', '无法读取设备分区表，按完整安装处理')
          : t('flash.reason.unreadEmpty', '设备上没有可识别的分区表，按完整安装处理') };
  } else {
    action = 'upgrade';
    reason = { code: 'layout', text: t('flash.reason.same', '分区布局一致，只更新固件与有变化的数据包') };
  }

  const appParts = plan.parts.filter((part) => part.role === 'app' && slots.includes(part.slot));
  const packParts = plan.parts.filter((part) => part.role === 'pack');
  const engineParts = plan.parts.filter((part) => part.role === 'pdf-engine');

  // A part is "already there" only when the device's own MD5 equals the release
  // file's. That covers a newer engine shipped with a release (engineRev/CRC
  // differ, so the bytes differ) as well as a pack whose header looks right but
  // whose body was damaged. Unknown (digest command failed) is written, not
  // trusted.
  const diff = { packs: {}, engine: engineParts.length ? 'write' : 'n/a' };
  let writtenPacks = packParts;
  let writtenEngine = engineParts;
  if (layoutMatches) {
    const status = (part) => {
      const probe = state.hashes?.[part.path];
      if (!probe || !probe.md5) return 'unknown';
      return probe.matches ? 'match' : 'write';
    };
    writtenPacks = packParts.filter((part) => {
      diff.packs[part.name] = status(part);
      return diff.packs[part.name] !== 'match';
    });
    writtenEngine = engineParts.filter((part) => {
      diff.engine = status(part);
      return diff.engine !== 'match';
    });
  } else {
    for (const part of packParts) diff.packs[part.name] = 'write';
  }

  const installOnly = layoutMatches
    ? []
    : plan.parts.filter((part) => part.role === 'bootloader' || part.role === 'partition-table' || part.role === 'boot-app0');
  const parts = [...installOnly, ...appParts, ...writtenPacks, ...writtenEngine].sort(byOffset);

  return {
    action,
    reason,
    parts,
    slots,
    diff,
    nvs: 'keep',
    clearNvsAvailable: true,
    version,
    warnings,
  };
}

/** Human-readable one-liner for the progress area. */
export function actionLabel(decision, plan) {
  const target = plan.target?.version || plan.version;
  if (decision.action === 'blocked') return decision.reason.text;
  const packs = decision.parts.filter((part) => part.role === 'pack').length;
  const engine = decision.parts.some((part) => part.role === 'pdf-engine');
  const extras = [
    packs ? t('flash.plan.packs', '{count} 个数据包', { count: packs }) : '',
    engine ? t('flash.plan.engine', 'PDF 引擎') : '',
  ].filter(Boolean).join(t('flash.plan.and', '与'));
  const sep = extras ? t('flash.plan.sep', '、') : '';
  if (decision.action === 'upgrade') {
    const slots = decision.parts.filter((part) => part.role === 'app').length;
    return t('flash.plan.upgrade', '更新到 {version}：写入 {slots} 个应用槽{extras}；保留设置与书库',
      { version: target, slots, extras: sep + extras });
  }
  return t('flash.plan.install', '完整安装 {version}：写入分区表、{slots} 个应用槽{extras}；保留设置与书库',
    { version: target, slots: decision.slots.length, extras: sep + extras });
}