#include "PluginManager.h"

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <ArduinoJson.h>
#include <Logging.h>

#include <algorithm>
#include <cstring>
#include <string_view>
#include <vector>

#include "HalStorage.h"
#include "PluginHash.h"
#include "cpyos_plugin_api.h"

namespace native_plugins {
namespace {

constexpr uint8_t kElfMagic[4] = {0x7F, 'E', 'L', 'F'};
constexpr uint16_t kMachineRiscV = 243;
constexpr uint16_t kMachineXtensa = 94;

// Extensions the firmware already renders. A converter must never claim one:
// it would shadow the native reader or create a conversion loop.
constexpr std::string_view kNativeExtensions[] = {
    ".epub", ".pdf", ".txt", ".md", ".xtc", ".xtch", ".cbz", ".png",
    ".jpg",  ".jpeg", ".bmp", ".gif", ".wav", ".mp3", ".opus", ".ogg", ".bin",
    ".json", ".css",  ".html", ".xml", ".zip",
};

bool isSimpleFileName(const std::string& name) {
  if (name.empty() || name.size() > 64) return false;
  if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos) return false;
  if (name == "." || name == "..") return false;
  return true;
}

}  // namespace

std::string toLower(std::string_view value) {
  std::string out;
  out.reserve(value.size());
  for (const char c : value) {
    out.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
  }
  return out;
}

bool isNativeBookExtension(std::string_view extension) {
  const std::string lower = toLower(extension);
  for (const std::string_view native : kNativeExtensions) {
    if (lower == native) return true;
  }
  return false;
}

namespace {
struct CatalogFormat {
  std::string_view extension;
  const char* label;
};
// Mirrors the published catalog's converter rows. Kept here (not fetched) so
// the file browser can list a book before any network or card catalog exists.
constexpr CatalogFormat kCatalogFormats[] = {
    {".fb2", "FB2"}, {".mobi", "MOBI"}, {".azw", "MOBI"}, {".prc", "MOBI"}, {".azw3", "AZW3"},
};
}  // namespace

bool isCatalogConverterExtension(std::string_view extension) {
  return catalogFormatLabel(extension) != nullptr;
}

const char* catalogFormatLabel(std::string_view extension) {
  const std::string lower = toLower(extension);
  for (const CatalogFormat& format : kCatalogFormats) {
    if (lower == format.extension) return format.label;
  }
  return nullptr;
}

bool supportsExtension(const PluginInfo& info, std::string_view extension) {
  if (info.kind != PluginInfo::Kind::Converter || !info.error.empty()) return false;
  const std::string lower = toLower(extension);
  for (const std::string& candidate : info.inputExtensions) {
    if (candidate == lower) return true;
  }
  return false;
}

namespace {
bool s_converterCacheValid = false;
std::vector<PluginInfo> s_converterCache;
}  // namespace

void invalidateScanCache() { s_converterCacheValid = false; }

const PluginInfo* converterForExtension(std::string_view extension) {
  if (!s_converterCacheValid) {
    s_converterCache = scan();
    s_converterCacheValid = true;
  }
  const std::string lower = toLower(extension);
  const PluginInfo* best = nullptr;
  for (const PluginInfo& info : s_converterCache) {
    if (info.kind != PluginInfo::Kind::Converter || !info.error.empty()) continue;
    bool claimed = false;
    for (const std::string& candidate : info.inputExtensions) {
      if (candidate == lower) {
        claimed = true;
        break;
      }
    }
    if (!claimed) continue;
    // Deterministic choice when two packages claim the same extension: the
    // lexicographically smallest id wins. A future UI can offer a picker.
    if (best == nullptr || info.id < best->id) best = &info;
  }
  return best;
}

const PluginInfo* brokenConverterForExtension(std::string_view extension) {
  if (!s_converterCacheValid) {
    s_converterCache = scan();
    s_converterCacheValid = true;
  }
  const std::string lower = toLower(extension);
  const PluginInfo* best = nullptr;
  for (const PluginInfo& info : s_converterCache) {
    if (info.kind != PluginInfo::Kind::Converter || info.error.empty()) continue;
    bool claimed = false;
    for (const std::string& candidate : info.inputExtensions) {
      if (candidate == lower) {
        claimed = true;
        break;
      }
    }
    if (!claimed) continue;
    if (best == nullptr || info.id < best->id) best = &info;
  }
  return best;
}

