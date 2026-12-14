#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

#include "ConvertedBooks.h"
#include "PluginManager.h"
#include "ZipBuilder.h"
#include "stubs/HalStorage.h"

// ConvertedBooks asks the plugin manager which converter owns a source
// extension. That is the only symbol it needs from there, so the host test
// supplies it directly and controls the "installed" package.
namespace native_plugins {
namespace {
PluginInfo gInstalled;
bool gHaveConverter = false;
}  // namespace

const PluginInfo* converterForExtension(std::string_view) { return gHaveConverter ? &gInstalled : nullptr; }
}  // namespace native_plugins

namespace {

constexpr char kSource[] = "/books/novel.fb2";
constexpr char kEpub[] = "/books/novel.epub";
constexpr char kIndex[] = "/.crosspoint/plugin_convert/index.txt";

void installConverter(const std::string& version, const std::string& sha) {
  native_plugins::PluginInfo info{};
  info.id = "fb2";
  info.version = version;
  info.elfSha = sha;
  info.kind = native_plugins::PluginInfo::Kind::Converter;
  info.inputExtensions = {".fb2"};
  native_plugins::gInstalled = info;
  native_plugins::gHaveConverter = true;
}

void uninstallConverter() { native_plugins::gHaveConverter = false; }

void putSource(const uint32_t mtime = 1700000000, const size_t size = 4096) {
  testfs::put(kSource, std::vector<uint8_t>(size, 'x'), mtime);
}

void putValidEpub() {
  testfs::put(kEpub, zipbuild::build({
                         {"mimetype", "application/epub+zip", false},
                         {"META-INF/container.xml", zipbuild::containerXml("OEBPS/content.opf"), true},
                         {"OEBPS/content.opf", zipbuild::opf(1), true},
                     }));
}

std::string indexLine(const std::string& version, const std::string& sha) {
  return std::string(kSource) + "\t" + kEpub + "\t4096\t1700000000\tfb2\t" + version + "\t" + sha + "\n";
}

}  // namespace

TEST(ConvertedBookProvenance, FiveFieldLineIsStale) {
  testfs::clear();
  installConverter("1.0.0", "sha-a");
  putSource();
  putValidEpub();
  // The pre-provenance format: no version, no binary hash.
  testfs::put(kIndex, std::string(kSource) + "\t" + kEpub + "\t4096\t1700000000\tfb2\n");
  converted_books::refresh();

  std::string existing;
  EXPECT_FALSE(converted_books::freshOutputFor(kSource, &existing));
}

TEST(ConvertedBookProvenance, MatchingProvenanceIsFresh) {
  testfs::clear();
  installConverter("1.0.0", "sha-a");
  putSource();
  putValidEpub();
  testfs::put(kIndex, indexLine("1.0.0", "sha-a"));
  converted_books::refresh();

  std::string existing;
  ASSERT_TRUE(converted_books::freshOutputFor(kSource, &existing));
  EXPECT_EQ(existing, kEpub);
}

TEST(ConvertedBookProvenance, VersionMismatchIsStale) {
  testfs::clear();
  installConverter("1.0.1", "sha-a");  // converter was updated
  putSource();
  putValidEpub();
  testfs::put(kIndex, indexLine("1.0.0", "sha-a"));
  converted_books::refresh();

  std::string existing;
  EXPECT_FALSE(converted_books::freshOutputFor(kSource, &existing));
}

TEST(ConvertedBookProvenance, ShaMismatchIsStale) {
  testfs::clear();
  installConverter("1.0.0", "sha-b");  // same version, different binary
  putSource();
  putValidEpub();
  testfs::put(kIndex, indexLine("1.0.0", "sha-a"));
  converted_books::refresh();

  std::string existing;
  EXPECT_FALSE(converted_books::freshOutputFor(kSource, &existing));
}

