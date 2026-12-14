// Locks the PEXT1 row contract the device enforces before it downloads a
// package. Everything rejected here would otherwise surface as an installed
// plugin that fails at runtime, or as an install pointed at a foreign URL.
#include <gtest/gtest.h>

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "plugins/PluginCatalog.h"
#include "plugins/PluginHash.h"
#include "plugins/PluginManager.h"

namespace native_plugins {

// The real rules live in PluginManager.cpp:181 and PluginHash.cpp:51, which
// link device-only code (esp_elf, mbedtls). Mirror them here.
bool isSafePluginId(const std::string& id) {
  if (id.empty() || id.size() > 32 || id.front() == '.') return false;
  for (const char c : id) {
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
                    c == '_' || c == '-';
    if (!ok) return false;
  }
  return true;
}

bool hexToSha256(const char* hex, uint8_t out[32]) {
  if (hex == nullptr) return false;
  size_t digits = 0;
  for (const char* p = hex; *p != '\0'; ++p, ++digits) {
    const bool ok = (*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F');
    if (!ok) return false;
  }
  if (digits != 64) return false;
  for (size_t i = 0; i < 32; ++i) out[i] = 0;
  return true;
}

}  // namespace native_plugins

using namespace native_plugins;

namespace {

constexpr const char* kSha = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr const char* kBase = "https://example.com/releases/download/plugin-catalog/";

std::string row(const std::vector<std::string>& fields) {
  std::string line;
  for (size_t i = 0; i < fields.size(); ++i) {
    if (i != 0) line.push_back('\t');
    line += fields[i];
  }
  return line;
}

std::vector<std::string> converterRow(const std::string& id = "mobi", const std::string& arch = "riscv32",
                                      const std::string& api = "2", const std::string& extensions = ".mobi,.azw",
                                      const std::string& caps = "convert.source,convert.output",
                                      const std::string& url = "") {
  return {id, "MOBI", "1.0.0", api, arch, "34048", kSha,
          url.empty() ? std::string(kBase) + id + "-" + arch + ".elf" : url, "converter", "converter",
          extensions, "epub", caps};
}

std::vector<std::string> appRow(const std::string& id = "2048", const std::string& arch = "riscv32") {
  return {id, "2048", "1.0.0", "1", arch, "2808", kSha, std::string(kBase) + id + "-" + arch + ".elf",
          "CPYOS native plugin"};
}

std::string catalogOf(const std::vector<std::vector<std::string>>& rows) {
  std::string text = "PEXT1\n";
  for (const auto& fields : rows) {
    text += row(fields);
    text.push_back('\n');
  }
  return text;
}

bool parse(const std::string& text, std::vector<CatalogEntry>& out, std::string& error,
           const char* base = kBase) {
  return parseCatalog(text.data(), text.size(), out, error, base);
}

}  // namespace

TEST(PluginCatalogParse, AcceptsAppAndConverterRows) {
  std::vector<CatalogEntry> out;
  std::string error;
  ASSERT_TRUE(parse(catalogOf({appRow(), converterRow()}), out, error)) << error;
  ASSERT_EQ(out.size(), 2u);
  EXPECT_EQ(out[0].kind, "app");
  EXPECT_EQ(out[0].api, 1u);
  EXPECT_EQ(out[1].kind, "converter");
  EXPECT_EQ(out[1].api, 2u);
  EXPECT_EQ(out[1].output, "epub");
  ASSERT_EQ(out[1].inputExtensions.size(), 2u);
  EXPECT_EQ(out[1].inputExtensions[0], ".mobi");
  EXPECT_EQ(out[1].requiresCaps.size(), 2u);
}

TEST(PluginCatalogParse, RejectsNonPextHeaderAndWrongFieldCount) {
  std::vector<CatalogEntry> out;
  std::string error;
  EXPECT_FALSE(parseCatalog("PEXT2\n", 6, out, error, kBase));
  EXPECT_EQ(error, "catalog header is not PEXT1");
  auto fields = appRow();
  fields.push_back("extra");
  EXPECT_FALSE(parse(catalogOf({fields}), out, error));
  EXPECT_EQ(error, "catalog row must have 9 or 13 fields");
}

TEST(PluginCatalogParse, RejectsConverterWithoutApi2) {
  std::vector<CatalogEntry> out;
  std::string error;
  EXPECT_FALSE(parse(catalogOf({converterRow("mobi", "riscv32", "1")}), out, error));
  EXPECT_EQ(error, "catalog converter rows must declare api 2");
  // api=2 is reserved for converters; an app row cannot claim it.
  auto api2app = appRow();
  api2app[3] = "2";
  EXPECT_FALSE(parse(catalogOf({api2app}), out, error));
  EXPECT_EQ(error, "catalog api 2 rows must be converters");
  // api=1 with a 9-field app row stays valid.
  EXPECT_TRUE(parse(catalogOf({appRow()}), out, error)) << error;
}

TEST(PluginCatalogParse, ConverterMustDeclareBothCapabilitiesOnly) {
  std::vector<CatalogEntry> out;
  std::string error;
  EXPECT_FALSE(parse(catalogOf({converterRow("mobi", "riscv32", "2", ".mobi", "convert.source")}), out, error));
  EXPECT_EQ(error, "catalog converter row must require convert.source and convert.output");

  EXPECT_FALSE(parse(catalogOf({converterRow("mobi", "riscv32", "2", ".mobi",
                                             "convert.source,convert.output,exec.raw")}),
                     out, error));
  EXPECT_EQ(error, "catalog requires an unknown capability");
}

TEST(PluginCatalogParse, ConverterNeedsEpubOutputAndExtensions) {
  std::vector<CatalogEntry> out;
  std::string error;
  EXPECT_FALSE(parse(catalogOf({converterRow("mobi", "riscv32", "2", "")}), out, error));
  EXPECT_EQ(error, "catalog converter row is incomplete");

  auto fields = converterRow();
  fields[10] = "mobi";  // no leading dot
  EXPECT_FALSE(parse(catalogOf({fields}), out, error));
  EXPECT_EQ(error, "catalog input extension must look like .mobi");
}

TEST(PluginCatalogParse, LowercasesExtensions) {
  std::vector<CatalogEntry> out;
  std::string error;
  ASSERT_TRUE(parse(catalogOf({converterRow("mobi", "riscv32", "2", ".MOBI,.Azw")}), out, error)) << error;
  ASSERT_EQ(out.size(), 1u);
  ASSERT_EQ(out[0].inputExtensions.size(), 2u);
  EXPECT_EQ(out[0].inputExtensions[0], ".mobi");
  EXPECT_EQ(out[0].inputExtensions[1], ".azw");
}

TEST(PluginCatalogParse, RejectsDuplicateIdPerArchitectureButAllowsOtherArch) {
  std::vector<CatalogEntry> out;
  std::string error;
  EXPECT_FALSE(parse(catalogOf({appRow("2048", "riscv32"), appRow("2048", "riscv32")}), out, error));
  EXPECT_EQ(error, "catalog repeats a plugin id for one architecture");
  EXPECT_TRUE(parse(catalogOf({appRow("2048", "riscv32"), appRow("2048", "xtensa")}), out, error)) << error;
  EXPECT_EQ(out.size(), 2u);
}

TEST(PluginCatalogParse, PinnedUrlAcceptsCanonicalShapeAndRejectsForeign) {
  std::vector<CatalogEntry> out;
  std::string error;
  ASSERT_TRUE(parse(catalogOf({converterRow()}), out, error)) << error;

  auto foreign = converterRow();
  foreign[7] = "https://evil.example.com/mobi-riscv32.elf";
  EXPECT_FALSE(parse(catalogOf({foreign}), out, error));
  EXPECT_EQ(error, "catalog row url is outside the catalog's release directory");
}

TEST(PluginCatalogParse, BaseLessCatalogKeepsFileAndAbsolutePaths) {
  std::vector<CatalogEntry> out;
  std::string error;
  auto file = converterRow("mobi", "riscv32", "2", ".mobi", "convert.source,convert.output",
                           "file:///tmp/plugins/mobi-riscv32.elf");
  ASSERT_TRUE(parse(catalogOf({file}), out, error, nullptr)) << error;
  auto absolute = converterRow("mobi", "riscv32", "2", ".mobi", "convert.source,convert.output",
                               "/.crosspoint/plugins/mobi.elf");
  EXPECT_TRUE(parse(catalogOf({absolute}), out, error, nullptr)) << error;
  // The same rows are rejected once a network base is known.
  EXPECT_FALSE(parse(catalogOf({file}), out, error, kBase));
}

TEST(PluginCatalogParse, RejectsMalformedIdentityFields) {
  std::vector<CatalogEntry> out;
  std::string error;
  auto badId = appRow(".hidden");
  EXPECT_FALSE(parse(catalogOf({badId}), out, error));
  EXPECT_EQ(error, "catalog row is invalid");

  auto badApi = appRow();
  badApi[3] = "1x";
  EXPECT_FALSE(parse(catalogOf({badApi}), out, error));

  auto badArch = appRow("2048", "armv7");
  EXPECT_FALSE(parse(catalogOf({badArch}), out, error));

  auto badDigest = appRow();
  badDigest[6] = "abc";
  EXPECT_FALSE(parse(catalogOf({badDigest}), out, error));

  auto badSize = appRow();
  badSize[5] = "0";
  EXPECT_FALSE(parse(catalogOf({badSize}), out, error));

  auto unsupportedApi = appRow();
  unsupportedApi[3] = "3";
  EXPECT_FALSE(parse(catalogOf({unsupportedApi}), out, error));
  EXPECT_EQ(error, "catalog api version is not supported");
}

TEST(PluginCatalogParse, RejectsEntryOverflow) {
  std::vector<std::vector<std::string>> rows;
  for (size_t i = 0; i < kMaxCatalogEntries + 1; ++i) rows.push_back(appRow("p" + std::to_string(i)));
  std::vector<CatalogEntry> out;
  std::string error;
  EXPECT_FALSE(parse(catalogOf(rows), out, error));
  EXPECT_EQ(error, "catalog has too many entries");
}

// The real catalog outgrew the 16-entry cap unnoticed: every network fetch
// returned "catalog has too many entries", which broke update checks and the
// missing-converter auto-install on both devices while every Python-side gate
// stayed green. Parse the file the release actually publishes.
TEST(PluginCatalogParse, ShippedCatalogParsesWithinBudget) {
  const std::string sourcePath = __FILE__;
  const std::string manifestPath =
      sourcePath.substr(0, sourcePath.rfind('/')) + "/../../site/plugins/manifest-v1.txt";
  std::ifstream in(manifestPath, std::ios::binary);
  ASSERT_TRUE(in.good()) << "cannot open " << manifestPath;
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

  std::vector<CatalogEntry> out;
  std::string error;
  ASSERT_TRUE(parseCatalog(text.data(), text.size(), out, error,
                           "https://github.com/Yana-Hangabina/cpyos/releases/download/plugin-catalog/"))
      << error;
  EXPECT_LE(out.size(), kMaxCatalogEntries);
  EXPECT_EQ(out.size() % 2u, 0u) << "every id ships one riscv32 and one xtensa row";
}
