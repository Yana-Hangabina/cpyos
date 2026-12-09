#include "kindle.h"

#ifndef KTL_HOST
/* The plugin link is -nostdlib; the compiler still emits these for struct
 * copies and local array initialisation. Keep them local to the ELF. */
void* memcpy(void* dst, const void* src, size_t len) {
  uint8_t* d = (uint8_t*)dst;
  const uint8_t* s = (const uint8_t*)src;
  while (len--) *d++ = *s++;
  return dst;
}
void* memset(void* dst, int value, size_t len) {
  uint8_t* d = (uint8_t*)dst;
  while (len--) *d++ = (uint8_t)value;
  return dst;
}
void* memmove(void* dst, const void* src, size_t len) {
  uint8_t* d = (uint8_t*)dst;
  const uint8_t* s = (const uint8_t*)src;
  if (d < s) {
    while (len--) *d++ = *s++;
  } else {
    d += len;
    s += len;
    while (len--) *--d = *--s;
  }
  return dst;
}
int memcmp(const void* a, const void* b, size_t len) {
  const uint8_t* x = (const uint8_t*)a;
  const uint8_t* y = (const uint8_t*)b;
  while (len--) {
    if (*x != *y) return *x < *y ? -1 : 1;
    ++x;
    ++y;
  }
  return 0;
}

/* libgcc helpers the Xtensa/RISC-V compilers emit for 64-bit shifts and
 * recognised byte-swap patterns. The plugin link is -nostdlib, so provide the
 * two the converter actually uses. */
__attribute__((used)) uint32_t __bswapsi2(uint32_t value) {
  return ((value & 0x000000FFu) << 24) | ((value & 0x0000FF00u) << 8) | ((value & 0x00FF0000u) >> 8) |
         ((value & 0xFF000000u) >> 24);
}

__attribute__((used)) uint64_t __lshrdi3(uint64_t value, int shift) {
  if (shift <= 0) return value;
  if (shift >= 64) return 0;
  const uint32_t hi = (uint32_t)(value >> 32);
  const uint32_t lo = (uint32_t)value;
  uint32_t out_hi;
  uint32_t out_lo;
  if (shift >= 32) {
    out_hi = 0;
    out_lo = hi >> (shift - 32);
  } else {
    out_hi = hi >> shift;
    out_lo = (lo >> shift) | (hi << (32 - shift));
  }
  return ((uint64_t)out_hi << 32) | out_lo;
}
#endif

void* ktl_alloc(KtlCtx* ctx, uint32_t bytes) {
  if (ctx == 0 || ctx->io.alloc == 0 || bytes == 0) return 0;
  return ctx->io.alloc(ctx->io.opaque, bytes);
}

void ktl_free(KtlCtx* ctx, void* pointer) {
  if (ctx != 0 && ctx->io.release != 0 && pointer != 0) ctx->io.release(ctx->io.opaque, pointer);
}

int ktl_read_exact(KtlCtx* ctx, uint64_t offset, void* buffer, uint32_t length) {
  if (ctx == 0 || ctx->io.read == 0 || buffer == 0) return 0;
  uint8_t* p = (uint8_t*)buffer;
  uint64_t at = offset;
  uint32_t left = length;
  while (left > 0) {
    const uint32_t take = left > 32768u ? 32768u : left;
    const int32_t got = ctx->io.read(ctx->io.opaque, at, p, (int32_t)take);
    if (got <= 0 || (uint32_t)got > take) return 0;
    p += got;
    at += (uint32_t)got;
    left -= (uint32_t)got;
  }
  return 1;
}

int ktl_cancelled(KtlCtx* ctx) {
  return ctx != 0 && ctx->io.cancelled != 0 && ctx->io.cancelled(ctx->io.opaque);
}

void ktl_progress(KtlCtx* ctx, int percent) {
  if (ctx != 0 && ctx->io.progress != 0) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    ctx->io.progress(ctx->io.opaque, percent);
  }
}

void ktl_log(KtlCtx* ctx, const char* message) {
  if (ctx != 0 && ctx->io.log != 0 && message != 0) ctx->io.log(ctx->io.opaque, message);
}

uint16_t ktl_rd16(const uint8_t* p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
uint32_t ktl_rd32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
uint64_t ktl_rd64(const uint8_t* p) { return ((uint64_t)ktl_rd32(p) << 32) | ktl_rd32(p + 4); }
void ktl_wr16(uint8_t* p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)v;
}
void ktl_wr32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)(v >> 24);
  p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);
  p[3] = (uint8_t)v;
}

