#include "kindle.h"

/* ------------------------------------------------------------------------- */
/* INDX                                                                      */
/* ------------------------------------------------------------------------- */

typedef struct IdxTag {
  uint32_t value[4];
  uint8_t count;
  uint8_t present;
} IdxTag;

typedef void (*IdxCallback)(void* user, const char* text, uint32_t text_len, const IdxTag* tags);

typedef struct IdxTagDef {
  uint8_t tag;
  uint8_t valuesPerEntry;
  uint8_t mask;
  uint8_t endFlag;
} IdxTagDef;

static uint32_t popcount8(uint8_t v) {
  uint32_t n = 0;
  while (v) {
    n += v & 1;
    v >>= 1;
  }
  return n;
}

static uint32_t vwi(const uint8_t* data, uint32_t len, uint32_t pos, uint32_t* value) {
  uint32_t v = 0;
  uint32_t used = 0;
  while (pos + used < len) {
    const uint8_t b = data[pos + used++];
    v = (v << 7) | (b & 0x7F);
    if (b & 0x80) break;
  }
  *value = v;
  return used;
}

static int index_read(KtlCtx* ctx, KtlPdb* pdb, uint32_t index, IdxCallback cb, void* user, uint32_t max_entries) {
  uint8_t* main = 0;
  uint32_t main_len = 0;
  if (!ktl_pdb_load_section(pdb, index, &main, &main_len)) return 0;
  if (main_len < 56 || ktl_memcmp(main, "INDX", 4) != 0) {
    ktl_free(ctx, main);
    return 0;
  }
  const uint32_t header_len = ktl_rd32(main + 4);
  const uint32_t sub_count = ktl_rd32(main + 24);
  const uint32_t total_entries = ktl_rd32(main + 36);
  if (header_len + 12 > main_len) {
    ktl_free(ctx, main);
    return 0;
  }
  const uint32_t tag_start = header_len;
  if (ktl_memcmp(main + tag_start, "TAGX", 4) != 0) {
    ktl_free(ctx, main);
    return 0;
  }
  const uint32_t tag_len = ktl_rd32(main + tag_start + 4);
  const uint32_t control_bytes = ktl_rd32(main + tag_start + 8);
  if (tag_start + tag_len > main_len || control_bytes > 8) {
    ktl_free(ctx, main);
    return 0;
  }
  IdxTagDef defs[64];
  uint32_t def_count = 0;
  for (uint32_t p = 12; p + 4 <= tag_len && def_count < 64; p += 4) {
    IdxTagDef d;
    d.tag = main[tag_start + p];
    d.valuesPerEntry = main[tag_start + p + 1];
    d.mask = main[tag_start + p + 2];
    d.endFlag = main[tag_start + p + 3];
    defs[def_count++] = d;
  }
  ktl_free(ctx, main);

  uint32_t seen = 0;
  for (uint32_t s = 1; s <= sub_count; ++s) {
    uint8_t* sub = 0;
    uint32_t sub_len = 0;
    if (!ktl_pdb_load_section(pdb, index + s, &sub, &sub_len)) break;
    if (sub_len < 28 || ktl_memcmp(sub, "INDX", 4) != 0) {
      ktl_free(ctx, sub);
      continue;
    }
    const uint32_t idxt = ktl_rd32(sub + 20);
    const uint32_t entries = ktl_rd32(sub + 24);
    if (idxt + 4 + entries * 2 > sub_len) {
      ktl_free(ctx, sub);
      continue;
    }
    uint32_t positions[512];
    uint32_t entry_count = entries < 511 ? entries : 511;
    for (uint32_t i = 0; i < entry_count; ++i) {
      positions[i] = ktl_rd16(sub + idxt + 4 + i * 2);
    }
    positions[entry_count] = idxt;
    for (uint32_t e = 0; e < entry_count && seen < max_entries; ++e) {
      const uint32_t start = positions[e];
      const uint32_t end = positions[e + 1];
      if (start >= end || start >= sub_len) continue;
      const uint32_t text_len = sub[start];
      if (start + 1 + text_len > end) continue;
      const char* text = (const char*)sub + start + 1;
      const uint32_t tag_bytes_start = start + 1 + text_len;
      if (tag_bytes_start + control_bytes > end) continue;
      IdxTag tags[64];
      ktl_memset(tags, 0, sizeof(tags));
      uint32_t control_index = 0;
      uint32_t data_pos = tag_bytes_start + control_bytes;
      for (uint32_t d = 0; d < def_count; ++d) {
        if (defs[d].endFlag == 1) {
          ++control_index;
          continue;
        }
        if (control_index >= control_bytes) break;
        const uint8_t cbyte = sub[tag_bytes_start + control_index];
        uint32_t value = cbyte & defs[d].mask;
        if (value != 0) {
          IdxTag* t = &tags[defs[d].tag & 63];
          t->present = 1;
          if (value == defs[d].mask && popcount8(defs[d].mask) > 1) {
            uint32_t byte_len = 0;
            data_pos += vwi(sub, end, data_pos, &byte_len);
            const uint32_t stop = data_pos + byte_len;
            while (data_pos < stop && t->count < 4) {
              uint32_t v = 0;
              data_pos += vwi(sub, end, data_pos, &v);
              t->value[t->count++] = v;
            }
          } else {
            uint8_t mask = defs[d].mask;
            uint32_t count = value;
            while ((mask & 1) == 0) {
              mask >>= 1;
              count >>= 1;
            }
            for (uint32_t c = 0; c < count; ++c) {
              for (uint32_t vi = 0; vi < defs[d].valuesPerEntry && t->count < 4; ++vi) {
                uint32_t v = 0;
                data_pos += vwi(sub, end, data_pos, &v);
                t->value[t->count++] = v;
              }
            }
          }
        }
      }
      cb(user, text, text_len, tags);
      ++seen;
    }
    ktl_free(ctx, sub);
  }
  (void)total_entries;
  return 1;
}

