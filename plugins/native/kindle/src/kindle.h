#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Kindle (MOBI 6 / KF8 / AZW3) -> store-only EPUB converter.
 *
 * The code is freestanding: the plugin build has no libc, so everything goes
 * through KtlIo. The same sources compile for the host test harness with a
 * POSIX-backed KtlIo.
 *
 * One input file in, one EPUB out. The converter never sees a path and never
 * opens anything else.
 */

#define KTL_MAX_CHAPTERS 512
#define KTL_MAX_RESOURCES 512
#define KTL_MAX_ZIP_ENTRIES 1024
#define KTL_MAX_TITLE 160
#define KTL_MAX_AUTHOR 160
#define KTL_MAX_LANGUAGE 24
#define KTL_MAX_ENTRY_NAME 64
#define KTL_MAX_TAG_STACK 32
#define KTL_MAX_TAG_NAME 24
#define KTL_READ_CHUNK 65536

typedef struct KtlIo {
  void* opaque;
  uint64_t size;
  /* Random access read. Returns bytes read, 0 at EOF, negative on error. */
  int32_t (*read)(void* opaque, uint64_t offset, void* buffer, int32_t capacity);
  /* Sequential write of the EPUB. All-or-error. */
  int32_t (*write)(void* opaque, const void* data, int32_t length);
  void* (*alloc)(void* opaque, uint32_t bytes);
  void (*release)(void* opaque, void* pointer);
  int (*cancelled)(void* opaque);
  /* Percent 0..100; called sparsely, may be NULL. */
  void (*progress)(void* opaque, int32_t percent);
  /* Single-line diagnostics, may be NULL. */
  void (*log)(void* opaque, const char* message);
} KtlIo;

typedef struct KtlCtx {
  KtlIo io;
  uint8_t* tmp;
  uint32_t tmp_cap;
  char fallback_title[KTL_MAX_TITLE];
  int failed;
} KtlCtx;

/* ---- utilities (kindle_util.c) ---- */

void* ktl_alloc(KtlCtx* ctx, uint32_t bytes);
void ktl_free(KtlCtx* ctx, void* pointer);
/* Read exactly `length` bytes from source offset. The host caps a single
 * source_read() at 64 KB (CPYOS_PLUGIN_ERR_RANGE), so every multi-KB read in
 * the converter must go through this chunked helper -- a single read of a
 * 181 KB MOBI image section fails on hardware only. */
int ktl_read_exact(KtlCtx* ctx, uint64_t offset, void* buffer, uint32_t length);
int ktl_cancelled(KtlCtx* ctx);
void ktl_progress(KtlCtx* ctx, int percent);
void ktl_log(KtlCtx* ctx, const char* message);

uint16_t ktl_rd16(const uint8_t* p);
uint32_t ktl_rd32(const uint8_t* p);
uint64_t ktl_rd64(const uint8_t* p);
void ktl_wr16(uint8_t* p, uint16_t v);
void ktl_wr32(uint8_t* p, uint32_t v);
void ktl_memcpy(void* dst, const void* src, uint32_t len);
void ktl_memset(void* dst, int value, uint32_t len);
int ktl_memcmp(const void* a, const void* b, uint32_t len);
uint32_t ktl_strlen(const char* s);
void ktl_strcpy(char* dst, uint32_t cap, const char* src);
int ktl_streq_ci(const char* a, const char* b);
void ktl_lower_ascii(char* s);
uint32_t ktl_u32_to_dec(char* out, uint32_t value);
uint32_t ktl_u32_to_hex(char* out, uint32_t value);
/* Decode a Big5/CP1252-ish single byte stream to UTF-8. */
uint32_t ktl_cp1252_to_utf8(const uint8_t* src, uint32_t len, uint8_t* dst, uint32_t cap);
uint32_t ktl_utf8_copy_sanitized(const uint8_t* src, uint32_t len, char* dst, uint32_t cap);

