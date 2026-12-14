#include "kindle.h"

/* ------------------------------------------------------------------------- */
/* HUFF/CDIC                                                                 */
/* ------------------------------------------------------------------------- */

typedef struct HuffPhrase {
  uint32_t offset;
  uint16_t length;
  uint16_t literal;
  uint8_t* decoded;
  uint32_t decoded_len;
} HuffPhrase;

typedef struct HuffState {
  uint32_t codelen[256];
  uint8_t term[256];
  uint32_t maxcode[256];
  uint32_t mincode[33];
  uint32_t dict_maxcode[33];
  HuffPhrase* phrases;
  uint32_t phrase_count;
  KtlCtx* ctx;
  uint8_t* cdic;
  uint32_t cdic_size;
  uint8_t* scratch[64];
  uint8_t* scratch_pool;
  uint32_t scratch_cap;
} HuffState;

static void huff_free(KtlCtx* ctx, HuffState* h) {
  if (h == 0) return;
  if (h->phrases) {
    for (uint32_t i = 0; i < h->phrase_count; ++i) {
      if (h->phrases[i].decoded) ktl_free(ctx, h->phrases[i].decoded);
    }
    ktl_free(ctx, h->phrases);
  }
  if (h->cdic) ktl_free(ctx, h->cdic);
  if (h->scratch_pool) ktl_free(ctx, h->scratch_pool);
  ktl_free(ctx, h);
}

