#include "kindle.h"

int ktl_convert_kf8(KtlCtx* ctx, KtlPdb* pdb, KtlZip* zip, KtlResource* resources, int resource_count,
                    uint32_t first_resource_section, KtlTocEntry* toc, int toc_cap, KtlConvertResult* result);

static int read_section_stream(KtlCtx* ctx, KtlPdb* pdb, uint32_t section, KtlZip* zip, const char* entry_name) {
  if (!ktl_zip_begin_file(zip, entry_name)) return 0;
  uint8_t* data = 0;
  uint32_t size = 0;
  if (!ktl_pdb_load_section(pdb, section, &data, &size)) return 0;
  uint32_t done = 0;
  while (done < size) {
    const uint32_t take = size - done > 32768 ? 32768 : size - done;
    if (!ktl_zip_write(zip, data + done, take)) {
      ktl_free(ctx, data);
      return 0;
    }
    done += take;
    if (ktl_cancelled(ctx)) {
      ktl_free(ctx, data);
      return 0;
    }
  }
  ktl_free(ctx, data);
  return ktl_zip_end_file(zip);
}

static int convert_mobi6(KtlCtx* ctx, KtlPdb* pdb, KtlZip* zip, KtlConvertResult* result) {
  KtlResource* resources = (KtlResource*)ktl_alloc(ctx, KTL_MAX_RESOURCES * (uint32_t)sizeof(KtlResource));
  KtlTocEntry* toc = (KtlTocEntry*)ktl_alloc(ctx, KTL_MAX_CHAPTERS * (uint32_t)sizeof(KtlTocEntry));
  uint8_t* text = (uint8_t*)ktl_alloc(ctx, 16384);
  uint8_t* utf8 = (uint8_t*)ktl_alloc(ctx, 32768);
  if (resources == 0 || toc == 0 || text == 0 || utf8 == 0) {
    if (resources) ktl_free(ctx, resources);
    if (toc) ktl_free(ctx, toc);
    if (text) ktl_free(ctx, text);
    if (utf8) ktl_free(ctx, utf8);
    ktl_log(ctx, "out of memory");
    return -1;
  }
  const int resource_count = ktl_collect_mobi6_resources(pdb, resources, KTL_MAX_RESOURCES);
  if (resource_count < 0) {
    ktl_free(ctx, resources);
    ktl_free(ctx, toc);
    ktl_free(ctx, text);
    ktl_free(ctx, utf8);
    ktl_log(ctx, "resource scan failed");
    return -1;
  }
  if (!ktl_write_epub_head(ctx, zip)) {
    ktl_log(ctx, "epub head failed");
    goto fail;
  }

  KtlHtml html;
  ktl_html_init(&html, ctx, zip, resources, resource_count, toc, KTL_MAX_CHAPTERS, pdb->title);
  ktl_progress(ctx, 3);
  for (uint16_t i = 0; i < pdb->text_records; ++i) {
    if (ktl_cancelled(ctx)) goto fail;
    uint32_t len = 0;
        if (!ktl_read_text_record(pdb, i, text, 16384, &len)) {
      ktl_log(ctx, "text record failed");
      goto fail;
    }
    const uint8_t* feed = text;
    uint32_t feed_len = len;
    if (pdb->encoding != 65001) {
      feed_len = ktl_cp1252_to_utf8(text, len, utf8, 32767);
      utf8[feed_len] = '\0';
      feed = utf8;
    }
        if (!ktl_html_feed(&html, feed, feed_len)) {
      ktl_log(ctx, "html feed failed");
      goto fail;
    }
    if ((i & 7) == 0) ktl_progress(ctx, 3 + (int)(80u * (i + 1u) / (pdb->text_records ? pdb->text_records : 1u)));
  }
    if (!ktl_html_end(&html)) {
      ktl_log(ctx, "html end failed");
      goto fail;
    }
  ktl_progress(ctx, 86);

  uint32_t first_section = pdb->first_resource;
  if (first_section == 0xFFFFFFFFu || first_section >= pdb->record_count) first_section = pdb->first_nontext;
  int cover_index = -1;
  if (pdb->cover_offset != 0xFFFFFFFFu) {
    const uint32_t cover_section = first_section + pdb->cover_offset;
    for (int i = 0; i < resource_count; ++i) {
      if (resources[i].section == cover_section) {
        cover_index = i;
        break;
      }
    }
  }

  for (int i = 0; i < resource_count; ++i) {
    if (ktl_cancelled(ctx)) goto fail;
    char name[KTL_MAX_ENTRY_NAME];
    ktl_strcpy(name, sizeof(name), "OEBPS/Images/");
    const uint32_t used = ktl_strlen(name);
    ktl_strcpy(name + used, sizeof(name) - used, resources[i].name);
    if (!read_section_stream(ctx, pdb, resources[i].section, zip, name)) {
      ktl_log(ctx, "resource stream failed");
      goto fail;
    }
    if ((i & 3) == 0) ktl_progress(ctx, 86 + (int)(12u * (i + 1u) / resource_count));
  }

  if (!ktl_write_epub_tail(ctx, zip, pdb, toc, html.toc_count, (int)html.chapter_count, resources, resource_count,
                           cover_index)) {
    ktl_log(ctx, "epub tail failed");
    goto fail;
  }
  result->chapters = html.chapter_count;
  result->resources = (uint32_t)resource_count;
  result->raw_size = pdb->text_length;
  result->kf8 = 0;
  ktl_free(ctx, resources);
  ktl_free(ctx, toc);
  ktl_free(ctx, text);
  ktl_free(ctx, utf8);
  ktl_progress(ctx, 100);
  return 0;

fail:
  ktl_log(ctx, "MOBI6 conversion failed");
  ktl_free(ctx, resources);
  ktl_free(ctx, toc);
  ktl_free(ctx, text);
  ktl_free(ctx, utf8);
  return -1;
}

