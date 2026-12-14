#include "ConvertedBooks.h"

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <HalStorage.h>
#include <Logging.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "EpubValidation.h"
#include "PluginManager.h"

namespace converted_books {
namespace {

constexpr char kDir[] = "/.crosspoint/plugin_convert";
constexpr char kIndexPath[] = "/.crosspoint/plugin_convert/index.txt";
constexpr char kTempPath[] = "/.crosspoint/plugin_convert/index.tmp";
constexpr size_t kIndexCap = 256 * 1024;
// source, epub, size, mtime, plugin id, plugin version, plugin sha
constexpr int kFieldCount = 7;
constexpr int kLegacyFieldCount = 5;

struct Entry {
  std::string source;
  std::string epub;
  uint64_t sourceSize = 0;
  uint32_t sourceMtime = 0;
  std::string pluginId;
  std::string pluginVersion;
  std::string pluginSha;
  // A 5-field line was written before provenance existed. Its output may be
  // anything the old converter produced, so it must never count as fresh.
  bool legacy = false;
};

std::vector<Entry> gEntries;
bool gLoaded = false;

bool splitLine(const std::string& line, Entry& out) {
  size_t start = 0;
  std::string fields[kFieldCount];
  int field = 0;
  for (size_t i = 0; i <= line.size() && field < kFieldCount; ++i) {
    if (i == line.size() || line[i] == '\t') {
      fields[field++] = line.substr(start, i - start);
      start = i + 1;
    }
  }
  if (field != kFieldCount && field != kLegacyFieldCount) return false;
  if (fields[0].empty() || fields[1].empty()) return false;
  out.source = fields[0];
  out.epub = fields[1];
  out.sourceSize = strtoull(fields[2].c_str(), nullptr, 10);
  out.sourceMtime = static_cast<uint32_t>(strtoul(fields[3].c_str(), nullptr, 10));
  out.pluginId = fields[4];
  out.legacy = field == kLegacyFieldCount;
  if (!out.legacy) {
    out.pluginVersion = fields[5];
    out.pluginSha = fields[6];
  }
  return true;
}

void load() {
  gEntries.clear();
  gLoaded = true;
  std::string text;
  if (!Storage.readFileToString("CONV", kIndexPath, kIndexCap, text)) return;
  size_t start = 0;
  while (start <= text.size()) {
    const size_t end = text.find('\n', start);
    const std::string line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
    Entry entry;
    if (splitLine(line, entry)) gEntries.push_back(std::move(entry));
    if (end == std::string::npos) break;
    start = end + 1;
  }
}

void ensureLoaded() {
  if (!gLoaded) load();
}

void writeIndex() {
  Storage.ensureDirectoryExists("/.crosspoint");
  Storage.ensureDirectoryExists(kDir);
  HalFile file;
  if (!Storage.openFileForWrite("CONV", kTempPath, file)) {
    LOG_ERR("CONV", "index temp open failed");
    return;
  }
  bool writeOk = true;
  for (const Entry& entry : gEntries) {
    const std::string line = entry.source + "\t" + entry.epub + "\t" + std::to_string(entry.sourceSize) + "\t" +
                             std::to_string(entry.sourceMtime) + "\t" + entry.pluginId + "\t" +
                             entry.pluginVersion + "\t" + entry.pluginSha + "\n";
    if (line.empty() || line[0] == '\t') continue;
    if (file.write(reinterpret_cast<const uint8_t*>(line.data()), line.size()) != line.size()) {
      writeOk = false;
      break;
    }
  }
  file.close();
  if (!writeOk) {
    LOG_ERR("CONV", "index write failed");
    Storage.remove(kTempPath);
    return;
  }
  bool saved = Storage.replaceFile(kTempPath, kIndexPath);
  if (!saved) {
    /* The SD VFS on the S31 port refuses rename() onto an existing file
     * (EEXIST) even though POSIX says it must replace. Drop the old index and
     * retry; the registry is a cache and regenerates on the next conversion. */
    const int firstError = errno;
    Storage.remove(kIndexPath);
    saved = Storage.replaceFile(kTempPath, kIndexPath);
    if (!saved) {
      LOG_ERR("CONV", "index rename failed (%d then %d)", firstError, errno);
      Storage.remove(kTempPath);
    }
  }
}

bool sourceMatches(const Entry& entry) {
  HalFile source = Storage.open(entry.source.c_str(), O_RDONLY);
  if (!source.isOpen() || source.isDirectory()) return false;
  const uint32_t mtime = source.modificationTime();
  // A filesystem without mtime reports 0. Size equality plus an output that
  // still validates is the best available evidence there; requiring an exact
  // mtime would re-convert the whole library on every boot.
  const bool matches = source.fileSize() == entry.sourceSize &&
                       (entry.sourceMtime == 0 || mtime == 0 || mtime == entry.sourceMtime);
  source.close();
  return matches;
}

// ".mobi" for "/BOOKS/novel.MOBI", or "" when the name has no extension.
std::string extensionOf(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  const size_t dot = path.find_last_of('.');
  if (dot == std::string::npos || (slash != std::string::npos && dot < slash) || dot + 1 >= path.size()) return "";
  std::string extension = path.substr(dot);
  for (char& c : extension) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return extension;
}

// True when `entry` was produced by the converter that is installed for this
// source extension today, at the same version and (when both are known) the
// same binary. An updated or swapped converter must re-convert: its output may
// have been written by a build with a bug the update fixes.
bool provenanceMatches(const Entry& entry) {
  const native_plugins::PluginInfo* converter = native_plugins::converterForExtension(extensionOf(entry.source));
  if (converter == nullptr) return false;
  if (entry.pluginId != converter->id || entry.pluginVersion != converter->version) return false;
  if (!entry.pluginSha.empty() && !converter->elfSha.empty() && entry.pluginSha != converter->elfSha) return false;
  return true;
}

bool endsWithEpub(const std::string& path) {
  if (path.size() < 5) return false;
  const size_t at = path.size() - 5;
  for (size_t i = 0; i < 5; ++i) {
    char c = path[at + i];
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (c != ".epub"[i]) return false;
  }
  return true;
}

// The index is a plain text file on a user-writable card, so an entry path is
// not proof that the host chose it. Only an absolute .epub path without a
// parent-directory hop can be one this code generated.
bool plausibleOutputPath(const std::string& path) {
  return !path.empty() && path[0] == '/' && path.find("/../") == std::string::npos && endsWithEpub(path);
}

}  // namespace

void refresh() {
  load();
  // Count first and only move when something actually needs pruning: moving
  // every entry into `live` and then discarding `live` because the sizes match
  // left gEntries holding moved-from (empty) entries, so every later lookup
  // (hide the generated EPUB, reuse a fresh conversion) silently missed.
  size_t stale = 0;
  for (const Entry& entry : gEntries) {
    if (!Storage.exists(entry.source.c_str()) || !Storage.exists(entry.epub.c_str())) ++stale;
  }
  if (stale == 0) return;
  std::vector<Entry> live;
  live.reserve(gEntries.size() - stale);
  for (Entry& entry : gEntries) {
    if (!Storage.exists(entry.source.c_str()) || !Storage.exists(entry.epub.c_str())) continue;
    live.push_back(std::move(entry));
  }
  LOG_INF("CONV", "pruned %u stale entries", static_cast<unsigned>(stale));
  gEntries = std::move(live);
  writeIndex();
}

void record(const std::string& sourcePath, const std::string& epubPath, uint64_t sourceSize,
            uint32_t sourceMtime, const std::string& pluginId, const std::string& pluginVersion,
            const std::string& pluginSha) {
  ensureLoaded();
  const auto apply = [&](Entry& entry) {
    entry.epub = epubPath;
    entry.sourceSize = sourceSize;
    entry.sourceMtime = sourceMtime;
    entry.pluginId = pluginId;
    entry.pluginVersion = pluginVersion;
    entry.pluginSha = pluginSha;
    entry.legacy = false;
  };
  for (Entry& entry : gEntries) {
    if (entry.source != sourcePath) continue;
    apply(entry);
    writeIndex();
    return;
  }
  Entry entry;
  entry.source = sourcePath;
  apply(entry);
  gEntries.push_back(std::move(entry));
  writeIndex();
  LOG_INF("CONV", "registered %s -> %s", sourcePath.c_str(), epubPath.c_str());
}

bool freshOutputFor(const std::string& sourcePath, std::string* epubPath) {
  ensureLoaded();
  for (auto it = gEntries.begin(); it != gEntries.end(); ++it) {
    if (it->source != sourcePath) continue;
    if (it->legacy || !provenanceMatches(*it) || !sourceMatches(*it)) return false;
    if (!plausibleOutputPath(it->epub) || !Storage.exists(it->epub.c_str())) return false;
    std::string reason;
    if (!epub_validation::validateEpubFile(it->epub, reason)) {
      // A recorded output that no longer parses is worse than no cache at all:
      // opening it lands the reader on "invalid book". Drop the record and the
      // file, so a corrupt EPUB neither shows up in the browser nor pushes the
      // next conversion onto a " (2)" name.
      LOG_ERR("CONV", "dropping unreadable conversion of %s: %s", sourcePath.c_str(), reason.c_str());
      const std::string unreadable = it->epub;
      gEntries.erase(it);
      writeIndex();
      Storage.remove(unreadable.c_str());
      return false;
    }
    if (epubPath != nullptr) *epubPath = it->epub;
    return true;
  }
  return false;
}

bool outputForSource(const std::string& sourcePath, std::string* epubPath) {
  ensureLoaded();
  for (const Entry& entry : gEntries) {
    if (entry.source != sourcePath) continue;
    // A converter overwrites this path on reconversion, so it must be one this
    // host would have produced; otherwise fall back to a freshly picked name.
    if (!plausibleOutputPath(entry.epub)) return false;
    if (epubPath != nullptr) *epubPath = entry.epub;
    return true;
  }
  return false;
}

bool isGeneratedEpub(const std::string& epubPath) {
  ensureLoaded();
  for (const Entry& entry : gEntries) {
    if (entry.epub == epubPath) return true;
  }
  return false;
}

void forgetSource(const std::string& sourcePath) {
  ensureLoaded();
  for (auto it = gEntries.begin(); it != gEntries.end(); ++it) {
    if (it->source != sourcePath) continue;
    gEntries.erase(it);
    writeIndex();
    return;
  }
}

}  // namespace converted_books

#endif  // CROSSPOINT_PLUGIN_RUNTIME