static int huff_load(KtlCtx* ctx, KtlPdb* pdb, HuffState** out) {
  *out = 0;
  uint8_t* huff = 0;
  uint32_t huff_len = 0;
  if (!ktl_pdb_load_section(pdb, pdb->huff_offset, &huff, &huff_len)) {
    return 0;
  }
  if (huff_len < 24 || ktl_memcmp(huff, "HUFF", 4) != 0) {
    ktl_free(ctx, huff);
    return 0;
  }
  const uint32_t off1 = ktl_rd32(huff + 8);
  const uint32_t off2 = ktl_rd32(huff + 12);
  if (off1 + 1024 > huff_len || off2 + 256 > huff_len) {
    ktl_free(ctx, huff);
    return 0;
  }
  HuffState* h = (HuffState*)ktl_alloc(ctx, sizeof(HuffState));
  if (h == 0) {
    ktl_free(ctx, huff);
    return 0;
  }
  ktl_memset(h, 0, sizeof(*h));
  h->ctx = ctx;
  for (uint32_t i = 0; i < 256; ++i) {
    const uint32_t v = ktl_rd32(huff + off1 + i * 4);
    const uint32_t codelen = v & 0x1F;
    h->term[i] = (v & 0x80) ? 1 : 0;
    h->codelen[i] = codelen;
    const uint32_t maxcode = v >> 8;
    h->maxcode[i] = codelen == 0 ? 0 : (((maxcode + 1) << (32 - codelen)) - 1);
  }
  h->mincode[0] = 0;
  h->dict_maxcode[0] = 0;
  for (uint32_t c = 1; c <= 32; ++c) {
    const uint32_t minv = ktl_rd32(huff + off2 + (c - 1) * 2 * 4);
    const uint32_t maxv = ktl_rd32(huff + off2 + (c - 1) * 2 * 4 + 4);
    h->mincode[c] = minv << (32 - c);
    h->dict_maxcode[c] = (((maxv + 1) << (32 - c)) - 1);
  }
  ktl_free(ctx, huff);

  /* CDIC records follow the HUFF record. */
  uint32_t total = 0;
  uint32_t phrase_total = 0;
  uint8_t** cdics = (uint8_t**)ktl_alloc(ctx, pdb->huff_count * (uint32_t)sizeof(uint8_t*));
  uint32_t* cdic_lens = (uint32_t*)ktl_alloc(ctx, pdb->huff_count * (uint32_t)sizeof(uint32_t));
  if (cdics == 0 || cdic_lens == 0) {
    if (cdics) ktl_free(ctx, cdics);
    if (cdic_lens) ktl_free(ctx, cdic_lens);
    huff_free(ctx, h);
    return 0;
  }
  uint32_t loaded = 0;
  for (uint32_t i = 1; i < pdb->huff_count; ++i) {
    uint8_t* cdic = 0;
    uint32_t cdic_len = 0;
    if (!ktl_pdb_load_section(pdb, pdb->huff_offset + i, &cdic, &cdic_len)) break;
    if (cdic_len < 16 || ktl_memcmp(cdic, "CDIC", 4) != 0) {
      ktl_free(ctx, cdic);
      continue;
    }
    const uint32_t phrases = ktl_rd32(cdic + 8);
    const uint32_t bits = ktl_rd32(cdic + 12);
    uint32_t n = (bits >= 16) ? 65536u : (1u << bits);
    const uint32_t remaining = phrases > phrase_total ? phrases - phrase_total : 0;
    if (remaining < n) n = remaining;
    if (n > 65536u) n = 65536u;
    if (n == 0) {
      ktl_free(ctx, cdic);
      continue;
    }
    uint32_t need = 0;
    if (16 + n * 2 > cdic_len) {
      ktl_free(ctx, cdic);
      continue;
    }
    for (uint32_t k = 0; k < n && phrase_total + k < 65536u; ++k) {
      const uint16_t off = ktl_rd16(cdic + 16 + k * 2);
      if (16u + off + 2u > cdic_len) continue;
      const uint16_t blen = ktl_rd16(cdic + 16 + off);
      need += blen & 0x7FFF;
    }
    if (total + need > 4u * 1024u * 1024u) {
      ktl_free(ctx, cdic);
      break;
    }
    cdics[loaded] = cdic;
    cdic_lens[loaded] = cdic_len;
    ++loaded;
    total += need;
    phrase_total += n;
  }
  if (loaded == 0 || phrase_total == 0) {
    for (uint32_t i = 0; i < loaded; ++i) ktl_free(ctx, cdics[i]);
    ktl_free(ctx, cdics);
    ktl_free(ctx, cdic_lens);
    huff_free(ctx, h);
    return 0;
  }

  h->cdic = (uint8_t*)ktl_alloc(ctx, total == 0 ? 1 : total);
  h->phrases = (HuffPhrase*)ktl_alloc(ctx, phrase_total * (uint32_t)sizeof(HuffPhrase));
  if (h->phrases != 0) ktl_memset(h->phrases, 0, phrase_total * (uint32_t)sizeof(HuffPhrase));
  if (h->cdic == 0 || h->phrases == 0) {
    for (uint32_t i = 0; i < loaded; ++i) ktl_free(ctx, cdics[i]);
    ktl_free(ctx, cdics);
    ktl_free(ctx, cdic_lens);
    huff_free(ctx, h);
    return 0;
  }
  h->cdic_size = total;
  h->scratch_cap = 65536;
  h->scratch_pool = (uint8_t*)ktl_alloc(ctx, h->scratch_cap * 64);
  if (h->scratch_pool == 0) {
    for (uint32_t k = 0; k < loaded; ++k) ktl_free(ctx, cdics[k]);
    ktl_free(ctx, cdics);
    ktl_free(ctx, cdic_lens);
    huff_free(ctx, h);
    return 0;
  }
  for (int i = 0; i < 64; ++i) h->scratch[i] = h->scratch_pool + (uint32_t)i * h->scratch_cap;
  h->phrase_count = 0;
  uint32_t dst = 0;
  for (uint32_t i = 0; i < loaded; ++i) {
    uint8_t* cdic = cdics[i];
    const uint32_t cdic_len = cdic_lens[i];
    const uint32_t phrases = ktl_rd32(cdic + 8);
    const uint32_t bits = ktl_rd32(cdic + 12);
    uint32_t n = (bits >= 16) ? 65536u : (1u << bits);
    const uint32_t remaining = phrases > h->phrase_count ? phrases - h->phrase_count : 0;
    if (remaining < n) n = remaining;
    if (n > 65536u) n = 65536u;
    if (n == 0) {
      ktl_free(ctx, cdic);
      continue;
    }
    if (16 + n * 2 > cdic_len) {
      ktl_free(ctx, cdic);
      continue;
    }
    for (uint32_t k = 0; k < n && h->phrase_count < phrase_total; ++k) {
      const uint16_t off = ktl_rd16(cdic + 16 + k * 2);
      uint16_t blen = 0;
      if (16u + off + 2u <= cdic_len) blen = ktl_rd16(cdic + 16 + off);
      const uint32_t len = blen & 0x7FFF;
      if (18u + off + len > cdic_len) {
        h->phrases[h->phrase_count].offset = dst;
        h->phrases[h->phrase_count].length = 0;
        h->phrases[h->phrase_count].literal = 1;
        ++h->phrase_count;
        continue;
      }
      ktl_memcpy(h->cdic + dst, cdic + 18 + off, len);
      h->phrases[h->phrase_count].offset = dst;
      h->phrases[h->phrase_count].length = (uint16_t)len;
      h->phrases[h->phrase_count].literal = (blen & 0x8000) ? 1 : 0;
      ++h->phrase_count;
      dst += len;
    }
    ktl_free(ctx, cdic);
  }
  ktl_free(ctx, cdics);
  ktl_free(ctx, cdic_lens);
  *out = h;
  return h->phrase_count > 0;
}

