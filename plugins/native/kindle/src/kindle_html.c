#include "kindle.h"

#if defined(KTL_HOST)
#include <stdio.h>
#endif

typedef struct {
  KtlHtml* html;
  const uint8_t* data;
  uint32_t len;
  uint32_t pos;
} Feed;

static int html_out(KtlHtml* h, const char* text, uint32_t len) {
  if (h->failed) return 0;
  if (!ktl_zip_write(h->zip, text, len)) {
    h->failed = 1;
    return 0;
  }
  return 1;
}

static int html_out_str(KtlHtml* h, const char* text) { return html_out(h, text, ktl_strlen(text)); }

static void xml_escape_to(KtlHtml* h, const char* text, uint32_t len) {
  for (uint32_t i = 0; i < len; ++i) {
    const char c = text[i];
    if (c == '&') html_out_str(h, "&amp;");
    else if (c == '<') html_out_str(h, "&lt;");
    else if (c == '>') html_out_str(h, "&gt;");
    else if (c == '"') html_out_str(h, "&quot;");
    else html_out(h, &c, 1);
  }
}

static int is_void_tag(const char* name) {
  static const char* kVoid[] = {"br", "hr", "img", "meta", "link", "input", "area", "base",
                                "col", "embed", "param", "source", "track", "wbr"};
  for (uint32_t i = 0; i < sizeof(kVoid) / sizeof(kVoid[0]); ++i) {
    if (ktl_streq_ci(name, kVoid[i])) return 1;
  }
  return 0;
}

static int name_in_stack(KtlHtml* h, const char* name) {
  for (int i = h->tag_sp - 1; i >= 0; --i) {
    if (ktl_streq_ci(h->tags[i], name)) return i;
  }
  return -1;
}

static void close_to(KtlHtml* h, int index) {
  while (h->tag_sp > index) {
    --h->tag_sp;
    html_out_str(h, "</");
    html_out_str(h, h->tags[h->tag_sp]);
    html_out_str(h, ">");
  }
}

static void close_all_tags(KtlHtml* h) { close_to(h, 0); }

static int open_chapter_impl(KtlHtml* h, const char* title) {
  if (h->chapter_open) {
    if (!ktl_html_close_chapter(h)) return 0;
  }
  if (h->chapter_count >= KTL_MAX_CHAPTERS) {
    h->failed = 1;
    return 0;
  }
  char name[KTL_MAX_ENTRY_NAME];
  char digits[5] = {'0', '0', '0', '0', '\0'};
  uint32_t value = h->chapter_count;
  for (int i = 3; i >= 0; --i) {
    digits[i] = (char)('0' + value % 10);
    value /= 10;
  }
  ktl_strcpy(name, sizeof(name), "OEBPS/Text/part");
  const uint32_t used = ktl_strlen(name);
  ktl_strcpy(name + used, sizeof(name) - used, digits);
  const uint32_t after = ktl_strlen(name);
  ktl_strcpy(name + after, sizeof(name) - after, ".xhtml");
  if (!ktl_zip_begin_file(h->zip, name)) {
    h->failed = 1;
    return 0;
  }
  h->chapter_open = 1;
  h->tag_sp = 0;
  h->chapter_title[0] = '\0';
  h->chapter_has_title = 0;
  h->heading_level = 0;
  h->head_skip = 0;

  html_out_str(h, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                  "<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>");
  xml_escape_to(h, h->book_title, ktl_strlen(h->book_title));
  html_out_str(h, "</title><link rel=\"stylesheet\" type=\"text/css\" href=\"../Styles/style.css\"/>");
  for (int i = 0; i < h->css_link_count; ++i) {
    html_out_str(h, "<link rel=\"stylesheet\" type=\"text/css\" href=\"../");
    html_out_str(h, h->css_links[i]);
    html_out_str(h, "\"/>");
  }
  html_out_str(h, "</head><body>");
  if (title != 0 && title[0] != '\0') {
    ktl_strcpy(h->chapter_title, sizeof(h->chapter_title), title);
    h->chapter_has_title = 1;
  }
  return 1;
}

int ktl_html_open_chapter(KtlHtml* h, const char* title) { return open_chapter_impl(h, title); }