/* ------------------------------------------------------------------------- */
/* KF8 tables                                                                */
/* ------------------------------------------------------------------------- */

typedef struct SkelEntry {
  uint32_t frag_count;
  uint32_t start;
  uint32_t length;
} SkelEntry;

typedef struct FragEntry {
  uint32_t insert_pos;
  uint32_t file_number;
  uint32_t sequence;
  uint32_t start;
  uint32_t length;
} FragEntry;

typedef struct Kf8Tables {
  SkelEntry* skel;
  uint32_t skel_count;
  FragEntry* frag;
  uint32_t frag_count;
} Kf8Tables;

static void on_skel(void* user, const char* text, uint32_t text_len, const IdxTag* tags) {
  (void)text;
  (void)text_len;
  Kf8Tables* t = (Kf8Tables*)user;
  if (t->skel_count >= 2048) return;
  SkelEntry* e = &t->skel[t->skel_count++];
  e->frag_count = tags[1].present && tags[1].count ? tags[1].value[0] : 0;
  e->start = tags[6].present && tags[6].count ? tags[6].value[0] : 0;
  e->length = tags[6].present && tags[6].count > 1 ? tags[6].value[1] : 0;
}

static void on_frag(void* user, const char* text, uint32_t text_len, const IdxTag* tags) {
  Kf8Tables* t = (Kf8Tables*)user;
  if (t->frag_count >= 16384) return;
  FragEntry* e = &t->frag[t->frag_count++];
  ktl_memset(e, 0, sizeof(*e));
  for (uint32_t i = 0; i < text_len; ++i) {
    if (text[i] < '0' || text[i] > '9') break;
    e->insert_pos = e->insert_pos * 10 + (uint32_t)(text[i] - '0');
  }
  e->file_number = tags[3].present && tags[3].count ? tags[3].value[0] : 0;
  e->sequence = tags[4].present && tags[4].count ? tags[4].value[0] : 0;
  e->start = tags[6].present && tags[6].count ? tags[6].value[0] : 0;
  e->length = tags[6].present && tags[6].count > 1 ? tags[6].value[1] : 0;
}

