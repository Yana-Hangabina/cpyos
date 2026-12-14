#include "kindle.h"

/* Minimal streaming FictionBook 2 -> EPUB converter.
 *
 * Scan pass: metadata, cover id, <binary> payload ranges. Render pass: section
 * chapters, paragraphs, inline markup and image references. The emitted EPUB is
 * the same store-only package the Kindle path produces, so the reader, progress,
 * covers and library all behave exactly like a normal EPUB. */

#define FB2_MAX_IMAGES 256
#define FB2_TAG_MAX 1024
#define FB2_TEXT_MAX 2048

typedef struct Fb2Image {
  char id[64];
  char name[32];
  char media[32];
  uint64_t offset;
  uint32_t length;
  uint8_t used;
} Fb2Image;

typedef struct Fb2Meta {
  char title[KTL_MAX_TITLE];
  char author[KTL_MAX_AUTHOR];
  char language[KTL_MAX_LANGUAGE];
  char cover_id[64];
  char encoding[24];
  Fb2Image images[FB2_MAX_IMAGES];
  int image_count;
  int cover_index;
} Fb2Meta;

typedef struct Fb2Cursor {
  KtlCtx* ctx;
  uint64_t pos;
  uint8_t buf[4096];
  uint32_t len;
  uint32_t idx;
} Fb2Cursor;

static void fb2_cursor_init(Fb2Cursor* c, KtlCtx* ctx) {
  c->ctx = ctx;
  c->pos = 0;
  c->len = 0;
  c->idx = 0;
}

static int fb2_get(Fb2Cursor* c) {
  if (c->idx >= c->len) {
    if (c->pos >= c->ctx->io.size) return -1;
    const uint64_t left = c->ctx->io.size - c->pos;
    const int32_t take = left > sizeof(c->buf) ? (int32_t)sizeof(c->buf) : (int32_t)left;
    const int32_t got = c->ctx->io.read(c->ctx->io.opaque, c->pos, c->buf, take);
    if (got <= 0) return -1;
    c->pos += (uint64_t)got;
    c->len = (uint32_t)got;
    c->idx = 0;
  }
  return c->buf[c->idx++];
}

static uint64_t fb2_tell(const Fb2Cursor* c) { return c->pos - c->len + c->idx; }

static int fb2_ascii_ci(int a, int b) {
  if (a >= 'A' && a <= 'Z') a = a - 'A' + 'a';
  if (b >= 'A' && b <= 'Z') b = b - 'A' + 'a';
  return a == b;
}

static int fb2_starts_with_ci(const char* text, const char* needle) {
  while (*needle) {
    if (fb2_ascii_ci((unsigned char)*text++, (unsigned char)*needle++) == 0) return 0;
  }
  return 1;
}

static const char* fb2_strchr(const char* s, char ch) {
  while (s && *s) {
    if (*s == ch) return s;
    ++s;
  }
  return 0;
}
static const char* fb2_strrchr(const char* s, char ch) {
  const char* last = 0;
  while (s && *s) {
    if (*s == ch) last = s;
    ++s;
  }
  return last;
}
static const char* fb2_strstr(const char* haystack, const char* needle) {
  if (!haystack || !needle) return 0;
  const uint32_t n = ktl_strlen(needle);
  if (n == 0) return haystack;
  for (const char* p = haystack; *p; ++p) {
    if (ktl_memcmp(p, needle, n) == 0) return p;
  }
  return 0;
}

static void fb2_attr(const char* tag, const char* name, char* out, uint32_t cap) {
  out[0] = '\0';
  const uint32_t name_len = ktl_strlen(name);
  for (const char* p = tag; *p; ++p) {
    if (*p != ' ' && *p != '\t' && *p != '\n') continue;
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '\n') ++p;
    const char* start = p;
    while (*p && *p != '=' && *p != ' ' && *p != '>' && *p != '/') ++p;
    const uint32_t len = (uint32_t)(p - start);
    if (len != name_len) continue;
    int same = 1;
    for (uint32_t i = 0; i < len; ++i) {
      if (!fb2_ascii_ci((unsigned char)start[i], (unsigned char)name[i])) {
        same = 0;
        break;
      }
    }
    if (!same) continue;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != '=') continue;
    ++p;
    while (*p == ' ' || *p == '\t') ++p;
    char quote = 0;
    if (*p == '"' || *p == '\'') quote = *p++;
    const char* value = p;
    if (quote) {
      while (*p && *p != quote) ++p;
    } else {
      while (*p && *p != ' ' && *p != '>' && *p != '/') ++p;
    }
    uint32_t n = (uint32_t)(p - value);
    if (n >= cap) n = cap - 1;
    for (uint32_t i = 0; i < n; ++i) out[i] = value[i];
    out[n] = '\0';
    return;
  }
}