static int huff_emit(HuffState* h, uint32_t index, uint8_t* out, uint32_t cap, uint32_t* out_len, int depth);

static int huff_unpack_bytes(HuffState* h, const uint8_t* data, uint32_t len, uint8_t* out, uint32_t cap,
                             uint32_t* out_len, int depth) {
  if (depth >= 64) return 0;
  uint32_t out_pos = 0;
  int32_t bitsleft = (int32_t)(len * 8);
  uint32_t pos = 0;
  int32_t n = 32;
  uint64_t x = 0;
  for (int i = 0; i < 8; ++i) x = (x << 8) | (pos + i < len ? data[pos + i] : 0);
  uint32_t guard = 0;
  while (1) {
    if (++guard > 100000) {
      break;
    }
    if (n <= 0) {
      pos += 4;
      x = 0;
      for (int i = 0; i < 8; ++i) x = (x << 8) | (pos + i < len ? data[pos + i] : 0);
      n += 32;
    }
    uint32_t code = n >= 0 ? (uint32_t)((x >> n) & 0xFFFFFFFFu) : 0;
    uint32_t codelen = h->codelen[code >> 24];
    uint32_t maxcode;
    if (codelen == 0) {
      break;
    }
    if (!h->term[code >> 24]) {
      while (codelen < 32 && code < h->mincode[codelen]) ++codelen;
      maxcode = codelen <= 32 ? h->dict_maxcode[codelen] : 0;
    } else {
      maxcode = h->maxcode[code >> 24];
    }
    if (codelen == 0 || codelen > 32) break;
    n -= codelen;
    if (bitsleft - (int32_t)codelen < 0) {
      break;
    }
    bitsleft -= codelen;
    const uint32_t r = (maxcode - code) >> (32 - codelen);
    if (r >= h->phrase_count) {
      break;
    }
    if (!huff_emit(h, r, out, cap, &out_pos, depth + 1)) {
      break;
    }
    if (out_pos >= cap) break;
  }
  *out_len = out_pos;
  return 1;
}

static int huff_emit(HuffState* h, uint32_t index, uint8_t* out, uint32_t cap, uint32_t* out_len, int depth) {
  if (index >= h->phrase_count || depth >= 64) return 0;
  HuffPhrase* p = &h->phrases[index];
  if (p->literal) {
    if (*out_len + p->length > cap) return 0;
    ktl_memcpy(out + *out_len, h->cdic + p->offset, p->length);
    *out_len += p->length;
    return 1;
  }
  if (p->decoded == 0) {
    uint32_t decoded_len = 0;
    if (!huff_unpack_bytes(h, h->cdic + p->offset, p->length, h->scratch[depth], h->scratch_cap, &decoded_len,
                           depth + 1)) {
      return 0;
    }
    p->decoded = (uint8_t*)ktl_alloc(h->ctx, decoded_len == 0 ? 1 : decoded_len);
    if (p->decoded == 0) return 0;
    ktl_memcpy(p->decoded, h->scratch[depth], decoded_len);
    p->decoded_len = decoded_len;
  }
  if (*out_len + p->decoded_len > cap) return 0;
  ktl_memcpy(out + *out_len, p->decoded, p->decoded_len);
  *out_len += p->decoded_len;
  return 1;
}

/* ------------------------------------------------------------------------- */
/* PalmDOC                                                                   */
/* ------------------------------------------------------------------------- */