bool validateElfFile(const std::string& path, size_t& sizeOut, std::string& error) {
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file.isOpen()) {
    error = "cannot open plugin.elf";
    return false;
  }
  const size_t size = file.fileSize();
  if (size < 52 || size > kElfCap) {
    error = size == 0 ? "plugin.elf is empty" : "plugin.elf is too large";
    return false;
  }
  uint8_t header[20] = {};
  if (file.read(header, sizeof(header)) != static_cast<int>(sizeof(header))) {
    error = "short ELF header";
    return false;
  }
  if (std::memcmp(header, kElfMagic, sizeof(kElfMagic)) != 0) {
    error = "not an ELF file";
    return false;
  }
  if (header[4] != 1) {  // ELFCLASS32
    error = "ELF is not 32-bit";
    return false;
  }
  if (header[5] != 1) {  // ELFDATA2LSB
    error = "ELF is not little-endian";
    return false;
  }
  const uint16_t type = static_cast<uint16_t>(header[16] | (header[17] << 8));
  if (type != 2 && type != 3) {  // ET_EXEC or ET_DYN
    error = "ELF is not executable";
    return false;
  }
  const uint16_t machine = static_cast<uint16_t>(header[18] | (header[19] << 8));
#if defined(__riscv)
  constexpr uint16_t expected = kMachineRiscV;
#elif defined(__XTENSA__)
  constexpr uint16_t expected = kMachineXtensa;
#else
#error "native plugin runtime has no architecture mapping"
#endif
  if (machine != expected) {
    error = "plugin.elf was built for another architecture";
    return false;
  }
  sizeOut = size;
  return true;
}

const char* expectedArch() {
#if defined(__riscv)
  return "riscv32";
#elif defined(__XTENSA__)
  return "xtensa";
#else
  return "unknown";
#endif
}

bool isSafePluginId(const std::string& id) {
  if (id.empty() || id.size() > 32) return false;
  if (id[0] == '.') return false;
  for (const char c : id) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                    c == '_' || c == '.';
    if (!ok) return false;
  }
  return true;
}

bool loadPlugin(const std::string& dirName, PluginInfo& out) {
  out = PluginInfo{};
  out.dirName = dirName;
  out.id = dirName;

  if (!isSafePluginId(dirName)) {
    out.error = "unsafe plugin directory name";
    return false;
  }

  const std::string dir = std::string(kPluginRoot) + "/" + dirName;
  const std::string manifestPath = dir + "/" + kManifestName;
  if (!Storage.exists(manifestPath.c_str())) {
    out.error = "manifest.json is missing";
    return false;
  }

  std::string json;
  if (!Storage.readFileToString("PLUG", manifestPath, kManifestCap, json)) {
    out.error = "cannot read manifest.json";
    return false;
  }

  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, json);
  if (err) {
    out.error = "manifest.json is not valid JSON";
    return false;
  }

  const char* id = doc["id"] | "";
  const char* name = doc["name"] | "";
  const char* version = doc["version"] | "";
  const char* arch = doc["arch"] | "";
  const char* entry = doc["entry"] | "app_main";
  const char* elf = doc["elf"] | kDefaultElfName;
  const int api = doc["api"] | 0;
  const char* kindText = doc["kind"] | "app";

  if (*id != '\0' && dirName != id) {
    out.error = "manifest id does not match its directory";
    return false;
  }
  if (api < 1 || api > kMaxManifestApi) {
    out.error = "manifest api version is not supported";
    return false;
  }
  out.apiGeneration = static_cast<uint8_t>(api);

  if (std::strcmp(kindText, "app") == 0) {
    out.kind = PluginInfo::Kind::App;
  } else if (std::strcmp(kindText, "converter") == 0) {
    out.kind = PluginInfo::Kind::Converter;
  } else {
    out.error = "manifest kind must be app or converter";
    return false;
  }

  if (out.kind == PluginInfo::Kind::Converter) {
    if (api < 2) {
      out.error = "converter packages must declare api 2";
      return false;
    }
    const char* output = doc["output"] | "";
    if (std::strcmp(output, "epub") != 0) {
      out.error = "manifest output must be epub";
      return false;
    }
    out.outputFormat = output;

    JsonArray extensions = doc["input_extensions"].as<JsonArray>();
    if (extensions.isNull() || extensions.size() == 0 || extensions.size() > 8) {
      out.error = "manifest input_extensions must list 1..8 extensions";
      return false;
    }
    for (JsonVariant value : extensions) {
      if (!value.is<const char*>()) {
        out.error = "manifest input_extensions must be strings";
        return false;
      }
      const std::string extension = toLower(value.as<const char*>());
      if (extension.size() < 2 || extension.size() > 9 || extension[0] != '.') {
        out.error = "manifest input extension must look like .mobi";
        return false;
      }
      bool safe = true;
      for (size_t i = 1; i < extension.size(); ++i) {
        const char c = extension[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
          safe = false;
          break;
        }
      }
      if (!safe) {
        out.error = "manifest input extension has unsupported characters";
        return false;
      }
      if (isNativeBookExtension(extension)) {
        out.error = "manifest cannot claim a native reader format";
        return false;
      }
      for (const std::string& existing : out.inputExtensions) {
        if (existing == extension) {
          out.error = "manifest repeats an input extension";
          return false;
        }
      }
      out.inputExtensions.push_back(extension);
    }

    JsonArray requiresArray = doc["requires"].as<JsonArray>();
    if (requiresArray.isNull()) {
      out.error = "manifest requires is missing";
      return false;
    }
    for (JsonVariant value : requiresArray) {
      if (!value.is<const char*>()) {
        out.error = "manifest requires must be strings";
        return false;
      }
      const char* capability = value.as<const char*>();
      if (std::strcmp(capability, "convert.source") != 0 && std::strcmp(capability, "convert.output") != 0) {
        out.error = "manifest requires an unknown capability";
        return false;
      }
      out.requiresCaps.emplace_back(capability);
    }
    if (std::find(out.requiresCaps.begin(), out.requiresCaps.end(), "convert.source") == out.requiresCaps.end() ||
        std::find(out.requiresCaps.begin(), out.requiresCaps.end(), "convert.output") == out.requiresCaps.end()) {
      out.error = "converter manifest must require convert.source and convert.output";
      return false;
    }
  } else {
    if (api >= 2) {
      out.error = "api 2 packages must declare kind converter";
      return false;
    }
    if (!doc["input_extensions"].isNull() || !doc["output"].isNull()) {
      out.error = "manifest app packages cannot declare input_extensions/output";
      return false;
    }
  }

  if (std::strcmp(arch, expectedArch()) != 0) {
    out.error = std::string("manifest arch must be ") + expectedArch();
    return false;
  }
  if (std::strcmp(entry, "app_main") != 0) {
    out.error = "only the app_main entry is supported";
    return false;
  }
  if (!isSimpleFileName(elf) || std::strlen(elf) < 4 || std::strcmp(elf + std::strlen(elf) - 4, ".elf") != 0) {
    out.error = "manifest elf must name a .elf file";
    return false;
  }

  const char* description = doc["description"] | "";
  const char* author = doc["author"] | "";

  out.name = *name != '\0' ? name : dirName;
  out.version = *version != '\0' ? version : "-";
  out.description = description;
  out.author = author;
  out.elfName = elf;
  out.elfPath = dir + "/" + out.elfName;
  out.crashed = Storage.exists((dir + "/" + kCrashMarkerName).c_str());

  size_t elfSize = 0;
  if (!validateElfFile(out.elfPath, elfSize, out.error)) {
    return false;
  }
  const char* expectedSha = doc["sha256"] | "";
  if (*expectedSha != '\0') {
    const std::string actual = sha256FileHex(out.elfPath.c_str());
    if (actual.empty() || actual != expectedSha) {
      out.error = "sha256 mismatch";
      return false;
    }
    out.elfSha = expectedSha;
  }
  out.elfSize = elfSize;
  out.error.clear();
  return true;
}

