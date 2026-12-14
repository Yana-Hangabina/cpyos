#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "EpubValidation.h"
#include "ZipBuilder.h"
#include "stubs/HalStorage.h"

// The vendored uzlib ships without its checksum sources; the firmware never
// calls uzlib_uncompress_chksum, so the linker drops the references there.
extern "C" uint32_t uzlib_adler32(const void*, unsigned int, uint32_t) { std::abort(); }
extern "C" uint32_t uzlib_crc32(const void*, unsigned int, uint32_t) { std::abort(); }

namespace {

using zipbuild::Entry;

constexpr char kPath[] = "/books/novel.epub";

std::vector<uint8_t> validEpub(const bool deflate, const int itemrefCount = 1, const size_t padding = 0) {
  return zipbuild::build({
      Entry{"mimetype", "application/epub+zip", false},
      Entry{"META-INF/container.xml", zipbuild::containerXml("OEBPS/content.opf"), deflate},
      Entry{"OEBPS/content.opf", zipbuild::opf(itemrefCount, padding), deflate},
      Entry{"OEBPS/c0.xhtml", "<html><body>hi</body></html>", deflate},
  });
}

std::string validate(const std::vector<uint8_t>& bytes) {
  testfs::put(kPath, bytes);
  std::string reason;
  const bool ok = epub_validation::validateEpubFile(kPath, reason);
  EXPECT_EQ(ok, reason.empty()) << "a passing file must not carry a reason";
  return ok ? std::string() : reason;
}

std::vector<uint8_t> prefixedEpub(const std::string& prefix, const size_t padding = 0) {
  return zipbuild::build({
      Entry{"mimetype", "application/epub+zip", false},
      Entry{"META-INF/container.xml", zipbuild::containerXml("OEBPS/content.opf"), true},
      Entry{"OEBPS/content.opf", zipbuild::opf(1, padding, prefix), true},
      Entry{"OEBPS/c0.xhtml", "<html><body>hi</body></html>", true},
  });
}

}  // namespace

TEST(EpubValidation, AcceptsStoredAndDeflatedPackages) {
  testfs::clear();
  EXPECT_EQ(validate(validEpub(false)), "");
  EXPECT_EQ(validate(validEpub(true)), "");
}

TEST(EpubValidation, RejectsAFileThatIsNotAZip) {
  testfs::clear();
  testfs::put(kPath, std::string("this is not a zip archive, it is a converter's bug report"));
  std::string reason;
  EXPECT_FALSE(epub_validation::validateEpubFile(kPath, reason));
  EXPECT_EQ(reason, "output is not a ZIP archive");
}

TEST(EpubValidation, RejectsATruncatedArchive) {
  testfs::clear();
  auto bytes = validEpub(true);
  bytes.resize(bytes.size() / 2);  // no end-of-central-directory record survives
  EXPECT_EQ(validate(bytes), "output is not a ZIP archive");
}

TEST(EpubValidation, RejectsAMissingFile) {
  testfs::clear();
  std::string reason;
  EXPECT_FALSE(epub_validation::validateEpubFile("/books/gone.epub", reason));
  EXPECT_EQ(reason, "output file is missing");
}

TEST(EpubValidation, RejectsAZipWithoutAContainer) {
  testfs::clear();
  EXPECT_EQ(validate(zipbuild::build({Entry{"mimetype", "application/epub+zip", false},
                                      Entry{"OEBPS/content.opf", zipbuild::opf(), true}})),
            "missing META-INF/container.xml");
}

TEST(EpubValidation, RejectsAContainerThatNamesNoRootfile) {
  testfs::clear();
  EXPECT_EQ(validate(zipbuild::build({
                Entry{"mimetype", "application/epub+zip", false},
                Entry{"META-INF/container.xml", "<?xml version=\"1.0\"?><container/>", true},
                Entry{"OEBPS/content.opf", zipbuild::opf(), true},
            })),
            "container.xml names no package document");
}

TEST(EpubValidation, RejectsAContainerThatClimbsOutOfTheArchive) {
  testfs::clear();
  EXPECT_EQ(validate(zipbuild::build({
                Entry{"mimetype", "application/epub+zip", false},
                Entry{"META-INF/container.xml", zipbuild::containerXml("../../etc/passwd"), true},
            })),
            "container.xml names no package document");
}