static int palmdoc_unpack(const uint8_t* in, uint32_t len, uint8_t* out, uint32_t cap, uint32_t* out_len) {
  uint32_t ip = 0;
  uint32_t op = 0;
  while (ip < len) {
    const uint8_t c = in[ip++];
    if (c >= 1 && c <= 8) {
      if (ip + c > len || op + c > cap) return 0;
      ktl_memcpy(out + op, in + ip, c);
      ip += c;
      op += c;
    } else if (c < 128) {
      if (op >= cap) return 0;
      out[op++] = c;
    } else if (c >= 192) {
      if (op + 1 >= cap) return 0;
      out[op++] = ' ';
      out[op++] = (uint8_t)(c ^ 128);
    } else {
      if (ip >= len) return 0;
      const uint16_t pair = (uint16_t)((c << 8) | in[ip++]);
      const uint32_t distance = (pair >> 3) & 0x07FF;
      const uint32_t length = (pair & 7) + 3;
      if (distance == 0 || op + length > cap) return 0;
      for (uint32_t i = 0; i < length; ++i) {
        const uint32_t src = op - distance;
        if (src >= op) return 0;
        out[op] = out[src];
        ++op;
      }
    }
  }
  *out_len = op;
  return 1;
}

/* ------------------------------------------------------------------------- */
/* PDB / header                                                              */
/* ------------------------------------------------------------------------- */

static uint32_t header_u32(const KtlPdb* pdb, uint32_t off) {
  return off + 4 <= pdb->rec0_size ? ktl_rd32(pdb->rec0 + off) : 0;
}
static uint16_t header_u16(const KtlPdb* pdb, uint32_t off) {
  return off + 2 <= pdb->rec0_size ? ktl_rd16(pdb->rec0 + off) : 0;
}

static void decode_string(const KtlPdb* pdb, const uint8_t* src, uint32_t len, char* dst, uint32_t cap) {
  if (len == 0 || cap == 0) {
    if (cap) dst[0] = '\0';
    return;
  }
  if (pdb->encoding == 65001) {
    ktl_utf8_copy_sanitized(src, len, dst, cap);
  } else {
    const uint32_t n = ktl_cp1252_to_utf8(src, len, (uint8_t*)dst, cap - 1);
    dst[n] = '\0';
  }
}

static void append_meta(char* dst, uint32_t cap, const char* value) {
  if (value == 0 || value[0] == '\0') return;
  uint32_t used = ktl_strlen(dst);
  if (used > 0 && used + 3 < cap) {
    ktl_strcpy(dst + used, cap - used, " & ");
    used = ktl_strlen(dst);
  }
  ktl_strcpy(dst + used, cap - used, value);
}

