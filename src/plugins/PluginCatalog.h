#pragma once

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Remote/local catalog for native plugin packages.
//
// The device first looks for a card catalog at
// /.crosspoint/plugins/catalog.txt; if it is absent it fetches the URL from
// CPYOS_PLUGIN_CATALOG_URL (or the default rolling `plugin-catalog` release
// asset). This keeps offline installation/test possible and makes the network
// path optional.
namespace native_plugins {

struct CatalogEntry {
  std::string id;
  std::string name;
  std::string version;
  uint32_t api = 0;
  std::string arch;
  size_t size = 0;
  std::string sha256;
  std::string url;
  std::string description;
  // Optional trailing columns (rows may stay at the original 9 fields).
  std::string kind = "app";
  std::vector<std::string> inputExtensions;
  std::string output;
  std::vector<std::string> requiresCaps;
};

constexpr const char* kCatalogHeader = "PEXT1";
constexpr const char* kLocalCatalogPath = "/.crosspoint/plugins/catalog.txt";
constexpr const char* kCatalogCachePath = "/.crosspoint/plugins/catalog.cache";
constexpr size_t kCatalogCap = 16384;
// The published catalog carries a riscv32 and an xtensa row per id. 9 ids is
// already 18 rows; a cap below that rejects the whole catalog ("catalog has too
// many entries") and breaks both update checks and converter auto-install.
// test/plugin_catalog_parse parses site/plugins/manifest-v1.txt in CI so the
// shipped catalog cannot silently outgrow this again.
constexpr size_t kMaxCatalogEntries = 32;

const char* catalogUrl();
// Directory of catalogUrl(), trailing slash included.
std::string catalogBaseUrl();
void setCatalogUrlOverride(const char* url);
// `requiredBaseUrl`, when non-empty, publishes the contract
// scripts/verify_plugin_catalog.py enforces before release: a row's URL is
// exactly <base><id>-<arch>.elf. Network and cached catalogs pass
// catalogBaseUrl(); the card-local catalog passes nullptr so a test server may
// place packages anywhere reachable.
bool parseCatalog(const char* text, size_t length, std::vector<CatalogEntry>& out, std::string& error,
                  const char* requiredBaseUrl = nullptr);
bool loadLocalCatalog(std::vector<CatalogEntry>& out, std::string& error);
bool loadCachedCatalog(std::vector<CatalogEntry>& out, std::string& error);
bool saveCatalogCache(const char* text, size_t length);

// Download one package into /.crosspoint/plugins/<id>/ and write its local
// manifest. The existing package is only replaced after size + SHA-256 pass.
using CatalogProgress = std::function<void(size_t downloaded, size_t total)>;
bool installCatalogEntry(const CatalogEntry& entry, const CatalogProgress& progress, const bool* cancelFlag,
                         std::string& error);

}  // namespace native_plugins

#endif  // CROSSPOINT_PLUGIN_RUNTIME