TEST(EpubValidation, RejectsAMissingPackageDocument) {
  testfs::clear();
  EXPECT_EQ(validate(zipbuild::build({
                Entry{"mimetype", "application/epub+zip", false},
                Entry{"META-INF/container.xml", zipbuild::containerXml("OEBPS/content.opf"), true},
            })),
            "package document is missing from the archive");
}

TEST(EpubValidation, RejectsAnEmptyPackageDocument) {
  testfs::clear();
  EXPECT_EQ(validate(zipbuild::build({
                Entry{"mimetype", "application/epub+zip", false},
                Entry{"META-INF/container.xml", zipbuild::containerXml("OEBPS/content.opf"), true},
                Entry{"OEBPS/content.opf", "", true},
            })),
            "package document is empty");
}

TEST(EpubValidation, RejectsAPackageWithoutASpine) {
  testfs::clear();
  const std::string noSpine = "<?xml version=\"1.0\"?><package><manifest/></package>";
  EXPECT_EQ(validate(zipbuild::build({
                Entry{"mimetype", "application/epub+zip", false},
                Entry{"META-INF/container.xml", zipbuild::containerXml("OEBPS/content.opf"), true},
                Entry{"OEBPS/content.opf", noSpine, true},
            })),
            "package document has no spine");
}

TEST(EpubValidation, RejectsAnEmptySpine) {
  testfs::clear();
  EXPECT_EQ(validate(validEpub(true, /*itemrefCount=*/0)), "package document has no spine items");
}

// A manifest long enough to push <spine> past the 16 KB early-stop prefix: the
// probe must keep streaming instead of reporting a false failure.
TEST(EpubValidation, FindsASpineBeyondTheFirstSixteenKilobytes) {
  testfs::clear();
  EXPECT_EQ(validate(validEpub(true, 1, /*padding=*/48 * 1024)), "");
}

// Some packagers percent-encode the space in full-path while the archive entry
// keeps the literal name; that must still validate.
TEST(EpubValidation, ResolvesAPercentEncodedPackagePath) {
  testfs::clear();
  EXPECT_EQ(validate(zipbuild::build({
                Entry{"mimetype", "application/epub+zip", false},
                Entry{"META-INF/container.xml", zipbuild::containerXml("OEBPS/My%20Book.opf"), true},
                Entry{"OEBPS/My Book.opf", zipbuild::opf(1), true},
            })),
            "");
}

// Every EPUB the reader's own fixtures use must pass, otherwise the gate would
// reject books that open fine today.
TEST(EpubValidation, AcceptsTheRepositoriesRealEpubFixtures) {
  testfs::clear();
  for (const char* name : {"test_kerning_ligature.epub", "test_jpeg_images.epub", "test_display_none.epub",
                           "crosspoint-table-edge-cases.epub", "font-prewarm-benchmark.epub"}) {
    const std::string path = std::string(TEST_EPUBS_DIR) + "/" + name;
    std::ifstream file(path, std::ios::binary);
    ASSERT_TRUE(file.good()) << path;
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    EXPECT_EQ(validate(bytes), "") << name;
  }
}

// A tag straddling a streamed chunk boundary must still be recognised.
TEST(EpubValidation, FindsItemrefSplitAcrossChunks) {
  testfs::clear();
  for (size_t padding = 900; padding < 1100; padding += 7) {
    EXPECT_EQ(validate(validEpub(true, 1, padding)), "") << "padding=" << padding;
  }
}

// The reader matches on the local name (xmlLocalNameEquals), so a prefixed OPF
// -- what several converters emit -- must not be rejected as "no spine".
TEST(EpubValidation, AcceptsANamespacePrefixedSpine) {
  testfs::clear();
  EXPECT_EQ(validate(prefixedEpub("opf:")), "");
  EXPECT_EQ(validate(prefixedEpub("calibre:")), "");
}

TEST(EpubValidation, FindsAPrefixedSpineAcrossChunkBoundaries) {
  testfs::clear();
  for (size_t padding = 900; padding < 1100; padding += 7) {
    EXPECT_EQ(validate(prefixedEpub("calibre:", padding)), "") << "padding=" << padding;
  }
}