void ktl_memcpy(void* dst, const void* src, uint32_t len) {
  uint8_t* d = (uint8_t*)dst;
  const uint8_t* s = (const uint8_t*)src;
  while (len--) *d++ = *s++;
}
void ktl_memset(void* dst, int value, uint32_t len) {
  uint8_t* d = (uint8_t*)dst;
  while (len--) *d++ = (uint8_t)value;
}
int ktl_memcmp(const void* a, const void* b, uint32_t len) {
  const uint8_t* x = (const uint8_t*)a;
  const uint8_t* y = (const uint8_t*)b;
  while (len--) {
    if (*x != *y) return *x < *y ? -1 : 1;
    ++x;
    ++y;
  }
  return 0;
}
uint32_t ktl_strlen(const char* s) {
  uint32_t n = 0;
  if (s != 0) {
    while (s[n] != '\0') ++n;
  }
  return n;
}
void ktl_strcpy(char* dst, uint32_t cap, const char* src) {
  if (dst == 0 || cap == 0) return;
  uint32_t i = 0;
  if (src != 0) {
    while (src[i] != '\0' && i + 1 < cap) {
      dst[i] = src[i];
      ++i;
    }
  }
  dst[i] = '\0';
}
void ktl_lower_ascii(char* s) {
  if (s == 0) return;
  for (uint32_t i = 0; s[i] != '\0'; ++i) {
    if (s[i] >= 'A' && s[i] <= 'Z') s[i] = (char)(s[i] - 'A' + 'a');
  }
}
int ktl_streq_ci(const char* a, const char* b) {
  if (a == 0 || b == 0) return 0;
  while (*a != '\0' && *b != '\0') {
    char ca = *a++;
    char cb = *b++;
    if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
    if (ca != cb) return 0;
  }
  return *a == '\0' && *b == '\0';
}

uint32_t ktl_u32_to_dec(char* out, uint32_t value) {
  char tmp[12];
  uint32_t n = 0;
  if (value == 0) {
    out[0] = '0';
    out[1] = '\0';
    return 1;
  }
  while (value > 0 && n < sizeof(tmp)) {
    tmp[n++] = (char)('0' + value % 10);
    value /= 10;
  }
  for (uint32_t i = 0; i < n; ++i) out[i] = tmp[n - 1 - i];
  out[n] = '\0';
  return n;
}

uint32_t ktl_u32_to_hex(char* out, uint32_t value) {
  static const char digits[] = "0123456789abcdef";
  char tmp[9];
  uint32_t n = 0;
  if (value == 0) {
    out[0] = '0';
    out[1] = '\0';
    return 1;
  }
  while (value > 0 && n < 8) {
    tmp[n++] = digits[value & 0xF];
    value >>= 4;
  }
  for (uint32_t i = 0; i < n; ++i) out[i] = tmp[n - 1 - i];
  out[n] = '\0';
  return n;
}

static uint32_t cp1252_codepoint(uint8_t c) {
  /* Windows-1252 0x80..0x9F; the rest is Latin-1. */
  static const uint16_t table[32] = {
      0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039,
      0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
      0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
  };
  if (c >= 0x80 && c <= 0x9F) return table[c - 0x80];
  return c;
}

static uint32_t utf8_emit(uint32_t cp, uint8_t* dst, uint32_t cap) {
  if (cp < 0x80) {
    if (cap < 1) return 0;
    dst[0] = (uint8_t)cp;
    return 1;
  }
  if (cp < 0x800) {
    if (cap < 2) return 0;
    dst[0] = (uint8_t)(0xC0 | (cp >> 6));
    dst[1] = (uint8_t)(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cap < 3) return 0;
  dst[0] = (uint8_t)(0xE0 | (cp >> 12));
  dst[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
  dst[2] = (uint8_t)(0x80 | (cp & 0x3F));
  return 3;
}

uint32_t ktl_cp1252_to_utf8(const uint8_t* src, uint32_t len, uint8_t* dst, uint32_t cap) {
  uint32_t out = 0;
  for (uint32_t i = 0; i < len; ++i) {
    const uint32_t n = utf8_emit(cp1252_codepoint(src[i]), dst + out, cap - out);
    if (n == 0) break;
    out += n;
  }
  return out;
}

uint32_t ktl_utf8_copy_sanitized(const uint8_t* src, uint32_t len, char* dst, uint32_t cap) {
  uint32_t out = 0;
  for (uint32_t i = 0; i < len && out + 1 < cap; ++i) {
    const uint8_t c = src[i];
    if (c < 0x80) {
      dst[out++] = (char)c;
      continue;
    }
    uint32_t need = 0;
    if ((c & 0xE0) == 0xC0) need = 1;
    else if ((c & 0xF0) == 0xE0) need = 2;
    else if ((c & 0xF8) == 0xF0) need = 3;
    if (i + need >= len || out + need + 1 >= cap) {
      dst[out++] = '?';
      continue;
    }
    int valid = 1;
    for (uint32_t k = 1; k <= need; ++k) {
      if ((src[i + k] & 0xC0) != 0x80) valid = 0;
    }
    if (!valid) {
      dst[out++] = '?';
      continue;
    }
    for (uint32_t k = 0; k <= need; ++k) dst[out++] = (char)src[i + k];
    i += need;
  }
  dst[out] = '\0';
  return out;
}