static int parse_header(KtlPdb* pdb, uint32_t section, int allow_select) {
  uint8_t* rec0 = 0;
  uint32_t size = 0;
  if (!ktl_pdb_load_section(pdb, section, &rec0, &size)) return 0;
  if (pdb->rec0 != 0) ktl_free(pdb->ctx, pdb->rec0);
  pdb->rec0 = rec0;
  pdb->rec0_size = size;
  pdb->base = section;

  pdb->compression = header_u16(pdb, 0);
  pdb->text_length = header_u32(pdb, 4);
  pdb->text_records = header_u16(pdb, 8);
  pdb->record_size = header_u16(pdb, 10);
  pdb->encryption = header_u16(pdb, 12);
  pdb->has_mobi = size >= 20 && ktl_memcmp(rec0 + 16, "MOBI", 4) == 0;
  pdb->version = 0;
  pdb->encoding = 1252;
  pdb->first_nontext = 0xFFFFFFFFu;
  pdb->first_resource = 0xFFFFFFFFu;
  pdb->last_content = 0;
  pdb->huff_offset = 0xFFFFFFFFu;
  pdb->huff_count = 0;
  pdb->exth_flags = 0;
  pdb->title_offset = 0;
  pdb->title_length = 0;
  pdb->ncx_index = 0xFFFFFFFFu;
  pdb->fragment_index = 0xFFFFFFFFu;
  pdb->skeleton_index = 0xFFFFFFFFu;
  pdb->guide_index = 0xFFFFFFFFu;
  pdb->fdst_index = 0xFFFFFFFFu;
  pdb->fdst_count = 0;
  pdb->traildata_flags = 0;
  pdb->cover_offset = 0xFFFFFFFFu;
  pdb->thumb_offset = 0xFFFFFFFFu;
  pdb->resource_count = 0;
  pdb->title[0] = '\0';
  pdb->author[0] = '\0';
  pdb->language[0] = '\0';
  pdb->cover_uri[0] = '\0';

  uint32_t exth_offset = 0;
  uint32_t exth_length = 0;
  if (pdb->has_mobi) {
    const uint32_t header_len = header_u32(pdb, 20);
    pdb->version = header_u32(pdb, 36);
    pdb->encoding = header_u32(pdb, 28);
    pdb->first_nontext = header_u32(pdb, 80);
    pdb->title_offset = header_u32(pdb, 84);
    pdb->title_length = header_u32(pdb, 88);
    pdb->first_resource = header_u32(pdb, 108);
    pdb->huff_offset = header_u32(pdb, 112);
    pdb->huff_count = header_u32(pdb, 116);
    pdb->exth_flags = header_u32(pdb, 128);
    exth_offset = 16 + header_len;
    if (pdb->version >= 5 && header_len + 16 >= 0xF4) pdb->traildata_flags = header_u16(pdb, 0xF2);
    if (header_len + 16 >= 0xF8) pdb->ncx_index = header_u32(pdb, 0xF4);
    if (pdb->version == 8) {
      pdb->fragment_index = header_u32(pdb, 0xF8);
      pdb->skeleton_index = header_u32(pdb, 0xFC);
      pdb->guide_index = header_u32(pdb, 0x104);
      pdb->fdst_index = header_u32(pdb, 0xC0);
      pdb->fdst_count = header_u32(pdb, 0xC4);
    }
    if (exth_offset <= pdb->rec0_size && pdb->rec0_size - exth_offset >= 12 &&
        (pdb->exth_flags & 0x40) != 0 &&
        ktl_memcmp(pdb->rec0 + exth_offset, "EXTH", 4) == 0) {
      exth_length = ktl_rd32(pdb->rec0 + exth_offset + 4);
      const uint32_t count = ktl_rd32(pdb->rec0 + exth_offset + 8);
      /* Clamp with subtraction: `exth_offset + exth_length` wraps for a
       * corrupted header and would let the loop read past rec0 (fuzz gate). */
      uint32_t exth_end = pdb->rec0_size;
      if (exth_length <= pdb->rec0_size - (exth_offset + 12)) {
        exth_end = exth_offset + 12 + exth_length;
      }
      uint32_t pos = exth_offset + 12;
      for (uint32_t i = 0; i < count && pos <= exth_end - 8; ++i) {
        const uint32_t type = ktl_rd32(pdb->rec0 + pos);
        const uint32_t len = ktl_rd32(pdb->rec0 + pos + 4);
        if (len < 8 || len > pdb->rec0_size - pos) break;
        const uint8_t* value = pdb->rec0 + pos + 8;
        const uint32_t value_len = len - 8;
        if (type == 100) {
          char tmp[KTL_MAX_AUTHOR];
          decode_string(pdb, value, value_len, tmp, sizeof(tmp));
          append_meta(pdb->author, sizeof(pdb->author), tmp);
        } else if (type == 524) {
          decode_string(pdb, value, value_len, pdb->language, sizeof(pdb->language));
        } else if (type == 201 && value_len >= 4) {
          pdb->cover_offset = ktl_rd32(value);
        } else if (type == 202 && value_len >= 4) {
          pdb->thumb_offset = ktl_rd32(value);
        } else if (type == 121 && value_len >= 4) {
          pdb->kf8_boundary = ktl_rd32(value);
        } else if (type == 125 && value_len >= 4) {
          pdb->resource_count = ktl_rd32(value);
        } else if (type == 129) {
          decode_string(pdb, value, value_len, pdb->cover_uri, sizeof(pdb->cover_uri));
        }
        pos += len;
      }
    }
  }

  if (pdb->title_length > 0 && pdb->title_offset <= pdb->rec0_size &&
      pdb->title_length <= pdb->rec0_size - pdb->title_offset) {
    decode_string(pdb, pdb->rec0 + pdb->title_offset, pdb->title_length, pdb->title, sizeof(pdb->title));
  }
  if (pdb->title[0] == '\0') {
    if (pdb->ctx->fallback_title[0] != '\0') ktl_strcpy(pdb->title, sizeof(pdb->title), pdb->ctx->fallback_title);
    else ktl_strcpy(pdb->title, sizeof(pdb->title), "Kindle Book");
  }
  if (pdb->language[0] == '\0') ktl_strcpy(pdb->language, sizeof(pdb->language), "und");

  const uint32_t first_content = pdb->has_mobi && pdb->version == 8 ? header_u32(pdb, 0xC0) : header_u32(pdb, 0xC0);
  (void)first_content;
  if (pdb->has_mobi) {
    const uint32_t last = header_u16(pdb, 194);
    pdb->last_content = last;
  }

  /* Absolute section numbers. */
  if (pdb->first_nontext != 0xFFFFFFFFu) pdb->first_nontext += section;
  if (pdb->first_resource != 0xFFFFFFFFu) pdb->first_resource += section;
  if (pdb->huff_offset != 0xFFFFFFFFu) pdb->huff_offset += section;
  if (pdb->ncx_index != 0xFFFFFFFFu) pdb->ncx_index += section;
  if (pdb->fragment_index != 0xFFFFFFFFu) pdb->fragment_index += section;
  if (pdb->skeleton_index != 0xFFFFFFFFu) pdb->skeleton_index += section;
  if (pdb->guide_index != 0xFFFFFFFFu) pdb->guide_index += section;
  if (pdb->fdst_index != 0xFFFFFFFFu) pdb->fdst_index += section;
  (void)allow_select;
  return 1;
}