TEST(ConvertedBookProvenance, UnknownShaOnEitherSideStillNeedsAMatchId) {
  testfs::clear();
  installConverter("1.0.0", "");  // manifest without a declared SHA
  putSource();
  putValidEpub();
  testfs::put(kIndex, indexLine("1.0.0", "sha-a"));
  converted_books::refresh();

  std::string existing;
  EXPECT_TRUE(converted_books::freshOutputFor(kSource, &existing));
}

TEST(ConvertedBookProvenance, NoInstalledConverterIsStale) {
  testfs::clear();
  uninstallConverter();
  putSource();
  putValidEpub();
  testfs::put(kIndex, indexLine("1.0.0", "sha-a"));
  converted_books::refresh();

  std::string existing;
  EXPECT_FALSE(converted_books::freshOutputFor(kSource, &existing));
}

TEST(ConvertedBookProvenance, ChangedSourceSizeIsStale) {
  testfs::clear();
  installConverter("1.0.0", "sha-a");
  putSource(1700000000, 4097);
  putValidEpub();
  testfs::put(kIndex, indexLine("1.0.0", "sha-a"));
  converted_books::refresh();

  std::string existing;
  EXPECT_FALSE(converted_books::freshOutputFor(kSource, &existing));
}

TEST(ConvertedBookProvenance, MissingMtimeDoesNotForceReconversion) {
  testfs::clear();
  installConverter("1.0.0", "sha-a");
  putSource(/*mtime=*/0);  // filesystem without a modification time
  putValidEpub();
  testfs::put(kIndex, indexLine("1.0.0", "sha-a"));
  converted_books::refresh();

  std::string existing;
  EXPECT_TRUE(converted_books::freshOutputFor(kSource, &existing));
}

TEST(ConvertedBookProvenance, CorruptOutputIsRejectedAndDroppedFromTheIndex) {
  testfs::clear();
  installConverter("1.0.0", "sha-a");
  putSource();
  testfs::put(kEpub, std::string("PK\x05\x06 not really an archive"));
  testfs::put(kIndex, indexLine("1.0.0", "sha-a"));
  converted_books::refresh();

  std::string existing;
  EXPECT_FALSE(converted_books::freshOutputFor(kSource, &existing));
  EXPECT_EQ(testfs::text(kIndex).find(kEpub), std::string::npos);  // entry erased + index rewritten
  EXPECT_EQ(testfs::files().count(kEpub), 0u);                     // and removed from the card
}

TEST(ConvertedBookProvenance, RecordWritesSevenFieldsWithProvenance) {
  testfs::clear();
  installConverter("2.3.4", "sha-z");
  putSource();

  converted_books::record(kSource, kEpub, 4096, 1700000000, "fb2", "2.3.4", "sha-z");

  const std::string line = testfs::text(kIndex);
  EXPECT_NE(line.find("fb2\t2.3.4\tsha-z"), std::string::npos) << line;
}

TEST(ConvertedBookProvenance, RecordDefaultsProvenanceForOlderCallers) {
  testfs::clear();
  putSource();

  converted_books::record(kSource, kEpub, 4096, 1700000000, "fb2");

  const std::string line = testfs::text(kIndex);
  EXPECT_NE(line.find("fb2\t\t\n"), std::string::npos) << line;  // unknown version, unknown sha
}

TEST(ConvertedBookProvenance, OutputForSourceRefusesAPathTheHostWouldNotPick) {
  testfs::clear();
  installConverter("1.0.0", "sha-a");
  putSource();
  // A hand-edited index that points at a real file which is not a generated
  // EPUB: a converter must never be told to overwrite it.
  testfs::put("/etc/passwd", std::string("root:x:0:0\n"));
  testfs::put(kIndex, std::string(kSource) + "\t/etc/passwd\t4096\t1700000000\tfb2\t1.0.0\tsha-a\n");
  converted_books::refresh();

  std::string existing;
  EXPECT_FALSE(converted_books::outputForSource(kSource, &existing));
}