/* ---- ZIP writer (kindle_zip.c) ---- */

typedef struct KtlZipEntry {
  char name[KTL_MAX_ENTRY_NAME];
  uint32_t crc;
  uint32_t size;
  uint32_t offset;
  uint16_t flags;
} KtlZipEntry;

typedef struct KtlZip {
  KtlCtx* ctx;
  uint8_t* buffer;
  uint32_t buffer_cap;
  uint32_t buffer_len;
  uint32_t total;
  uint32_t central_offset;
  uint32_t central_size;
  uint16_t entry_count;
  KtlZipEntry* entries;
  uint16_t entry_cap;
  int active;
  int failed;
} KtlZip;

int ktl_zip_init(KtlZip* zip, KtlCtx* ctx, uint32_t entry_capacity);
void ktl_zip_free(KtlZip* zip);
int ktl_zip_add_buffer(KtlZip* zip, const char* name, const uint8_t* data, uint32_t length);
int ktl_zip_begin_file(KtlZip* zip, const char* name);
int ktl_zip_write(KtlZip* zip, const void* data, uint32_t length);
int ktl_zip_write_str(KtlZip* zip, const char* text);
int ktl_zip_end_file(KtlZip* zip);
int ktl_zip_finish(KtlZip* zip);
void ktl_zip_abort(KtlZip* zip);

/* ---- MOBI parsing (kindle_mobi.c) ---- */

typedef struct KtlResource {
  uint32_t section;
  uint32_t size;
  uint8_t kind; /* 1 = image, 2 = font/resc/other */
  char name[KTL_MAX_ENTRY_NAME]; /* Images/... or empty */
  char media[16];
  char ext[6];
} KtlResource;

typedef struct KtlTocEntry {
  char title[96];
  uint16_t chapter;
} KtlTocEntry;

typedef struct KtlPdb {
  KtlCtx* ctx;
  uint32_t record_count;
  uint32_t base; /* section index of record 0 (0, or KF8 boundary + 1) */
  uint8_t* rec0;
  uint32_t rec0_size;

  uint16_t compression;
  uint32_t text_length;
  uint16_t text_records;
  uint16_t record_size;
  uint16_t encryption;

  int has_mobi;
  uint32_t version;
  uint32_t encoding;
  uint32_t first_nontext;
  uint32_t first_resource;
  uint32_t last_content;
  uint32_t huff_offset;
  uint32_t huff_count;
  uint32_t exth_flags;
  uint32_t title_offset;
  uint32_t title_length;
  uint32_t ncx_index;
  uint32_t fragment_index;
  uint32_t skeleton_index;
  uint32_t guide_index;
  uint32_t fdst_index;
  uint32_t fdst_count;
  uint16_t traildata_flags;
  void* huff_state; /* lazily built HUFF/CDIC tables */

  uint32_t kf8_boundary; /* EXTH 121, 0xFFFFFFFF if absent */
  uint32_t cover_offset; /* EXTH 201 */
  uint32_t thumb_offset; /* EXTH 202 */
  uint32_t resource_count; /* EXTH 125 */

  char title[KTL_MAX_TITLE];
  char author[KTL_MAX_AUTHOR];
  char language[KTL_MAX_LANGUAGE];
  char cover_uri[64];
} KtlPdb;

/* Open record 0 and parse the header/EXTH. On a combo file this also parses
 * the KF8 record 0 and selects it (base = boundary + 1). */
int ktl_pdb_open(KtlCtx* ctx, KtlPdb* pdb);
void ktl_pdb_close(KtlPdb* pdb);
uint32_t ktl_pdb_section_size(KtlPdb* pdb, uint32_t index);
int ktl_pdb_load_section(KtlPdb* pdb, uint32_t index, uint8_t** out, uint32_t* out_size);
int ktl_pdb_is_kf8(const KtlPdb* pdb);
int ktl_pdb_detect_drm(const KtlPdb* pdb);