int ktl_html_close_chapter(KtlHtml* h) {
  if (!h->chapter_open) return 1;
  close_all_tags(h);
  html_out_str(h, "</body></html>");
  if (!ktl_zip_end_file(h->zip)) {
    h->failed = 1;
    return 0;
  }
  h->chapter_open = 0;

  if (h->toc != 0 && h->toc_count < h->toc_cap) {
    KtlTocEntry* e = &h->toc[h->toc_count++];
    e->chapter = (uint16_t)h->chapter_count;
    if (h->chapter_has_title && h->chapter_title[0] != '\0') {
      ktl_strcpy(e->title, sizeof(e->title), h->chapter_title);
    } else {
      ktl_strcpy(e->title, sizeof(e->title), "Chapter ");
      char num[12];
      ktl_u32_to_dec(num, h->chapter_count + 1);
      const uint32_t len = ktl_strlen(e->title);
      ktl_strcpy(e->title + len, sizeof(e->title) - len, num);
    }
  }
  h->chapter_count++;
  return 1;
}

static void append_title(KtlHtml* h, const char* text, uint32_t len) {
  if (!h->chapter_has_title) {
    uint32_t used = ktl_strlen(h->chapter_title);
    for (uint32_t i = 0; i < len && used + 1 < sizeof(h->chapter_title); ++i) {
      const char c = text[i];
      h->chapter_title[used++] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
    }
    h->chapter_title[used] = '\0';
    if (used > 0) h->chapter_has_title = 1;
  }
}

static int feed_text(KtlHtml* h, const uint8_t* data, uint32_t len) {
  if (len == 0 || h->head_skip) return 1;
  if (!h->chapter_open) {
    // Text before any <body>/page break: open a chapter lazily so plain
    // PalmDOC books still produce a readable document.
    if (!open_chapter_impl(h, 0)) return 0;
  }
  if (h->heading_level > 0) append_title(h, (const char*)data, len);
  xml_escape_to(h, (const char*)data, len);
  return 1;
}

static int parse_attr(const char* tag, uint32_t len, const char* wanted, char* out, uint32_t cap) {
  out[0] = '\0';
  uint32_t i = 1;
  while (i < len && tag[i] != '\0') {
    if (tag[i] == '>' || tag[i] == '/') break;
    while (i < len && (tag[i] == ' ' || tag[i] == '\t' || tag[i] == '\r' || tag[i] == '\n')) ++i;
    if (i >= len || tag[i] == '>' || tag[i] == '/') break;
    const uint32_t name_start = i;
    while (i < len && tag[i] != '=' && tag[i] != '>' && tag[i] != '/' && tag[i] != ' ' && tag[i] != '\t' &&
           tag[i] != '\r' && tag[i] != '\n') {
      ++i;
    }
    const uint32_t name_len = i - name_start;
    if (name_len == 0) {
      ++i;
      continue;
    }
    while (i < len && (tag[i] == ' ' || tag[i] == '\t')) ++i;
    if (i >= len || tag[i] != '=') continue;
    ++i;
    while (i < len && (tag[i] == ' ' || tag[i] == '\t')) ++i;
    char quote = 0;
    if (i < len && (tag[i] == '"' || tag[i] == '\'')) quote = tag[i++];
    const uint32_t value_start = i;
    if (quote != 0) {
      while (i < len && tag[i] != quote) ++i;
    } else {
      while (i < len && tag[i] != ' ' && tag[i] != '>' && tag[i] != '/') ++i;
    }
    const uint32_t value_len = i - value_start;
    if (quote != 0 && i < len) ++i;

    int match = 1;
    if (name_len != ktl_strlen(wanted)) match = 0;
    else {
      for (uint32_t k = 0; k < name_len; ++k) {
        char a = tag[name_start + k];
        char b = wanted[k];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) {
          match = 0;
          break;
        }
      }
    }
    if (match) {
      uint32_t n = value_len < cap - 1 ? value_len : cap - 1;
      for (uint32_t k = 0; k < n; ++k) out[k] = tag[value_start + k];
      out[n] = '\0';
      return 1;
    }
  }
  return 0;
}

static void emit_attr(KtlHtml* h, const char* tag, uint32_t len, const char* name) {
  char value[256];
  if (!parse_attr(tag, len, name, value, sizeof(value)) || value[0] == '\0') return;
  html_out_str(h, " ");
  html_out_str(h, name);
  html_out_str(h, "=\"");
  xml_escape_to(h, value, ktl_strlen(value));
  html_out_str(h, "\"");
}

