#include "kindle.h"

static void zip_wl16(uint8_t* p, uint16_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
}
static void zip_wl32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static uint32_t g_crc_table[256];
static int g_crc_ready = 0;

static void crc_init(void) {
  if (g_crc_ready) return;
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
    g_crc_table[i] = c;
  }
  g_crc_ready = 1;
}

static uint32_t crc_update(uint32_t crc, const uint8_t* data, uint32_t len) {
  crc_init();
  for (uint32_t i = 0; i < len; ++i) crc = g_crc_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
  return crc;
}

static uint32_t crc_of(const uint8_t* data, uint32_t len) {
  return crc_update(0xFFFFFFFFu, data, len) ^ 0xFFFFFFFFu;
}

static int zip_flush(KtlZip* zip) {
  if (zip->failed) return 0;
  if (zip->buffer_len == 0) return 1;
  const int32_t written = zip->ctx->io.write(zip->ctx->io.opaque, zip->buffer, (int32_t)zip->buffer_len);
  if (written != (int32_t)zip->buffer_len) {
    ktl_log(zip->ctx, "zip output write failed");
    zip->failed = 1;
    return 0;
  }
  zip->total += zip->buffer_len;
  zip->buffer_len = 0;
  return 1;
}

static int zip_raw(KtlZip* zip, const void* data, uint32_t len) {
  const uint8_t* p = (const uint8_t*)data;
  while (len > 0) {
    const uint32_t space = zip->buffer_cap - zip->buffer_len;
    if (space == 0) {
      if (!zip_flush(zip)) return 0;
      continue;
    }
    const uint32_t take = len < space ? len : space;
    ktl_memcpy(zip->buffer + zip->buffer_len, p, take);
    zip->buffer_len += take;
    p += take;
    len -= take;
  }
  return 1;
}

static int write_local_header(KtlZip* zip, const char* name, uint16_t flags, uint32_t crc, uint32_t size) {
  uint8_t h[30];
  const uint32_t name_len = ktl_strlen(name);
  if (name_len == 0 || name_len >= KTL_MAX_ENTRY_NAME) return 0;
  zip_wl32(h + 0, 0x04034b50u);
  zip_wl16(h + 4, 20);
  zip_wl16(h + 6, flags);
  zip_wl16(h + 8, 0);       /* stored */
  zip_wl16(h + 10, 0);      /* time */
  zip_wl16(h + 12, 0x21);   /* 1980-01-01 */
  zip_wl32(h + 14, crc);
  zip_wl32(h + 18, size);
  zip_wl32(h + 22, size);
  zip_wl16(h + 26, (uint16_t)name_len);
  zip_wl16(h + 28, 0);
  return zip_raw(zip, h, sizeof(h)) && zip_raw(zip, name, name_len);
}

static int write_central(KtlZip* zip, const KtlZipEntry* e) {
  uint8_t h[46];
  const uint32_t name_len = ktl_strlen(e->name);
  zip_wl32(h + 0, 0x02014b50u);
  zip_wl16(h + 4, 20);
  zip_wl16(h + 6, 20);
  zip_wl16(h + 8, e->flags);
  zip_wl16(h + 10, 0);
  zip_wl16(h + 12, 0);
  zip_wl16(h + 14, 0x21);
  zip_wl32(h + 16, e->crc);
  zip_wl32(h + 20, e->size);
  zip_wl32(h + 24, e->size);
  zip_wl16(h + 28, (uint16_t)name_len);
  zip_wl16(h + 30, 0);
  zip_wl16(h + 32, 0);
  zip_wl16(h + 34, 0);
  zip_wl16(h + 36, 0);
  zip_wl32(h + 38, 0);
  zip_wl32(h + 42, e->offset);
  return zip_raw(zip, h, sizeof(h)) && zip_raw(zip, e->name, name_len);
}

int ktl_zip_init(KtlZip* zip, KtlCtx* ctx, uint32_t entry_capacity) {
  ktl_memset(zip, 0, sizeof(*zip));
  zip->ctx = ctx;
  zip->buffer_cap = 32768;
  zip->buffer = (uint8_t*)ktl_alloc(ctx, zip->buffer_cap);
  zip->entries = (KtlZipEntry*)ktl_alloc(ctx, entry_capacity * (uint32_t)sizeof(KtlZipEntry));
  zip->entry_cap = (uint16_t)entry_capacity;
  if (zip->buffer == 0 || zip->entries == 0) {
    zip->failed = 1;
    return 0;
  }
  crc_init();
  return 1;
}