static void fb2_lower(char* s) {
  for (; *s; ++s) {
    if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
  }
}

static void fb2_decode(const Fb2Meta* meta, const uint8_t* src, uint32_t len, char* dst, uint32_t cap) {
  if (cap == 0) return;
  if (ktl_streq_ci(meta->encoding, "utf-8") || meta->encoding[0] == '\0') {
    ktl_utf8_copy_sanitized(src, len, dst, cap);
    return;
  }
  /* Windows-1251 / ISO-8859-5 style Cyrillic page. Latin punctuation and
   * ASCII stay put; the high half is mapped through the 1251 table. */
  static const uint16_t high[128] = {
      0x0402, 0x0403, 0x201A, 0x0453, 0x201E, 0x2026, 0x2020, 0x2021, 0x20AC, 0x2030, 0x0409, 0x2039, 0x040A,
      0x040C, 0x040B, 0x040F, 0x0452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x003F, 0x2122,
      0x0459, 0x203A, 0x045A, 0x045C, 0x045B, 0x045F, 0x00A0, 0x040E, 0x045E, 0x0408, 0x00A4, 0x0490, 0x00A6,
      0x00A7, 0x0401, 0x00A9, 0x0404, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x0407, 0x00B0, 0x00B1, 0x0406, 0x0456,
      0x0491, 0x00B5, 0x00B6, 0x00B7, 0x0451, 0x2116, 0x0454, 0x00BB, 0x0458, 0x0405, 0x0455, 0x0457, 0x0410,
      0x0411, 0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417, 0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D,
      0x041E, 0x041F, 0x0420, 0x0421, 0x0422, 0x0423, 0x0424, 0x0425, 0x0426, 0x0427, 0x0428, 0x0429, 0x042A,
      0x042B, 0x042C, 0x042D, 0x042E, 0x042F, 0x0430, 0x0431, 0x0432, 0x0433, 0x0434, 0x0435, 0x0436, 0x0437,
      0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E, 0x043F, 0x0440, 0x0441, 0x0442, 0x0443, 0x0444,
      0x0445, 0x0446, 0x0447, 0x0448, 0x0449, 0x044A, 0x044B, 0x044C, 0x044D, 0x044E, 0x044F,
  };
  uint32_t out = 0;
  for (uint32_t i = 0; i < len && out + 1 < cap; ++i) {
    const uint32_t cp = src[i] < 0x80 ? src[i] : high[src[i] - 0x80];
    if (cp < 0x80) {
      dst[out++] = (char)cp;
    } else if (cp < 0x800) {
      if (out + 2 >= cap) break;
      dst[out++] = (char)(0xC0 | (cp >> 6));
      dst[out++] = (char)(0x80 | (cp & 0x3F));
    } else {
      if (out + 3 >= cap) break;
      dst[out++] = (char)(0xE0 | (cp >> 12));
      dst[out++] = (char)(0x80 | ((cp >> 6) & 0x3F));
      dst[out++] = (char)(0x80 | (cp & 0x3F));
    }
  }
  dst[out] = '\0';
}


static int fb2_find(const char* data, uint32_t len, const char* needle, uint32_t* pos) {
  const uint32_t n = ktl_strlen(needle);
  for (uint32_t i = 0; i + n <= len; ++i) {
    if (ktl_memcmp(data + i, needle, n) == 0) {
      *pos = i;
      return 1;
    }
  }
  return 0;
}

static void fb2_tag_text(const char* data, uint32_t len, const char* tag, char* out, uint32_t cap, const Fb2Meta* meta) {
  out[0] = '\0';
  char open[48] = "<";
  ktl_strcpy(open + 1, sizeof(open) - 1, tag);
  uint32_t pos = 0;
  if (!fb2_find(data, len, open, &pos)) return;
  uint32_t gt = pos;
  while (gt < len && data[gt] != '>') ++gt;
  char close[52] = "</";
  ktl_strcpy(close + 2, sizeof(close) - 2, tag);
  uint32_t end = 0;
  if (!fb2_find(data + (gt < len ? gt + 1 : len), len - (gt < len ? gt + 1 : len), close, &end)) return;
  const uint32_t start = gt < len ? gt + 1 : len;
  fb2_decode(meta, (const uint8_t*)data + start, end, out, cap);
}