std::vector<PluginInfo> scan() {
  std::vector<std::string> dirs;
  HalFile root = Storage.open(kPluginRoot, O_RDONLY);
  if (root.isOpen() && root.isDirectory()) {
    root.rewindDirectory();
    for (HalFile entry = root.openNextFile(); entry; entry = root.openNextFile()) {
      if (!entry.isDirectory()) {
        entry.close();
        continue;
      }
      char name[64] = {};
      entry.getName(name, sizeof(name));
      entry.close();
      if (name[0] != '\0' && name[0] != '.' && isSafePluginId(name) && dirs.size() < 64) {
        dirs.emplace_back(name);
      }
    }
    root.close();
  } else {
    LOG_INF("PLUG", "plugin root missing: %s", kPluginRoot);
  }

  std::vector<PluginInfo> plugins;
  plugins.reserve(dirs.size());
  for (const auto& dirName : dirs) {
    const std::string manifestPath = std::string(kPluginRoot) + "/" + dirName + "/" + kManifestName;
    if (!Storage.exists(manifestPath.c_str())) continue;
    PluginInfo info;
    loadPlugin(dirName, info);
    if (!info.error.empty()) {
      LOG_INF("PLUG", "package %s rejected: %s", dirName.c_str(), info.error.c_str());
    }
    plugins.push_back(std::move(info));
  }
  std::sort(plugins.begin(), plugins.end(), [](const PluginInfo& a, const PluginInfo& b) {
    const std::string& an = a.name.empty() ? a.dirName : a.name;
    const std::string& bn = b.name.empty() ? b.dirName : b.name;
    return an < bn;
  });
  return plugins;
}

}  // namespace native_plugins

#endif  // CROSSPOINT_PLUGIN_RUNTIME
