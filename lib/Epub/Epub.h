#pragma once
#include <CancelCheck.h>
#include <ContentProtection.h>
#include <Print.h>

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "Epub/BookMetadataCache.h"
#include "Epub/css/CssParser.h"

class ZipFile;

class Epub {
 public:
  // Why the last load() failed. The reader shows a different card for each:
  // StorageIo is retryable after a card remount, Format is the book, and
  // OutOfMemory needs the current attempt abandoned. None means load() succeeded
  // (or never ran). Protection failures are carried by getProtectionError().
  enum class LoadError : uint8_t { None, StorageIo, Format, OutOfMemory };

  // Bibliographic fields carried by the KOReader sync "extended metadata"
  // payload (series / ISBN / ASIN). Only read on demand: the reader's metadata
  // cache does not store them, so loadSyncMetadata() re-parses the OPF.
  struct SyncMetadata {
    std::string isbn;
    std::string asin;
    std::string series;
    std::optional<float> seriesIndex;
  };

 private:
  // the ncx file (EPUB 2)
  std::string tocNcxItem;
  // the nav file (EPUB 3)
  std::string tocNavItem;
  // where is the EPUB file?
  std::string filepath;
  // Logical source path used for progress, bookmarks, recents and stats. For a
  // converted FB2 this is the .fb2 on the card; filepath is its generated EPUB.
  // Equal to filepath for every other book.
  std::string sourcePath;
  // the base path for items in the EPUB file
  std::string contentBasePath;
  // Uniq cache key based on filepath
  std::string cachePath;
  // Spine and TOC cache
  std::unique_ptr<BookMetadataCache> bookMetadataCache;
  // CSS parser for styling
  std::unique_ptr<CssParser> cssParser;
  // CSS files
  std::vector<std::string> cssFiles;
  // Font files declared in the OPF manifest (A5: EPUB-embedded fonts). Absolute
  // zip paths, in manifest order; the reader picks the first loadable one.
  std::vector<std::string> embeddedFonts;
  // Optional encrypted-entry accessor. Entries are decoded in memory and stay
  // encrypted at rest. Null when the accessor is not needed or unavailable.
  std::unique_ptr<freeink::content::ContentDecryptor> decryptor;
  // User-presentable reason the encrypted-entry accessor could not be opened.
  std::string protectionError;
  // Cause of the last failed load(); see the public enum.
  LoadError loadError = LoadError::None;
  // Why the most recent protected item read failed. Reset at the start of each
  // read so a caller inspecting it after a false result sees this read only.
  mutable freeink::content::ContentDecryptor::Failure lastDecryptFailure =
      freeink::content::ContentDecryptor::Failure::None;

  bool findContentOpfFile(std::string* contentOpfFile, ZipFile* sharedZip = nullptr) const;
  bool parseContentOpf(BookMetadataCache::BookMetadata& bookMetadata, bool writeSpineEntries = true,
                       bool metadataOnly = false, ZipFile* sharedZip = nullptr);
  bool generateThumbBmpForCover(int height, const std::string& coverImageHref) const;
  bool openProtection();
  bool parseTocNcxFile() const;
  bool parseTocNavFile() const;
  void discoverCssFilesFromZip();
  CssParser::ParseResult parseCssFiles(CssParser::CacheStatus existingCacheStatus) const;