static int handle_img(KtlHtml* h, const char* tag, uint32_t len) {
  char rec[32];
  int index = -1;
  if (parse_attr(tag, len, "recindex", rec, sizeof(rec))) {
    index = 0;
    for (uint32_t i = 0; rec[i] >= '0' && rec[i] <= '9'; ++i) index = index * 10 + (rec[i] - '0');
    index -= 1;
  } else {
    char src[128];
    if (parse_attr(tag, len, "src", src, sizeof(src))) {
      for (int i = 0; i < h->resource_count; ++i) {
        const char* base = h->resources[i].name;
        const char* tail = base;
        while (*tail != '\0') ++tail;
        while (tail > base && tail[-1] != '/') --tail;
        if (ktl_streq_ci(src, tail)) {
          index = i;
          break;
        }
      }
    }
  }
    if (index < 0 || index >= h->resource_count || h->resources[index].kind != 1) return 1; /* drop */
  html_out_str(h, "<img src=\"../Images/");
  html_out_str(h, h->resources[index].name);
  html_out_str(h, "\" alt=\"\"/>");
  return 1;
}

static int handle_tag(KtlHtml* h, const char* tag, uint32_t len) {
  uint32_t i = 1;
  while (i < len && (tag[i] == ' ' || tag[i] == '\t')) ++i;
  int closing = 0;
  if (i < len && tag[i] == '/') {
    closing = 1;
    ++i;
  }
  char name[KTL_MAX_TAG_NAME];
  uint32_t n = 0;
  while (i < len && n + 1 < sizeof(name) &&
         ((tag[i] >= 'a' && tag[i] <= 'z') || (tag[i] >= 'A' && tag[i] <= 'Z') || (tag[i] >= '0' && tag[i] <= '9') ||
          tag[i] == ':' || tag[i] == '-' || tag[i] == '_')) {
    name[n++] = tag[i++];
  }
  name[n] = '\0';
  if (n == 0) return 1;
  ktl_lower_ascii(name);

  if (ktl_streq_ci(name, "html") || ktl_streq_ci(name, "head") || ktl_streq_ci(name, "body") ||
      ktl_streq_ci(name, "title")) {
    if (ktl_streq_ci(name, "head")) h->head_skip = closing ? 0 : 1;
    if (!closing && ktl_streq_ci(name, "body")) {
      h->head_skip = 0;
      if (!h->chapter_open && !open_chapter_impl(h, 0)) return 0;
    }
    return 1;
  }
  if (ktl_streq_ci(name, "meta") || ktl_streq_ci(name, "link")) return 1;
  if (ktl_streq_ci(name, "mbp:pagebreak") || ktl_streq_ci(name, "pagebreak")) {
    if (h->chapter_open) {
      if (!ktl_html_close_chapter(h)) return 0;
    }
    return open_chapter_impl(h, 0);
  }
  if (name[0] == 'm' && ktl_memcmp(name, "mbp:", 4) == 0) return 1;

  if (closing) {
    if (ktl_streq_ci(name, "h1") || ktl_streq_ci(name, "h2") || ktl_streq_ci(name, "h3") ||
        ktl_streq_ci(name, "h4") || ktl_streq_ci(name, "h5") || ktl_streq_ci(name, "h6")) {
      h->heading_level = 0;
    }
    const int at = name_in_stack(h, name);
    if (at >= 0) {
      close_to(h, at + 1);
      html_out_str(h, "</");
      html_out_str(h, name);
      html_out_str(h, ">");
      h->tag_sp = at;
    }
    return 1;
  }

  if (!h->chapter_open) {
    if (!open_chapter_impl(h, 0)) return 0;
  }

  if (ktl_streq_ci(name, "img")) return handle_img(h, tag, len);
  if (ktl_streq_ci(name, "br")) return html_out_str(h, "<br/>");
  if (ktl_streq_ci(name, "hr")) return html_out_str(h, "<hr/>");

  if (ktl_streq_ci(name, "h1") || ktl_streq_ci(name, "h2") || ktl_streq_ci(name, "h3") ||
      ktl_streq_ci(name, "h4") || ktl_streq_ci(name, "h5") || ktl_streq_ci(name, "h6")) {
    h->heading_level = 1;
    if (!h->chapter_has_title) h->chapter_title[0] = '\0';
  }

  html_out_str(h, "<");
  html_out_str(h, name);
  if (ktl_streq_ci(name, "a")) {
    emit_attr(h, tag, len, "href");
  } else if (ktl_streq_ci(name, "td") || ktl_streq_ci(name, "th")) {
    emit_attr(h, tag, len, "colspan");
    emit_attr(h, tag, len, "rowspan");
    emit_attr(h, tag, len, "align");
  } else if (ktl_streq_ci(name, "font")) {
    emit_attr(h, tag, len, "color");
    emit_attr(h, tag, len, "face");
    emit_attr(h, tag, len, "size");
  } else {
    emit_attr(h, tag, len, "id");
    emit_attr(h, tag, len, "class");
    emit_attr(h, tag, len, "style");
    emit_attr(h, tag, len, "width");
    emit_attr(h, tag, len, "height");
    emit_attr(h, tag, len, "align");
    emit_attr(h, tag, len, "valign");
  }
  html_out_str(h, ">");

  if (is_void_tag(name)) {
    /* <img> handled above; the rest are already complete. */
    html_out_str(h, "");
    return 1;
  }
  if (h->tag_sp < KTL_MAX_TAG_STACK) {
    ktl_strcpy(h->tags[h->tag_sp], sizeof(h->tags[h->tag_sp]), name);
    h->tag_sp++;
  }
  return 1;
}

