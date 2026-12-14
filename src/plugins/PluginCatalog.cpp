#include "PluginCatalog.h"

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <ArduinoJson.h>

#include "HalStorage.h"
#include "Logging.h"
#include "PluginHash.h"
#include "PluginManager.h"
#include "cpyos_plugin_api.h"
#include "network/AssetDownload.h"
#include "network/HttpDownloader.h"
#include "util/FilePublish.h"

namespace native_plugins {
namespace {
std::string g_catalogOverride;

bool installFile(const std::string& temp, const std::string& target) {
  // One owner for "put this verified file where an old one already sits": the
  // rename, the remove-then-rename and the in-place overwrite all live in
  // file_publish, and the outcome is logged by name instead of returning a bare
  // false that the caller can only report as "install failed".
  return file_publish::succeeded(file_publish::replace("PLUG", temp, target));
}

// Put a backed-up file back where the canonical one belongs. A failed restore
// is logged and left alone; the package then fails validation visibly rather
// than silently installing something half-written.
void restoreFrom(const std::string& backup, const std::string& target) {
  if (!Storage.exists(backup.c_str())) return;
  Storage.remove(target.c_str());
  if (!file_publish::succeeded(file_publish::replace("PLUG", backup, target))) {
    LOG_ERR("PLUG", "cannot restore %s from %s", target.c_str(), backup.c_str());
  }
}

bool writeTextFile(const char* path, const char* data, size_t length) {
  HalFile file;
  if (!Storage.openFileForWrite("PLUG", path, file)) return false;
  const size_t written = file.write(reinterpret_cast<const uint8_t*>(data), length);
  file.close();
  return written == length;
}

bool writeManifest(const std::string& dir, const CatalogEntry& entry) {
  JsonDocument doc;
  doc["id"] = entry.id;
  doc["name"] = entry.name;
  doc["version"] = entry.version;
  doc["api"] = entry.api;
  doc["arch"] = entry.arch;
  doc["entry"] = "app_main";
  doc["elf"] = kDefaultElfName;
  doc["description"] = entry.description;
  doc["sha256"] = entry.sha256;
  if (entry.api >= 2 || entry.kind == "converter") {
    doc["kind"] = entry.kind;
    doc["output"] = entry.output;
    JsonArray extensions = doc["input_extensions"].to<JsonArray>();
    for (const std::string& extension : entry.inputExtensions) extensions.add(extension);
    JsonArray requiresArray = doc["requires"].to<JsonArray>();
    for (const std::string& capability : entry.requiresCaps) requiresArray.add(capability);
  }
  std::string json;
  serializeJson(doc, json);
  const std::string temp = dir + "/manifest.part";
  if (!writeTextFile(temp.c_str(), json.data(), json.size())) return false;
  return installFile(temp, dir + "/" + kManifestName);
}

}  // namespace

// Rolling asset-only release (tag `plugin-catalog`), not the Pages tree.
// `site/plugins/**` is deliberately excluded from the release-tree sync, so the
// Pages URL stayed 404 after the builds began shipping the plugin runtime. The
// tag is re-uploaded in place when packages change; a card-side
// `/.crosspoint/plugins/catalog.txt` still overrides this path.
constexpr const char* kDefaultCatalogUrl =
    "https://github.com/Yana-Hangabina/cpyos/releases/download/plugin-catalog/manifest-v1.txt";

const char* catalogUrl() {
  if (!g_catalogOverride.empty()) return g_catalogOverride.c_str();
#if defined(CPYOS_PLUGIN_CATALOG_URL)
  return CPYOS_PLUGIN_CATALOG_URL;
#else
  return kDefaultCatalogUrl;
#endif
}

std::string catalogBaseUrl() {
  const std::string url = catalogUrl();
  const size_t slash = url.rfind('/');
  return slash == std::string::npos ? std::string() : url.substr(0, slash + 1);
}

void setCatalogUrlOverride(const char* url) {
  g_catalogOverride = url != nullptr ? url : "";
}

bool loadLocalCatalog(std::vector<CatalogEntry>& out, std::string& error) {
  out.clear();
  error.clear();
  std::string text;
  if (!Storage.exists(kLocalCatalogPath)) return false;
  if (!Storage.readFileToString("PLUG", kLocalCatalogPath, kCatalogCap + 1, text)) return false;
  return parseCatalog(text.data(), text.size(), out, error);
}

bool loadCachedCatalog(std::vector<CatalogEntry>& out, std::string& error) {
  out.clear();
  error.clear();
  std::string text;
  if (!Storage.exists(kCatalogCachePath)) return false;
  if (!Storage.readFileToString("PLUG", kCatalogCachePath, kCatalogCap + 1, text)) return false;
  return parseCatalog(text.data(), text.size(), out, error, catalogBaseUrl().c_str());
}

bool saveCatalogCache(const char* text, const size_t length) {
  const std::string temp = std::string(kCatalogCachePath) + ".part";
  if (!writeTextFile(temp.c_str(), text, length)) return false;
  return file_publish::succeeded(file_publish::replace("PLUG", temp, kCatalogCachePath));
}

bool installCatalogEntry(const CatalogEntry& entry, const CatalogProgress& progress, const bool* cancelFlag,
                         std::string& error) {
  error.clear();
  if (!isSafePluginId(entry.id) || entry.url.empty() || entry.sha256.size() != 64) {
    error = "invalid catalog entry";
    return false;
  }
  const std::string dir = std::string(kPluginRoot) + "/" + entry.id;
  if (!Storage.ensureDirectoryExists(kPluginRoot) || !Storage.ensureDirectoryExists(dir.c_str())) {
    error = "cannot create plugin directory";
    return false;
  }
  const std::string temp = dir + "/plugin.part";
  Storage.remove(temp.c_str());
  const std::string localSource = entry.url.rfind("file://", 0) == 0 ? entry.url.substr(7) : entry.url;
  if (!localSource.empty() && localSource[0] == '/') {
    HalFile source = Storage.open(localSource.c_str(), O_RDONLY);
    HalFile target;
    if (!source.isOpen() || !Storage.openFileForWrite("PLUG", temp.c_str(), target)) {
      error = "cannot open local package";
      return false;
    }
    uint8_t buffer[512];
    size_t copied = 0;
    bool ok = true;
    for (;;) {
      if (cancelFlag != nullptr && *cancelFlag) {
        ok = false;
        error = "download cancelled";
        break;
      }
      const int read = source.read(buffer, sizeof(buffer));
      if (read < 0) {
        ok = false;
        break;
      }
      if (read == 0) break;
      if (target.write(buffer, static_cast<size_t>(read)) != static_cast<size_t>(read)) {
        ok = false;
        break;
      }
      copied += static_cast<size_t>(read);
      if (progress) progress(copied, entry.size);
    }
    source.close();
    target.close();
    if (!ok) {
      Storage.remove(temp.c_str());
      error = "cannot copy local package";
      return false;
    }
  } else {
    // `temp` is this module's own scratch name, verified before installFile
    // publishes it. netdl::downloadAsset is the shared policy every
    // GitHub-hosted asset now uses: mirror ladder, measured route pick, one
    // session, Range resume across candidates (2026-12-08 hardware round).
    netdl::AssetRequest request;
    request.logTag = "PLUG";
    request.expectedSize = entry.size;
    request.progress = progress;
    request.cancelFlag = cancelFlag;
    request.timeoutMs = 20000;
    const netdl::AssetResult result = netdl::downloadAsset(entry.url, temp, request);
    if (result.outcome != HttpDownloader::OK) {
      Storage.remove(temp.c_str());
      error = result.outcome == HttpDownloader::ABORTED ? "download cancelled" : "download failed";
      return false;
    }
  }
  size_t actualSize = 0;
  {
    HalFile file = Storage.open(temp.c_str(), O_RDONLY);
    if (!file.isOpen()) {
      Storage.remove(temp.c_str());
      error = "cannot read downloaded package";
      return false;
    }
    actualSize = file.fileSize();
    file.close();
  }
  if (actualSize != entry.size) {
    Storage.remove(temp.c_str());
    error = "downloaded size mismatch";
    return false;
  }
  const std::string actualSha = sha256FileHex(temp.c_str());
  if (actualSha.empty() || actualSha != entry.sha256) {
    Storage.remove(temp.c_str());
    // An unreadable temp file and a swapped payload are different failures; only
    // the second one is worth saying "mismatch" about.
    error = actualSha.empty() ? "cannot read downloaded package" : "downloaded sha256 mismatch";
    return false;
  }
  size_t validatedSize = 0;
  if (!validateElfFile(temp.c_str(), validatedSize, error)) {
    Storage.remove(temp.c_str());
    return false;
  }
  // From here on the canonical files change. Anything below that fails must put
  // the previous package back: a card-full manifest write or a rejected upgrade
  // must not cost the user a working converter.
  invalidateScanCache();
  const std::string elfTarget = dir + "/" + kDefaultElfName;
  const std::string manifestTarget = dir + "/" + kManifestName;
  const std::string elfBackup = dir + "/plugin.elf.bak";
  const std::string manifestBackup = dir + "/manifest.json.bak";
  const bool hadElf = Storage.exists(elfTarget.c_str());
  const bool hadManifest = Storage.exists(manifestTarget.c_str());
  Storage.remove(elfBackup.c_str());
  Storage.remove(manifestBackup.c_str());
  const bool backedUp =
      (!hadElf || file_publish::succeeded(file_publish::replace("PLUG", elfTarget, elfBackup))) &&
      (!hadManifest || file_publish::succeeded(file_publish::replace("PLUG", manifestTarget, manifestBackup)));
  if (!backedUp) {
    restoreFrom(elfBackup, elfTarget);
    restoreFrom(manifestBackup, manifestTarget);
    Storage.remove(temp.c_str());
    error = "cannot back up the installed package";
    return false;
  }
  if (!installFile(temp, elfTarget)) {
    restoreFrom(elfBackup, elfTarget);
    restoreFrom(manifestBackup, manifestTarget);
    Storage.remove(temp.c_str());
    error = "cannot install plugin.elf";
    return false;
  }
  if (!writeManifest(dir, entry)) {
    Storage.remove(elfTarget.c_str());
    restoreFrom(elfBackup, elfTarget);
    restoreFrom(manifestBackup, manifestTarget);
    error = "cannot write manifest.json";
    return false;
  }
  PluginInfo info;
  if (!loadPlugin(entry.id, info)) {
    error = info.error.empty() ? "installed package failed validation" : info.error;
    Storage.remove(elfTarget.c_str());
    Storage.remove(manifestTarget.c_str());
    if (hadElf || hadManifest) {
      restoreFrom(elfBackup, elfTarget);
      restoreFrom(manifestBackup, manifestTarget);
    } else {
      Storage.removeDir(dir.c_str());
    }
    return false;
  }
  Storage.remove(elfBackup.c_str());
  Storage.remove(manifestBackup.c_str());
  LOG_INF("PLUG", "installed %s %s (%u bytes)", entry.id.c_str(), entry.version.c_str(),
          static_cast<unsigned>(actualSize));
  return true;
}

}  // namespace native_plugins

#endif  // CROSSPOINT_PLUGIN_RUNTIME