static int fb2_scan_binary(Fb2Cursor* c, Fb2Meta* meta) {
  /* The tag buffer is heap-backed: the plugin task stack is 24 KB on the
   * ESP32-S31 port and this scan already sits on top of two 4 KB cursors. */
  char* tag = (char*)ktl_alloc(c->ctx, FB2_TAG_MAX);
  if (tag == 0) return 0;
  int ok = 1;
  while (1) {
    int ch = fb2_get(c);
    if (ch < 0) break;
    if (ch != '<') continue;
    uint32_t n = 0;
    tag[n++] = '<';
    while (1) {
      ch = fb2_get(c);
      if (ch < 0) {
        ktl_log(c->ctx, "FB2 is truncated: unterminated tag in the binary scan");
        ok = 0;
        goto done;
      }
      if (ch == '>' || n + 1 >= FB2_TAG_MAX) {
        if (ch == '>') tag[n++] = '>';
        break;
      }
      tag[n++] = (char)ch;
    }
    tag[n] = '\0';
    if (!fb2_starts_with_ci(tag, "<binary")) continue;
    char id[64];
    char media[32];
    fb2_attr(tag, "id", id, sizeof(id));
    fb2_attr(tag, "content-type", media, sizeof(media));
    const uint64_t start = fb2_tell(c);
    /* Find </binary>. */
    char window[24] = {0};
    uint32_t wlen = 0;
    uint64_t close_start = 0;
    int found = 0;
    while (1) {
      ch = fb2_get(c);
      if (ch < 0) break;
      if (wlen == 16) {
        for (uint32_t i = 1; i < 16; ++i) window[i - 1] = window[i];
        --wlen;
      }
      window[wlen++] = (char)ch;
      if (wlen >= 9 && ktl_streq_ci(window + wlen - 9, "</binary>")) {
        close_start = fb2_tell(c) - 9;
        found = 1;
        break;
      }
    }
    if (!found) break;
    if (id[0] == '\0' || meta->image_count >= FB2_MAX_IMAGES) continue;
    Fb2Image* img = &meta->images[meta->image_count++];
    ktl_strcpy(img->id, sizeof(img->id), id);
    ktl_strcpy(img->media, sizeof(img->media), media[0] ? media : "image/jpeg");
    const char* ext = media[0] ? (fb2_strstr(media, "png") ? "png" : fb2_strstr(media, "gif") ? "gif" : fb2_strstr(media, "bmp") ? "bmp" : "jpg") : "jpg";
    char num[8];
    ktl_u32_to_dec(num, (uint32_t)meta->image_count);
    ktl_strcpy(img->name, sizeof(img->name), "img");
    const uint32_t used = ktl_strlen(img->name);
    ktl_strcpy(img->name + used, sizeof(img->name) - used, num);
    const uint32_t after = ktl_strlen(img->name);
    ktl_strcpy(img->name + after, sizeof(img->name) - after, ".");
    const uint32_t dotpos = ktl_strlen(img->name);
    ktl_strcpy(img->name + dotpos, sizeof(img->name) - dotpos, ext);
    img->offset = start;
    img->length = (uint32_t)(close_start >= start ? close_start - start : 0);
    img->used = 1;
  }
done:
  ktl_free(c->ctx, tag);
  return ok;
}