static int feed_pending(KtlHtml* h) {
  uint32_t guard = 0;
  while (h->carry_len > 0) {
    if (++guard > 100000) {
#if defined(KTL_HOST)
      fprintf(stderr, "\n[html] stuck carry=%d first=%02x\n", h->carry_len, h->carry[0]);
#endif
      h->failed = 1;
      return 0;
    }
    const uint8_t* p = h->carry;
    if (p[0] == '<') {
      uint32_t end = 0;
      for (uint32_t i = 1; i < (uint32_t)h->carry_len; ++i) {
        if (p[i] == '>') {
          end = i;
          break;
        }
      }
      if (end == 0) {
        if (h->carry_len >= (int)sizeof(h->carry)) {
          /* Runaway tag: treat the '<' as text and continue. */
          feed_text(h, p, 1);
          for (int i = 1; i < h->carry_len; ++i) h->carry[i - 1] = h->carry[i];
          --h->carry_len;
          continue;
        }
        return 1;
      }
      char tag[1024];
      const uint32_t n = end + 1 < sizeof(tag) ? end + 1 : (uint32_t)sizeof(tag) - 1;
      for (uint32_t i = 0; i < n; ++i) tag[i] = (char)p[i];
      tag[n] = '\0';
      handle_tag(h, tag, n);
      for (int i = (int)end + 1; i < h->carry_len; ++i) h->carry[i - end - 1] = h->carry[i];
      h->carry_len -= (int)end + 1;
      continue;
    }
    if (p[0] == '&') {
      uint32_t end = 0;
      for (uint32_t i = 1; i < (uint32_t)h->carry_len && i < 12; ++i) {
        if (p[i] == ';') {
          end = i;
          break;
        }
      }
      if (end == 0) {
        if (h->carry_len < 12) return 1; /* could still be completed */
        feed_text(h, p, 1);
        for (int i = 1; i < h->carry_len; ++i) h->carry[i - 1] = h->carry[i];
        --h->carry_len;
        continue;
      }
      char entity[16];
      const uint32_t n = end + 1 < sizeof(entity) ? end + 1 : (uint32_t)sizeof(entity) - 1;
      for (uint32_t i = 0; i < n; ++i) entity[i] = (char)p[i];
      entity[n] = '\0';
      if (entity[1] == '#') {
        if (h->heading_level > 0) append_title(h, entity, n);
        html_out_str(h, entity);
      } else if (ktl_streq_ci(entity, "&amp;")) html_out_str(h, "&amp;");
      else if (ktl_streq_ci(entity, "&lt;")) html_out_str(h, "&lt;");
      else if (ktl_streq_ci(entity, "&gt;")) html_out_str(h, "&gt;");
      else if (ktl_streq_ci(entity, "&quot;")) html_out_str(h, "&quot;");
      else if (ktl_streq_ci(entity, "&apos;")) html_out_str(h, "&apos;");
      else if (ktl_streq_ci(entity, "&nbsp;")) html_out_str(h, "&#160;");
      else if (ktl_streq_ci(entity, "&mdash;")) html_out_str(h, "\xE2\x80\x94");
      else if (ktl_streq_ci(entity, "&ndash;")) html_out_str(h, "\xE2\x80\x93");
      else if (ktl_streq_ci(entity, "&hellip;")) html_out_str(h, "\xE2\x80\xA6");
      else if (ktl_streq_ci(entity, "&copy;")) html_out_str(h, "\xC2\xA9");
      else if (ktl_streq_ci(entity, "&reg;")) html_out_str(h, "\xC2\xAE");
      else if (ktl_streq_ci(entity, "&trade;")) html_out_str(h, "\xE2\x84\xA2");
      else if (ktl_streq_ci(entity, "&lsquo;")) html_out_str(h, "\xE2\x80\x98");
      else if (ktl_streq_ci(entity, "&rsquo;")) html_out_str(h, "\xE2\x80\x99");
      else if (ktl_streq_ci(entity, "&ldquo;")) html_out_str(h, "\xE2\x80\x9C");
      else if (ktl_streq_ci(entity, "&rdquo;")) html_out_str(h, "\xE2\x80\x9D");
      else html_out_str(h, "&#63;");
      for (int i = (int)end + 1; i < h->carry_len; ++i) h->carry[i - end - 1] = h->carry[i];
      h->carry_len -= (int)end + 1;
      continue;
    }
    uint32_t run = 0;
    while (run < (uint32_t)h->carry_len && p[run] != '<' && p[run] != '&') ++run;
    feed_text(h, p, run);
    for (int i = (int)run; i < h->carry_len; ++i) h->carry[i - run] = h->carry[i];
    h->carry_len -= (int)run;
  }
  return 1;
}