void ktl_zip_free(KtlZip* zip) {
  if (zip->buffer != 0) ktl_free(zip->ctx, zip->buffer);
  if (zip->entries != 0) ktl_free(zip->ctx, zip->entries);
  ktl_memset(zip, 0, sizeof(*zip));
}

int ktl_zip_add_buffer(KtlZip* zip, const char* name, const uint8_t* data, uint32_t length) {
  if (zip->failed || zip->entry_count >= zip->entry_cap) return 0;
  const uint32_t offset = zip->total + zip->buffer_len;
  if (!write_local_header(zip, name, 0, crc_of(data, length), length)) return 0;
  if (!zip_raw(zip, data, length)) return 0;
  KtlZipEntry* e = &zip->entries[zip->entry_count++];
  ktl_strcpy(e->name, sizeof(e->name), name);
  e->flags = 0;
  e->crc = crc_of(data, length);
  e->size = length;
  e->offset = offset;
  return 1;
}

int ktl_zip_begin_file(KtlZip* zip, const char* name) {
  if (zip->failed || zip->active || zip->entry_count >= zip->entry_cap) return 0;
  const uint32_t name_len = ktl_strlen(name);
  if (name_len == 0 || name_len >= KTL_MAX_ENTRY_NAME) return 0;
  KtlZipEntry* e = &zip->entries[zip->entry_count];
  ktl_memset(e, 0, sizeof(*e));
  ktl_strcpy(e->name, sizeof(e->name), name);
  e->flags = 0x0008;
  e->crc = 0xFFFFFFFFu; /* running register; finalised in end_file */
  e->offset = zip->total + zip->buffer_len;
  if (!write_local_header(zip, name, e->flags, 0, 0)) return 0;
  zip->active = 1;
  return 1;
}

int ktl_zip_write(KtlZip* zip, const void* data, uint32_t length) {
  if (zip->failed || !zip->active) return 0;
  KtlZipEntry* e = &zip->entries[zip->entry_count];
  e->crc = crc_update(e->crc, (const uint8_t*)data, length);
  e->size += length;
  if (!zip_raw(zip, data, length)) return 0;
  return 1;
}

int ktl_zip_write_str(KtlZip* zip, const char* text) {
  return ktl_zip_write(zip, text, ktl_strlen(text));
}

int ktl_zip_end_file(KtlZip* zip) {
  if (zip->failed || !zip->active) return 0;
  KtlZipEntry* e = &zip->entries[zip->entry_count];
  const uint32_t crc = e->crc ^ 0xFFFFFFFFu;
  if (!zip_flush(zip)) return 0;
  uint8_t d[16];
  zip_wl32(d + 0, 0x08074b50u);
  zip_wl32(d + 4, crc);
  zip_wl32(d + 8, e->size);
  zip_wl32(d + 12, e->size);
  if (!zip_raw(zip, d, sizeof(d))) return 0;
  e->crc = crc;
  zip->entry_count++;
  zip->active = 0;
  return 1;
}

int ktl_zip_finish(KtlZip* zip) {
  if (zip->failed || zip->active || !zip_flush(zip)) return 0;
  zip->central_offset = zip->total;
  for (uint16_t i = 0; i < zip->entry_count; ++i) {
    if (!write_central(zip, &zip->entries[i])) return 0;
  }
  zip->central_size = (zip->total + zip->buffer_len) - zip->central_offset;
  uint8_t eocd[22];
  zip_wl32(eocd + 0, 0x06054b50u);
  zip_wl16(eocd + 4, 0);
  zip_wl16(eocd + 6, 0);
  zip_wl16(eocd + 8, zip->entry_count);
  zip_wl16(eocd + 10, zip->entry_count);
  zip_wl32(eocd + 12, zip->central_size);
  zip_wl32(eocd + 16, zip->central_offset);
  zip_wl16(eocd + 20, 0);
  if (!zip_raw(zip, eocd, sizeof(eocd))) return 0;
  return zip_flush(zip);
}

void ktl_zip_abort(KtlZip* zip) {
  zip->failed = 1;
  zip->active = 0;
}