static void fb2_metadata(Fb2Meta* meta, KtlCtx* ctx) {
  const uint32_t cap = 262144;
  uint8_t* raw = (uint8_t*)ktl_alloc(ctx, cap);
  if (raw == 0) return;
  uint32_t len = 0;
  if (ctx->io.size > 0) {
    len = ctx->io.size < cap ? (uint32_t)ctx->io.size : cap;
    if (!ktl_read_exact(ctx, 0, raw, len)) len = 0;
  }
  if (len == 0) {
    ktl_free(ctx, raw);
    return;
  }
  /* Encoding from the XML declaration. */
  uint32_t enc = 0;
  if (fb2_find((const char*)raw, len, "encoding=", &enc)) {
    const uint32_t quote = (raw[enc + 9] == '"' || raw[enc + 9] == '\'') ? enc + 9 : enc + 9;
    const char q = (char)raw[quote];
    if (q == '"' || q == '\'') {
      uint32_t i = quote + 1;
      uint32_t n = 0;
      while (i < len && raw[i] != q && n + 1 < sizeof(meta->encoding)) meta->encoding[n++] = (char)raw[i++];
      meta->encoding[n] = '\0';
      fb2_lower(meta->encoding);
    }
  }
  fb2_tag_text((const char*)raw, len, "book-title", meta->title, sizeof(meta->title), meta);
  fb2_tag_text((const char*)raw, len, "lang", meta->language, sizeof(meta->language), meta);
  /* Author: first/middle/last or nickname inside the first <author> block. */
  uint32_t a = 0;
  if (fb2_find((const char*)raw, len, "<author", &a)) {
    a += 7;
    uint32_t ae = 0;
    if (fb2_find((const char*)raw + a, len - a, "</author>", &ae)) {
      char first[64], middle[64], last[64], nick[64];
      fb2_tag_text((const char*)raw + a, ae, "first-name", first, sizeof(first), meta);
      fb2_tag_text((const char*)raw + a, ae, "middle-name", middle, sizeof(middle), meta);
      fb2_tag_text((const char*)raw + a, ae, "last-name", last, sizeof(last), meta);
      fb2_tag_text((const char*)raw + a, ae, "nickname", nick, sizeof(nick), meta);
      if (first[0] || last[0]) {
        ktl_strcpy(meta->author, sizeof(meta->author), first);
        const uint32_t u = ktl_strlen(meta->author);
        if (middle[0]) {
          if (u) ktl_strcpy(meta->author + u, sizeof(meta->author) - u, " ");
          const uint32_t u2 = ktl_strlen(meta->author);
          ktl_strcpy(meta->author + u2, sizeof(meta->author) - u2, middle);
        }
        const uint32_t u3 = ktl_strlen(meta->author);
        if (last[0]) {
          if (u3) ktl_strcpy(meta->author + u3, sizeof(meta->author) - u3, " ");
          const uint32_t u4 = ktl_strlen(meta->author);
          ktl_strcpy(meta->author + u4, sizeof(meta->author) - u4, last);
        }
      } else {
        ktl_strcpy(meta->author, sizeof(meta->author), nick);
      }
    }
  }
  /* Cover id from <coverpage>. */
  uint32_t cp = 0;
  if (fb2_find((const char*)raw, len, "<coverpage", &cp)) {
    uint32_t ce = 0;
    if (fb2_find((const char*)raw + cp, len - cp, "</coverpage>", &ce)) {
      char tag[512];
      uint32_t rel = 0;
      const int has_image = fb2_find((const char*)raw + cp, ce, "<image", &rel);
      uint32_t p = cp + rel;
      if (has_image && p + 6 < cp + ce) {
        uint32_t gt = p;
        while (gt < cp + ce && raw[gt] != '>') ++gt;
        uint32_t n = gt - p + 1 < sizeof(tag) ? gt - p + 1 : sizeof(tag) - 1;
        for (uint32_t i = 0; i < n; ++i) tag[i] = (char)raw[p + i];
        tag[n] = '\0';
        char href[80];
        fb2_attr(tag, "l:href", href, sizeof(href));
        if (href[0] == '\0') fb2_attr(tag, "href", href, sizeof(href));
        const char* hash = fb2_strchr(href, '#');
        if (hash) ktl_strcpy(meta->cover_id, sizeof(meta->cover_id), hash + 1);
      }
    }
  }
  ktl_free(ctx, raw);
  if (meta->title[0] == '\0' && ctx->fallback_title[0] != '\0') {
    ktl_strcpy(meta->title, sizeof(meta->title), ctx->fallback_title);
  }
  if (meta->title[0] == '\0') ktl_strcpy(meta->title, sizeof(meta->title), "FB2 Book");
  if (meta->language[0] == '\0') ktl_strcpy(meta->language, sizeof(meta->language), "und");
}