/* Decompress one text record. `out_cap` must be >= 4096. */
int ktl_decompress_text(KtlPdb* pdb, const uint8_t* data, uint32_t length, uint8_t* out, uint32_t out_cap,
                        uint32_t* out_len);

/* Load the text record `index` (0-based within the text section list) into
 * `out`, trimming the trailing data entries described by traildata_flags.
 * `*out_len` receives the decompressed length. `out` must hold 16 KiB. */
int ktl_read_text_record(KtlPdb* pdb, uint16_t index, uint8_t* out, uint32_t out_cap, uint32_t* out_len);

/* Build the resource table for MOBI 6 (images between first_resource and the
 * end of the content). Returns the number of resources, or -1. */
int ktl_collect_mobi6_resources(KtlPdb* pdb, KtlResource* resources, int capacity);

/* Build the KF8 resource table (one entry per section from first_resource to
 * the end/boundary; image records get names, everything else is type 2). */
int ktl_collect_kf8_resources(KtlPdb* pdb, KtlResource* resources, int capacity,
                              uint32_t* out_first_section);

/* ---- HTML sanitizer + EPUB chapters (kindle_html.c) ---- */

typedef struct KtlHtml {
  KtlCtx* ctx;
  KtlZip* zip;
  KtlResource* resources;
  int resource_count;
  int chapter_open;
  uint32_t chapter_count;
  char book_title[KTL_MAX_TITLE];
  char chapter_title[96];
  int chapter_has_title;
  char tags[KTL_MAX_TAG_STACK][KTL_MAX_TAG_NAME];
  int tag_sp;
  uint8_t carry[2048];
  int carry_len;
  int heading_level;
  int head_skip;
  KtlTocEntry* toc;
  int toc_count;
  int toc_cap;
  char css_links[16][KTL_MAX_ENTRY_NAME];
  int css_link_count;
  int failed;
} KtlHtml;

void ktl_html_init(KtlHtml* html, KtlCtx* ctx, KtlZip* zip, KtlResource* resources, int resource_count,
                   KtlTocEntry* toc, int toc_cap, const char* book_title);
int ktl_html_feed(KtlHtml* html, const uint8_t* data, uint32_t length);
int ktl_html_end(KtlHtml* html);
/* KF8 parts are complete XHTML documents; feed only the body content. */
int ktl_html_feed_document(KtlHtml* html, const uint8_t* data, uint32_t length);
/* Open a chapter explicitly (used when a KF8 part has no page breaks). */
int ktl_html_open_chapter(KtlHtml* html, const char* title);
int ktl_html_close_chapter(KtlHtml* html);
/* Additional stylesheet (relative to OEBPS, e.g. "Styles/style0001.css"). */
void ktl_html_add_css_link(KtlHtml* html, const char* path);

/* ---- Conversion orchestration (kindle_convert.c) ---- */

typedef struct KtlConvertResult {
  uint32_t chapters;
  uint32_t resources;
  uint32_t raw_size;
  int kf8;
} KtlConvertResult;

int ktl_convert(KtlCtx* ctx, KtlConvertResult* result);

/* EPUB scaffolding (kindle_epub.c). The head must be written before any
 * chapter because the EPUB mimetype entry has to be first in the archive. */
void ktl_part_name(uint32_t index, char* out, uint32_t cap);
int ktl_write_epub_head(KtlCtx* ctx, KtlZip* zip);
int ktl_write_epub_tail(KtlCtx* ctx, KtlZip* zip, KtlPdb* pdb, const KtlTocEntry* toc, int toc_count,
                        int chapter_count, const KtlResource* images, int image_count, int cover_index);
/* FB2 converter (kindle_fb2.c). Shares the ZIP/HTML/EPUB scaffolding. */
int ktl_is_fb2(KtlCtx* ctx);
int ktl_convert_fb2(KtlCtx* ctx, KtlConvertResult* result);
