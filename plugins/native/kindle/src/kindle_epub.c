#include "kindle.h"

static void xml_esc(KtlZip* zip, const char* text) {
  if (text == 0) return;
  for (const char* p = text; *p; ++p) {
    if (*p == '&') ktl_zip_write_str(zip, "&amp;");
    else if (*p == '<') ktl_zip_write_str(zip, "&lt;");
    else if (*p == '>') ktl_zip_write_str(zip, "&gt;");
    else if (*p == '"') ktl_zip_write_str(zip, "&quot;");
    else ktl_zip_write(zip, p, 1);
  }
}

void ktl_part_name(uint32_t index, char* out, uint32_t cap) {
  char digits[5] = {'0', '0', '0', '0', '\0'};
  uint32_t v = index;
  for (int i = 3; i >= 0; --i) {
    digits[i] = (char)('0' + v % 10);
    v /= 10;
  }
  ktl_strcpy(out, cap, "Text/part");
  const uint32_t used = ktl_strlen(out);
  ktl_strcpy(out + used, cap - used, digits);
  const uint32_t after = ktl_strlen(out);
  ktl_strcpy(out + after, cap - after, ".xhtml");
}

int ktl_write_epub_head(KtlCtx* ctx, KtlZip* zip) {
  (void)ctx;
  static const char kMimetype[] = "application/epub+zip";
  static const char kContainer[] =
      "<?xml version=\"1.0\"?><container version=\"1.0\" "
      "xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
      "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" "
      "media-type=\"application/oebps-package+xml\"/></rootfiles></container>";
  static const char kStyle[] =
      "body { text-align: justify; }\n"
      "p { margin: 0.25em 0; }\n"
      "h1,h2,h3,h4,h5,h6 { text-align: center; font-weight: bold; margin: 1em 0 0.7em 0; }\n"
      "img { display: block; margin: 0.5em auto; max-width: 100%; }\n"
      "table { border-collapse: collapse; margin: 0.5em auto; }\n"
      "td,th { padding: 0.15em 0.35em; }\n";
  if (!ktl_zip_add_buffer(zip, "mimetype", (const uint8_t*)kMimetype, (uint32_t)ktl_strlen(kMimetype))) return 0;
  if (!ktl_zip_add_buffer(zip, "META-INF/container.xml", (const uint8_t*)kContainer,
                          (uint32_t)ktl_strlen(kContainer))) return 0;
  if (!ktl_zip_add_buffer(zip, "OEBPS/Styles/style.css", (const uint8_t*)kStyle, (uint32_t)ktl_strlen(kStyle)))
    return 0;
  return 1;
}

int ktl_write_epub_tail(KtlCtx* ctx, KtlZip* zip, KtlPdb* pdb, const KtlTocEntry* toc, int toc_count,
                        int chapter_count, const KtlResource* images, int image_count, int cover_index) {
  (void)ctx;
  if (!ktl_zip_begin_file(zip, "OEBPS/content.opf")) return 0;
  ktl_zip_write_str(zip, "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                          "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"2.0\" unique-identifier=\"bookid\">"
                          "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:title>");
  xml_esc(zip, pdb->title);
  ktl_zip_write_str(zip, "</dc:title><dc:creator>");
  xml_esc(zip, pdb->author[0] != '\0' ? pdb->author : "Unknown");
  ktl_zip_write_str(zip, "</dc:creator><dc:language>");
  xml_esc(zip, pdb->language);
  ktl_zip_write_str(zip, "</dc:language><dc:identifier id=\"bookid\">kindle-");
  char idbuf[16];
  ktl_u32_to_hex(idbuf, (uint32_t)(ctx == 0 ? 0 : ctx->io.size));
  ktl_zip_write_str(zip, idbuf);
  ktl_zip_write_str(zip, "</dc:identifier>");
  if (cover_index >= 0 && cover_index < image_count) {
    ktl_zip_write_str(zip, "<meta name=\"cover\" content=\"cover-image\"/>");
  }
  ktl_zip_write_str(zip, "</metadata><manifest>"
                          "<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>"
                          "<item id=\"style\" href=\"Styles/style.css\" media-type=\"text/css\"/>");
  for (int i = 0; i < chapter_count && i < KTL_MAX_CHAPTERS; ++i) {
    char part[32];
    ktl_part_name((uint32_t)i, part, sizeof(part));
    ktl_zip_write_str(zip, "<item id=\"chapter-");
    char num[8];
    ktl_u32_to_dec(num, (uint32_t)i);
    ktl_zip_write_str(zip, num);
    ktl_zip_write_str(zip, "\" href=\"");
    ktl_zip_write_str(zip, part);
    ktl_zip_write_str(zip, "\" media-type=\"application/xhtml+xml\"/>");
  }
  for (int i = 0; i < image_count; ++i) {
    if (images[i].kind != 1 || images[i].name[0] == '\0') continue;
    ktl_zip_write_str(zip, "<item id=\"");
    if (i == cover_index) ktl_zip_write_str(zip, "cover-image");
    else {
      ktl_zip_write_str(zip, "image-");
      char num[8];
      ktl_u32_to_dec(num, (uint32_t)i);
      ktl_zip_write_str(zip, num);
    }
    ktl_zip_write_str(zip, "\" href=\"Images/");
    ktl_zip_write_str(zip, images[i].name);
    ktl_zip_write_str(zip, "\" media-type=\"");
    ktl_zip_write_str(zip, images[i].media[0] ? images[i].media : "application/octet-stream");
    ktl_zip_write_str(zip, "\"/>");
  }
  ktl_zip_write_str(zip, "</manifest><spine toc=\"ncx\">");
  for (int i = 0; i < chapter_count && i < KTL_MAX_CHAPTERS; ++i) {
    ktl_zip_write_str(zip, "<itemref idref=\"chapter-");
    char num[8];
    ktl_u32_to_dec(num, (uint32_t)i);
    ktl_zip_write_str(zip, num);
    ktl_zip_write_str(zip, "\"/>");
  }
  char first[32];
  ktl_part_name(0, first, sizeof(first));
  ktl_zip_write_str(zip, "</spine><guide><reference type=\"text\" title=\"Start\" href=\"");
  ktl_zip_write_str(zip, first);
  ktl_zip_write_str(zip, "\"/></guide></package>");
  if (!ktl_zip_end_file(zip)) return 0;

  if (!ktl_zip_begin_file(zip, "OEBPS/toc.ncx")) return 0;
  ktl_zip_write_str(zip, "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                          "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\">"
                          "<head><meta name=\"dtb:uid\" content=\"kindle\"/></head><docTitle><text>");
  xml_esc(zip, pdb->title);
  ktl_zip_write_str(zip, "</text></docTitle><navMap>");
  for (int i = 0; i < toc_count && i < KTL_MAX_CHAPTERS; ++i) {
    char num[8];
    ktl_u32_to_dec(num, (uint32_t)(i + 1));
    char part[32];
    ktl_part_name(toc[i].chapter, part, sizeof(part));
    ktl_zip_write_str(zip, "<navPoint id=\"nav-");
    ktl_zip_write_str(zip, num);
    ktl_zip_write_str(zip, "\" playOrder=\"");
    ktl_zip_write_str(zip, num);
    ktl_zip_write_str(zip, "\"><navLabel><text>");
    xml_esc(zip, toc[i].title);
    ktl_zip_write_str(zip, "</text></navLabel><content src=\"");
    ktl_zip_write_str(zip, part);
    ktl_zip_write_str(zip, "\"/></navPoint>");
  }
  ktl_zip_write_str(zip, "</navMap></ncx>");
  return ktl_zip_end_file(zip);
}