static int fb2_write_image(KtlCtx* ctx, KtlZip* zip, const Fb2Image* img) {
  if (!img->used || img->length == 0) return 1;
  char path[KTL_MAX_ENTRY_NAME];
  ktl_strcpy(path, sizeof(path), "OEBPS/Images/");
  const uint32_t p = ktl_strlen(path);
  ktl_strcpy(path + p, sizeof(path) - p, img->name);
  if (!ktl_zip_begin_file(zip, path)) return 0;
  uint8_t in[3072];
  uint8_t out[2304];
  uint64_t pos = img->offset;
  uint32_t left = img->length;
  uint32_t quartet = 0;
  uint32_t qcount = 0;
  uint8_t carry[3];
  /* Decode with arithmetic instead of a 256-entry literal. */
  while (left > 0) {
    const uint32_t take = left < sizeof(in) ? left : (uint32_t)sizeof(in);
    if (!ktl_read_exact(ctx, pos, in, take)) {
      ktl_zip_abort(zip);
      return 0;
    }
    pos += take;
    left -= take;
    uint32_t op = 0;
    for (uint32_t i = 0; i < take; ++i) {
      const uint8_t ch = in[i];
      int v;
      if (ch >= 'A' && ch <= 'Z') v = ch - 'A';
      else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + 26;
      else if (ch >= '0' && ch <= '9') v = ch - '0' + 52;
      else if (ch == '+') v = 62;
      else if (ch == '/') v = 63;
      else continue;
      quartet = (quartet << 6) | (uint32_t)v;
      if (++qcount == 4) {
        carry[0] = (uint8_t)(quartet >> 16);
        carry[1] = (uint8_t)(quartet >> 8);
        carry[2] = (uint8_t)quartet;
        for (uint32_t k = 0; k < 3; ++k) out[op++] = carry[k];
        qcount = 0;
        quartet = 0;
      }
    }
    if (op > 0 && !ktl_zip_write(zip, out, op)) {
      ktl_zip_abort(zip);
      return 0;
    }
    if ((pos & 0x3FFF) == 0 && ktl_cancelled(ctx)) {
      ktl_zip_abort(zip);
      return 0;
    }
  }
  if (qcount >= 2) {
    out[0] = (uint8_t)(quartet >> (qcount == 2 ? 4 : 10));
    uint32_t n = qcount - 1;
    if (qcount == 3) out[1] = (uint8_t)(quartet >> 2);
    if (n > 0 && !ktl_zip_write(zip, out, n)) {
      ktl_zip_abort(zip);
      return 0;
    }
  }
  return ktl_zip_end_file(zip);
}

/* ---- Render pass -------------------------------------------------------- */

typedef struct Fb2Render {
  KtlCtx* ctx;
  KtlZip* zip;
  KtlHtml* html;
  const Fb2Meta* meta;
  KtlResource* resources;
  int resource_count;
  int section_depth;
  int body_depth;
  int in_body;
  int body_seen;
  int in_title;
  int in_binary;
  int in_cover;
  int chapter_open;
  int chapter_serial;
  uint8_t text[FB2_TEXT_MAX];
  uint32_t text_len;
  char decoded[8192];
} Fb2Render;

static int fb2_image_index(const Fb2Meta* meta, const char* id) {
  for (int i = 0; i < meta->image_count; ++i) {
    if (ktl_streq_ci(meta->images[i].id, id)) return i;
  }
  return -1;
}

static void fb2_emit_text(Fb2Render* r) {
  if (r->text_len == 0) return;
  fb2_decode(r->meta, r->text, r->text_len, r->decoded, sizeof(r->decoded));
  ktl_html_feed(r->html, (const uint8_t*)r->decoded, ktl_strlen(r->decoded));
  r->text_len = 0;
}

static void fb2_emit(Fb2Render* r, const char* text) {
  fb2_emit_text(r);
  ktl_html_feed(r->html, (const uint8_t*)text, ktl_strlen(text));
}