void ktl_html_init(KtlHtml* html, KtlCtx* ctx, KtlZip* zip, KtlResource* resources, int resource_count,
                   KtlTocEntry* toc, int toc_cap, const char* book_title) {
  ktl_memset(html, 0, sizeof(*html));
  html->ctx = ctx;
  html->zip = zip;
  html->resources = resources;
  html->resource_count = resource_count;
  html->toc = toc;
  html->toc_cap = toc_cap;
  ktl_strcpy(html->book_title, sizeof(html->book_title), book_title == 0 ? "Book" : book_title);
}

void ktl_html_add_css_link(KtlHtml* h, const char* path) {
  if (h->css_link_count >= 16 || path == 0) return;
  ktl_strcpy(h->css_links[h->css_link_count], sizeof(h->css_links[0]), path);
  ++h->css_link_count;
}

int ktl_html_feed(KtlHtml* h, const uint8_t* data, uint32_t length) {
  if (h->failed) return 0;
  for (uint32_t i = 0; i < length; ++i) {
    if (h->carry_len >= (int)sizeof(h->carry)) {
      if (!feed_pending(h)) return 0;
    }
    h->carry[h->carry_len++] = data[i];
    if (data[i] == '>' || data[i] == ';') {
      if (!feed_pending(h)) return 0;
    }
    if ((i & 0x3FF) == 0 && ktl_cancelled(h->ctx)) return 0;
  }
  return feed_pending(h);
}

int ktl_html_end(KtlHtml* h) {
  if (h->failed) {
    ktl_log(h->ctx, "html end: feed failed flag");
    return 0;
  }
  if (!feed_pending(h)) {
    ktl_log(h->ctx, "html end: carry flush failed");
    return 0;
  }
  if (!h->chapter_open && h->chapter_count == 0) {
    if (!open_chapter_impl(h, 0)) {
      ktl_log(h->ctx, "html end: open chapter failed");
      return 0;
    }
  }
  if (!h->chapter_open) return 1;
  if (!ktl_html_close_chapter(h)) {
    ktl_log(h->ctx, "html end: close chapter failed");
    return 0;
  }
  return 1;
}

int ktl_html_feed_document(KtlHtml* h, const uint8_t* data, uint32_t length) {
  /* Find <body ...> and stop at its closing tag. Anything before the body is
   * document metadata we already supply ourselves. */
  uint32_t start = 0;
  int found = 0;
  for (uint32_t i = 0; i + 5 < length; ++i) {
    if (data[i] == '<' && (data[i + 1] == 'b' || data[i + 1] == 'B') &&
        (data[i + 2] == 'o' || data[i + 2] == 'O') && (data[i + 3] == 'd' || data[i + 3] == 'D') &&
        (data[i + 4] == 'y' || data[i + 4] == 'Y')) {
      while (i < length && data[i] != '>') ++i;
      start = i + 1;
      found = 1;
      break;
    }
  }
  if (!found) start = 0;
  uint32_t end = length;
  for (uint32_t i = start; i + 6 < length; ++i) {
    if (data[i] == '<' && data[i + 1] == '/' &&
        (data[i + 2] == 'b' || data[i + 2] == 'B') && (data[i + 3] == 'o' || data[i + 3] == 'O') &&
        (data[i + 4] == 'd' || data[i + 4] == 'D') && (data[i + 5] == 'y' || data[i + 5] == 'Y')) {
      end = i;
      break;
    }
  }
  return ktl_html_feed(h, data + start, end - start);
}