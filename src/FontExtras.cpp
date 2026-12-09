#include "FontExtras.h"

#include <HalClock.h>
#include <HalStorage.h>
#include <Logging.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <mbedtls/sha256.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "FontInstaller.h"
#include "NetworkStartup.h"
#include "SdCardFontRegistry.h"
#include "network/CrossMuxEndpoints.h"
#include "network/DownloadProbe.h"
#include "network/DownloadRoutes.h"
#include "network/DownloadSession.h"
#include "network/HttpDownloader.h"
#include "network/RouteMemory.h"
#include "network/SegmentedDownload.h"
#include "util/FilePublish.h"

namespace font_extras {
namespace {

#ifdef CPYOS_FONT_EXTRAS_MANIFEST_URL
constexpr char kDefaultManifestUrl[] = CPYOS_FONT_EXTRAS_MANIFEST_URL;
#else
constexpr char kDefaultManifestUrl[] = "";
#endif
#ifdef CPYOS_FONT_EXTRAS_MANIFEST_RAW_URL
constexpr char kRawManifestUrl[] = CPYOS_FONT_EXTRAS_MANIFEST_RAW_URL;
#else
constexpr char kRawManifestUrl[] = "";
#endif

std::string g_manifestOverride;
// Which route worked is not held here any more. It used to be a RAM string
// (`g_preferredMirror`) that this file both stored and cleared, so every boot re-paid
// route discovery for something the device had learned minutes earlier. network/
// RouteMemory.h owns that answer now -- the TTL, the consecutive-failure eviction, the
// on-disk record and its fail-closed parse -- and this file only asks it and reports to
// it. A second holder of the same answer is what src/pdf/PdfEngineUpdate.cpp's stale
// mirror list became.
// Language-neutral diagnostics for the last failure: path, byte counts, the
// publish outcome label. Never a translated string and never a credential -- the
// UI appends it to the reason so a field report can name the file and the step
// instead of the single "无法写入存储卡" that 0.8.2 offered.
std::string g_lastDetail;
// Families the published CJK packs install under (font-extras/packs.json).
// Kept here -- the module that owns the installed-pack state -- so callers ask a
// question ("can a CJK pack fix this?") instead of each carrying a copy of the
// names. See cjkFallbackInstalled() for the limits of a name-based answer.
constexpr const char* kCjkPackFamilies[] = {"CPYOSCJKCore", "CPYOSCJK"};
constexpr size_t kFileBufferBytes = 4096;
constexpr int kManifestAttemptTimeoutMs = 20000;
constexpr int kPackAttemptTimeoutMs = 30000;
// A pack this small is not worth three TLS handshakes of route measuring; the
// shortlist order is used as-is.
constexpr uint64_t kProbeMinBytes = 512 * 1024;
constexpr int kProbeTimeoutMs = 6000;
constexpr size_t kProbeSampleBytes = 32768;

// lwIP asserts if SNTP's pending DNS callback runs without the TCPIP lock when
// the browser/network code clears the DNS cache (same class of crash as the
// browser's udp_new_ip_type abort). Font network work never needs the clock.
// The depth counter keeps nesting honest: the activity holds the suspension for
// the whole Wi-Fi session while individual requests pause on top of it.
class TimeSyncPause {
 public:
  TimeSyncPause() { NetworkStartup::suspendTimeSync(); }
  ~TimeSyncPause() { NetworkStartup::resumeTimeSync(); }
  TimeSyncPause(const TimeSyncPause&) = delete;
  TimeSyncPause& operator=(const TimeSyncPause&) = delete;
};

bool requireWifi(std::string& error) {
  if (WiFi.status() == WL_CONNECTED) return true;
  error = "Wi-Fi 未连接";
  return false;
}

bool readTextFile(const std::string& path, std::string& out, const size_t cap) {
  return Storage.readFileToString("FEXT", path, cap, out);
}

bool writeTextFile(const std::string& path, const std::string& text) {
  const std::string tmp = path + ".tmp";
  HalFile file;
  if (!Storage.openFileForWrite("FEXT", tmp, file)) {
    g_lastDetail = "cannot create " + tmp;
    return false;
  }
  const size_t written = file.write(reinterpret_cast<const uint8_t*>(text.data()), text.size());
  file.close();
  if (written != text.size()) {
    Storage.remove(tmp.c_str());
    g_lastDetail = "short write to " + tmp;
    return false;
  }
  // The state file is replaced, not created, on every install -- and a FAT rename
  // over an existing entry is the one this card has been seen to refuse.
  const auto outcome = file_publish::replace("FEXT", tmp, path);
  if (!file_publish::succeeded(outcome)) {
    g_lastDetail = std::string(file_publish::name(outcome)) + ": " + path;
    Storage.remove(tmp.c_str());
    return false;
  }
  return true;
}

// SdFat's mkdir() returns false when the directory already exists, so a second
// call (installLocalFile then saveInstalled) would fail. ensureDirectoryExists()
// is idempotent.
bool ensureStateDir() { return Storage.ensureDirectoryExists(kStateDir); }

bool sha256File(const char* path, uint8_t out[32]) {
  HalFile file;
  if (!Storage.openFileForRead("FEXT", path, file)) return false;
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  uint8_t buffer[kFileBufferBytes];
  bool ok = true;
  for (;;) {
    const int read = file.read(buffer, sizeof(buffer));
    if (read < 0) {
      ok = false;
      break;
    }
    if (read == 0) break;
    mbedtls_sha256_update(&ctx, buffer, static_cast<size_t>(read));
  }
  if (ok) mbedtls_sha256_finish(&ctx, out);
  mbedtls_sha256_free(&ctx);
  return ok;
}

bool sfntMagicValid(const char* path) {
  HalFile file;
  if (!Storage.openFileForRead("FEXT", path, file)) return false;
  uint8_t magic[4] = {};
  const int read = file.read(magic, sizeof(magic));
  file.close();
  if (read != 4) return false;
  const uint32_t tag = (static_cast<uint32_t>(magic[0]) << 24) | (static_cast<uint32_t>(magic[1]) << 16) |
                       (static_cast<uint32_t>(magic[2]) << 8) | magic[3];
  return tag == 0x00010000u || tag == 0x4F54544Fu /*OTTO*/ || tag == 0x74746366u /*ttcf*/ ||
         tag == 0x74727565u /*true*/ || tag == 0x74797031u /*typ1*/;
}

bool fileSizeMatches(const char* path, const uint64_t size) {
  HalFile file;
  if (!Storage.openFileForRead("FEXT", path, file)) return false;
  const size_t actualSize = file.size();
  file.close();
  return actualSize == size;
}

bool parseInstalledLine(const std::string& line, InstalledPack& pack) {
  // <id>\t<kind>\t<family>\t<file>\t<size>\t<sha256>
  std::vector<std::string> fields;
  size_t start = 0;
  for (size_t i = 0; i <= line.size(); ++i) {
    if (i == line.size() || line[i] == '\t') {
      fields.push_back(line.substr(start, i - start));
      start = i + 1;
    }
  }
  if (fields.size() != 6) return false;
  if (fields[0].empty() || fields[0].size() > kMaxIdBytes || !isValidId(fields[0].c_str())) return false;
  if (!parseKind(fields[1].c_str(), pack.kind)) return false;
  if (fields[2].size() > kMaxFamilyBytes || fields[2].empty()) return false;
  if (pack.kind == Kind::Fallback && !isValidFamily(fields[2].c_str())) return false;
  if (pack.kind == Kind::Emoji && fields[2] != "-") return false;
  if (fields[3].empty() || fields[3].size() > kMaxFileBytes || !isValidFileName(fields[3].c_str())) return false;
  char* end = nullptr;
  const unsigned long long size = std::strtoull(fields[4].c_str(), &end, 10);
  if (end == nullptr || *end != '\0' || size < 512 || size > kMaxPackBytes) return false;
  if (!parseSha256Hex(fields[5].c_str(), pack.sha256)) return false;
  std::memcpy(pack.id, fields[0].data(), fields[0].size());
  pack.id[fields[0].size()] = '\0';
  std::memcpy(pack.family, fields[2].data(), fields[2].size());
  pack.family[fields[2].size()] = '\0';
  std::memcpy(pack.file, fields[3].data(), fields[3].size());
  pack.file[fields[3].size()] = '\0';
  pack.size = static_cast<uint64_t>(size);
  return true;
}

bool parseInstalled(const std::string& text, std::vector<InstalledPack>& out) {
  out.clear();
  bool header = false;
  size_t start = 0;
  while (start < text.size()) {
    size_t end = text.find('\n', start);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(start, end - start);
    start = end + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    if (!header) {
      if (line != "FEXTI1") return false;
      header = true;
      continue;
    }
    InstalledPack pack;
    if (!parseInstalledLine(line, pack)) return false;
    out.push_back(pack);
  }
  return header;
}

bool saveInstalled(const std::vector<InstalledPack>& packs) {
  std::string text = "FEXTI1\n";
  for (const auto& pack : packs) {
    char line[256];
    char sha[65];
    for (size_t i = 0; i < 32; ++i) std::snprintf(sha + i * 2, 3, "%02x", pack.sha256[i]);
    std::snprintf(line, sizeof(line), "%s\t%s\t%s\t%s\t%llu\t%s\n", pack.id, kindName(pack.kind), pack.family,
                  pack.file, static_cast<unsigned long long>(pack.size), sha);
    text += line;
  }
  return ensureStateDir() && writeTextFile(kStateFile, text);
}

bool recordInstalled(const Pack& pack) {
  std::vector<InstalledPack> installed;
  loadInstalled(installed);
  installed.erase(std::remove_if(installed.begin(), installed.end(),
                                 [&](const InstalledPack& entry) { return std::strcmp(entry.id, pack.id) == 0; }),
                  installed.end());
  InstalledPack entry;
  std::strncpy(entry.id, pack.id, sizeof(entry.id) - 1);
  std::strncpy(entry.family, pack.family, sizeof(entry.family) - 1);
  std::strncpy(entry.file, pack.file, sizeof(entry.file) - 1);
  entry.kind = pack.kind;
  entry.size = pack.size;
  std::memcpy(entry.sha256, pack.sha256, sizeof(entry.sha256));
  installed.push_back(entry);
  return saveInstalled(installed);
}

std::string familyDir(const std::string& family) {
  const char* root = SdCardFontRegistry::findFamilyRoot(family.c_str());
  if (root == nullptr) root = SdCardFontRegistry::defaultWriteRoot();
  return std::string(root) + "/" + family;
}

}  // namespace

const char* manifestUrl() {
  if (!g_manifestOverride.empty()) return g_manifestOverride.c_str();
  return kDefaultManifestUrl;
}

const std::string& lastDetail() { return g_lastDetail; }

void setManifestUrlOverride(const char* url) {
  g_manifestOverride = (url != nullptr) ? url : "";
  // A different manifest network is a different answer to "which route is fast", so the
  // remembered one is not just unhelpful here, it is wrong. route_memory::clear() drops
  // both the RAM record and the file.
  route_memory::clear();
}

namespace {
Failure classifyHttp(const HttpDownloader::DownloadError result, const bool timedOut) {
  switch (result) {
    case HttpDownloader::NO_WIFI:
      return Failure::NoWifi;
    case HttpDownloader::UNAUTHORIZED:
      return Failure::HttpStatus;
    case HttpDownloader::FILE_ERROR:
      return Failure::SdCard;
    case HttpDownloader::ABORTED:
      return Failure::Network;  // the caller reports a cancel separately
    case HttpDownloader::OK:
      return Failure::None;
    case HttpDownloader::HTTP_ERROR:
    default:
      return timedOut ? Failure::Timeout : Failure::Network;
  }
}
}  // namespace

bool fetchManifest(std::vector<Pack>& packs, bool& fromCache, std::string& error,
                   const ProgressCallback& progress, const bool* cancelFlag, Failure* failure) {
  packs.clear();
  fromCache = false;
  error.clear();
  g_lastDetail.clear();
  if (failure != nullptr) *failure = Failure::None;
  const char* url = manifestUrl();
  if (url == nullptr || *url == '\0') {
    error = "font extras manifest URL is not configured";
    if (failure != nullptr) *failure = Failure::Manifest;
    return false;
  }
  ensureStateDir();

  // The mirror list is CrossMuxEndpoints' own, read at each site rather than through a
  // private wrapper here: the array, its length and its shape are static_asserted there,
  // and a local alias was just a second place to be wrong.
  constexpr size_t mirrorCount = CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRROR_COUNT;
  const char* const* mirrors = CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS;
  std::vector<download_routes::Candidate> candidates;
  if (!g_manifestOverride.empty()) {
    candidates.push_back({"override", url, kManifestAttemptTimeoutMs});
  } else {
    candidates = download_routes::buildManifestShortlist(url, kRawManifestUrl, mirrors, mirrorCount,
                                                         kManifestAttemptTimeoutMs, 4);
  }

  const bool wifiReady = WiFi.status() == WL_CONNECTED;
  std::string networkText;
  bool networkOk = false;
  Failure networkFailure = wifiReady ? Failure::Network : Failure::NoWifi;
  if (!wifiReady) {
    // Never start TLS/DNS on a dead radio: lwIP asserts udp_new_ip_type when
    // SNTP's DNS callback runs without the TCPIP lock. The cache below still
    // gives the UI a usable list.
    LOG_INF("FEXT", "Wi-Fi is not connected; using the cached manifest");
  } else {
    TimeSyncPause timeSyncPause;
    for (const auto& candidate : candidates) {
      if (cancelFlag != nullptr && *cancelFlag) {
        error = "已取消";
        return false;
      }
      networkText.clear();
      LOG_INF("FEXT", "manifest attempt [%s]: %s", candidate.label.c_str(), candidate.url.c_str());
      const uint32_t attemptStarted = millis();
      // Stream into RAM instead of opening an SD file: the manifest is tiny and
      // this is the same fetchUrl path OTA uses on this low-internal-RAM board.
      HttpDownloader::DownloadError result = HttpDownloader::HTTP_ERROR;
      const bool ok = HttpDownloader::fetchUrl(
          candidate.url,
          [&networkText, progress, cancelFlag](const uint8_t* data, const size_t len) {
            if (cancelFlag != nullptr && *cancelFlag) return false;
            if (networkText.size() + len > kMaxManifestBytes) return false;
            networkText.append(reinterpret_cast<const char*>(data), len);
            if (progress) progress(networkText.size(), 0);
            return true;
          },
          "", "", {}, candidate.timeoutMs, cancelFlag, &result);
      const bool timedOut = millis() - attemptStarted >= static_cast<uint32_t>(candidate.timeoutMs) - 500;
      networkFailure = classifyHttp(result, timedOut);
      if (cancelFlag != nullptr && *cancelFlag) {
        error = "已取消";
        return false;
      }
      if (ok && !networkText.empty()) {
        // Report the route the manifest actually came in on -- and only when its answer
        // is evidence about routes. mirrorPrefixForUrl() returns "" for "not one of the
        // mirrors", which route_memory stores as its direct-GitHub token; that is right
        // for the `raw` candidate (raw.githubusercontent.com, genuinely GitHub direct)
        // and wrong for the Pages one, which says nothing about GitHub at all. Recording
        // Pages as "direct won" would make buildGithubShortlist put the 2026-12-03 table's
        // slowest host (1.3-7.7 KB/s) first for every later pack.
        const std::string prefix = download_routes::mirrorPrefixForUrl(candidate.url, mirrors, mirrorCount);
        if (!prefix.empty() || download_routes::isGithubHosted(candidate.url)) {
          route_memory::noteSuccess(prefix.c_str());
        }
        LOG_INF("FEXT", "manifest served by %s", candidate.label.c_str());
        networkOk = true;
        break;
      }
    }
  }

  std::string text;
  if (networkOk) {
    text = std::move(networkText);
    char parseError[96] = {};
    size_t count = 0;
    std::vector<Pack> parsed(kMaxPacks);
    if (!parseManifest(text.data(), text.size(), parsed.data(), kMaxPacks, count, parseError, sizeof(parseError))) {
      error = parseError;
      LOG_ERR("FEXT", "manifest rejected: %s", parseError);
      if (failure != nullptr) *failure = Failure::Manifest;
      return false;
    }
    packs.assign(parsed.begin(), parsed.begin() + static_cast<ptrdiff_t>(count));
    // Keep the last good manifest for offline listing/uninstall.
    if (writeTextFile(kManifestCache, text)) {
      LOG_INF("FEXT", "manifest cached: %zu packs", count);
    }
    return true;
  }

  if (!readTextFile(kManifestCache, text, kMaxManifestBytes + 1)) {
    error = "无法获取字体扩展清单";
    if (failure != nullptr) *failure = networkFailure;
    return false;
  }
  char parseError[96] = {};
  size_t count = 0;
  std::vector<Pack> parsed(kMaxPacks);
  if (!parseManifest(text.data(), text.size(), parsed.data(), kMaxPacks, count, parseError, sizeof(parseError))) {
    error = parseError;
    if (failure != nullptr) *failure = Failure::Manifest;
    return false;
  }
  packs.assign(parsed.begin(), parsed.begin() + static_cast<ptrdiff_t>(count));
  fromCache = true;
  // The list is usable, but the caller still learns that the network failed.
  if (failure != nullptr) *failure = networkFailure;
  LOG_INF("FEXT", "using cached manifest: %zu packs", count);
  return true;
}

bool loadCachedManifest(std::vector<Pack>& packs, std::string& error) {
  packs.clear();
  error.clear();
  std::string text;
  if (!readTextFile(kManifestCache, text, kMaxManifestBytes + 1)) {
    error = "没有已缓存的清单";
    return false;
  }
  char parseError[96] = {};
  size_t count = 0;
  std::vector<Pack> parsed(kMaxPacks);
  if (!parseManifest(text.data(), text.size(), parsed.data(), kMaxPacks, count, parseError, sizeof(parseError))) {
    error = parseError;
    return false;
  }
  packs.assign(parsed.begin(), parsed.begin() + static_cast<ptrdiff_t>(count));
  return true;
}

bool loadInstalled(std::vector<InstalledPack>& out) {
  out.clear();
  std::string text;
  if (!Storage.exists(kStateFile)) return true;
  if (!readTextFile(kStateFile, text, 8 * 1024)) {
    LOG_ERR("FEXT", "cannot read %s", kStateFile);
    return false;
  }
  if (!parseInstalled(text, out)) {
    // A power loss during saveInstalled can leave a truncated file. Treat it as
    // empty instead of blocking every install/read for the rest of the boot.
    LOG_ERR("FEXT", "installed state is corrupt; continuing with an empty set");
    out.clear();
  }
  return true;
}

std::string packPath(const Pack& pack) {
  if (pack.kind == Kind::Emoji) return kEmojiPath;
  char path[256] = {};
  FontInstaller::buildFontPath(pack.family, pack.file, path, sizeof(path));
  return path;
}

bool isInstalled(const Pack& pack) {
  std::vector<InstalledPack> installed;
  if (!loadInstalled(installed)) return false;
  for (const auto& entry : installed) {
    if (std::strcmp(entry.id, pack.id) != 0) continue;
    if (entry.size != pack.size || std::memcmp(entry.sha256, pack.sha256, sizeof(pack.sha256)) != 0) return false;
    const std::string path = packPath(pack);
    return fileSizeMatches(path.c_str(), pack.size);
  }
  return false;
}

bool installedFallbackFamilies(std::vector<std::string>& out) {
  out.clear();
  std::vector<InstalledPack> installed;
  if (!loadInstalled(installed)) return false;
  for (const auto& entry : installed) {
    if (entry.kind != Kind::Fallback) continue;
    if (out.size() >= kMaxSupplementFamilies) break;
    const Pack pack = [&] {
      Pack p;
      std::strncpy(p.id, entry.id, sizeof(p.id) - 1);
      std::strncpy(p.family, entry.family, sizeof(p.family) - 1);
      std::strncpy(p.file, entry.file, sizeof(p.file) - 1);
      p.kind = entry.kind;
      p.size = entry.size;
      std::memcpy(p.sha256, entry.sha256, sizeof(p.sha256));
      return p;
    }();
    if (fileSizeMatches(packPath(pack).c_str(), entry.size)) out.emplace_back(entry.family);
  }
  return true;
}

bool emojiInstalled() {
  std::vector<InstalledPack> installed;
  if (!loadInstalled(installed)) return false;
  for (const auto& entry : installed) {
    if (entry.kind != Kind::Emoji) continue;
    return fileSizeMatches(kEmojiPath, entry.size);
  }
  return false;
}

bool cjkFallbackInstalled() {
  // Ask the loader's own view rather than re-reading the state file, so "a pack
  // is installed" and "the loader will register it" cannot disagree (the loader
  // stops after kMaxSupplementFamilies, and the last entries would never load).
  std::vector<std::string> families;
  if (!installedFallbackFamilies(families)) return false;
  for (const auto& family : families) {
    for (const char* known : kCjkPackFamilies) {
      if (family == known) return true;
    }
  }
  return false;
}

// Remove the scratch names a previous attempt could have left behind. Two names,
// because 0.8.2 staged a pack download twice -- this module wrote `<name>.part`
// and then handed that path to a downloader that stages at `<dest>.part` itself --
// so a stale `<name>.part.part` on the card makes every later attempt fail at the
// same step, and FAT does not always let it be deleted.
void clearScratch(const std::string& temp, const size_t expectedSize) {
  // An incomplete part is kept: it is what lets the next attempt (or the next
  // candidate, or the next run after an outage) continue with Range instead of
  // re-downloading from zero -- measured 2026-12-08, a 50 s network drop threw
  // away 1.2 MB of a 10 MB pack. Only a file that already claims to be the
  // whole pack is dropped, because it can only fail verification anyway.
  if (Storage.exists(temp.c_str())) {
    HalFile have;
    size_t onCard = 0;
    if (Storage.openFileForRead("FEXT", temp, have)) {
      onCard = have.size();
      have.close();
    }
    if (onCard >= expectedSize && !Storage.remove(temp.c_str())) {
      LOG_ERR("FEXT", "stale scratch file could not be removed: %s", temp.c_str());
    }
  }
  const std::string legacy = temp + ".part";
  if (!Storage.exists(legacy.c_str())) return;
  if (Storage.remove(legacy.c_str())) {
    LOG_INF("FEXT", "removed the scratch file an older build left: %s", legacy.c_str());
  } else {
    LOG_ERR("FEXT", "could not remove %s left by an older build", legacy.c_str());
  }
}

// Free bytes on the card, or SIZE_MAX when the card cannot say. A full card and a
// refused rename need different words; collapsing them is what made the 0.8.2
// report undiagnosable.
size_t freeSpace() {
  uint64_t total = 0;
  uint64_t free = 0;
  if (!Storage.getSpace(total, free)) return SIZE_MAX;
  return static_cast<size_t>(free);
}

bool downloadAndInstall(const Pack& pack, const ProgressCallback& progress, const bool* cancelFlag,
                        std::string& error, Failure* failure) {
  error.clear();
  g_lastDetail.clear();
  if (failure != nullptr) *failure = Failure::None;
  if (!requireWifi(error)) {
    if (failure != nullptr) *failure = Failure::NoWifi;
    return false;
  }
  const size_t free = freeSpace();
  // 64 KiB of slack: the state file and its .tmp sibling have to fit as well.
  if (free != SIZE_MAX && free < pack.size + 64 * 1024) {
    error = "存储卡空间不足";
    g_lastDetail = "free " + std::to_string(free / 1024) + " KB, need " +
                   std::to_string(static_cast<size_t>(pack.size / 1024)) + " KB";
    LOG_ERR("FEXT", "%s: %s", pack.id, g_lastDetail.c_str());
    if (failure != nullptr) *failure = Failure::SdFull;
    return false;
  }
  TimeSyncPause timeSyncPause;
  if (!ensureStateDir()) {
    error = "无法创建字体扩展目录";
    g_lastDetail = std::string("cannot create ") + kStateDir;
    if (failure != nullptr) *failure = Failure::SdCard;
    return false;
  }
  const std::string target = packPath(pack);
  if (pack.kind == Kind::Fallback) {
    const std::string dir = familyDir(pack.family);
    if (!Storage.ensureDirectoryExists(dir.c_str())) {
      error = "无法创建字体目录";
      g_lastDetail = "cannot create " + dir;
      if (failure != nullptr) *failure = Failure::SdCard;
      return false;
    }
  }
  const std::string temp = target + ".part";
  clearScratch(temp, pack.size);

  // The mirror list is CrossMuxEndpoints' own (the array, its count and its shape are
  // static_asserted there). Reading it at each site replaces this file's private
  // `mirrorList()` wrapper, whose only content was the same two names -- the shape that
  // left src/pdf/PdfEngineUpdate.cpp holding a list that had gone stale.
  constexpr size_t mirrorCount = CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRROR_COUNT;
  const char* const* mirrors = CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS;
  // Which route to try first is route_memory's answer, not a string this file keeps.
  // The buffer keeps the sentinel untouched: "" means "no record" and route_memory's
  // direct-GitHub token is handed to buildGithubShortlist as it was stored, because
  // interpreting that token is the shortlist's job alone (DownloadRoutes.h:31).
  char remembered[route_memory::kMaxRouteBytes + 1] = {};
  route_memory::route(remembered, sizeof(remembered));
  // Only a route we actually tried may be charged with the failure. The probe can
  // pick a different mirror than the remembered one (measured 2026-12-04: e4p chose
  // github.tbap.top on an 82 ms connect while gh-proxy.org was remembered), and
  // charging the remembered route for someone else's failure forgets a good route.
  bool rememberedAttempted = false;
  // Six slots: three mirrors + R2 + direct + the advertised URL. Three was the
  // shape that left the second-best mirror out of the ladder entirely (2026-12-07,
  // see buildGithubShortlist).
  auto candidates = download_routes::buildGithubShortlist(pack.url, remembered, mirrors, mirrorCount, 6,
                                                          kPackAttemptTimeoutMs);
  if (candidates.empty()) candidates.push_back({"direct", pack.url, kPackAttemptTimeoutMs});
  if (pack.size >= kProbeMinBytes && candidates.size() > 1) {
    // Measure before committing. Walking the list in order means the first route
    // that answers wins no matter how slow it is, which is what made a 2.5 MB
    // pack take "a very long download" and then fail. Small packs skip this:
    // three TLS handshakes cost more than the file.
    // R2 is excluded from the ranking rather than judged by it: it answers a TCP
    // connect in ~200 ms and would win, while the same object measured 0-2 KB per
    // 13-15 s from this device (2026-12-04). It keeps its place just before GitHub
    // direct as a fallback, and the probe only orders the routes that actually move
    // bytes.
    std::vector<download_routes::Candidate> probeList;
    std::vector<download_routes::Candidate> r2Entries;
    for (const auto& candidate : candidates) {
      (candidate.label == "r2" ? r2Entries : probeList).push_back(candidate);
    }
    if (probeList.size() > 1) {
      const std::string chosen =
          download_probe::selectUrl(probeList, pack.url, kProbeSampleBytes, kProbeTimeoutMs, "FEXT", cancelFlag);
      for (size_t i = 0; i < probeList.size(); ++i) {
        if (probeList[i].url != chosen || probeList[i].label == "github") continue;
        // GitHub direct keeps its place at the end even when it wins the RTT probe:
        // measured 1.3-8.8 KB/s on this network, so promoting it trades a healthy
        // mirror for the slowest host (the 2026-12-03 ordering rule).
        std::rotate(probeList.begin(), probeList.begin() + static_cast<ptrdiff_t>(i),
                    probeList.begin() + static_cast<ptrdiff_t>(i) + 1);
        break;
      }
    }
    // R2 is a last-resort entry: it measured 0-2 KB per 13-15 s from this device, so
    // it must never be promoted ahead of a route that moves bytes.
    probeList.insert(probeList.end(), r2Entries.begin(), r2Entries.end());
    candidates = std::move(probeList);
  }

  // One TLS connection, owned by this run (network/DownloadSession.h). Before it, every
  // attempt built its own client through freeink::fetchResumable, so a pack whose body
  // was resumed, and a run that then walked two more mirrors, paid a 4-11 s handshake for
  // each. The reuse rules are not relaxed here: Session::fetch drops the socket the
  // moment an answer is not provably whole, which is SecureHttpClient's own
  // "reuse only a provably clean connection" condition.
  const std::string userAgent = netdl::deviceUserAgent();
  netdl::Request runRequest;
  runRequest.userAgent = userAgent;
  runRequest.timeoutMs = kPackAttemptTimeoutMs;
  // The caller's flag goes *into* the connection, not only between attempts: Request's
  // cancelFlag is polled during DNS/TCP/TLS and on every body chunk, which is what makes
  // Cancel a cancel (AGENTS networking rule 5). downloadToFile() re-adopts it per call.
  runRequest.cancelFlag = cancelFlag;
  netdl::Session session(std::move(runRequest));

  // The facts behind "is this pack worth more than one connection", read once for the
  // run. netdl::planTransfer() owns the decision and downloadSegmented() re-reads the
  // same facts at its own moment, so this copy only picks the entry point.
  // hasMemoryForTls() is asked once rather than per candidate: the activity ran the
  // identical preflight before starting this task, and a refusal logs an error line.
  netdl::Capability caps = netdl::currentCapability();
  caps.memoryOk = HttpDownloader::hasMemoryForTls();
  netdl::Limits limits;  // the shipped policy defaults; a call site must not tune them

  bool downloaded = false;
  // A route that answers a bounded Range with a whole body cannot be cut into segments.
  // Learned per attempt from the engine's own report, and kept for the rest of the run on
  // purpose: paying four legs and four handshakes to re-learn it on the next mirror costs
  // the whole body, while losing parallelism there costs seconds.
  bool routeRefusesRange = false;
  bool networkGone = false;
  uint32_t attemptHandshakes = 0;
  unsigned attemptLegs = 1;
  Failure networkFailure = Failure::Download;
  for (const auto& candidate : candidates) {
    // Cancel is checked here as well as inside the transfer: the probe above can run for
    // kRouteProbeBudgetMs without looking at the flag, and a user who pressed Cancel then
    // should not first pay for another whole attempt.
    if (cancelFlag != nullptr && *cancelFlag) {
      session.close();
      error = "已取消";
      if (failure != nullptr) *failure = Failure::Network;
      return false;
    }
    LOG_INF("FEXT", "download %s [%s]: %s", pack.id, candidate.label.c_str(), candidate.url.c_str());
    if (remembered[0] != '\0') {
      const std::string candidateRoute =
          download_routes::mirrorPrefixForUrl(candidate.url, mirrors, mirrorCount);
      const bool sameAsRemembered =
          candidateRoute == remembered ||
          (candidateRoute.empty() &&
           download_routes::isGithubHosted(download_routes::stripMirrorPrefix(candidate.url, mirrors, mirrorCount)) &&
           std::strcmp(remembered, route_memory::kDirectRoute) == 0);
      if (sameAsRemembered) rememberedAttempted = true;
    }
    const uint32_t attemptStarted = millis();
    HttpDownloader::DownloadError result = HttpDownloader::OK;
    // What this run already holds. The sequential path resumes from here, so a
    // candidate that dies mid-body (or a run that died and is retried) costs a
    // Range request instead of the whole file; a file that already claims the
    // whole size is deleted because it can only be a failed verification.
    uint64_t resumeFrom = 0;
    {
      HalFile have;
      if (Storage.openFileForRead("FEXT", temp, have)) {
        resumeFrom = have.size();
        have.close();
      }
    }
    if (resumeFrom >= pack.size) {
      Storage.remove(temp.c_str());
      resumeFrom = 0;
    }
    const netdl::Plan plan = netdl::planTransfer(pack.size, caps, limits, routeRefusesRange);
    if (plan.parallel) {
      // The legs each need a socket, so the run's own connection goes down first rather
      // than spending one of CONFIG_LWIP_MAX_SOCKETS's slots on an idle client.
      // downloadSegmented() owns the legs' sessions and closes them on every path,
      // including the range-rejected restart onto one connection.
      session.close();
      netdl::SegmentedOptions options;
      options.request.userAgent = userAgent;
      options.request.timeoutMs = candidate.timeoutMs;
      options.request.cancelFlag = cancelFlag;
      options.limits = limits;
      // Honoured per leg *and* by the join loop, which stops asking the legs to continue
      // as soon as it is set. The legs are joined, never killed, so no socket or SD handle
      // is left owned by nobody.
      options.cancelFlag = cancelFlag;
      options.logTag = "FEXT";
      options.progress = [progress](const uint64_t done, const uint64_t total) {
        if (progress != nullptr) progress(static_cast<size_t>(done), static_cast<size_t>(total));
      };
      const netdl::SegmentedReport report = netdl::downloadSegmented(candidate.url, temp, pack.size, options);
      routeRefusesRange = report.rangeRejected;
      attemptHandshakes = report.handshakes;
      attemptLegs = report.started;
      result = HttpDownloader::fromOutcome(report.outcome);
    } else {
      // CallerOwned: `temp` is already this module's scratch name, and it is verified
      // before it is published. Letting the downloader stage it a second time added a
      // rename whose failure looked like a dead card. `&session` is the point of the
      // exercise: the transfer then runs over this run's connection (netdl::fetchToFile
      // inside downloadToFile) instead of a client built for the occasion.
      result = HttpDownloader::downloadToFile(candidate.url, temp, progress, cancelFlag, "", "", {}, false,
                                              candidate.timeoutMs, HttpDownloader::Staging::CallerOwned, &session,
                                              resumeFrom);
      attemptHandshakes = session.handshakes();
      attemptLegs = 1;
    }
    // Read before close(): the verdict is the session's, and close() does not reset it, so
    // this is the only point where it can still be attributed to the route that earned it.
    const bool sawIgnoredRange = session.rangeIgnored();
    if (result == HttpDownloader::OK) {
      // R2 has no prefix in the mirror list, so mirrorPrefixForUrl maps it to ""
      // and noteSuccess would record it as "direct GitHub won" -- the one token
      // that puts the origin ahead of every mirror on the next run.
      if (candidate.label != "r2") {
        route_memory::noteSuccess(download_routes::mirrorPrefixForUrl(candidate.url, mirrors, mirrorCount).c_str());
      }
      LOG_INF("FEXT", "pack body complete via %s: %u legs, %u handshakes, %llu bytes", candidate.label.c_str(),
              attemptLegs, static_cast<unsigned>(attemptHandshakes), static_cast<unsigned long long>(pack.size));
      // The socket goes down before the card work. The sha256 pass reads the whole pack
      // back and the rename follows; neither needs a TLS session, and holding one open
      // across a multi-second SD read buys nothing but a socket the next attempt cannot
      // prove is clean. The destructor would do this at scope exit; saying it here is what
      // keeps the claim checkable instead of relying on which return path runs.
      session.close();
      downloaded = true;
      break;
    }
    // Keep the bytes when they are still trustworthy. A transport failure (mapped
// to HTTP_ERROR) leaves a file whose length is exactly what was written, so the
// next candidate can continue from it; a storage failure means a write may have
// stopped halfway and the length no longer describes the content, so that part
// is removed instead of trusted.
    const bool keepPartial = result == HttpDownloader::HTTP_ERROR || result == HttpDownloader::TIMEOUT ||
                             result == HttpDownloader::NO_WIFI || result == HttpDownloader::UNAUTHORIZED;
    if (!keepPartial && !Storage.remove(temp.c_str())) {
      g_lastDetail = "could not remove " + temp;
    }
    // A route that just failed must not be the connection the next route inherits.
    session.close();
    if (result == HttpDownloader::ABORTED) {
      error = "已取消";
      if (failure != nullptr) *failure = Failure::Network;
      return false;
    }
    if (result == HttpDownloader::NO_WIFI) {
      // Every host timed out: the link itself is down, so the remaining
      // candidates would only re-wait the same 90 s each. Report it as a
      // network failure (not a route failure -- the route was never at fault)
      // and keep the partial for a Range resume when the user retries.
      LOG_ERR("FEXT", "network went away mid-download; stopping the route ladder at %s",
              candidate.label.c_str());
      networkGone = true;
      session.close();
      break;
    }
    const bool timedOut = millis() - attemptStarted >= static_cast<uint32_t>(candidate.timeoutMs) - 500;
    networkFailure = classifyHttp(result, timedOut);
    if (networkFailure == Failure::Network || networkFailure == Failure::Download) networkFailure = Failure::Download;
    // Name the four causes apart in the one channel the error card shows, because
    // DownloadError has a single value for "the transfer did not produce a file". A served
    // status survives on the session path too (downloadToFile records the session's own),
    // so a 404 stays a 404, a body that stopped early says "no response" with its leg
    // count, a route that will not honour Range says so, and the checksum mismatch is still
    // reported by the verifier below as Failure::Verify. The segmented engine keeps no HTTP
    // status in its report, so reading HttpDownloader::lastStatus() there would show the
    // *previous* candidate's answer as this one's cause -- which is exactly the kind of
    // plausible wrong reason this file was rewritten to stop producing.
    const int servedStatus = plan.parallel ? 0 : HttpDownloader::lastStatus();
    g_lastDetail = std::string(candidate.label) + ": " +
                   (servedStatus != 0 ? "status " + std::to_string(servedStatus)
                                      : (plan.parallel ? "segmented run short" : "no response")) +
                   ", legs " + std::to_string(attemptLegs) +
                   (routeRefusesRange || sawIgnoredRange ? ", range ignored" : "");
  }
  if (!downloaded) {
    if (networkGone) {
      // Not the route's fault: leave route_memory alone, keep the .part, and say
      // what actually happened so the card can offer "retry" instead of "failed".
      error = "网络不可用";
      if (failure != nullptr) *failure = Failure::NoWifi;
      return false;
    }
    // The remembered route is charged once per failed pack, not once per candidate: a
    // candidate that was never the remembered one has no claim on its failure count, and a
    // run that recovered on a later route already rewrote the record through
    // noteSuccess(). Two of these and route_memory stops trusting the route.
    if (rememberedAttempted) {
      route_memory::noteFailure();
    } else if (remembered[0] != '\0') {
      LOG_INF("FEXT", "route memory kept: the remembered route was never attempted");
    }
    error = "下载失败";
    if (failure != nullptr) *failure = networkFailure;
    return false;
  }

  HalFile file;
  if (!Storage.openFileForRead("FEXT", temp, file)) {
    error = "无法读取下载文件";
    g_lastDetail = "cannot read back " + temp;
    Storage.remove(temp.c_str());
    if (failure != nullptr) *failure = Failure::SdCard;
    return false;
  }
  const size_t actualSize = file.size();
  file.close();
  if (actualSize != pack.size) {
    LOG_ERR("FEXT", "size mismatch for %s: got %u expected %llu", pack.id, static_cast<unsigned>(actualSize),
            static_cast<unsigned long long>(pack.size));
    error = "文件大小不符";
    g_lastDetail = "size " + std::to_string(static_cast<unsigned long long>(actualSize)) + " of " +
                   std::to_string(pack.size);
    Storage.remove(temp.c_str());
    if (failure != nullptr) *failure = Failure::Verify;
    return false;
  }
  uint8_t actualSha[32] = {};
  if (!sha256File(temp.c_str(), actualSha) ||
      std::memcmp(actualSha, pack.sha256, sizeof(actualSha)) != 0) {
    LOG_ERR("FEXT", "sha256 mismatch for %s", pack.id);
    error = "校验失败";
    g_lastDetail = "sha256 mismatch: " + temp;
    Storage.remove(temp.c_str());
    if (failure != nullptr) *failure = Failure::Verify;
    return false;
  }
  if (!sfntMagicValid(temp.c_str())) {
    LOG_ERR("FEXT", "not an sfnt font: %s", pack.file);
    error = "不是有效的字体文件";
    g_lastDetail = std::string("not sfnt: ") + temp;
    Storage.remove(temp.c_str());
    if (failure != nullptr) *failure = Failure::Verify;
    return false;
  }
  const auto outcome = file_publish::replace("FEXT", temp, target);
  if (!file_publish::succeeded(outcome)) {
    error = "无法安装字体文件";
    g_lastDetail = std::string(file_publish::name(outcome)) + ": " + target;
    Storage.remove(temp.c_str());
    if (failure != nullptr) *failure = Failure::SdCard;
    return false;
  }
  if (outcome == file_publish::Outcome::CopiedOver) {
    // Not an error, but worth a line: it says this card refuses rename-over-existing,
    // which is the fact that made the old code report a storage failure here.
    LOG_INF("FEXT", "installed %s by overwriting the previous face in place", pack.id);
  }

  if (!recordInstalled(pack)) {
    error = "无法保存安装状态";
    if (g_lastDetail.empty()) g_lastDetail = "cannot save " + std::string(kStateFile);
    if (failure != nullptr) *failure = Failure::SdCard;
    return false;
  }
  LOG_INF("FEXT", "installed %s (%s, %llu bytes)", pack.id, pack.kind == Kind::Emoji ? "emoji" : "fallback",
          static_cast<unsigned long long>(pack.size));
  return true;
}

bool removePack(const Pack& pack, std::string& error) {
  error.clear();
  const std::string target = packPath(pack);
  Storage.remove(target.c_str());
  if (pack.kind == Kind::Fallback) {
    // Dedicated family directory. Only remove it when empty: rmdir() is the
    // non-recursive form, so a user file in the same directory is never
    // destroyed by an uninstall.
    Storage.rmdir(familyDir(pack.family).c_str());
  }
  std::vector<InstalledPack> installed;
  loadInstalled(installed);
  installed.erase(std::remove_if(installed.begin(), installed.end(),
                                 [&](const InstalledPack& entry) { return std::strcmp(entry.id, pack.id) == 0; }),
                  installed.end());
  if (!saveInstalled(installed)) {
    error = "无法更新安装状态";
    return false;
  }
  return true;
}

bool installLocalFile(const char* id, const char* kindNameText, const char* family, const char* sourcePath,
                      std::string& error) {
  error.clear();
  Kind kind;
  if (!parseKind(kindNameText, kind)) {
    error = "invalid kind";
    return false;
  }
  if (!isValidId(id)) {
    error = "invalid id";
    return false;
  }
  if (sourcePath == nullptr || sourcePath[0] == '\0') {
    error = "missing source";
    return false;
  }
  const char* slash = std::strrchr(sourcePath, '/');
  const char* file = slash != nullptr ? slash + 1 : sourcePath;
  if (!isValidFileName(file)) {
    error = "invalid font filename";
    return false;
  }
  if (kind == Kind::Fallback && !isValidFamily(family)) {
    error = "invalid family";
    return false;
  }
  if (kind == Kind::Emoji && (family == nullptr || std::strcmp(family, "-") != 0)) {
    error = "emoji family must be '-'";
    return false;
  }
  HalFile source;
  if (!Storage.openFileForRead("FEXT", sourcePath, source)) {
    error = "cannot open source font";
    return false;
  }
  const size_t size = source.size();
  source.close();
  if (size < 512 || size > kMaxPackBytes) {
    error = "source size out of range";
    return false;
  }
  if (!sfntMagicValid(sourcePath)) {
    error = "source is not an sfnt";
    return false;
  }

  Pack pack;
  std::strncpy(pack.id, id, sizeof(pack.id) - 1);
  std::strncpy(pack.family, family != nullptr ? family : "-", sizeof(pack.family) - 1);
  std::strncpy(pack.file, file, sizeof(pack.file) - 1);
  std::strncpy(pack.name, id, sizeof(pack.name) - 1);
  pack.kind = kind;
  pack.size = size;
  if (!sha256File(sourcePath, pack.sha256)) {
    error = "cannot hash source";
    return false;
  }

  if (!ensureStateDir()) {
    error = "cannot create state dir";
    return false;
  }
  if (kind == Kind::Fallback && !Storage.ensureDirectoryExists(familyDir(pack.family).c_str())) {
    error = "cannot create font dir";
    return false;
  }
  const std::string target = packPath(pack);
  const std::string temp = target + ".part";
  Storage.remove(temp.c_str());
  HalFile in;
  HalFile out;
  if (!Storage.openFileForRead("FEXT", sourcePath, in) || !Storage.openFileForWrite("FEXT", temp, out)) {
    Storage.remove(temp.c_str());
    error = "cannot copy source";
    return false;
  }
  uint8_t buffer[4096];
  bool ok = true;
  for (;;) {
    const int read = in.read(buffer, sizeof(buffer));
    if (read < 0) {
      ok = false;
      break;
    }
    if (read == 0) break;
    if (out.write(buffer, static_cast<size_t>(read)) != static_cast<size_t>(read)) {
      ok = false;
      break;
    }
  }
  in.close();
  out.close();
  if (!ok || !Storage.replaceFile(temp.c_str(), target.c_str())) {
    Storage.remove(temp.c_str());
    error = "cannot install local font";
    return false;
  }
  if (!recordInstalled(pack)) {
    error = "cannot save install state";
    return false;
  }
  LOG_INF("FEXT", "local install %s (%s, %u bytes) -> %s", pack.id, kindName(pack.kind),
          static_cast<unsigned>(pack.size), target.c_str());
  return true;
}

bool removeById(const char* id, std::string& error) {
  error.clear();
  if (id == nullptr || id[0] == '\0') {
    error = "missing id";
    return false;
  }
  std::vector<InstalledPack> installed;
  if (!loadInstalled(installed)) {
    error = "installed state unreadable";
    return false;
  }
  for (const auto& entry : installed) {
    if (std::strcmp(entry.id, id) != 0) continue;
    Pack pack;
    std::strncpy(pack.id, entry.id, sizeof(pack.id) - 1);
    std::strncpy(pack.family, entry.family, sizeof(pack.family) - 1);
    std::strncpy(pack.file, entry.file, sizeof(pack.file) - 1);
    pack.kind = entry.kind;
    pack.size = entry.size;
    std::memcpy(pack.sha256, entry.sha256, sizeof(pack.sha256));
    return removePack(pack, error);
  }
  error = "unknown pack id";
  return false;
}

std::string formatSize(const uint64_t bytes) {
  char buffer[32];
  if (bytes >= 1024 * 1024) {
    std::snprintf(buffer, sizeof(buffer), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else if (bytes >= 1024) {
    std::snprintf(buffer, sizeof(buffer), "%.0f KB", static_cast<double>(bytes) / 1024.0);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%llu B", static_cast<unsigned long long>(bytes));
  }
  return buffer;
}

bool debugCheck(std::vector<Pack>& packs, bool& fromCache, std::string& error) {
  return fetchManifest(packs, fromCache, error);
}

bool debugInstallById(const char* id, std::string& error) {
  std::vector<Pack> packs;
  bool fromCache = false;
  if (!fetchManifest(packs, fromCache, error)) return false;
  for (const auto& pack : packs) {
    if (std::strcmp(pack.id, id) == 0) {
      return downloadAndInstall(pack, nullptr, nullptr, error);
    }
  }
  error = "unknown pack id";
  return false;
}

void debugPrintStatus() {
  std::vector<InstalledPack> installed;
  if (!loadInstalled(installed)) {
    LOG_ERR("FEXT", "installed state unreadable");
    return;
  }
  LOG_INF("FEXT", "installed packs: %zu (manifest=%s)", installed.size(), manifestUrl());
  for (const auto& entry : installed) {
    const std::string path = packPath([&] {
      Pack p;
      std::strncpy(p.id, entry.id, sizeof(p.id) - 1);
      std::strncpy(p.family, entry.family, sizeof(p.family) - 1);
      std::strncpy(p.file, entry.file, sizeof(p.file) - 1);
      p.kind = entry.kind;
      return p;
    }());
    LOG_INF("FEXT", "  %s kind=%s family=%s file=%s size=%llu present=%d", entry.id, kindName(entry.kind),
            entry.family, entry.file, static_cast<unsigned long long>(entry.size),
            Storage.exists(path.c_str()) ? 1 : 0);
  }
}

}  // namespace font_extras