static uint32_t base32_value(const char* text, uint32_t len) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < len; ++i) {
    char c = text[i];
    uint32_t d;
    if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
    else if (c >= 'A' && c <= 'V') d = (uint32_t)(c - 'A' + 10);
    else if (c >= 'a' && c <= 'v') d = (uint32_t)(c - 'a' + 10);
    else break;
    v = (v << 5) | d;
  }
  return v;
}

/* ------------------------------------------------------------------------- */
/* Rewriting helpers                                                         */
/* ------------------------------------------------------------------------- */

typedef struct FlowFile {
  char path[KTL_MAX_ENTRY_NAME]; /* Styles/style0001.css or Images/svg0001.svg */
} FlowFile;

static int is_hex_digit(char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'V') || (c >= 'a' && c <= 'v'); }

static void append_text(char* dst, uint32_t cap, const char* src) {
  const uint32_t used = ktl_strlen(dst);
  ktl_strcpy(dst + used, cap - used, src);
}

/* Append at the write cursor, not at strlen(out): during a rewrite the buffer
 * past `op` has never been terminated, so the old append_text() walked into
 * whatever the heap held next and then copied with a huge/underflowed capacity.
 * On the host that often found a zero byte and merely produced corrupt links;
 * on the S31 PSRAM heap it overwrote neighbouring allocations and the plugin
 * faulted inside the next store. */
static void append_at(char* out, uint32_t out_cap, uint32_t* op, const char* src) {
  uint32_t n = ktl_strlen(src);
  if (*op + n + 1 > out_cap) n = out_cap > *op + 1 ? out_cap - *op - 1 : 0;
  if (n > 0) ktl_memcpy(out + *op, src, n);
  *op += n;
  out[*op] = '\0';
}

static void rewrite_part(KtlCtx* ctx, char* out, uint32_t out_cap, const char* in, uint32_t in_len,
                         const KtlResource* resources, int resource_count, const FlowFile* flows, int flow_count,
                         const Kf8Tables* tables, const uint32_t* skel_bounds, const uint32_t* part_starts) {
  uint32_t op = 0;
  out[0] = '\0';
  for (uint32_t i = 0; i < in_len && op + 1 < out_cap;) {
    if (in[i] == 'k' && in_len - i >= 13 && ktl_memcmp(in + i, "kindle:embed:", 13) == 0) {
      uint32_t j = i + 13;
      uint32_t num = base32_value(in + j, 10);
      while (j < in_len && in[j] != '"' && in[j] != '\'' && in[j] != ')' && in[j] != ' ' && in[j] != '>') ++j;
      if (num > 0 && num <= (uint32_t)resource_count && resources[num - 1].kind == 1) {
        append_at(out, out_cap, &op, "../Images/");
        append_at(out, out_cap, &op, resources[num - 1].name);
      }
      i = j;
      continue;
    }
    if (in[i] == 'k' && in_len - i >= 12 && ktl_memcmp(in + i, "kindle:flow:", 12) == 0) {
      uint32_t j = i + 12;
      uint32_t num = base32_value(in + j, 10);
      while (j < in_len && in[j] != '"' && in[j] != '\'' && in[j] != ')' && in[j] != ' ' && in[j] != '>') ++j;
      if (num > 0 && num < (uint32_t)flow_count) {
        append_at(out, out_cap, &op, "../");
        append_at(out, out_cap, &op, flows[num].path);
      }
      i = j;
      continue;
    }
    if (in[i] == 'k' && in_len - i >= 15 && ktl_memcmp(in + i, "kindle:pos:fid:", 15) == 0) {
      uint32_t j = i + 15;
      char fidbuf[16];
      uint32_t fn = 0;
      while (j < in_len && is_hex_digit(in[j]) && fn + 1 < sizeof(fidbuf)) fidbuf[fn++] = in[j++];
      fidbuf[fn] = '\0';
      uint32_t part = 0;
      if (j + 4 < in_len && ktl_memcmp(in + j, ":off:", 5) == 0) {
        j += 5;
        char offbuf[16];
        uint32_t on = 0;
        while (j < in_len && is_hex_digit(in[j]) && on + 1 < sizeof(offbuf)) offbuf[on++] = in[j++];
        offbuf[on] = '\0';
        const uint32_t fid = base32_value(fidbuf, fn);
        const uint32_t off = base32_value(offbuf, on);
        if (fid < tables->frag_count) {
          const uint32_t pos = tables->frag[fid].insert_pos + off;
          for (uint32_t p = 0; p + 1 < tables->skel_count; ++p) {
            if (pos >= skel_bounds[p] && pos < skel_bounds[p + 1]) {
              part = p;
              break;
            }
          }
        }
      }
      char part_path[32];
      ktl_part_name(part, part_path, sizeof(part_path));
      append_at(out, out_cap, &op, part_path + 5); /* drop "Text/" */
      i = j;
      continue;
    }
    if (in[i] == 'a' && in_len - i > 4 && (ktl_memcmp(in + i, "aid=", 4) == 0 || ktl_memcmp(in + i, "AID=", 4) == 0)) {
      uint32_t j = i;
      while (j < in_len && in[j] != ' ' && in[j] != '>') ++j;
      i = j;
      continue;
    }
    out[op++] = in[i++];
  }
  out[op] = '\0';
  (void)part_starts;
  (void)ctx;
}

