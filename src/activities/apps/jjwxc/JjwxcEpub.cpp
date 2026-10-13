#include "JjwxcEpub.h"

#include <I18n.h>
#include <Logging.h>
#include <WeReadXhtmlCodec.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

constexpr const char* kTag = "JJWXC";

// The three fixed EPUB entries. Identical in spirit to WeRead's constants
// (WeReadClient.cpp:1749-1760); styles.css is byte-for-byte the same rule.
constexpr char kMimetype[] = "application/epub+zip";
constexpr char kContainer[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
    "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
    "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" "
    "media-type=\"application/oebps-package+xml\"/></rootfiles></container>";
constexpr char kStylesheet[] = "p{text-indent:2em}";
constexpr char kXhtmlOpen[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                              "<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>";
constexpr char kNavOpen[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                            "<html xmlns=\"http://www.w3.org/1999/xhtml\" "
                            "xmlns:epub=\"http://www.idpf.org/2007/ops\"><head><title>";
constexpr char kOpfOpen[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                            "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" "
                            "unique-identifier=\"book-id\"><metadata "
                            "xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:identifier id=\"book-id\">";

// A JJWXC novel is Chinese prose; the TXT pipeline used to hardcode "en" into
// book.bin, which is one of the things this packaging fixes.
constexpr char kLanguage[] = "zh-CN";

// Longest composed nav line: prefix + an escaped 95-byte title + suffix. Only
// the five XML metacharacters expand (1 -> 5 bytes), so 512 leaves room for the
// theoretical all-ampersand title without ever truncating a real one.
constexpr size_t kLineBytes = 512;

}  // namespace

namespace JjwxcEpub {

size_t xmlEscapeInto(char* dst, const size_t dstSize, const char* src) {
  if (!dst || dstSize == 0) return 0;
  dst[0] = '\0';
  if (!src) return 0;
  size_t n = 0;
  for (const auto* p = reinterpret_cast<const unsigned char*>(src); *p; ++p) {
    char single[2] = {static_cast<char>(*p), '\0'};
    const char* escaped = single;
    switch (*p) {
      case '&': escaped = "&amp;"; break;
      case '<': escaped = "&lt;"; break;
      case '>': escaped = "&gt;"; break;
      case '"': escaped = "&quot;"; break;
      case '\'': escaped = "&apos;"; break;
      default: break;
    }
    const size_t len = strlen(escaped);
    if (n + len + 1 > dstSize) break;
    memcpy(dst + n, escaped, len);
    n += len;
  }
  dst[n] = '\0';
  return n;
}

namespace {

bool literal(HalFile& file, const char* text) { return WeReadXhtmlCodec::writeLiteral(file, text); }

// The cover entry is named after what the bytes actually are: Epub picks its
// decoder from the href's extension (lib/Epub/Epub.cpp:62), so a PNG saved under
// a .jpg name would fail to become a thumbnail.
bool coverIsPng(const std::string& path) {
  HalFile file;
  if (!Storage.openFileForRead(kTag, path, file)) return false;
  uint8_t magic[8] = {};
  return file.read(magic, sizeof(magic)) == static_cast<int>(sizeof(magic)) &&
         memcmp(magic, "\x89PNG\r\n\x1a\n", sizeof(magic)) == 0;
}

}  // namespace

// ---------------------------------------------------------------------------
// ChapterWriter
// ---------------------------------------------------------------------------

bool ChapterWriter::flushOut() {
  if (outLen_ == 0) return true;
  const size_t wanted = outLen_;
  const size_t written = file_.write(reinterpret_cast<const uint8_t*>(out_), wanted);
  outLen_ = 0;
  if (written == wanted) return true;
  LOG_ERR(kTag, "short chapter write (%u/%u): %s", (unsigned)written, (unsigned)wanted, partPath_.c_str());
  return false;
}

bool ChapterWriter::put(const char c) {
  if (outLen_ >= kOutBytes && !flushOut()) return false;
  out_[outLen_++] = c;
  return true;
}

bool ChapterWriter::putLiteral(const char* text) {
  if (!text) return true;
  const size_t len = strlen(text);
  size_t done = 0;
  while (done < len) {
    if (outLen_ >= kOutBytes && !flushOut()) return false;
    const size_t take = std::min(len - done, kOutBytes - outLen_);
    memcpy(out_ + outLen_, text + done, take);
    outLen_ += take;
    done += take;
  }
  return true;
}

bool ChapterWriter::putEscaped(const char c) {
  switch (c) {
    case '&': return putLiteral("&amp;");
    case '<': return putLiteral("&lt;");
    case '>': return putLiteral("&gt;");
    default: return put(c);
  }
}

bool ChapterWriter::closeParagraph() {
  if (!paragraphOpen_) return true;
  paragraphOpen_ = false;
  return putLiteral("</p>");
}

bool ChapterWriter::begin(const std::string& finalPath, const char* title) {
  abort();
  finalPath_ = finalPath;
  partPath_ = finalPath + ".part";
  if (Storage.exists(partPath_.c_str())) Storage.remove(partPath_.c_str());
  if (!Storage.openFileForWrite(kTag, partPath_, file_)) {
    LOG_ERR(kTag, "cannot open %s", partPath_.c_str());
    return false;
  }
  active_ = true;
  outLen_ = 0;
  paragraphOpen_ = false;

  if (!putLiteral(kXhtmlOpen)) {
    abort();
    return false;
  }
  // The chapter name is the document title *and* the visible heading: a plain
  // text body carries no heading of its own, and <h1> is one of the reader's
  // recognised header tags (ChapterHtmlSlimParser.cpp:50).
  for (const char* p = title; p && *p; ++p) {
    if (!putEscaped(*p)) {
      abort();
      return false;
    }
  }
  if (!putLiteral("</title></head><body><h1>")) {
    abort();
    return false;
  }
  for (const char* p = title; p && *p; ++p) {
    if (!putEscaped(*p)) {
      abort();
      return false;
    }
  }
  if (!putLiteral("</h1>")) {
    abort();
    return false;
  }
  return true;
}

bool ChapterWriter::feed(const char* data, const size_t len) {
  if (!active_) return false;
  for (size_t i = 0; i < len; ++i) {
    const char c = data[i];
    if (c == '\r') continue;
    if (c == '\n') {
      // Any run of newlines ends one paragraph and starts the next, so both the
      // "one paragraph per line" and the "blank line between paragraphs" shapes
      // the API has been seen to return come out as separate <p> elements.
      if (!closeParagraph()) return false;
      continue;
    }
    // Control characters other than tab are not legal XML 1.0 and would make the
    // whole document unparseable.
    if (static_cast<unsigned char>(c) < 0x20 && c != '\t') continue;
    if (!paragraphOpen_) {
      if (!putLiteral("<p>")) return false;
      paragraphOpen_ = true;
    }
    if (!putEscaped(c)) return false;
  }
  return true;
}

bool ChapterWriter::finish(uint32_t& outBytes) {
  outBytes = 0;
  if (!active_) return false;
  const bool ok = closeParagraph() && putLiteral("</body></html>") && flushOut();
  file_.flush();
  // Explicit close: the handle is a member and atomicReplace() renames over the
  // destination (AGENTS.md rule #5).
  file_.close();
  active_ = false;
  if (!ok) {
    Storage.remove(partPath_.c_str());
    return false;
  }
  if (!WeReadStore::atomicReplace(partPath_, finalPath_)) {
    LOG_ERR(kTag, "atomicReplace failed: %s", finalPath_.c_str());
    Storage.remove(partPath_.c_str());
    return false;
  }
  HalFile written;
  if (Storage.openFileForRead(kTag, finalPath_, written)) {
    const uint64_t size = written.fileSize64();
    if (size <= UINT32_MAX) outBytes = static_cast<uint32_t>(size);
  }
  return true;
}

void ChapterWriter::abort() {
  if (file_.isOpen()) file_.close();
  active_ = false;
  paragraphOpen_ = false;
  outLen_ = 0;
  if (!partPath_.empty() && Storage.exists(partPath_.c_str())) Storage.remove(partPath_.c_str());
}

bool writePlaceholder(const std::string& finalPath, const char* title, const char* note) {
  // Deliberately goes through the same writer as a real chapter: the stub is
  // built from this chapter's own title plus a fixed localised note, so there is
  // no path by which another chapter's body can end up in this file.
  ChapterWriter writer;
  if (!writer.begin(finalPath, title)) return false;
  const size_t noteLen = note ? strlen(note) : 0;
  if (!writer.feed(note ? note : "", noteLen)) {
    writer.abort();
    return false;
  }
  uint32_t bytes = 0;
  if (!writer.finish(bytes)) return false;
  return true;
}

// ---------------------------------------------------------------------------
// Packaging
// ---------------------------------------------------------------------------

namespace {

// Everything but Missing has a file on the card worth putting in the book.
bool isIncluded(const JjwxcStore::TocRecord& rec) { return JjwxcStore::isPackaged(rec.state); }

}  // namespace

Result packageBook(const JjwxcStore::NovelRecord& novel, uint8_t* buffer, const size_t bufferSize,
                   const CancelCheck isCancelled, void* cancelCtx, const ProgressCallback onProgress,
                   void* progressCtx) {
  if (!buffer || bufferSize < 1024 || novel.novelId[0] == '\0') return Result::StorageWrite;

  JjwxcStore::TocReader toc;
  if (!toc.open(novel.novelId)) return Result::StorageWrite;
  const uint32_t count = toc.count();
  if (count == 0) return Result::Empty;

  const std::string navPath = JjwxcStore::navPartPath(novel.novelId);
  const std::string opfPath = JjwxcStore::contentPartPath(novel.novelId);
  const std::string partPath = JjwxcStore::bookPartPath(novel.novelId);
  const std::string centralPath = JjwxcStore::centralPartPath(novel.novelId);
  const std::string finalPath = JjwxcStore::finalBookPath(novel);
  const std::string coverPath = JjwxcStore::coverSourcePath(novel.novelId);
  const bool hasCover = Storage.exists(coverPath.c_str());
  const bool coverPng = hasCover && coverIsPng(coverPath);

  // A failed pass leaves both part files behind otherwise, and the next run's
  // reclaim would only catch them on entry.
  const auto dropParts = [&navPath, &opfPath] {
    if (Storage.exists(navPath.c_str())) Storage.remove(navPath.c_str());
    if (Storage.exists(opfPath.c_str())) Storage.remove(opfPath.c_str());
  };

  if (Storage.exists(navPath.c_str())) Storage.remove(navPath.c_str());
  if (Storage.exists(opfPath.c_str())) Storage.remove(opfPath.c_str());
  HalFile nav;
  HalFile opf;
  if (!Storage.openFileForWrite(kTag, navPath, nav) || !Storage.openFileForWrite(kTag, opfPath, opf)) {
    LOG_ERR(kTag, "cannot open nav/opf parts for %s", novel.novelId);
    // One of the two may already be open; close both before unlinking (rule #5).
    if (nav.isOpen()) nav.close();
    if (opf.isOpen()) opf.close();
    dropParts();
    return Result::StorageWrite;
  }

  char title[512];
  xmlEscapeInto(title, sizeof(title), novel.title);
  char author[128];
  xmlEscapeInto(author, sizeof(author), novel.author);

  char line[kLineBytes];
  Result result = Result::Ok;
  uint32_t included = 0;

  // ---- pass 1: nav entries + OPF manifest ---------------------------------
  const bool navOk = literal(nav, kNavOpen) && literal(nav, title) &&
                     literal(nav, "</title></head><body><nav epub:type=\"toc\"><ol>");
  const bool opfOk = literal(opf, kOpfOpen) && literal(opf, "jjwxc-") && literal(opf, novel.novelId) &&
                     literal(opf, "</dc:identifier><dc:title>") && literal(opf, title) && literal(opf, "</dc:title>");
  if (!navOk || !opfOk) result = Result::StorageWrite;
  if (result == Result::Ok && author[0] != '\0') {
    if (!literal(opf, "<dc:creator>") || !literal(opf, author) || !literal(opf, "</dc:creator>")) {
      result = Result::StorageWrite;
    }
  }
  if (result == Result::Ok) {
    int n = snprintf(line, sizeof(line), "<dc:language>%s</dc:language></metadata><manifest>"
                                         "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" "
                                         "properties=\"nav\"/>"
                                         "<item id=\"style\" href=\"styles.css\" media-type=\"text/css\"/>",
                     kLanguage);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(line) || !literal(opf, line)) result = Result::StorageWrite;
  }
  if (result == Result::Ok && hasCover) {
    // The href must carry the same extension as the ZIP entry: Epub picks the
    // cover decoder from that extension (lib/Epub/Epub.cpp:62), while the
    // media-type attribute is what ContentOpfParser matches on.
    const int n = snprintf(line, sizeof(line),
                           "<item id=\"cover-image\" href=\"cover.%s\" media-type=\"image/%s\" "
                           "properties=\"cover-image\"/>",
                           coverPng ? "png" : "jpg", coverPng ? "png" : "jpeg");
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(line) || !literal(opf, line)) result = Result::StorageWrite;
  }

  for (uint32_t i = 0; result == Result::Ok && i < count; ++i) {
    if (isCancelled && isCancelled(cancelCtx)) {
      result = Result::Cancelled;
      break;
    }
    JjwxcStore::TocRecord rec;
    if (!toc.read(i, rec)) {
      result = Result::StorageWrite;
      break;
    }
    if (!isIncluded(rec)) continue;
    const std::string source = JjwxcStore::chapterPath(novel.novelId, rec.chapterId);
    if (!Storage.exists(source.c_str())) continue;

    char entry[32];
    int n = snprintf(entry, sizeof(entry), "ch%06lu.xhtml", static_cast<unsigned long>(i));
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(entry)) {
      result = Result::StorageWrite;
      break;
    }
    n = snprintf(line, sizeof(line), "<li><a href=\"%s\">", entry);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(line)) {
      result = Result::StorageWrite;
      break;
    }
    size_t used = static_cast<size_t>(n);
    used += xmlEscapeInto(line + used, sizeof(line) - used, rec.title);
    // A stub otherwise reads exactly like a real chapter here, and the nav is the
    // only place the shape of the book is visible before one is opened and found to
    // say "[本章未购买]". Appended inside the anchor so it inherits the link style.
    const char* mark = nullptr;
    if (!JjwxcStore::isReadable(rec.state)) {
      mark = (rec.state == static_cast<uint8_t>(JjwxcStore::ChapterState::Locked)) ? tr(STR_JJWXC_NAV_LOCKED)
                                                                                   : tr(STR_JJWXC_NAV_UNPURCHASED);
    }
    if (mark != nullptr && used < sizeof(line)) used += xmlEscapeInto(line + used, sizeof(line) - used, mark);
    const int tail = snprintf(line + used, sizeof(line) - used, "</a></li>");
    if (tail <= 0 || used + static_cast<size_t>(tail) >= sizeof(line) || !literal(nav, line)) {
      result = Result::StorageWrite;
      break;
    }
    n = snprintf(line, sizeof(line), "<item id=\"ch%06lu\" href=\"%s\" media-type=\"application/xhtml+xml\"/>",
                 static_cast<unsigned long>(i), entry);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(line) || !literal(opf, line)) {
      result = Result::StorageWrite;
      break;
    }
    ++included;
  }

  if (result == Result::Ok && included == 0) {
    // Nothing on the card: an empty EPUB would be a book that opens to no pages.
    result = Result::Empty;
  }
  if (result == Result::Ok && (!literal(nav, "</ol></nav></body></html>") || !literal(opf, "</manifest><spine>"))) {
    result = Result::StorageWrite;
  }

  // ---- pass 2: spine ------------------------------------------------------
  for (uint32_t i = 0; result == Result::Ok && i < count; ++i) {
    if (isCancelled && isCancelled(cancelCtx)) {
      result = Result::Cancelled;
      break;
    }
    JjwxcStore::TocRecord rec;
    if (!toc.read(i, rec)) {
      result = Result::StorageWrite;
      break;
    }
    if (!isIncluded(rec)) continue;
    if (!Storage.exists(JjwxcStore::chapterPath(novel.novelId, rec.chapterId).c_str())) continue;
    const int n = snprintf(line, sizeof(line), "<itemref idref=\"ch%06lu\"/>", static_cast<unsigned long>(i));
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(line) || !literal(opf, line)) {
      result = Result::StorageWrite;
      break;
    }
  }
  if (result == Result::Ok && !literal(opf, "</spine></package>")) result = Result::StorageWrite;

  nav.flush();
  opf.flush();
  // Explicit close before the ZIP pass reopens both files for reading (rule #5's
  // "before reopen" case): SdFat would otherwise hand the reader a handle whose
  // cached size predates everything just written.
  nav.close();
  opf.close();
  toc.close();
  if (result != Result::Ok) {
    dropParts();
    return result;
  }

  // ---- pass 3: assemble ---------------------------------------------------
  if (!Storage.ensureDirectoryExists(JjwxcStore::kOutputDir)) return Result::StorageWrite;
  WeReadStore::StoreOnlyZipWriter zip;
  if (!zip.begin(partPath, centralPath, buffer, bufferSize)) {
    dropParts();
    return Result::StorageWrite;
  }
  const bool fixedOk =
      zip.addBuffer("mimetype", reinterpret_cast<const uint8_t*>(kMimetype), strlen(kMimetype)) &&
      zip.addBuffer("META-INF/container.xml", reinterpret_cast<const uint8_t*>(kContainer), strlen(kContainer)) &&
      zip.addFile("OEBPS/content.opf", opfPath, nullptr, nullptr) &&
      zip.addFile("OEBPS/nav.xhtml", navPath, nullptr, nullptr) &&
      zip.addBuffer("OEBPS/styles.css", reinterpret_cast<const uint8_t*>(kStylesheet), strlen(kStylesheet)) &&
      (!hasCover || zip.addFile(coverPng ? "OEBPS/cover.png" : "OEBPS/cover.jpg", coverPath, nullptr, nullptr));
  if (!fixedOk) {
    zip.abort();
    dropParts();
    return Result::StorageWrite;
  }

  JjwxcStore::TocReader spine;
  if (!spine.open(novel.novelId)) {
    zip.abort();
    dropParts();
    return Result::StorageWrite;
  }
  Result packResult = Result::Ok;
  for (uint32_t i = 0; packResult == Result::Ok && i < spine.count(); ++i) {
    if (isCancelled && isCancelled(cancelCtx)) {
      packResult = Result::Cancelled;
      break;
    }
    JjwxcStore::TocRecord rec;
    if (!spine.read(i, rec)) {
      packResult = Result::StorageWrite;
      break;
    }
    if (!isIncluded(rec)) continue;
    const std::string source = JjwxcStore::chapterPath(novel.novelId, rec.chapterId);
    if (!Storage.exists(source.c_str())) continue;
    char entryName[48];
    const int n = snprintf(entryName, sizeof(entryName), "OEBPS/ch%06lu.xhtml", static_cast<unsigned long>(i));
    // addFile() pings its callback once per 4 KB buffer, which would run the bar
    // past 100%; the per-chapter ping below is the one the caller counts.
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(entryName) || !zip.addFile(entryName, source, nullptr, nullptr)) {
      packResult = Result::StorageWrite;
      break;
    }
    if (onProgress) onProgress(progressCtx);
  }
  spine.close();

  if (packResult != Result::Ok) {
    zip.abort();
    dropParts();
    return packResult;
  }
  // finish() writes the central directory back out of central.part and removes it.
  if (!zip.finish(nullptr, nullptr)) {
    dropParts();
    return Result::Integrity;
  }
  if (!WeReadStore::looksLikeZip(partPath)) {
    LOG_ERR(kTag, "packaged EPUB failed validation: %s", partPath.c_str());
    Storage.remove(partPath.c_str());
    dropParts();
    return Result::Integrity;
  }
  dropParts();
  if (!WeReadStore::atomicReplace(partPath, finalPath)) {
    LOG_ERR(kTag, "atomicReplace failed: %s", finalPath.c_str());
    Storage.remove(partPath.c_str());
    return Result::StorageWrite;
  }
  LOG_INF(kTag, "packaged %lu chapters into %s", static_cast<unsigned long>(included), finalPath.c_str());
  return Result::Ok;
}

}  // namespace JjwxcEpub