static void fb2_tag(Fb2Render* r, const char* tag) {
  char name[64];
  uint32_t i = 1;
  int closing = 0;
  while (tag[i] == '/' || tag[i] == ' ') {
    if (tag[i] == '/') closing = 1;
    ++i;
  }
  uint32_t n = 0;
  while (tag[i] && n + 1 < sizeof(name) && tag[i] != ' ' && tag[i] != '>' && tag[i] != '/') name[n++] = tag[i++];
  name[n] = '\0';
  fb2_lower(name);
  if (n == 0) return;

  if (ktl_streq_ci(name, "binary")) {
    r->in_binary = closing ? 0 : 1;
    return;
  }
  if (r->in_binary) {
    if (closing) r->in_binary = 0;
    return;
  }
  if (ktl_streq_ci(name, "description") || ktl_streq_ci(name, "body")) {
    if (!closing && ktl_streq_ci(name, "body")) {
      r->in_body = 1;
      r->body_seen = 1;
      r->body_depth++;
    } else if (closing && ktl_streq_ci(name, "body")) {
      r->body_depth--;
      if (r->body_depth <= 0) r->in_body = 0;
    }
    return;
  }
  if (!r->in_body) return;
  if (ktl_streq_ci(name, "coverpage")) {
    r->in_cover = closing ? 0 : 1;
    return;
  }
  if (r->in_cover) return;

  if (ktl_streq_ci(name, "section")) {
    if (!closing) {
      if (r->section_depth == 0) {
        if (r->chapter_open) ktl_html_close_chapter(r->html);
        r->chapter_serial++;
        r->chapter_open = ktl_html_open_chapter(r->html, 0);
      } else {
        fb2_emit(r, "<div>");
      }
      r->section_depth++;
    } else {
      r->section_depth--;
      if (r->section_depth == 0) {
        if (r->chapter_open) {
          ktl_html_close_chapter(r->html);
          r->chapter_open = 0;
        }
      } else {
        fb2_emit(r, "</div>");
      }
    }
    return;
  }
  if (!r->chapter_open) {
    r->chapter_serial++;
    r->chapter_open = ktl_html_open_chapter(r->html, 0);
  }
  if (ktl_streq_ci(name, "title")) {
    if (!closing) {
      fb2_emit(r, "<h1>");
      r->in_title = 1;
    } else {
      fb2_emit(r, "</h1>");
      r->in_title = 0;
    }
    return;
  }
  if (r->in_title && (ktl_streq_ci(name, "p") || ktl_streq_ci(name, "empty-line"))) return;
  if (ktl_streq_ci(name, "p")) {
    fb2_emit(r, closing ? "</p>" : "<p>");
  } else if (ktl_streq_ci(name, "emphasis")) {
    fb2_emit(r, closing ? "</em>" : "<em>");
  } else if (ktl_streq_ci(name, "strong")) {
    fb2_emit(r, closing ? "</strong>" : "<strong>");
  } else if (ktl_streq_ci(name, "strikethrough")) {
    fb2_emit(r, closing ? "</s>" : "<s>");
  } else if (ktl_streq_ci(name, "sub")) {
    fb2_emit(r, closing ? "</sub>" : "<sub>");
  } else if (ktl_streq_ci(name, "sup")) {
    fb2_emit(r, closing ? "</sup>" : "<sup>");
  } else if (ktl_streq_ci(name, "code")) {
    fb2_emit(r, closing ? "</code>" : "<code>");
  } else if (ktl_streq_ci(name, "subtitle")) {
    fb2_emit(r, closing ? "</p>" : "<p class=\"subtitle\">");
  } else if (ktl_streq_ci(name, "empty-line")) {
    fb2_emit(r, "<br/>");
  } else if (ktl_streq_ci(name, "v")) {
    fb2_emit(r, closing ? "</p>" : "<p>");
  } else if (ktl_streq_ci(name, "poem") || ktl_streq_ci(name, "stanza") || ktl_streq_ci(name, "cite") ||
             ktl_streq_ci(name, "epigraph") || ktl_streq_ci(name, "annotation")) {
    fb2_emit(r, closing ? "</div>" : "<div>");
  } else if (ktl_streq_ci(name, "a")) {
    if (closing) {
      fb2_emit(r, "</a>");
    } else {
      char href[128];
      fb2_attr(tag, "l:href", href, sizeof(href));
      if (href[0] == '\0') fb2_attr(tag, "href", href, sizeof(href));
      fb2_emit(r, "<a href=\"");
      fb2_emit(r, href);
      fb2_emit(r, "\">");
    }
  } else if (ktl_streq_ci(name, "image")) {
    if (closing) return;
    char href[128];
    fb2_attr(tag, "l:href", href, sizeof(href));
    if (href[0] == '\0') fb2_attr(tag, "href", href, sizeof(href));
    const char* hash = fb2_strchr(href, '#');
    const int idx = hash ? fb2_image_index(r->meta, hash + 1) : -1;
    if (idx >= 0 && idx < r->resource_count && r->resources[idx].kind == 1) {
      fb2_emit(r, "<img src=\"");
      fb2_emit(r, r->resources[idx].name);
      fb2_emit(r, "\"/>");
    }
  }
}