/* ------------------------------------------------------------------------- */
/* KF8 conversion                                                            */
/* ------------------------------------------------------------------------- */

int ktl_convert_kf8(KtlCtx* ctx, KtlPdb* pdb, KtlZip* zip, KtlResource* resources, int resource_count,
                    uint32_t first_resource_section, KtlTocEntry* toc, int toc_cap, KtlConvertResult* result) {
  (void)first_resource_section;
  /* Two 2049-entry tables cannot live on the plugin task stack: the S31 port
   * gives that task 24 KB (ESP32-S3 32 KB), and these alone are 16 KB. */
  uint32_t* skel_bounds = 0;
  uint32_t* part_starts = 0;
  FlowFile* flows = 0;
  char (*flow_names)[KTL_MAX_ENTRY_NAME] = 0;
  if (pdb->skeleton_index == 0xFFFFFFFFu || pdb->fragment_index == 0xFFFFFFFFu) {
    ktl_log(ctx, "KF8 indexes missing");
    return -1;
  }
  /* rawML: concatenate the decompressed text records. */
  uint8_t* raw = (uint8_t*)ktl_alloc(ctx, pdb->text_length + 4096);
  if (raw == 0) return -1;
  uint32_t raw_len = 0;
  uint8_t* record = (uint8_t*)ktl_alloc(ctx, 16384);
  if (record == 0) {
    ktl_free(ctx, raw);
    return -1;
  }
  for (uint16_t i = 0; i < pdb->text_records; ++i) {
    uint32_t len = 0;
    if (!ktl_read_text_record(pdb, i, record, 16384, &len)) break;
    if (raw_len + len > pdb->text_length + 4096) break;
    ktl_memcpy(raw + raw_len, record, len);
    raw_len += len;
    if (raw_len >= pdb->text_length) break;
  }
  ktl_free(ctx, record);
  if (raw_len == 0) {
    ktl_free(ctx, raw);
    return -1;
  }
  ktl_progress(ctx, 10);

  Kf8Tables tables;
  ktl_memset(&tables, 0, sizeof(tables));
  tables.skel = (SkelEntry*)ktl_alloc(ctx, 2048 * (uint32_t)sizeof(SkelEntry));
  tables.frag = (FragEntry*)ktl_alloc(ctx, 16384 * (uint32_t)sizeof(FragEntry));
  if (tables.skel == 0 || tables.frag == 0) {
    if (tables.skel) ktl_free(ctx, tables.skel);
    if (tables.frag) ktl_free(ctx, tables.frag);
    ktl_free(ctx, raw);
    return -1;
  }
  if (!index_read(ctx, pdb, pdb->skeleton_index, on_skel, &tables, 2048) || tables.skel_count == 0) {
    ktl_log(ctx, "skeleton index failed");
    goto cleanup;
  }
  if (!index_read(ctx, pdb, pdb->fragment_index, on_frag, &tables, 16384) || tables.frag_count == 0) {
    ktl_log(ctx, "fragment index failed");
    goto cleanup;
  }
  ktl_progress(ctx, 18);

  /* FDST flows. */
  uint32_t flow_starts[64];
  uint32_t flow_count = 1;
  flow_starts[0] = 0;
  if (pdb->fdst_index != 0xFFFFFFFFu && pdb->fdst_count > 1) {
    uint8_t* fdst = 0;
    uint32_t fdst_len = 0;
    if (ktl_pdb_load_section(pdb, pdb->fdst_index, &fdst, &fdst_len) && fdst_len >= 12 &&
        ktl_memcmp(fdst, "FDST", 4) == 0) {
      const uint32_t n = ktl_rd32(fdst + 8);
      flow_count = 0;
      for (uint32_t i = 0; i < n && 12 + i * 8 + 4 <= fdst_len && flow_count < 64; ++i) {
        flow_starts[flow_count++] = ktl_rd32(fdst + 12 + i * 8);
      }
      ktl_free(ctx, fdst);
    } else if (fdst) {
      ktl_free(ctx, fdst);
    }
    if (flow_count == 0) {
      flow_count = 1;
      flow_starts[0] = 0;
    }
  }
  for (uint32_t i = 0; i < flow_count; ++i) {
    if (flow_starts[i] > raw_len) flow_starts[i] = raw_len;
  }
  /* The last flow ends at raw_len; build flow slice ranges. */
  uint32_t flow_begin[64];
  uint32_t flow_end[64];
  for (uint32_t i = 0; i < flow_count; ++i) {
    flow_begin[i] = flow_starts[i];
    flow_end[i] = (i + 1 < flow_count) ? flow_starts[i + 1] : raw_len;
  }

  /* Together with the two 2049-entry tables these two arrays were another 8 KB
   of stack; keep the whole KF8 working set off the 24 KB plugin stack. */
  flows = (FlowFile*)ktl_alloc(ctx, 64u * (uint32_t)sizeof(FlowFile));
  flow_names = (char (*)[KTL_MAX_ENTRY_NAME])ktl_alloc(ctx, 64u * KTL_MAX_ENTRY_NAME);
  if (flows == 0 || flow_names == 0) goto cleanup;
  ktl_memset(flows, 0, 64u * (uint32_t)sizeof(FlowFile));
  for (uint32_t i = 1; i < flow_count; ++i) {
    const uint8_t* f = raw + flow_begin[i];
    const uint32_t flen = flow_end[i] - flow_begin[i];
    const int is_svg = flen >= 4 && (ktl_memcmp(f, "<svg", 4) == 0);
    char num[8];
    ktl_u32_to_dec(num, i);
    if (is_svg) {
      ktl_strcpy(flows[i].path, sizeof(flows[i].path), "Images/svg");
      append_text(flows[i].path, sizeof(flows[i].path), num);
      append_text(flows[i].path, sizeof(flows[i].path), ".svg");
    } else {
      ktl_strcpy(flows[i].path, sizeof(flows[i].path), "Styles/style");
      append_text(flows[i].path, sizeof(flows[i].path), num);
      append_text(flows[i].path, sizeof(flows[i].path), ".css");
    }
    ktl_strcpy(flow_names[i], sizeof(flow_names[i]), "OEBPS/");
    append_text(flow_names[i], sizeof(flow_names[i]), flows[i].path);
  }

  if (!ktl_write_epub_head(ctx, zip)) {
    ktl_log(ctx, "epub head failed");
    goto cleanup;
  }

  /* Skeleton bounds for link retargeting. */
  skel_bounds = (uint32_t*)ktl_alloc(ctx, 2049 * (uint32_t)sizeof(uint32_t));
  part_starts = (uint32_t*)ktl_alloc(ctx, 2049 * (uint32_t)sizeof(uint32_t));
  if (skel_bounds == 0 || part_starts == 0) goto cleanup;
  for (uint32_t i = 0; i < tables.skel_count; ++i) skel_bounds[i] = tables.skel[i].start;
  skel_bounds[tables.skel_count] = raw_len;

  KtlHtml html;
  ktl_html_init(&html, ctx, zip, resources, resource_count, toc, toc_cap, pdb->title);
  for (uint32_t i = 1; i < flow_count; ++i) {
    const uint32_t plen = ktl_strlen(flows[i].path);
    if (plen > 4 && ktl_streq_ci(flows[i].path + plen - 4, ".css")) ktl_html_add_css_link(&html, flows[i].path);
  }
  uint32_t frag_ptr = 0;
  uint32_t base_ptr = 0;
  char* part = 0;
  uint32_t part_cap = 0;
  for (uint32_t s = 0; s < tables.skel_count; ++s) {
    if (ktl_cancelled(ctx)) goto cleanup;
    const SkelEntry* sk = &tables.skel[s];
    if (sk->start > raw_len || sk->length > raw_len - sk->start) break;
    base_ptr = sk->start + sk->length;
    part_starts[s] = sk->start;
    uint32_t total = sk->length;
    for (uint32_t f = 0; f < sk->frag_count && frag_ptr + f < tables.frag_count; ++f) {
      total += tables.frag[frag_ptr + f].length;
    }
    if (total + 1 > part_cap) {
      if (part != 0) ktl_free(ctx, part);
      part_cap = total + 1;
      part = (char*)ktl_alloc(ctx, part_cap);
      if (part == 0) goto cleanup;
    }
    /* Assemble skeleton + fragments. */
    uint32_t out_pos = 0;
    uint32_t cursor = 0;
    for (uint32_t f = 0; f < sk->frag_count && frag_ptr < tables.frag_count; ++f, ++frag_ptr) {
      const FragEntry* fr = &tables.frag[frag_ptr];
      uint32_t insert = fr->insert_pos;
      if (insert < sk->start) insert = sk->start;
      if (insert > sk->start + sk->length) insert = sk->start + sk->length;
      insert -= sk->start;
      if (insert < cursor) insert = cursor;
      const uint32_t copy = insert - cursor;
      if (out_pos + copy > part_cap) break;
      ktl_memcpy(part + out_pos, raw + sk->start + cursor, copy);
      out_pos += copy;
      cursor = insert;
      uint32_t fstart = base_ptr;
      if (fstart + fr->length > raw_len) break;
      if (out_pos + fr->length > part_cap) break;
      ktl_memcpy(part + out_pos, raw + fstart, fr->length);
      out_pos += fr->length;
      base_ptr += fr->length;
    }
    if (cursor < sk->length && out_pos + (sk->length - cursor) <= part_cap) {
      ktl_memcpy(part + out_pos, raw + sk->start + cursor, sk->length - cursor);
      out_pos += sk->length - cursor;
    }
    part[out_pos] = '\0';

    char* rewritten = (char*)ktl_alloc(ctx, out_pos * 3 + 1024);
    if (rewritten == 0) goto cleanup;
    rewrite_part(ctx, rewritten, out_pos * 3 + 1024, part, out_pos, resources, resource_count, flows, (int)flow_count,
                 &tables, skel_bounds, part_starts);
    /* Each source XHTML part becomes one chapter; the sanitizer may split it
     * further at page breaks. */
    if (!ktl_html_open_chapter(&html, 0)) {
      ktl_free(ctx, rewritten);
      goto cleanup;
    }
    if (!ktl_html_feed_document(&html, (const uint8_t*)rewritten, ktl_strlen(rewritten))) {
      ktl_free(ctx, rewritten);
      goto cleanup;
    }
    if (!ktl_html_close_chapter(&html)) {
      ktl_free(ctx, rewritten);
      goto cleanup;
    }
    ktl_free(ctx, rewritten);
    if ((s & 7) == 0) ktl_progress(ctx, 20 + (int)(55u * (s + 1) / tables.skel_count));
  }
  if (part != 0) ktl_free(ctx, part);
  if (!ktl_html_end(&html)) goto cleanup;

  /* Flow files (CSS/SVG). */
  for (uint32_t i = 1; i < flow_count; ++i) {
    if (flows[i].path[0] == '\0') continue;
    if (!ktl_zip_begin_file(zip, flow_names[i])) goto cleanup;
    char* rewritten_flow = (char*)ktl_alloc(ctx, (flow_end[i] - flow_begin[i]) * 3 + 1024);
    if (rewritten_flow == 0) goto cleanup;
    rewrite_part(ctx, rewritten_flow, (flow_end[i] - flow_begin[i]) * 3 + 1024, (const char*)raw + flow_begin[i],
                 flow_end[i] - flow_begin[i], resources, resource_count, flows, (int)flow_count, &tables, skel_bounds,
                 part_starts);
    if (!ktl_zip_write(zip, rewritten_flow, ktl_strlen(rewritten_flow))) {
      ktl_free(ctx, rewritten_flow);
      goto cleanup;
    }
    ktl_free(ctx, rewritten_flow);
    if (!ktl_zip_end_file(zip)) goto cleanup;
  }
  /* Images. */
  for (int i = 0; i < resource_count; ++i) {
    if (resources[i].kind != 1) continue;
    char name[KTL_MAX_ENTRY_NAME];
    ktl_strcpy(name, sizeof(name), "OEBPS/Images/");
    append_text(name, sizeof(name), resources[i].name);
    uint8_t* img = 0;
    uint32_t img_len = 0;
    if (!ktl_pdb_load_section(pdb, resources[i].section, &img, &img_len)) continue;
    if (!ktl_zip_begin_file(zip, name)) {
      ktl_free(ctx, img);
      goto cleanup;
    }
    if (!ktl_zip_write(zip, img, img_len)) {
      ktl_free(ctx, img);
      goto cleanup;
    }
    ktl_free(ctx, img);
    if (!ktl_zip_end_file(zip)) goto cleanup;
  }
  /* Cover from EXTH 129 (kindle:embed:XXXX). */
  int cover_index = -1;
  if (pdb->cover_uri[0] != '\0') {
    const char* p = pdb->cover_uri;
    while (*p && !(p[0] == 'k' && ktl_memcmp(p, "kindle:embed:", 13) == 0)) ++p;
    if (*p) {
      const uint32_t num = base32_value(p + 13, 10);
      if (num > 0 && num <= (uint32_t)resource_count && resources[num - 1].kind == 1) cover_index = (int)num - 1;
    }
  }
  if (!ktl_write_epub_tail(ctx, zip, pdb, toc, html.toc_count, (int)html.chapter_count, resources, resource_count,
                           cover_index))
    goto cleanup;
  result->chapters = html.chapter_count;
  result->resources = (uint32_t)resource_count;
  result->raw_size = raw_len;
  result->kf8 = 1;
  ktl_progress(ctx, 100);
  ktl_free(ctx, flow_names);
  ktl_free(ctx, flows);
  ktl_free(ctx, part_starts);
  ktl_free(ctx, skel_bounds);
  ktl_free(ctx, tables.skel);
  ktl_free(ctx, tables.frag);
  ktl_free(ctx, raw);
  return 0;

cleanup:
  ktl_free(ctx, flow_names);
  ktl_free(ctx, flows);
  ktl_free(ctx, part_starts);
  ktl_free(ctx, skel_bounds);
  if (tables.skel) ktl_free(ctx, tables.skel);
  if (tables.frag) ktl_free(ctx, tables.frag);
  ktl_free(ctx, raw);
  ktl_log(ctx, "KF8 conversion failed");
  return -1;
}