uint32_t ktl_pdb_section_size(KtlPdb* pdb, uint32_t index) {
  if (index >= pdb->record_count) return 0;
  uint8_t table[8];
  if (!ktl_read_exact(pdb->ctx, 78 + index * 8, table, 8)) return 0;
  const uint32_t start = ktl_rd32(table);
  uint32_t end;
  if (index + 1 == pdb->record_count) {
    end = (uint32_t)pdb->ctx->io.size;
  } else {
    /* Read the next entry's full 8-byte record header, not 4 bytes: the
     * ESP32-S3 SD path faults on a 4-byte source_read from the plugin task,
     * while 8-byte and 4 KiB reads are fine. The extra four bytes are the
     * next record's attribute/ID and are ignored. */
    if (!ktl_read_exact(pdb->ctx, 78 + (index + 1) * 8, table, 8)) return 0;
    end = ktl_rd32(table);
  }
  return end > start ? end - start : 0;
}

int ktl_pdb_load_section(KtlPdb* pdb, uint32_t index, uint8_t** out, uint32_t* out_size) {
  *out = 0;
  *out_size = 0;
  if (index >= pdb->record_count) return 0;
  /* One 16-byte read covers this entry and the next one, so the loader never
   * re-reads a record-table entry it has just read. */
  uint8_t table[16];
  const uint32_t entries = (index + 1 < pdb->record_count) ? 16u : 8u;
  if (!ktl_read_exact(pdb->ctx, 78 + index * 8, table, entries)) {
    return 0;
  }
  const uint32_t start = ktl_rd32(table);
  const uint32_t end = (entries == 16u) ? ktl_rd32(table + 8) : (uint32_t)pdb->ctx->io.size;
  const uint32_t size = end > start ? end - start : 0;
  if (size == 0 || size > 16u * 1024u * 1024u) return 0;
  uint8_t* data = (uint8_t*)ktl_alloc(pdb->ctx, size);
  if (data == 0) return 0;
  if (!ktl_read_exact(pdb->ctx, start, data, size)) {
    ktl_free(pdb->ctx, data);
    return 0;
  }
  *out = data;
  *out_size = size;
  return 1;
}

int ktl_pdb_open(KtlCtx* ctx, KtlPdb* pdb) {
  ktl_memset(pdb, 0, sizeof(*pdb));
  pdb->ctx = ctx;
  uint8_t header[78];
  if (ctx->io.size < 78 || !ktl_read_exact(ctx, 0, header, 78)) return 0;
  const int is_mobi = ktl_memcmp(header + 60, "BOOK", 4) == 0 && ktl_memcmp(header + 64, "MOBI", 4) == 0;
  const int is_palmdoc = ktl_memcmp(header + 60, "TEXt", 4) == 0 && ktl_memcmp(header + 64, "REAd", 4) == 0;
  if (!is_mobi && !is_palmdoc) return 0;
  pdb->record_count = ktl_rd16(header + 76);
  if (pdb->record_count < 2) return 0;
  pdb->kf8_boundary = 0xFFFFFFFFu;
  if (!parse_header(pdb, 0, 1)) return 0;

  if (pdb->version != 8 && pdb->kf8_boundary != 0xFFFFFFFFu && pdb->kf8_boundary + 1 < pdb->record_count) {
    /* Combo MOBI7+KF8: prefer the KF8 part, but keep the boundary for resource
     * range decisions. If the KF8 header is unusable, fall back to the MOBI7
     * part that is already parsed. */
    KtlPdb kf8;
    ktl_memset(&kf8, 0, sizeof(kf8));
    kf8.ctx = ctx;
    kf8.record_count = pdb->record_count;
    kf8.kf8_boundary = pdb->kf8_boundary;
    if (parse_header(&kf8, pdb->kf8_boundary + 1, 1) && kf8.version == 8) {
      ktl_free(ctx, pdb->rec0);
      *pdb = kf8;
    } else {
      if (kf8.rec0) ktl_free(ctx, kf8.rec0);
      /* pdb is still the MOBI7 header parsed above. */
    }
  }
  return 1;
}