int ktl_convert(KtlCtx* ctx, KtlConvertResult* result) {
  ktl_memset(result, 0, sizeof(*result));
  const int is_fb2 = ktl_is_fb2(ctx);
  if (is_fb2) return ktl_convert_fb2(ctx, result);
  KtlPdb pdb;
  if (!ktl_pdb_open(ctx, &pdb)) {
    ktl_log(ctx, "not a MOBI/AZW3 file");
    return -1;
  }
  if (ktl_pdb_detect_drm(&pdb)) {
    ktl_pdb_close(&pdb);
    ktl_log(ctx, "DRM-protected book");
    return -2;
  }
  KtlZip zip;
  if (!ktl_zip_init(&zip, ctx, KTL_MAX_ZIP_ENTRIES)) {
    ktl_pdb_close(&pdb);
    ktl_log(ctx, "zip init failed");
    return -1;
  }

  int rc;
  if (ktl_pdb_is_kf8(&pdb)) {
    KtlResource* resources = (KtlResource*)ktl_alloc(ctx, KTL_MAX_RESOURCES * (uint32_t)sizeof(KtlResource));
    KtlTocEntry* toc = (KtlTocEntry*)ktl_alloc(ctx, KTL_MAX_CHAPTERS * (uint32_t)sizeof(KtlTocEntry));
    uint32_t first = 0;
    if (resources == 0 || toc == 0) {
      if (resources) ktl_free(ctx, resources);
      if (toc) ktl_free(ctx, toc);
      rc = -1;
    } else {
      const int count = ktl_collect_kf8_resources(&pdb, resources, KTL_MAX_RESOURCES, &first);
      rc = count <= 0 ? -1 : ktl_convert_kf8(ctx, &pdb, &zip, resources, count, first, toc, KTL_MAX_CHAPTERS, result);
      ktl_free(ctx, resources);
      ktl_free(ctx, toc);
    }
  } else {
    rc = convert_mobi6(ctx, &pdb, &zip, result);
  }
  if (rc == 0) {
    if (!ktl_zip_finish(&zip)) {
      ktl_log(ctx, "zip finish failed");
      rc = -1;
    }
  } else {
    ktl_zip_abort(&zip);
  }
  ktl_zip_free(&zip);
  ktl_pdb_close(&pdb);
  return rc;
}