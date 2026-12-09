#include "ConvertedBooks.h"

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <HalStorage.h>
#include <Logging.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace converted_books {
namespace {

constexpr char kDir[] = "/.crosspoint/plugin_convert";
constexpr char kIndexPath[] = "/.crosspoint/plugin_convert/index.txt";
constexpr char kTempPath[] = "/.crosspoint/plugin_convert/index.tmp";
constexpr size_t kIndexCap = 256 * 1024;

struct Entry {
  std::string source;
  std::string epub;
  uint64_t sourceSize = 0;
  uint32_t sourceMtime = 0;
  std::string pluginId;
};

std::vector<Entry> gEntries;
bool gLoaded = false;

bool splitLine(const std::string& line, Entry& out) {
  size_t start = 0;
  std::string fields[5];
  int field = 0;
  for (size_t i = 0; i <= line.size() && field < 5; ++i) {
    if (i == line.size() || line[i] == '\t') {
      fields[field++] = line.substr(start, i - start);
      start = i + 1;
    }
  }
  if (field != 5 || fields[0].empty() || fields[1].empty()) return false;
  out.source = fields[0];
  out.epub = fields[1];
  out.sourceSize = strtoull(fields[2].c_str(), nullptr, 10);
  out.sourceMtime = static_cast<uint32_t>(strtoul(fields[3].c_str(), nullptr, 10));
  out.pluginId = fields[4];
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
                             std::to_string(entry.sourceMtime) + "\t" + entry.pluginId + "\n";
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
  const bool matches = source.fileSize() == entry.sourceSize &&
                       (entry.sourceMtime == 0 || source.modificationTime() == entry.sourceMtime);
  source.close();
  return matches;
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
            uint32_t sourceMtime, const std::string& pluginId) {
  ensureLoaded();
  for (Entry& entry : gEntries) {
    if (entry.source != sourcePath) continue;
    entry.epub = epubPath;
    entry.sourceSize = sourceSize;
    entry.sourceMtime = sourceMtime;
    entry.pluginId = pluginId;
    writeIndex();
    return;
  }
  Entry entry;
  entry.source = sourcePath;
  entry.epub = epubPath;
  entry.sourceSize = sourceSize;
  entry.sourceMtime = sourceMtime;
  entry.pluginId = pluginId;
  gEntries.push_back(std::move(entry));
  writeIndex();
  LOG_INF("CONV", "registered %s -> %s", sourcePath.c_str(), epubPath.c_str());
}

bool freshOutputFor(const std::string& sourcePath, std::string* epubPath) {
  ensureLoaded();
  for (const Entry& entry : gEntries) {
    if (entry.source != sourcePath) continue;
    if (!Storage.exists(entry.epub.c_str()) || !sourceMatches(entry)) return false;
    if (epubPath != nullptr) *epubPath = entry.epub;
    return true;
  }
  return false;
}

bool outputForSource(const std::string& sourcePath, std::string* epubPath) {
  ensureLoaded();
  for (const Entry& entry : gEntries) {
    if (entry.source != sourcePath) continue;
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