void ktl_pdb_close(KtlPdb* pdb) {
  if (pdb->rec0 != 0) ktl_free(pdb->ctx, pdb->rec0);
  if (pdb->huff_state != 0) huff_free(pdb->ctx, (HuffState*)pdb->huff_state);
  pdb->rec0 = 0;
  pdb->huff_state = 0;
}

int ktl_pdb_is_kf8(const KtlPdb* pdb) { return pdb->has_mobi && pdb->version >= 8; }

int ktl_pdb_detect_drm(const KtlPdb* pdb) { return pdb->encryption != 0; }

/* ------------------------------------------------------------------------- */
/* Text records                                                              */
/* ------------------------------------------------------------------------- */

static void trim_trailing(uint8_t* data, uint32_t* size, uint16_t flags) {
  if (flags == 0) return;
  const int multibyte = flags & 1;
  uint16_t f = flags;
  int trailers = 0;
  while (f > 1) {
    if (f & 2) ++trailers;
    f >>= 1;
  }
  for (int t = 0; t < trailers; ++t) {
    uint32_t num = 0;
    const uint32_t start = *size > 4 ? *size - 4 : 0;
    for (uint32_t i = start; i < *size; ++i) {
      if (data[i] & 0x80) num = 0;
      num = (num << 7) | (data[i] & 0x7F);
    }
    if (num == 0 || num > *size) break;
    *size -= num;
  }
  if (multibyte && *size > 0) {
    const uint32_t num = (data[*size - 1] & 3) + 1;
    if (num <= *size) *size -= num;
  }
}

int ktl_read_text_record(KtlPdb* pdb, uint16_t index, uint8_t* out, uint32_t out_cap, uint32_t* out_len) {
  uint8_t* raw = 0;
  uint32_t raw_size = 0;
  if (!ktl_pdb_load_section(pdb, pdb->base + 1 + index, &raw, &raw_size)) return 0;
  trim_trailing(raw, &raw_size, pdb->traildata_flags);
  int ok = 0;
  if (pdb->compression == 1) {
    if (raw_size <= out_cap) {
      ktl_memcpy(out, raw, raw_size);
      *out_len = raw_size;
      ok = 1;
    }
  } else if (pdb->compression == 2) {
    ok = palmdoc_unpack(raw, raw_size, out, out_cap, out_len);
  } else if (pdb->compression == 0x4448) {
    HuffState* huff = (HuffState*)pdb->huff_state;
    if (huff == 0) {
      if (huff_load(pdb->ctx, pdb, &huff)) pdb->huff_state = huff;
    }
    if (huff != 0) ok = huff_unpack_bytes(huff, raw, raw_size, out, out_cap, out_len, 0);
  }
  ktl_free(pdb->ctx, raw);
  return ok;
}

/* ------------------------------------------------------------------------- */
/* Resources                                                                 */
/* ------------------------------------------------------------------------- */

static int image_magic(const uint8_t* data, uint32_t size, const char** ext, const char** media) {
  if (size >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
    *ext = "jpg";
    *media = "image/jpeg";
    return 1;
  }
  if (size >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') {
    *ext = "png";
    *media = "image/png";
    return 1;
  }
  if (size >= 6 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F') {
    *ext = "gif";
    *media = "image/gif";
    return 1;
  }
  if (size >= 2 && data[0] == 'B' && data[1] == 'M') {
    *ext = "bmp";
    *media = "image/bmp";
    return 1;
  }
  return 0;
}

