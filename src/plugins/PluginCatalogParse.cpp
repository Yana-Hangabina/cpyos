#include "PluginCatalog.h"

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <cstdlib>
#include <cstring>

#include "PluginHash.h"
#include "PluginManager.h"

// The PEXT1 parser is split from PluginCatalog.cpp so a host test can exercise
// the row rules without the SD/JSON/network half of the installer. Everything
// here is text-in, entries-out; the only two outside functions it calls
// (isSafePluginId, hexToSha256) are stubbed by test/plugin_catalog_parse.
namespace native_plugins {
namespace {

bool safeEntryId(const std::string& id) { return isSafePluginId(id); }

std::string asciiLower(std::string value) {
  for (char& c : value) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return value;
}

bool validDigest(const std::string& digest) {
  uint8_t bytes[32];
  return hexToSha256(digest.c_str(), bytes);
}

bool parseUnsigned(const std::string& text, size_t& out) {
  if (text.empty()) return false;
  size_t value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') return false;
    value = value * 10 + static_cast<size_t>(c - '0');
    if (value > kElfCap) return false;
  }
  out = value;
  return true;
}

void splitComma(const std::string& text, std::vector<std::string>& out) {
  out.clear();
  size_t start = 0;
  while (start <= text.size()) {
    const size_t comma = text.find(',', start);
    const std::string item = text.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
    if (!item.empty()) out.push_back(item);
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
}

}  // namespace

bool parseCatalog(const char* text, const size_t length, std::vector<CatalogEntry>& out, std::string& error,
                  const char* requiredBaseUrl) {
  out.clear();
  error.clear();
  if (text == nullptr || length == 0 || length > kCatalogCap) {
    error = "catalog is empty or too large";
    return false;
  }
  std::vector<std::string> lines;
  size_t start = 0;
  while (start < length) {
    size_t end = start;
    while (end < length && text[end] != '\n') ++end;
    std::string line(text + start, end - start);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    lines.push_back(std::move(line));
    start = end + 1;
  }
  if (lines.empty() || lines[0] != kCatalogHeader) {
    error = "catalog header is not PEXT1";
    return false;
  }
  for (size_t i = 1; i < lines.size(); ++i) {
    if (lines[i].empty()) continue;
    std::vector<std::string> fields;
    size_t fieldStart = 0;
    while (fieldStart <= lines[i].size()) {
      const size_t tab = lines[i].find('\t', fieldStart);
      if (tab == std::string::npos) {
        fields.push_back(lines[i].substr(fieldStart));
        break;
      }
      fields.push_back(lines[i].substr(fieldStart, tab - fieldStart));
      fieldStart = tab + 1;
    }
    if (fields.size() != 9 && fields.size() != 13) {
      error = "catalog row must have 9 or 13 fields";
      return false;
    }
    CatalogEntry entry;
    entry.id = fields[0];
    entry.name = fields[1];
    entry.version = fields[2];
    entry.arch = fields[4];
    entry.sha256 = fields[6];
    entry.url = fields[7];
    entry.description = fields[8];
    if (fields.size() == 13) {
      entry.kind = fields[9];
      splitComma(fields[10], entry.inputExtensions);
      entry.output = fields[11];
      splitComma(fields[12], entry.requiresCaps);
      if (entry.kind != "app" && entry.kind != "converter") {
        error = "catalog kind is invalid";
        return false;
      }
    }
    if (!safeEntryId(entry.id) || entry.name.empty() || entry.version.empty() ||
        fields[3].empty() || fields[3].find_first_not_of("0123456789") != std::string::npos ||
        (entry.arch != "riscv32" && entry.arch != "xtensa") || !parseUnsigned(fields[5], entry.size) ||
        entry.size == 0 || !validDigest(entry.sha256) || entry.url.empty() ||
        (entry.url.compare(0, 8, "https://") != 0 && entry.url.compare(0, 7, "http://") != 0 &&
         entry.url.compare(0, 7, "file://") != 0 && entry.url[0] != '/')) {
      error = "catalog row is invalid";
      return false;
    }
    if (requiredBaseUrl != nullptr && requiredBaseUrl[0] != '\0' &&
        entry.url != std::string(requiredBaseUrl) + entry.id + "-" + entry.arch + ".elf") {
      // A mirrored catalog is only as trustworthy as the publisher gate, which
      // requires rows to sit next to the manifest. Without this, a mirror that
      // swapped the manifest could point "mobi" at its own ELF+sha256 pair.
      error = "catalog row url is outside the catalog's release directory";
      return false;
    }
    entry.api = static_cast<uint32_t>(std::strtoul(fields[3].c_str(), nullptr, 10));
    if (entry.api < 1 || entry.api > kMaxManifestApi) {
      error = "catalog api version is not supported";
      return false;
    }
    if (entry.api >= 2 && entry.kind != "converter") {
      error = "catalog api 2 rows must be converters";
      return false;
    }
    if (entry.kind == "converter") {
      // Everything here would also be rejected by loadPlugin after the package
      // was downloaded and published; catch it while the row is still text.
      if (entry.api < 2) {
        error = "catalog converter rows must declare api 2";
        return false;
      }
      if (entry.output != "epub" || entry.inputExtensions.empty() || entry.requiresCaps.empty()) {
        error = "catalog converter row is incomplete";
        return false;
      }
      bool sourceCap = false;
      bool outputCap = false;
      for (const std::string& capability : entry.requiresCaps) {
        if (capability == "convert.source") {
          sourceCap = true;
        } else if (capability == "convert.output") {
          outputCap = true;
        } else {
          error = "catalog requires an unknown capability";
          return false;
        }
      }
      if (!sourceCap || !outputCap) {
        error = "catalog converter row must require convert.source and convert.output";
        return false;
      }
      for (std::string& extension : entry.inputExtensions) {
        extension = asciiLower(extension);
        if (extension.size() < 2 || extension.size() > 9 || extension[0] != '.') {
          error = "catalog input extension must look like .mobi";
          return false;
        }
      }
    }
    // One id per architecture: the published catalog carries a riscv32 and an
    // xtensa row for every id, and a repeated pair would make install order the
    // only thing deciding which binary lands in the directory.
    for (const CatalogEntry& existing : out) {
      if (existing.id == entry.id && existing.arch == entry.arch) {
        error = "catalog repeats a plugin id for one architecture";
        return false;
      }
    }
    if (out.size() >= kMaxCatalogEntries) {
      error = "catalog has too many entries";
      return false;
    }
    out.push_back(std::move(entry));
  }
  return true;
}

}  // namespace native_plugins

#endif  // CROSSPOINT_PLUGIN_RUNTIME
