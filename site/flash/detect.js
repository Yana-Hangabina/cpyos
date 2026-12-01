/* Read-only device inspection: what is on this chip right now.
 *
 * Every read is bounded and verified (see reader.js); a failed region is
 * recorded in `errors` instead of aborting, so a partially readable device
 * still produces a card ("分区表不可读，将按完整安装处理") rather than a blank
 * error. Nothing here writes flash.
 */

import {
  APP_DESC_SPAN,
  layoutKey,
  parseAppDesc,
  parseOtaData,
  parsePartitionTable,
} from './format.js';

const TABLE_BYTES = 0x1000;
const OTA_BYTES = 0x2000;

function withRetry(read, attempts = 2) {
  return async (address, size, label) => {
    let last;
    for (let attempt = 1; attempt <= attempts; attempt += 1) {
      try {
        return await read(address, size, attempt > 1 ? `${label}（重试 ${attempt}）` : label);
      } catch (error) {
        last = error;
        if (attempt < attempts) await new Promise((resolve) => setTimeout(resolve, 250));
      }
    }
    throw last;
  };
}

export async function detect(plan, io) {
  const read = withRetry(io.read);
  const state = {
    chip: io.chip,
    security: io.security,
    errors: [],
    table: null,
    tableBytes: null,
    layoutKey: null,
    otadata: null,
    otadataBytes: null,
    slots: [],
    hashes: {},
  };

  try {
    const bytes = await read(plan.tableAddress, TABLE_BYTES, '分区表');
    state.tableBytes = bytes;
    state.table = parsePartitionTable(bytes);
    state.layoutKey = await layoutKey(state.table);
  } catch (error) {
    state.errors.push(`分区表：${error.message}`);
  }

  try {
    const bytes = await read(plan.otadataAddress, OTA_BYTES, '启动记录');
    state.otadataBytes = bytes;
    state.otadata = parseOtaData(bytes);
  } catch (error) {
    state.errors.push(`启动记录：${error.message}`);
  }

  for (const slot of plan.slots) {
    let desc = { valid: false, version: '', project: '' };
    try {
      desc = parseAppDesc(await read(slot.offset + 0x20, APP_DESC_SPAN, `应用槽 ${slot.index}`));
    } catch (error) {
      state.errors.push(`应用槽 ${slot.index}：${error.message}`);
    }
    state.slots.push({ index: slot.index, desc });
  }

  // Pack and engine offsets are only meaningful under the plan's own partition
  // table. The comparison is the device's own MD5 of the exact byte range, so a
  // newer engine or a damaged pack body is detected without transferring it.
  if (state.table && state.layoutKey === plan.layoutKey) {
    for (const part of plan.parts.filter((item) => item.role === 'pack' || item.role === 'pdf-engine')) {
      let digest = null;
      let error = null;
      for (let attempt = 0; attempt < 2 && digest === null; attempt += 1) {
        try {
          digest = String(await io.hash(part.offset, part.size)).toLowerCase();
        } catch (cause) {
          error = cause;
          if (attempt === 0) await new Promise((resolve) => setTimeout(resolve, 200));
        }
      }
      state.hashes[part.path] = digest === null
        ? { md5: null, error: error?.message || '校验失败' }
        : { md5: digest, matches: digest === part.md5 };
    }
  }

  return state;
}