int ktl_collect_mobi6_resources(KtlPdb* pdb, KtlResource* resources, int capacity) {
  uint32_t start = pdb->first_resource;
  if (start == 0xFFFFFFFFu || start >= pdb->record_count) start = pdb->first_nontext;
  if (start == 0xFFFFFFFFu || start >= pdb->record_count) return 0;
  int count = 0;
  for (uint32_t i = start; i < pdb->record_count && count < capacity; ++i) {
    uint8_t head[16];
    const uint32_t size = ktl_pdb_section_size(pdb, i);
    if (size < 8) continue;
    const uint32_t to_read = size < sizeof(head) ? size : sizeof(head);
    uint8_t table[8];
    if (!ktl_read_exact(pdb->ctx, 78 + i * 8, table, 8)) break;
    const uint32_t offset = ktl_rd32(table);
    if (!ktl_read_exact(pdb->ctx, offset, head, to_read)) continue;
    const char* ext = 0;
    const char* media = 0;
    if (!image_magic(head, to_read, &ext, &media)) continue;
    KtlResource* r = &resources[count];
    ktl_memset(r, 0, sizeof(*r));
    r->section = i;
    r->size = size;
    r->kind = 1;
    char num[12];
    ktl_u32_to_dec(num, (uint32_t)count + 1);
    ktl_strcpy(r->name, sizeof(r->name), "image");
    for (uint32_t k = 0; k < 5 - ktl_strlen(num) && ktl_strlen(r->name) + 1 < sizeof(r->name); ++k) {
      const uint32_t used = ktl_strlen(r->name);
      r->name[used] = '0';
      r->name[used + 1] = '\0';
    }
    const uint32_t used = ktl_strlen(r->name);
    ktl_strcpy(r->name + used, sizeof(r->name) - used, num);
    const uint32_t after = ktl_strlen(r->name);
    ktl_strcpy(r->name + after, sizeof(r->name) - after, ".");
    const uint32_t dot = ktl_strlen(r->name);
    ktl_strcpy(r->name + dot, sizeof(r->name) - dot, ext);
    ktl_strcpy(r->media, sizeof(r->media), media);
    ktl_strcpy(r->ext, sizeof(r->ext), ext);
    ++count;
  }
  return count;
}

int ktl_collect_kf8_resources(KtlPdb* pdb, KtlResource* resources, int capacity, uint32_t* out_first_section) {
  uint32_t start = pdb->first_resource;
  if (start == 0xFFFFFFFFu || start >= pdb->record_count) start = pdb->first_nontext;
  if (start == 0xFFFFFFFFu || start >= pdb->record_count) return 0;
  *out_first_section = start;
  int count = 0;
  for (uint32_t i = start; i < pdb->record_count && count < capacity; ++i) {
    const uint32_t size = ktl_pdb_section_size(pdb, i);
    if (size == 0) continue;
    uint8_t head[16];
    const uint32_t to_read = size < sizeof(head) ? size : sizeof(head);
    uint8_t table[8];
    if (!ktl_read_exact(pdb->ctx, 78 + i * 8, table, 8)) break;
    const uint32_t offset = ktl_rd32(table);
    if (!ktl_read_exact(pdb->ctx, offset, head, to_read)) continue;
    KtlResource* r = &resources[count];
    ktl_memset(r, 0, sizeof(*r));
    r->section = i;
    r->size = size;
    const char* ext = 0;
    const char* media = 0;
    if (image_magic(head, to_read, &ext, &media)) {
      r->kind = 1;
      char num[12];
      ktl_u32_to_dec(num, (uint32_t)count + 1);
      ktl_strcpy(r->name, sizeof(r->name), "image");
      const uint32_t used = ktl_strlen(r->name);
      ktl_strcpy(r->name + used, sizeof(r->name) - used, num);
      const uint32_t after = ktl_strlen(r->name);
      ktl_strcpy(r->name + after, sizeof(r->name) - after, ".");
      const uint32_t dot = ktl_strlen(r->name);
      ktl_strcpy(r->name + dot, sizeof(r->name) - dot, ext);
      ktl_strcpy(r->media, sizeof(r->media), media);
      ktl_strcpy(r->ext, sizeof(r->ext), ext);
    } else {
      r->kind = 2;
    }
    ++count;
  }
  return count;
}