int ktl_is_fb2(KtlCtx* ctx) {
  uint8_t head[4096];
  const uint32_t n = ctx->io.size < sizeof(head) ? (uint32_t)ctx->io.size : (uint32_t)sizeof(head);
  /* source_read() may return short reads on the device; one full-length read
   * made a valid 792-byte FB2 report "not a MOBI/AZW3 file". */
  if (n == 0 || !ktl_read_exact(ctx, 0, head, n)) return 0;
  for (uint32_t i = 0; i + 12 < n; ++i) {
    if (head[i] == '<' && fb2_starts_with_ci((const char*)head + i, "<FictionBook")) return 1;
  }
  return 0;
}

int ktl_convert_fb2(KtlCtx* ctx, KtlConvertResult* result) {
  Fb2Render* render = 0;
  Fb2Cursor* cur = 0;
  char* tag = 0;
  Fb2Meta* meta = (Fb2Meta*)ktl_alloc(ctx, sizeof(Fb2Meta));
  if (meta == 0) return -1;
  ktl_memset(meta, 0, sizeof(*meta));
  fb2_metadata(meta, ctx);
  /* Cursors, the render state and the tag buffer live on the plugin heap: the
   * S31 plugin task stack is 24 KB (the ESP32-S3 one 32 KB) and these three
   * alone are ~15 KB, which crashed the device with a stack protection fault
   * even though the same conversion passed on the 8 MB host stack. */
  Fb2Cursor* scan = (Fb2Cursor*)ktl_alloc(ctx, sizeof(Fb2Cursor));
  if (scan == 0) {
    ktl_free(ctx, meta);
    return -1;
  }
  fb2_cursor_init(scan, ctx);
  const int scan_ok = fb2_scan_binary(scan, meta);
  ktl_free(ctx, scan);
  if (!scan_ok) {
    ktl_log(ctx, "FB2 scan failed: truncated or unreadable file");
    ktl_free(ctx, meta);
    return -1;
  }
  for (int i = 0; i < meta->image_count; ++i) {
    if (meta->cover_id[0] && ktl_streq_ci(meta->images[i].id, meta->cover_id)) meta->cover_index = i;
  }
  if (meta->cover_index < 0 && meta->image_count > 0) meta->cover_index = 0;

  KtlResource* resources = (KtlResource*)ktl_alloc(ctx, FB2_MAX_IMAGES * (uint32_t)sizeof(KtlResource));
  KtlTocEntry* toc = (KtlTocEntry*)ktl_alloc(ctx, KTL_MAX_CHAPTERS * (uint32_t)sizeof(KtlTocEntry));
  if (resources == 0 || toc == 0) {
    if (resources) ktl_free(ctx, resources);
    if (toc) ktl_free(ctx, toc);
    ktl_free(ctx, meta);
    return -1;
  }
  ktl_memset(resources, 0, FB2_MAX_IMAGES * sizeof(KtlResource));
  for (int i = 0; i < meta->image_count; ++i) {
    resources[i].kind = 1;
    resources[i].size = meta->images[i].length;
    ktl_strcpy(resources[i].name, sizeof(resources[i].name), meta->images[i].name);
    ktl_strcpy(resources[i].media, sizeof(resources[i].media), meta->images[i].media);
    const char* dot = fb2_strrchr(meta->images[i].name, '.');
    ktl_strcpy(resources[i].ext, sizeof(resources[i].ext), dot ? dot + 1 : "jpg");
  }

  KtlZip* zip = (KtlZip*)ktl_alloc(ctx, sizeof(KtlZip));
  if (zip == 0) {
    ktl_free(ctx, resources);
    ktl_free(ctx, toc);
    ktl_free(ctx, meta);
    return -1;
  }
  if (!ktl_zip_init(zip, ctx, KTL_MAX_ZIP_ENTRIES)) {
    ktl_free(ctx, zip);
    ktl_free(ctx, resources);
    ktl_free(ctx, toc);
    ktl_free(ctx, meta);
    return -1;
  }
  if (!ktl_write_epub_head(ctx, zip)) {
    ktl_log(ctx, "epub head failed");
    goto fail;
  }
  KtlHtml html;
  ktl_html_init(&html, ctx, zip, resources, meta->image_count, toc, KTL_MAX_CHAPTERS, meta->title);
  render = (Fb2Render*)ktl_alloc(ctx, sizeof(Fb2Render));
  cur = (Fb2Cursor*)ktl_alloc(ctx, sizeof(Fb2Cursor));
  tag = (char*)ktl_alloc(ctx, FB2_TAG_MAX);
  if (render == 0 || cur == 0 || tag == 0) {
    ktl_log(ctx, "out of memory");
    goto fail;
  }
  ktl_memset(render, 0, sizeof(*render));
  render->ctx = ctx;
  render->zip = zip;
  render->html = &html;
  render->meta = meta;
  render->resources = resources;
  render->resource_count = meta->image_count;

  fb2_cursor_init(cur, ctx);
  int truncated = 0;
  while (1) {
    if (ktl_cancelled(ctx)) goto fail;
    const int ch = fb2_get(cur);
    if (ch < 0) break;
    if (ch == '<') {
      if (!render->in_binary && !render->in_cover) fb2_emit_text(render);
      else render->text_len = 0;
      uint32_t n = 0;
      tag[n++] = '<';
      int done = 0;
      while (!done) {
        int c2 = fb2_get(cur);
        if (c2 < 0) {
          truncated = 1;
          break;
        }
        if (c2 == '>' || n + 1 >= FB2_TAG_MAX) {
          if (c2 == '>') tag[n++] = '>';
          done = 1;
        } else {
          tag[n++] = (char)c2;
        }
      }
      tag[n] = '\0';
      if (n > 3 && tag[1] == '!' && tag[2] == '-' && tag[3] == '-') {
        /* Comment: drop until -->. */
        int c2 = 0;
        int dashes = 0;
        while ((c2 = fb2_get(cur)) >= 0) {
          if (c2 == '>') {
            if (dashes >= 2) break;
          }
          dashes = (c2 == '-') ? dashes + 1 : 0;
        }
        continue;
      }
      fb2_tag(render, tag);
    } else if (render->in_body && !render->in_binary && !render->in_cover && render->chapter_open) {
      if (render->text_len + 1 < sizeof(render->text)) render->text[render->text_len++] = (uint8_t)ch;
      else fb2_emit_text(render);
    }
  }
  fb2_emit_text(render);
  if (render->chapter_open) ktl_html_close_chapter(&html);
  if (truncated) {
    ktl_log(ctx, "FB2 is truncated: the file ends inside a tag");
    goto fail;
  }
  /* A file with no <body> (or a body that never produced a chapter) has no
   * readable text. ktl_html_end would otherwise open an empty chapter and the
   * conversion would "succeed" with a blank book, which is worse than failing:
   * the shelf would show a book that opens to nothing. */
  if (!render->body_seen || html.chapter_count == 0) {
    ktl_log(ctx, "FB2 has no readable sections (missing body or empty body)");
    goto fail;
  }
  if (!ktl_html_end(&html)) {
    ktl_log(ctx, "html end failed");
    goto fail;
  }
  for (int i = 0; i < meta->image_count; ++i) {
    if (!fb2_write_image(ctx, zip, &meta->images[i])) {
      ktl_log(ctx, "image stream failed");
      goto fail;
    }
  }
  KtlPdb epubMeta;
  ktl_memset(&epubMeta, 0, sizeof(epubMeta));
  ktl_strcpy(epubMeta.title, sizeof(epubMeta.title), meta->title);
  ktl_strcpy(epubMeta.author, sizeof(epubMeta.author), meta->author);
  ktl_strcpy(epubMeta.language, sizeof(epubMeta.language), meta->language);
  if (!ktl_write_epub_tail(ctx, zip, &epubMeta, toc, html.toc_count, (int)html.chapter_count, resources,
                           meta->image_count, meta->cover_index)) {
    ktl_log(ctx, "epub tail failed");
    goto fail;
  }
  if (!ktl_zip_finish(zip)) {
    ktl_log(ctx, "zip finish failed");
    goto fail;
  }
  result->chapters = html.chapter_count;
  result->resources = (uint32_t)meta->image_count;
  result->raw_size = (uint32_t)(ctx->io.size > 0xFFFFFFFFull ? 0xFFFFFFFFu : ctx->io.size);
  result->kf8 = 0;
  ktl_free(ctx, tag);
  ktl_free(ctx, cur);
  ktl_free(ctx, render);
  ktl_zip_free(zip);
  ktl_free(ctx, zip);
  ktl_free(ctx, resources);
  ktl_free(ctx, toc);
  ktl_free(ctx, meta);
  ktl_progress(ctx, 100);
  return 0;

fail:
  ktl_free(ctx, tag);
  ktl_free(ctx, cur);
  ktl_free(ctx, render);
  ktl_zip_abort(zip);
  ktl_zip_free(zip);
  ktl_free(ctx, zip);
  ktl_free(ctx, resources);
  ktl_free(ctx, toc);
  ktl_free(ctx, meta);
  return -1;
}