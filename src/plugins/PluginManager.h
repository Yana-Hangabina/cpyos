#pragma once

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Installed native plugins live under a fixed SD directory:
//   /.crosspoint/plugins/<id>/manifest.json
//   /.crosspoint/plugins/<id>/plugin.elf
// The manager only reads and validates; installation stays an out-of-band copy
// (file transfer, USB drive, or the serial putfile bench command).
namespace native_plugins {

struct PluginInfo {
  enum class Kind : uint8_t { App, Converter };

  std::string dirName;
  std::string id;
  std::string name;
  std::string version;
  std::string description;
  std::string author;
  std::string elfName;
  std::string elfPath;
  std::string elfSha;  // manifest-declared SHA-256, empty when not declared
  size_t elfSize = 0;
  bool crashed = false;  // a previous run left its .running marker
  std::string error;     // non-empty when the package is not loadable
  uint8_t apiGeneration = 1;
  Kind kind = Kind::App;
  std::string outputFormat;              // converters: "epub"
  std::vector<std::string> inputExtensions;  // converters: ".mobi", ...
  std::vector<std::string> requiresCaps;     // converters: "convert.source", ...
};

// Native formats that a converter package must never claim. Letting a plugin
// register ".epub" would shadow the reader and could create conversion loops.
bool isNativeBookExtension(std::string_view extension);

// Formats the published catalog can supply through a converter. The file
// browser lists these even when no converter is installed, so a tap can explain
// what is missing and install it instead of hiding the book.
bool isCatalogConverterExtension(std::string_view extension);

// Short display label for a catalog-supplied format ("FB2", "MOBI", "AZW3"),
// or nullptr when the extension is not one of them.
const char* catalogFormatLabel(std::string_view extension);

// True when this converter package handles the extension (case-insensitive).
bool supportsExtension(const PluginInfo& info, std::string_view extension);

// Converter lookup for the file browser. The scan is cached until
// invalidateScanCache() is called by install/delete flows. Returns nullptr when
// no installed, loadable converter claims the extension.
const PluginInfo* converterForExtension(std::string_view extension);

// The installed package that claims the extension but failed validation, with
// `error` saying why. The UI must not report that package as "not installed":
// downloading it again is a repair, not a first install.
const PluginInfo* brokenConverterForExtension(std::string_view extension);
void invalidateScanCache();

constexpr const char* kPluginRoot = "/.crosspoint/plugins";
constexpr const char* kManifestName = "manifest.json";
constexpr const char* kDefaultElfName = "plugin.elf";
constexpr const char* kCrashMarkerName = ".running";
constexpr size_t kManifestCap = 4096;
constexpr size_t kElfCap = 2u * 1024u * 1024u;
// Manifest api 1 is the frozen append-only ABI used by every existing game
// package. api 2 requires the conversion services; the C struct version stays 1.
constexpr int kMaxManifestApi = 2;

// Structural ELF validation shared by the scanner and the catalog installer.
bool validateElfFile(const std::string& path, size_t& sizeOut, std::string& error);

// Expected architecture string in manifest.json for this firmware.
const char* expectedArch();

// Scan every subdirectory of kPluginRoot. Invalid packages are returned too,
// with `error` set, so the UI can explain why a folder was rejected.
std::vector<PluginInfo> scan();

// Validate one directory name (without path). Kept public for host tests.
bool isSafePluginId(const std::string& id);

// Read + validate a package. `dirName` is a directory under kPluginRoot.
bool loadPlugin(const std::string& dirName, PluginInfo& out);

}  // namespace native_plugins

#endif  // CROSSPOINT_PLUGIN_RUNTIME