 public:
  explicit Epub(std::string filepath, const std::string& cacheDir);
  Epub(std::string filepath, std::string sourcePath, const std::string& cacheDir);
  ~Epub() = default;
  std::string& getBasePath() { return contentBasePath; }
  bool load(bool buildIfMissing = true, bool skipLoadingCss = false);
  LoadError getLoadError() const { return loadError; }
  bool loadMetadata(std::string& title, std::string& author);
  bool loadSyncMetadata(SyncMetadata& metadata);
  bool clearCache() const;
  void setupCacheDir() const;
  const std::string& getCachePath() const;
  const std::string& getPath() const;
  const std::string& getSourcePath() const { return sourcePath; }
  // Empty unless the encrypted-entry accessor failed to open.
  const std::string& getProtectionError() const { return protectionError; }
  // Why the last protected read failed; None for plain content or success.
  freeink::content::ContentDecryptor::Failure getLastDecryptFailure() const { return lastDecryptFailure; }
  // True when this package carries encrypted entries and the per-book key was
  // opened (openProtection()). Used to decide whether the reader's plaintext
  // section/html caches may be left on the card after a session.
  bool isProtected() const { return decryptor != nullptr; }
  const std::string& getTitle() const;
  const std::string& getAuthor() const;
  const std::string& getLanguage() const;
  // Font files declared in the OPF manifest (A5: EPUB-embedded fonts), in
  // manifest order; the reader picks the first loadable one.
  const std::vector<std::string>& getEmbeddedFonts() const { return embeddedFonts; }
  // Fill embeddedFonts from the package's own file list when the OPF-derived list
  // is empty. Needed because load() returns from the metadata cache without
  // re-parsing the OPF, so the manifest-derived list only exists on a cache build.
  // Bounded and idempotent; a no-op once the list is non-empty.
  void discoverEmbeddedFontsFromZip();
  std::string getCoverOverridePath() const;
  bool hasCoverOverride() const;
  std::string getCoverBmpPath(bool cropped = false, bool originalThresholds = false) const;
  bool generateCoverBmp(bool cropped = false, bool originalThresholds = false) const;
  std::string getThumbBmpPath() const;
  std::string getThumbBmpPath(int height) const;
  bool generateThumbBmp(int height) const;
  // Locate the cover without building spine, TOC, or reading caches.
  bool generateThumbBmpFromSource(int height);
  uint8_t* readItemContentsToBytes(const std::string& itemHref, size_t* size = nullptr,
                                   bool trailingNullByte = false) const;
  bool readItemContentsToStream(const std::string& itemHref, Print& out, size_t chunkSize, bool allowEarlyStop = false,
                                size_t psramChunkSize = 0, CancelCheck cancellation = {}) const;
  // Extract an item to a file on SD. On failure the partial file is removed.
  bool extractItemToFile(const std::string& itemHref, const std::string& destPath, CancelCheck cancellation = {}) const;
  bool getItemSize(const std::string& itemHref, size_t* size) const;
  BookMetadataCache::SpineEntry getSpineItem(int spineIndex) const;
  BookMetadataCache::TocEntry getTocItem(int tocIndex) const;
  int getSpineItemsCount() const;
  // OPF linear flags: an auxiliary document is openable but is not a reading
  // position and carries no progress weight.
  bool isLinearSpineItem(int spineIndex) const;
  int getLinearSpineItemsCount() const;
  int getSpineIndexForLinearIndex(int linearIndex) const;
  int getLinearIndexForSpineIndex(int spineIndex) const;
  int getNextLinearSpineIndex(int spineIndex) const;
  int getPreviousLinearSpineIndex(int spineIndex) const;
  int getTocItemsCount() const;
  int getSpineIndexForTocIndex(int tocIndex) const;
  int getTocIndexForSpineIndex(int spineIndex) const;
  size_t getCumulativeSpineItemSize(int spineIndex) const;
  // First spine index whose cumulative size reaches `bytes`, or -1 when unknown
  // (not loaded, past the end, or the size window could not be read).
  int getSpineIndexForSize(size_t bytes) const;
  int getSpineIndexForTextReference() const;

  size_t getBookSize() const;
  float calculateProgress(int currentSpineIndex, float currentSpineRead) const;
  // Percentage jumps select weighted linear content; the outputs are unchanged on failure.
  bool findSpineForProgress(float fraction, int& spineIndex, float& chapterFraction) const;
  CssParser* getCssParser() const { return cssParser.get(); }
  int resolveHrefToSpineIndex(const std::string& href) const;
};
