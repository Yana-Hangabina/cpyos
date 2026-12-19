#include "EpubReaderActivity.h"
#include "AnnotationExport.h"
#include "booksource/BookSource.h"
#include "booksource/RowTail.h"
#include "components/StatusCards.h"

#include "NetworkStartup.h"

#include <Epub/Page.h>
#include <Epub/FontManifest.h>
#include <Epub/blocks/TextBlock.h>
#include <Epub/css/CssParser.h>
#include <FontCacheManager.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <Print.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <SdCardFontCache.h>
#include <SdCardFontSystem.h>
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
#include "ReaderBlockFonts.h"
#include "SystemFontPack.h"
#include "Typography.h"
#endif
#include "EmojiFont.h"
#include <TtfEpdFont.h>
#include <TrustedTime.h>
#include <Txt.h>
#include <WiFi.h>

#ifdef ENABLE_CHINESE_VERSION
namespace {
uint64_t readerMonotonicMs();
}  // namespace
#endif

// The windowed-push watchdog lives in main.cpp: the area path has no bounded
// wait inside epdiy, so callers arm a deadline and a stuck scan restarts instead
// of hanging the device (this board has no reset button).
extern void armScanWatchdog(uint32_t timeoutMs);
extern void disarmScanWatchdog();
#include <esp_system.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <functional>
#include <iterator>
#include <limits>

#include "AchievementsStore.h"
#include "BleInput.h"
#include <ChangedRegion.h>
#include <PanelInsets.h>
#include "BookmarkEntry.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "DictionaryWordSelectActivity.h"
#include "EpubReaderBookmarksActivity.h"
#include "EpubReaderChapterSelectionActivity.h"
#include "EpubReaderFootnoteSelectActivity.h"

#if defined(CROSSPOINT_PLUS_PORT)
// Port bench entry point (CMD:embfont). Embedded CFF faces used to be skipped
// here because the vendored FreeType scaled their outlines twice; the driver
// now loads unhinted when no pshinter module is linked, so both outline kinds
// are used.
extern "C" bool plus_embedded_font_enabled();
#endif
#include "EpubReaderFootnotesActivity.h"
#include "EpubReaderPercentSelectionActivity.h"
#include "EpubReaderUtils.h"
#include "KOReaderCredentialStore.h"
#include "KOReaderSyncActivity.h"
#include "MappedInputManager.h"
#include "ProgressMapper.h"
#include "QrDisplayActivity.h"
#include "ReaderActivity.h"
#include "ReaderFontSizes.h"
#include "ReaderToolbarUi.h"
#include "SelectionActionBar.h"
#include "SelectionGeometry.h"
#include "ReaderUtils.h"
#include "ReadingStatsStore.h"
#include "RecentBooksStore.h"
#include "SdCardFontSystem.h"
#include "SilentRestart.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "activities/settings/SettingsActivity.h"
#include "activities/settings/TextSettingsActivity.h"
#include "components/FontPreloadView.h"
#include "util/HtmlToPlainText.h"
#include "util/BookCacheUtils.h"
#include "util/BookmarkFile.h"
#include "util/DictionaryRegistry.h"
#include "util/ReadingBackground.h"
#include "util/ReadingGuideLine.h"
#include "util/SelectionText.h"
#ifdef ENABLE_CHINESE_VERSION
#include <WeReadStore.h>

#include "activities/apps/weread/WeReadProgressSyncActivity.h"
#include "activities/settings/FontDownloadActivity.h"
#include "activities/settings/FontExtrasActivity.h"
#endif
#include "components/UITheme.h"
#include "components/icons/listIcons.h"
#include "fontIds.h"
#include "util/AchievementPopupUtils.h"
#include "util/BookmarkUtil.h"
#include "util/ButtonNavigator.h"
#include "util/ScreenshotUtil.h"
#include "util/TimeUtils.h"

#ifdef BOARD_HAS_PSRAM
// Implemented by the linked book-source component (see
// JjwxcApp/src/app/JjwxcReaderMethods.cpp). The reader needs only the
// ownership test to drop its derived caches when a sourced book closes; when
// no component is linked the build provides a false-returning stub.
bool parseJjwxcNovelIdFromPath(const std::string& path, char* out, size_t cap);
#endif

namespace {
constexpr uint8_t MAX_PAGE_TURN_RATE = 30;
// The X4 Pro and X4 Classic carry the X4's panel but sit outside isXteinkDevice()
// (that helper also gates power management). Overlay refresh choices are per-panel:
// this family runs the grayscale anti-aliasing pass, so chrome painted over a
// fresh page needs the HALF ghost-cleanup and closing re-renders the page.
// EEGO A4 runs the same grayscale AA pass on its UC8279C 4-gray panel, so its
// overlay paints need the identical full-waveform treatment: a FAST differential
// after the AA waveform leaves the covered page ghosting through the chrome.
bool xteinkClassPanel() {
  return gpio.isXteinkDevice() || BoardConfig::isX4Pro() || FREEINK_DEVICE_X4CLASSIC || FREEINK_DEVICE_EEGO_A4;
}

constexpr int PAGE_TURN_RATES[] = {1, 1, 3, 6, 12};
constexpr float bookmarkProgressEpsilon = 0.0001f;

// refreshed UI reader chrome (frame 04). The header uses the reader's status face
// (a vector face on Read Pico, the small UI face elsewhere); the numeric face
// is the same tabular one the old status bar used for clock and page counts.
#if FREEINK_DEVICE_READPICO
constexpr int kChromeTextFont = READER_STATUS_FONT_ID;
constexpr int kChromeNumericFont = BaseTheme::STATUS_NUMERIC_FONT_ID;
#else
constexpr int kChromeTextFont = SMALL_FONT_ID;
constexpr int kChromeNumericFont = UI_10_FONT_ID;
#endif
// Reader footer wave band: the mock's 280x18 strip is 18 css ≈ 33 device px
// at 684/372, floating in a 20 css (≈37 px) row beside the percentage.
constexpr int kChromeWaveHeight = 40;
constexpr int kChromeWaveBarH = 33;
constexpr int kChromeHeaderGap = 8;   // air between the header rule and the body
constexpr int kChromeFooterGap = 8;   // air between the body and the wave
constexpr int kChromeWaveToPages = 10;  // air between the wave and its page numbers

int clampPercent(int percent) {
  if (percent < 0) {
    return 0;
  }
  if (percent > 100) {
    return 100;
  }
  return percent;
}

constexpr char READ_FOLDER[] = "/read";

bool isInReadFolder(const std::string& path) {
  constexpr size_t n = sizeof(READ_FOLDER) - 1;
  return path.size() > n && path.compare(0, n, READ_FOLDER) == 0 && path[n] == '/';
}

struct ProgressRange {
  float start;
  float end;
};

ProgressRange getPageProgressRange(const std::shared_ptr<Epub>& epub, const int spineIndex, const int page,
                                   const int pageCount) {
  if (pageCount <= 1) {
    return {epub->calculateProgress(spineIndex, 0.0f), epub->calculateProgress(spineIndex, 1.0f)};
  }

  const float step = 1.0f / static_cast<float>(pageCount - 1);
  const float anchor = std::clamp(static_cast<float>(page) * step, 0.0f, 1.0f);
  const float start = std::max(0.0f, anchor - (step * 0.5f));
  const float end = std::min(1.0f, anchor + (step * 0.5f));
  return {epub->calculateProgress(spineIndex, start), epub->calculateProgress(spineIndex, end)};
}

bool bookmarkMatchesProgress(const BookmarkEntry& bookmark, const int spineIndex, const int page, const int pageCount,
                             const ProgressRange& pageRange) {
  if (bookmark.computedSpineIndex == spineIndex && bookmark.computedChapterPageCount == pageCount &&
      bookmark.computedChapterProgress == page) {
    return true;
  }

  const float bookmarkProgress = std::clamp(bookmark.percentage, 0.0f, 1.0f);
  return bookmarkProgress + bookmarkProgressEpsilon >= pageRange.start &&
         bookmarkProgress - bookmarkProgressEpsilon <= pageRange.end;
}

std::string buildReadFolderDestination(const std::string& srcPath) {
  const size_t lastSlash = srcPath.rfind('/');
  const std::string filename = (lastSlash != std::string::npos) ? srcPath.substr(lastSlash + 1) : srcPath;

  Storage.mkdir(READ_FOLDER);
  std::string dstPath = std::string(READ_FOLDER) + "/" + filename;
  if (!Storage.exists(dstPath.c_str())) {
    return dstPath;
  }

  const size_t dotPos = filename.rfind('.');
  const std::string base = (dotPos != std::string::npos) ? filename.substr(0, dotPos) : filename;
  const std::string ext = (dotPos != std::string::npos) ? filename.substr(dotPos) : "";
  int suffix = 2;
  do {
    dstPath = std::string(READ_FOLDER) + "/" + base + " (" + std::to_string(suffix) + ")" + ext;
    suffix++;
  } while (Storage.exists(dstPath.c_str()) && suffix < 100);
  return dstPath;
}

void moveFinishedBookToReadFolder(const std::string& srcPath, const std::string& dstPath) {
  LOG_INF("ERS", "Moving finished epub: %s -> %s", srcPath.c_str(), dstPath.c_str());
  if (!Storage.rename(srcPath.c_str(), dstPath.c_str())) {
    LOG_ERR("ERS", "Failed to move finished book to '/Read' folder");
    return;
  }

  // Protected-book sidecars travel with the book; a protected book separated
  // from its key no longer opens, so a failed move rolls everything back.
  static constexpr const char* SIDECARS[] = {".key", ".rights"};
  for (size_t i = 0; i < std::size(SIDECARS); i++) {
    const std::string from = srcPath + SIDECARS[i];
    if (!Storage.exists(from.c_str())) continue;
    const std::string to = dstPath + SIDECARS[i];
    if (Storage.rename(from.c_str(), to.c_str())) continue;
    LOG_ERR("ERS", "Failed to move sidecar %s -> %s", from.c_str(), to.c_str());
    for (size_t j = 0; j < i; j++) {
      Storage.rename((dstPath + SIDECARS[j]).c_str(), (srcPath + SIDECARS[j]).c_str());
    }
    if (!Storage.rename(dstPath.c_str(), srcPath.c_str())) {
      LOG_ERR("ERS", "Failed to restore epub after sidecar move failure: %s -> %s", dstPath.c_str(), srcPath.c_str());
    }
    return;
  }

  const bool artifactsOk = relocateBookArtifacts(srcPath, dstPath);
  const bool referencesOk = relocateBookReferences(srcPath, dstPath);
  if (!artifactsOk || !referencesOk) {
    LOG_ERR("ERS", "Finished-book data migration incomplete: %s -> %s", srcPath.c_str(), dstPath.c_str());
  }
}

int getChapterTocIndex(const Epub& epub, const int spineIndex, std::optional<uint32_t> visibleOffset,
                       uint8_t* chapterProgress = nullptr) {
  if (Txt::isTxtOrMd(epub.getSourcePath()) && visibleOffset) {
    const int index = Txt::tocIndexForPosition(epub.getSourcePath(), epub.getCachePath(), *visibleOffset, chapterProgress);
    if (index >= 0 && index < epub.getTocItemsCount()) return index;
  }
  return epub.getTocIndexForSpineIndex(spineIndex);
}

std::string getStatsChapterTitle(const Epub& epub, const int spineIndex, std::optional<uint32_t> visibleOffset,
                                 uint8_t* chapterProgress = nullptr) {
  int tocIndex = getChapterTocIndex(epub, spineIndex, visibleOffset, chapterProgress);
  if (tocIndex < 0) {
    int nearestTocIndex = -1;
    int nearestSpineIndex = -1;
    for (int index = 0; index < epub.getTocItemsCount(); ++index) {
      const int tocSpineIndex = epub.getSpineIndexForTocIndex(index);
      if (tocSpineIndex <= spineIndex && tocSpineIndex >= nearestSpineIndex) {
        nearestSpineIndex = tocSpineIndex;
        nearestTocIndex = index;
      }
    }
    tocIndex = nearestTocIndex;
  }
  return tocIndex < 0 ? "" : epub.getTocItem(tocIndex).title;
}

uint8_t getStatsChapterProgressPercent(const int currentPage, const int pageCount) {
  if (pageCount <= 0) return 0;
  return static_cast<uint8_t>(clampPercent(
      static_cast<int>((static_cast<float>(currentPage + 1) / static_cast<float>(pageCount)) * 100.0f + 0.5f)));
}

}  // namespace

bool EpubReaderActivity::needsPartialRebuild() const {
  return section && !section->isBuilding() && section->isPartial() && failedBuildSpine_ != currentSpineIndex &&
         section->currentPage + PARTIAL_REBUILD_START_MARGIN >= static_cast<int>(section->pageCount);
}

bool EpubReaderActivity::deferBluetoothStart() const {
  // Preparation blocks a new host, not an existing reader/menu connection.
  return !section || section->isBuilding() || section->pageCount == 0 || needsPartialRebuild();
}

void EpubReaderActivity::prepareChapterBuild() {
  // C3 and PSRAM hosts retain existing links; parser memory guards still apply.
#if FREEINK_CAP_BLE_HID_HOST && !CROSSPOINT_BLE_HOST_PSRAM && !CONFIG_IDF_TARGET_ESP32C3
  bleinput::stop();
#endif
#if CONFIG_IDF_TARGET_ESP32C3 && FREEINK_CAP_BLE_HID_HOST
  // Reclaim arenas before parser allocations interleave with them; retain the
  // selected font and coverage index for both layout and subsequent reading.
  if (auto* cache = renderer.getFontCacheManager()) cache->releaseSdFontCaches();
#endif
}

bool EpubReaderActivity::updateChapterBuild() {
  RenderLock lock(RenderLock::Mode::Try);
  if (!lock.ownsLock()) return true;
  if (!section) return true;

  if (needsPartialRebuild() && buildViewportWidth > 0) {
    const ReaderRenderSpec buildSpec = effectiveRenderSpec(buildViewportWidth, buildViewportHeight);
    prepareChapterBuild();
    if (!section->startBuild(buildSpec)) {
      if (!handleBuildFailure("deferred partial start", section->buildError())) requestUpdate();
      return false;
    }
    LOG_DBG("ERS", "Reader near partial watermark (%d/%d), resuming extension build", section->currentPage,
            section->pageCount);
  }
  if (!section->isBuilding()) return true;

  bool suspendForBluetooth = false;
#if CONFIG_IDF_TARGET_ESP32C3 && FREEINK_CAP_BLE_HID_HOST
  suspendForBluetooth = SETTINGS.bluetoothEnabled;
#endif
  // A paused parser still owns its heap. Build beyond the restart margin, then
  // persist a partial cache and release the parser to bound its lifetime.
  const int buildWindow = BUILD_WINDOW_AHEAD + (suspendForBluetooth ? PARTIAL_REBUILD_START_MARGIN : 0);
  const bool pendingReposition = cachedVisibleTextOffset.has_value() || cachedChapterTotalPageCount != 0;
  // Not under an open toolbar/panel: those repaint straight onto the page in the framebuffer.
  if (((!suspendForBluetooth && section->isPartial()) || (suspendForBluetooth && pendingReposition) ||
       static_cast<int>(section->pageCount) < section->currentPage + buildWindow) &&
      overlay == Overlay::None && buildTickHeapGate()) {
    // A build step can lend the framebuffer (image probes), which hands it back white while the
    // panel still shows the page; redraw so nothing is later painted over the blank buffer.
    const uint32_t loansBefore = renderer.frameBufferLoanCount();
    if (!section->buildSomeMore(BACKGROUND_BUILD_PAGES_PER_TICK)) {
      if (!handleBuildFailure("background build", section->buildError())) requestUpdate();
      return false;
    }
    if (renderer.frameBufferLoanCount() != loansBefore) {
      pageBufferStale = true;
      requestUpdate();
    }
    if (section->isBuildComplete() && applyDeferredReposition()) requestUpdate();
  }

  if (suspendForBluetooth && section->isBuilding() && !pendingReposition &&
      static_cast<int>(section->pageCount) >= section->currentPage + buildWindow) {
    section->suspendBuild();
    if (section->buildError() != Section::BuildError::None) {
      if (!handleBuildFailure("partial suspend", section->buildError())) requestUpdate();
      return false;
    }
  }
  return true;
}

EpubReaderActivity::~EpubReaderActivity() {
  // Idempotent backstop: onExit() normally already released the embedded font.
  releaseEmbeddedFont();
  ImageBlock::setExtractor(nullptr, nullptr);
  settleOverlayRefresh();
  discardOverlayPage();
  section.reset();
  if (pendingReadFolderMove && epub) {
    const std::string srcPath = epub->getSourcePath();
    const std::string dstPath = buildReadFolderDestination(srcPath);
    epub.reset();
    moveFinishedBookToReadFolder(srcPath, dstPath);
  } else {
    epub.reset();
  }
}

void EpubReaderActivity::onExit() {
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  signInReminder_.dismiss();
#endif
  // If the reader was closed before loop() got a chance to consume the
  // show-time hint write, persist it here (onExit runs on the UI task too).
  if (hintPersistPending_.exchange(false)) {
    const bool persisted = SETTINGS.saveToFile();
    LOG_INF("ERS", "gesture hint marked seen on exit; persisted=%d", persisted ? 1 : 0);
  }
  waterTurnDirection = 0;  // 未消费的动画请求不跨 Activity 存活 / an unconsumed request never outlives the reader
  // The DU exemption is reader-page scoped; never leave it armed for other screens.
  GfxRenderer::setExperimentalReaderDu(false);
  // A5: drop the book's embedded font (if any) before anything else is torn down,
  // so the renderer never keeps a pointer to a freed face.
  releaseEmbeddedFont();
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
  // M2 pinned up to three block-size faces for this session's cached sections.
  // Clearing the pins lets the next configure() (reader re-entry or a UI scale
  // change) release them.
  system_font_pack::releasePinnedPointSizes();
#endif
  if (footnoteDepth > 0 && epub) {
    const SavedPosition& origin = savedPositions[0];
    saveProgress(origin.spineIndex, origin.pageNumber, 0);
  }

#ifdef ENABLE_CHINESE_VERSION
  if (weReadTracking_) {
    flushWeReadPendingSeconds();
    // Leaving the book is a natural settle point: if Wi-Fi is already up the
    // remainder is handed to the background worker before the reader dies.
    kickWeReadTimeSync();
    weReadTracking_ = false;
    weReadClock_.stop();
  }
#endif

  READING_STATS.endSession();
  ACHIEVEMENTS.recordSessionEnded(READING_STATS.getLastSessionSnapshot());
#if FREEINK_DEVICE_READPICO
  // Four frames of PSRAM; the reader is the only owner and gives them back here.
  freePageCache();
#endif
#ifdef BOARD_HAS_PSRAM
  {
    // The reader decompresses spine items and lays out pages into plaintext
    // files under /.crosspoint/epub_*/. Those are a copy of the book that bypasses
    // any protection on the EPUB itself, so they must not outlive the session.
    // Rebuilt on the next open; the cost is one re-index, the alternative is a
    // plaintext chapter cache on the card.
    char novelId[16];
    if (epub && parseJjwxcNovelIdFromPath(epub->getSourcePath(), novelId, sizeof(novelId))) {
      section.reset();
      const std::string cache = epub->getCachePath();
      Storage.removeDir((cache + "/sections").c_str());
      Storage.removeDir((cache + "/html").c_str());
      LOG_DBG("ERS", "Removed derived plaintext caches for JJWXC book %s", novelId);
    }
  }
#endif
  showPendingAchievementPopups(renderer);
  ReaderActivity::onExit();
#if FREEINK_DEVICE_EEGO_A4
  // EEGO uses a single-pass grayscale page; force a clean first frame after exit.
  renderer.requestNextFullRefresh();
#endif
}

#if CROSSPOINT_VECTOR_FONTS
namespace {
// Reads an uncompressed zip member into a PSRAM buffer that grows by doubling. A
// body font is megabytes, so this must never touch internal RAM; doubling keeps
// the total copy at O(n), and the cap stops a corrupt or hostile entry from
// exhausting PSRAM.
class PsramGrowingSink final : public Print {
 public:
  static constexpr uint32_t kMaxBytes = 6u * 1024u * 1024u;

  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* data, size_t size) override {
    if (size == 0) return 0;
    if (size_ + size > kMaxBytes) {
      overflowed_ = true;
      return 0;
    }
    if (!ensure(static_cast<uint32_t>(size_ + size))) return 0;
    memcpy(buf_.get() + size_, data, size);
    size_ += size;
    return size;
  }

  bool overflowed() const { return overflowed_; }
  uint32_t size() const { return size_; }
  const uint8_t* data() const { return buf_.get(); }
  memory::ByteBuffer take() {
    size_ = cap_ = 0;
    return std::move(buf_);
  }

 private:
  bool ensure(uint32_t need) {
    if (buf_ && cap_ >= need) return true;
    uint32_t next = cap_ ? cap_ : 64u * 1024u;
    while (next < need) next *= 2;
    if (next > kMaxBytes) next = kMaxBytes;
    auto grown = memory::makePsramByteBufferUninitializedNoThrow(next);
    if (!grown) return false;
    if (buf_) memcpy(grown.get(), buf_.get(), size_);
    buf_ = std::move(grown);
    cap_ = next;
    return true;
  }
  memory::ByteBuffer buf_;
  uint32_t size_ = 0;
  uint32_t cap_ = 0;
  bool overflowed_ = false;
};

}  // namespace
#endif

void EpubReaderActivity::loadEmbeddedFontIfPresent() {
#if CROSSPOINT_VECTOR_FONTS
  if (!epub) return;
  // The OPF-derived list is only built while the metadata cache is generated;
  // Epub::load() short-circuits from that cache on later opens, so fall back to
  // the package's own file list. This is what made the font silently disappear
  // after the first open on the device.
  epub->discoverEmbeddedFontsFromZip();
  if (epub->getEmbeddedFonts().empty()) return;
#if defined(CROSSPOINT_PLUS_PORT)
#endif

  const auto pointSize = SETTINGS.fontPointSize;
  const bool havePsram = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) > 0;
  const size_t cacheBytes = havePsram ? 1024 * 1024 : 32 * 1024;
  const uint16_t maxGlyphs = havePsram ? 4096 : 768;
  const bool fourBit = renderer.getGrayscaleLevels() == 16;

  for (const auto& href : epub->getEmbeddedFonts()) {
    PsramGrowingSink sink;
    if (!epub->readItemContentsToStream(href, sink, 4096, /*allowEarlyStop=*/false, /*psramChunkSize=*/64 * 1024)) {
      LOG_DBG("ERS", "Embedded font read failed: %s", href.c_str());
      continue;
    }
    const uint32_t fontBytes = sink.size();
    if (sink.overflowed() || fontBytes < 512) {
      LOG_DBG("ERS", "Embedded font rejected (size %u): %s", static_cast<unsigned>(fontBytes), href.c_str());
      continue;
    }
    auto face = makeUniqueNoThrow<TtfEpdFont>();
    if (!face) return;
    auto bytes = sink.take();
    face->addResidentSource(TtfEpdFont::Regular, bytes.get(), fontBytes);
    if (!face->load(pointSize, /*twoBit=*/true, cacheBytes, maxGlyphs, fourBit)) {
      LOG_DBG("ERS", "Embedded font parse failed: %s", href.c_str());
      continue;
    }
    face->build(" ");
    const std::string family = epubfont::familyFromHref(href);
    const int id = readerVectorFontId((family + "\x01epub").c_str(), static_cast<uint8_t>(pointSize));
    renderer.insertFont(id, face->family());
    renderer.registerTtfFont(id, face.get());
#if defined(CROSSPOINT_PLUS_PORT)
    // Facts for the CFF scale report: face metrics vs what the renderer measures
    // for one glyph. TTF and CFF at the same point size should print the same.
    {
      const EpdFontData* fd = face->family().getData(EpdFontFamily::REGULAR);
      if (fd != nullptr) {
        LOG_DBG("ERS", "embedded face metrics: advY=%u asc=%d desc=%d", (unsigned)fd->advanceY, fd->ascender,
                fd->descender);
      }
      LOG_DBG("ERS", "embedded face measure: line=%d A=%d", renderer.getLineHeight(id),
              renderer.getTextWidth(id, "A"));
    }
#endif
    embeddedFontBytes_ = std::move(bytes);
    embeddedFont_ = face.release();
    embeddedFontId_ = id;
    embeddedFontFourBit_ = fourBit;
    SETTINGS.readerFontOverrideId = id;
    LOG_DBG("ERS", "Embedded EPUB font: %s @%upt id=%d (%u bytes)", family.c_str(), static_cast<unsigned>(pointSize), id,
            static_cast<unsigned>(fontBytes));
    return;
  }
#endif
}

void EpubReaderActivity::releaseEmbeddedFont() {
#if CROSSPOINT_VECTOR_FONTS
  if (embeddedFontId_ != 0) {
    // Order mirrors SdCardFontSystem: drop the renderer's references first, then
    // free the face (its FreeType faces read the resident bytes), then the bytes.
    renderer.unregisterTtfFont(embeddedFontId_);
    renderer.removeFont(embeddedFontId_);
    embeddedFontId_ = 0;
  }
  SETTINGS.readerFontOverrideId = 0;
  delete embeddedFont_;
  embeddedFont_ = nullptr;
  embeddedFontBytes_.reset();
  embeddedFontFourBit_ = false;
#endif
}

bool EpubReaderActivity::loadBook() {
  faultKind_ = FaultKind::None;
  auto loadedEpub = makeUniqueNoThrow<Epub>(bookPath, bookPath, "/.crosspoint");
  if (!loadedEpub) {
    LOG_ERR("ERS", "Failed to allocate EPUB object");
    faultKind_ = FaultKind::OutOfMemory;
    return false;
  }

  const bool uncached = !Storage.exists((loadedEpub->getCachePath() + "/book.bin").c_str());
  if (uncached) {
#if FREEINK_CAP_BLE_HID_HOST && !CROSSPOINT_BLE_HOST_PSRAM && !CONFIG_IDF_TARGET_ESP32C3
    bleinput::stop();
#endif
    disableFastInitialRefresh();
    status_card::showWait(renderer, tr(STR_INDEXING), nullptr, nullptr, -1, false, millis());
  }

  bool loaded;
  {
    std::optional<GfxRenderer::FrameBufferLoan> loan;
    if (uncached) loan.emplace(renderer);
    loaded = loadedEpub->load(true, SETTINGS.embeddedStyle == 0);
  }
  if (!loaded) {
    // Surfaced by handleLoadFailure() as a dialog; loadedEpub dies with this
    // scope, so carry the reason out in a member.
    loadProtectionError = loadedEpub->getProtectionError();
    if (loadProtectionError.empty()) faultKind_ = faultKindForLoadError(loadedEpub->getLoadError());
    LOG_ERR("ERS", "Failed to load EPUB%s%s", loadProtectionError.empty() ? "" : ": ", loadProtectionError.c_str());
    return false;
  }
  epub = std::move(loadedEpub);

  ImageBlock::clearSessionRenderFailures();
  ImageBlock::setExtractor(epub.get(), [](void* ctx, const char* src, const char* dest, CancelCheck cancellation) {
    return static_cast<Epub*>(ctx)->extractItemToFile(src, dest, cancellation);
  });

  epub->setupCacheDir();

#ifdef ENABLE_CHINESE_VERSION
  wereadBookId_[0] = '\0';
  if (WeReadStore::findBookIdForPath(epub->getSourcePath(), wereadBookId_, sizeof(wereadBookId_)) &&
      strncmp(wereadBookId_, "MP_WXS_", 7) == 0) {
    wereadBookId_[0] = '\0';
  }
  if (wereadBookId_[0]) {
    const uint32_t timestamp = TimeUtils::getCurrentValidTimestamp();
    if (timestamp != 0) {
      switch (WeReadStore::promoteShelfBook(wereadBookId_, timestamp)) {
        case WeReadStore::ShelfSortResult::Ok:
          break;
        case WeReadStore::ShelfSortResult::Degraded:
          LOG_DBG("WR", "Large shelf: recent book promotion deferred until sync");
          break;
        case WeReadStore::ShelfSortResult::StorageError:
          LOG_ERR("WR", "Failed to promote recently opened shelf book");
          break;
      }
    }
  }
#endif
  bool hasSavedProgress = false;

  HalFile f;
  if (Storage.openFileForRead("ERS", epub->getCachePath() + "/progress.bin", f)) {
    uint8_t data[10];
    int dataSize = f.read(data, sizeof(data));
    if (dataSize == 4 || dataSize == 6 || dataSize == 10) {
      hasSavedProgress = true;
      currentSpineIndex = data[0] + (data[1] << 8);
      nextPageNumber = data[2] + (data[3] << 8);
      if (nextPageNumber == UINT16_MAX) {
        LOG_DBG("ERS", "Ignoring stale last-page sentinel from progress cache");
        nextPageNumber = 0;
      }
      cachedSpineIndex = currentSpineIndex;
      LOG_DBG("ERS", "Loaded cache: %d, %d", currentSpineIndex, nextPageNumber);
    }
    if (dataSize == 6) {
      cachedChapterTotalPageCount = data[4] + (data[5] << 8);
    } else if (dataSize == 10) {
      cachedChapterTotalPageCount = data[4] + (data[5] << 8);
      cachedVisibleTextOffset = static_cast<uint32_t>(data[6]) | (static_cast<uint32_t>(data[7]) << 8) |
                                (static_cast<uint32_t>(data[8]) << 16) | (static_cast<uint32_t>(data[9]) << 24);
    }
  }

  if (!hasSavedProgress && Txt::isTxtOrMd(bookPath)) {
    uint32_t visibleOffset = 0;
    switch (Txt::restoreLegacyProgress(bookPath, epub->getCachePath(), visibleOffset)) {
      case txt_progress::LegacyResult::Absent:
        break;
      case txt_progress::LegacyResult::Restored:
        currentSpineIndex = cachedSpineIndex = 0;
        nextPageNumber = 0;
        cachedVisibleTextOffset = pendingOffsetJump = visibleOffset;
        legacyProgressPending = true;
        break;
      case txt_progress::LegacyResult::Failed:
        legacyProgressPending = true;
        loadProtectionError = "txt progress migration failed";
        return false;
    }
  }

  if (currentSpineIndex == 0) {
    const int textSpineIndex = epub->getSpineIndexForTextReference();
    // -1 when the book has no linear spine item at all: stay where we are.
    if (textSpineIndex > 0) {
      currentSpineIndex = textSpineIndex;
      cachedVisibleTextOffset.reset();
      LOG_DBG("ERS", "Opened for first time, navigating to text reference at index %d", textSpineIndex);
    }
  }

#ifdef ENABLE_CHINESE_VERSION
  if (wereadBookId_[0]) {
    float initialProgress = 0.0f;
    const bool loaded = WeReadStore::loadInitialProgress(wereadBookId_, initialProgress);
    if (hasSavedProgress || !loaded || initialProgress <= 0.0f) {
      WeReadStore::clearInitialProgress(wereadBookId_);
    } else if (jumpToFraction(initialProgress)) {
      clearInitialProgressAfterSave_ = true;
    } else {
      WeReadStore::clearInitialProgress(wereadBookId_);
    }
    // Effective reading time starts counting only for WeRead books with the
    // opt-in enabled; the ledger itself lives on the card.
    weread_time_sync::begin();
    if (weread_time_sync::enabled()) {
      const uint64_t nowMs = readerMonotonicMs();
      weReadClock_.begin(nowMs);
      weReadLastSampleMs_ = nowMs;
      weReadTracking_ = true;
    }
  }
#endif

  READING_STATS.beginSession(
      epub->getSourcePath(), epub->getTitle(), epub->getAuthor(), epub->getCoverBmpPath(),
      clampPercent(static_cast<int>(epub->calculateProgress(currentSpineIndex, 0.0f) * 100.0f + 0.5f)),
      getStatsChapterTitle(*epub, currentSpineIndex, cachedVisibleTextOffset), 0);

  loadLinkStack();
  loadCachedBookmarks();
  // A5: honour a font carried inside the package, if any (and if the user has not
  // chosen an SD font). Done last so the override applies to the first render.
  loadEmbeddedFontIfPresent();
  return true;
}

ChapterPosition EpubReaderActivity::chapterPosition() const {
  if (section) return {section->currentPage, section->estimatedTotalPages()};
  return {nextPageNumber, cachedChapterTotalPageCount};
}

int EpubReaderActivity::bookPercentFor(const ChapterPosition& position) const {
  if (!epub || epub->getBookSize() == 0 || !position.hasTotal()) return 0;
  // The page index can run past the chapter's estimated total while it is still
  // building, so the fraction is clamped before the cast.
  const float fraction = epub->calculateProgress(currentSpineIndex, position.chapterFraction());
  return static_cast<int>(std::clamp(fraction, 0.0f, 1.0f) * 100.0f + 0.5f);
}

void EpubReaderActivity::openReaderMenu() {
  clearPendingTurns();
  if (usesToolbarMenu()) {
    // Reached from a child activity's result handler (footnotes, bookmarks,
    // go-to-percent... cancelled back to the menu), so the framebuffer holds
    // that screen, not the page: re-render the page and let renderBook() put
    // the toolbar on top. The in-reader fast path is openOverlay().
    overlay = Overlay::Toolbar;
    focusedTool = 0;
    panelHoldJumped = false;
    panelCursorShown = !mappedInput.hasTouch();
    if (!toolbarUi) toolbarUi = makeUniqueNoThrow<ReaderToolbarUi>(renderer);
    if (!toolbarUi) {
      LOG_ERR("ERS", "OOM allocating reader toolbar");
      overlay = Overlay::None;
      return;
    }
    toolbarUi->begin();
    discardOverlayPage();
    requestUpdate();
    return;
  }
  const ChapterPosition position = chapterPosition();
  const int currentPage = position.displayPage();
  const int totalPages = position.totalPages;
  const int bookProgressPercent = bookPercentFor(position);
#ifdef BOARD_HAS_PSRAM
  resolveJjwxcBook();
  const bool isJjwxc = jjwxcBook_;
#else
  const bool isJjwxc = false;
#endif
  startActivityForResultWith<EpubReaderMenuActivity>(
      [this](const ActivityResult& result) {
        READING_STATS.resumeSession();
        const auto& menu = std::get<MenuResult>(result.data);
        if (SETTINGS.orientation != menu.orientation) {
          applyOrientation(menu.orientation);
        }
        toggleAutoPageTurn(menu.pageTurnRate);
#if FREEINK_DEVICE_EEGO_A4
        // EEGO's single-pass grayscale page must clear the menu first.
        pagesUntilFullRefresh = 1;
        forcedRefreshPending = true;
#endif
        if (!result.isCancelled) {
          onReaderMenuConfirm(static_cast<EpubReaderMenuActivity::MenuAction>(menu.action));
        }
      },
      epub->getTitle(), currentPage, totalPages, bookProgressPercent, SETTINGS.orientation,
      !currentPageFootnotes.empty(), !cachedBookmarks.empty(), isJjwxc, selectedMenuAction);
}

ReaderRenderSpec EpubReaderActivity::effectiveRenderSpec(const uint16_t width, const uint16_t height) const {
  auto spec = SETTINGS.readerRenderSpec(width, height);
  spec.collectTouchLinks = mappedInput.hasTouch();
  if (stylesDisabledForSession_) spec.embeddedStyle = false;
  return spec;
}

bool EpubReaderActivity::handleBuildFailure(const char* stage, const Section::BuildError error) {
  if (failedBuildSpine_ == currentSpineIndex) return false;
  bool retry = false;
#ifndef BOARD_HAS_PSRAM
  retry = error == Section::BuildError::OutOfMemory && !stylesDisabledForSession_ && SETTINGS.embeddedStyle != 0;
#endif
  if (retry) {
    // A page number is not a content position after CSS changes. Explicit
    // anchor/percentage/offset requests retain precedence over the displayed page.
    if (pendingPageJump == std::numeric_limits<uint16_t>::max()) {
      pendingPercentJump = true;
      pendingSpineProgress = 1.0f;
    }
    if (pendingAnchor.empty() && !pendingPercentJump && !pendingOffsetJump) {
      if (renderedSpineIndex_ == currentSpineIndex && currentPageVisibleOffset) {
        pendingOffsetJump = currentPageVisibleOffset;
      } else if (cachedSpineIndex == currentSpineIndex && cachedVisibleTextOffset) {
        pendingOffsetJump = cachedVisibleTextOffset;
      }
    }
    pendingPageJump.reset();
    clearDeferredReposition();
    nextPageNumber = 0;
    stylesDisabledForSession_ = true;
  }
  if (section) section->abandonBuild();
  section.reset();
  if (auto* css = epub->getCssParser()) css->clear();
  discardOverlayPage();
  currentPageLinks.clear();
  currentPageFootnotes.resize(0);
  if (auto* cache = renderer.getFontCacheManager()) cache->releaseSdFontCaches();
  buildHeapPaused = false;
  buildPopupPending = false;
  failedBuildSpine_ = retry ? -1 : currentSpineIndex;
  if (!retry) faultKind_ = faultKindForBuildError(error);
  LOG_ERR("ERS", "Build failed: spine=%d stage=%s error=%u retryWithoutCss=%d (free=%u, min=%u, maxAlloc=%u)",
          currentSpineIndex, stage, static_cast<unsigned>(error), retry, static_cast<unsigned>(ESP.getFreeHeap()),
          static_cast<unsigned>(ESP.getMinFreeHeap()), static_cast<unsigned>(ESP.getMaxAllocHeap()));
  if (retry) {
    requestUpdate();
  } else {
    automaticPageTurnActive = false;
  }
  return retry;
}

EpubReaderActivity::FaultKind EpubReaderActivity::faultKindForBuildError(const Section::BuildError error) {
  switch (error) {
    case Section::BuildError::Io:
      return FaultKind::StorageIo;
    case Section::BuildError::OutOfMemory:
      return FaultKind::OutOfMemory;
    case Section::BuildError::ProtectedContent:
      return FaultKind::StaleCache;
    case Section::BuildError::InvalidData:
    case Section::BuildError::None:
    default:
      return FaultKind::InvalidBook;
  }
}

EpubReaderActivity::FaultKind EpubReaderActivity::faultKindForLoadError(const Epub::LoadError error) {
  switch (error) {
    case Epub::LoadError::StorageIo:
      return FaultKind::StorageIo;
    case Epub::LoadError::OutOfMemory:
      return FaultKind::OutOfMemory;
    case Epub::LoadError::Format:
    case Epub::LoadError::None:
    default:
      // A generic open failure with no protection reason is normally a card that
      // cannot be written; Epub reports StorageIo for those sites. Anything else
      // reaching here could not be read as a book at all.
      return FaultKind::InvalidBook;
  }
}

bool EpubReaderActivity::faultActive() const {
  return loadFault_ || (epub && faultKind_ != FaultKind::None && failedBuildSpine_ == currentSpineIndex);
}

bool EpubReaderActivity::faultRetryable() const {
  // A storage card can recover and an allocation can succeed on the next pass; a
  // package the parser rejected will not change by retrying it, and neither will
  // a cache sealed with a key this device no longer holds -- only a re-cache does.
  return faultKind_ == FaultKind::StorageIo || faultKind_ == FaultKind::OutOfMemory;
}

void EpubReaderActivity::clearFaultState() {
  loadFault_ = false;
  faultKind_ = FaultKind::None;
  failedBuildSpine_ = -1;
}

void EpubReaderActivity::paintFaultCard() {
  renderer.clearScreen();
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), faultRetryable() ? tr(STR_RETRY) : "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  switch (faultKind_) {
    case FaultKind::StorageIo:
      // The card is what makes this diagnosable: the old path said "invalid
      // book", which sent every report after the file instead of the card.
      status_card::showMessage(renderer, tr(STR_SD_CARD_ERROR), tr(STR_SD_CARD_ERROR_DETAIL));
      break;
    case FaultKind::OutOfMemory:
      status_card::showMessage(renderer, tr(STR_DICT_LOW_MEMORY), nullptr);
      break;
    case FaultKind::StaleCache:
      // Keeping this off the card-error card is the whole point: the bytes were
      // read fine, they just no longer decrypt, so "reinsert the card" sends the
      // user after the wrong thing. Only a re-cache replaces the sealed entries;
      // the same words the open-time key refusal uses say exactly that.
      status_card::showMessage(renderer, tr(STR_WEREAD_RECACHE_BOOK), tr(STR_BOOK_KEY_LOST));
      break;
    case FaultKind::InvalidBook:
    case FaultKind::None:
    default:
      status_card::showMessage(renderer, tr(STR_INDEX_FAILED), nullptr);
      break;
  }
}

bool EpubReaderActivity::handleFaultInput() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) || mappedInput.wasBackGesture()) {
    finish();
    return true;
  }
  if (!faultRetryable()) return true;
  int tapX = 0;
  int tapY = 0;
  // The card owns the screen: a tap is the touch boards' Retry (they have no
  // Confirm key), and Confirm is the button boards' equivalent.
  if (mappedInput.wasScreenTapped(tapX, tapY) ||
      mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    faultRecoveryTried_ = false;  // an explicit retry may attempt a remount again
    retryAfterFault(/*allowRecovery=*/true);
  }
  return true;
}

void EpubReaderActivity::retryAfterFault(const bool allowRecovery) {
  if (allowRecovery) faultRecoveryTried_ = false;
  const bool wasLoadFault = loadFault_ || !epub;
  clearFaultState();
  if (wasLoadFault) {
    loadProtectionError.clear();
    if (!loadBook()) {
      if (!handleLoadFailure()) {
        finish();
        return;
      }
    } else {
      faultRecoveryTried_ = false;
    }
    requestUpdate();
    return;
  }
  // A chapter's build failed: drop the section so the next render rebuilds it
  // with the current settings. The book object itself is still valid.
  {
    RenderLock lock;
    section.reset();
  }
  requestUpdate();
}

bool EpubReaderActivity::buildTickHeapGate() {
  const size_t freeHeap = ESP.getFreeHeap();
  const size_t maxBlock = ESP.getMaxAllocHeap();
  buildHeapPaused = freeHeap < BACKGROUND_BUILD_MIN_FREE_HEAP || maxBlock < BACKGROUND_BUILD_MIN_MAX_ALLOC;
#ifndef BOARD_HAS_PSRAM
  if (buildHeapPaused && !stylesDisabledForSession_ && SETTINGS.embeddedStyle != 0) return true;
#endif
  return !buildHeapPaused;
}

void EpubReaderActivity::showBuildPopup(GfxRenderer& renderer, int& pagesUntilFullRefresh) {
  if (!buildPopupPending || !renderer.hasFrameBuffer()) return;
  status_card::showWait(renderer, tr(STR_INDEXING), nullptr, nullptr, -1, false, millis());
  pagesUntilFullRefresh = 1;
  buildPopupPending = false;
}

void EpubReaderActivity::openDictionaryWordSelect() {
  // A configured-but-deleted dictionary keeps its name in the settings, so the
  // empty-name check alone let the lookup open and fail on the first word. Ask
  // the registry whether the folder still holds a usable dictionary.
  std::string dictionaryBase;
  if (!DictionaryRegistry::resolveBasePath(SETTINGS.dictionaryName, dictionaryBase)) {
    showDictionaryMessage = true;
    dictionaryMessageTime = millis();
    requestUpdate();
    return;
  }
  if (!section) return;
  auto page = section->loadPage(section->currentPage);
  if (!page) return;

  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);
  orientedMarginTop = selectionMarginTop();
  orientedMarginLeft += SETTINGS.screenMargin;

  VocabularyContext vocabulary;
  if (epub) {
    vocabulary.title = epub->getTitle();
    vocabulary.author = epub->getAuthor();
  }
  vocabulary.chapter = currentChapterTitle();
  vocabulary.page = static_cast<uint16_t>(section->currentPage + 1);
  vocabulary.spine = static_cast<uint16_t>(currentSpineIndex);
  if (currentPageVisibleOffset) vocabulary.startOffset = *currentPageVisibleOffset;
  startActivityForResultWith<DictionaryWordSelectActivity>(
      [this](const ActivityResult&) {
        READING_STATS.resumeSession();
        requestUpdate();
      },
      std::move(page), orientedMarginLeft, orientedMarginTop, /*selectOnly=*/false, std::move(vocabulary));
}

#ifdef ENABLE_CHINESE_VERSION
bool EpubReaderActivity::maybeOfferCompleteChineseFont() {
  const uint32_t codepoint = pendingMissingChineseCodepoint_.exchange(0, std::memory_order_relaxed);
  if (codepoint == 0 || FontExtrasActivity::wasPromptShownThisBoot()) return false;

#if defined(CROSSPOINT_SYSTEM_FONT_PACK) && defined(BOARD_HAS_PSRAM)
  // The embedded vector pack already covers the common 8,105 characters. A
  // missing glyph now means an extension is needed (rare CJK, another script,
  // or an emoji outside the bundled subset). Offer the downloadable packs
  // instead of switching to the old 2-bit NotoSansSC .cpfont: that path is
  // cleared by SdCardFontSystem::begin() on the next boot and hides 16-level AA.
  LOG_INF("FONT", "Missing glyph U+%04X; offering the Font Extras download", static_cast<unsigned>(codepoint));
  auto extras =
      makeUniqueNoThrow<FontExtrasActivity>(renderer, mappedInput, FontExtrasActivity::Purpose::ReaderPrompt);
  if (!extras) {
    LOG_ERR("FONT", "OOM allocating FontExtrasActivity (%zu bytes)", sizeof(FontExtrasActivity));
    return false;
  }
  startActivityForResult(std::move(extras), [this](const ActivityResult&) {
    READING_STATS.resumeSession();
    requestUpdate();
  });
  return true;
#else
  if (SETTINGS.sdFontFamilyName[0] != '\0') return false;

  LOG_INF("FONT", "Missing built-in Chinese glyph U+%04X; offering automatic NotoSansSC install",
          static_cast<unsigned>(codepoint));
  if (FontDownloadActivity::wasChineseFontPromptShownThisBoot()) return false;
  auto downloader =
      makeUniqueNoThrow<FontDownloadActivity>(renderer, mappedInput, FontDownloadActivity::Purpose::ReaderAutoInstall);
  if (!downloader) {
    LOG_ERR("FONT", "OOM allocating FontDownloadActivity (%zu bytes)", sizeof(FontDownloadActivity));
    return false;
  }
  startActivityForResult(std::move(downloader), [this](const ActivityResult&) {
    READING_STATS.resumeSession();
    requestUpdate();
  });
  return true;
#endif
}
#endif
namespace {
// Length of the UTF-8 sequence at `p` (1..4). Invalid lead bytes count as one so
// a damaged footnote body cannot stall the card layout.
size_t footnoteUtf8Length(const char* p) {
  const auto c = static_cast<unsigned char>(*p);
  if (c < 0x80) return 1;
  if ((c & 0xE0) == 0xC0) return 2;
  if ((c & 0xF0) == 0xE0) return 3;
  if ((c & 0xF8) == 0xF0) return 4;
  return 1;
}

// Collects at most `limit` bytes while the footnote item streams by, so the card
// never materializes a whole chapter in RAM.
class BoundedCollector final : public Print {
 public:
  explicit BoundedCollector(const size_t limit) : limit_(limit) {}
  size_t write(uint8_t c) override {
    if (data_.size() >= limit_) return 0;
    data_.push_back(static_cast<char>(c));
    return 1;
  }
  size_t write(const uint8_t* buffer, size_t size) override {
    const size_t room = limit_ > data_.size() ? limit_ - data_.size() : 0;
    const size_t take = std::min(size, room);
    data_.append(reinterpret_cast<const char*>(buffer), take);
    return take;
  }
  const std::string& data() const { return data_; }

 private:
  std::string data_;
  size_t limit_;
};
}  // namespace

bool EpubReaderActivity::handlePinchGesture() {
  // Two-finger pinch adjusts the font size by one step (spread = larger). The
  // SDK reports the gesture once, on release, so a gesture costs one reflow
  // instead of a frame-by-frame relayout (which e-ink cannot sustain).
  //
  // Must run from the reading surface, not from handleOverlayInput(): that one
  // only executes while a sheet is open, so a pinch in the page never reached it.
  float pinchScale = 0.0f;
  if (!mappedInput.wasPinch(pinchScale)) return false;
  // 1.08 / 0.92: a real two-finger spread rarely reaches 1.15 on this panel, and
  // the tighter thresholds made enlarging feel dead while shrinking worked.
  if (pinchScale < 1.08f && pinchScale > 0.92f) return false;
  const auto sizes = readerFontPointSizes(&sdFontSystem.registry(), SETTINGS.sdFontFamilyName);
  if (sizes.size() < 2) return false;
  const uint8_t current = snapToNearestPointSize(sizes, SETTINGS.fontPointSize);
  size_t index = 0;
  while (index < sizes.size() && sizes[index] != current) ++index;
  if (index >= sizes.size()) return false;
  int next = static_cast<int>(index);
  next += pinchScale >= 1.15f ? 1 : -1;
  next = std::clamp(next, 0, static_cast<int>(sizes.size()) - 1);
  const uint8_t nextPt = sizes[static_cast<size_t>(next)];
  LOG_DBG("ERS", "pinch %.2f -> %u pt", pinchScale, static_cast<unsigned>(nextPt));
  if (nextPt == SETTINGS.fontPointSize) return true;  // at the end of the range
  if (!readerFontPointSizeIsNative(&sdFontSystem.registry(), SETTINGS.sdFontFamilyName, nextPt)) {
    SETTINGS.useBuiltinReaderFontAt(nextPt);
  } else {
    SETTINGS.fontPointSize = nextPt;
  }
  // A pinch that repaginates with no visible acknowledgement reads as "nothing
  // happened" — show the resulting size for a moment.
  fontStepHintPointSize = SETTINGS.fontPointSize;
  fontStepHintUntilMs = millis() + 4000;
  applyTextSettingLive();
  return true;
}

namespace {
size_t countUtf8Codepoints(const char* text) {
  size_t count = 0;
  for (const char* p = text; p && *p; ++p) {
    if ((static_cast<unsigned char>(*p) & 0xC0) != 0x80) ++count;
  }
  return count;
}

// The long-press gesture, its travel allowance, the dropped-sample gap and the
// drag repaint cap are all constants of the shared tracker in SelectionHold.h --
// the PDF reader runs the same state machine, and these numbers must not exist
// twice.

constexpr int kAnnotationCardButtonH = 40;
// Paragraph-comment bubbles are ~20-30 px wide/high; a finger target needs more.
// Grow mostly away from the text: the bubble sits 3 px after the last glyph, so
// a large left pad would steal taps on the final character. The right side is
// the page margin, and the vertical pad uses the line's leading.
constexpr int kCommentBubbleHitPadLeft = 2;
constexpr int kCommentBubbleHitPadRight = 8;
constexpr int kCommentBubbleHitPadY = 8;
// Last-resort marker for a final line that reaches the screen edge with a count
// too wide to print. 14 px fits any line (lineEnd is at most screenWidth - 30) and
// still reads as a tappable dot once the hit padding is applied.
constexpr int kCommentMarkerSize = 14;
}  // namespace

void EpubReaderActivity::loadAnnotations() {
  annotations_.clear();
  annotationBubbles_.clear();
  annotationsLoaded = true;
  if (!epub) return;
  const std::string path = epub->getCachePath() + "/annotations.bin";
  HalFile file;
  if (!Storage.openFileForRead("ERS", path, file)) return;  // none yet is normal
  const size_t size = file.size();
  if (size == 0 || size > 64 * 1024) {
    file.close();
    LOG_ERR("ERS", "annotations: implausible size %u", static_cast<unsigned>(size));
    return;
  }
  std::vector<uint8_t> bytes(size);
  const int got = file.read(bytes.data(), size);
  file.close();
  if (got != static_cast<int>(size)) {
    LOG_ERR("ERS", "annotations: short read %d/%u", got, static_cast<unsigned>(size));
    return;
  }
  if (!annotations::deserialize(bytes.data(), bytes.size(), annotations_)) {
    // Rejected whole: a half-trusted range would underline the wrong sentence.
    annotations_.clear();
    LOG_ERR("ERS", "annotations: rejected %u bytes", static_cast<unsigned>(size));
    return;
  }
  LOG_DBG("ERS", "annotations: %u entries", static_cast<unsigned>(annotations_.size()));
}

void EpubReaderActivity::saveAnnotations() {
  if (!epub) return;
  annotations::normalize(annotations_);
  const auto bytes = annotations::serialize(annotations_);
  const std::string path = epub->getCachePath() + "/annotations.bin";
  const std::string tmp = path + ".tmp";
  {
    HalFile file;
    if (!Storage.openFileForWrite("ERS", tmp, file)) {
      LOG_ERR("ERS", "annotations: cannot open %s for write", tmp.c_str());
      return;
    }
    const size_t written = file.write(bytes.data(), bytes.size());
    file.close();
    if (written != bytes.size()) {
      LOG_ERR("ERS", "annotations: short write %u/%u", static_cast<unsigned>(written),
              static_cast<unsigned>(bytes.size()));
      Storage.remove(tmp.c_str());
      return;
    }
  }
  // FAT rename does not replace an existing file. Using rename() here made every
  // save fail once annotations.bin existed, so a delete/rename wrote a .tmp,
  // failed to install it, and the next load restored the old entry.
  if (!Storage.replaceFile(tmp.c_str(), path.c_str())) {
    LOG_ERR("ERS", "annotations: replace failed");
    Storage.remove(tmp.c_str());
    return;
  }
  LOG_DBG("ERS", "annotations: saved %u entries", static_cast<unsigned>(annotations_.size()));
}

void EpubReaderActivity::drawAnnotations(const Page& page, const int fontId, const int marginLeft,
                                         const int marginTop) {
  annotationBubbles_.clear();
  if (annotations_.empty()) return;
  const int ascender = renderer.getFontAscenderSize(fontId);
  const int lineHeight = renderer.getLineHeight(fontId);
  const int screenW = renderer.getScreenWidth();
  constexpr int kBubbleW = 18;
  constexpr int kBubbleH = 16;
  for (const auto& element : page.elements) {
    if (!element || element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    const auto* block = line.getBlock().get();
    if (!block || block->wordCount() == 0) continue;
    uint32_t offset = block->getVisibleOffset();
    const int lineX = marginLeft + line.xPos;
    const int lineY = marginTop + line.yPos;
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      const char* text = block->wordText(i);
      const uint32_t wordStart = offset;
      const uint32_t wordEnd = wordStart + static_cast<uint32_t>(countUtf8Codepoints(text));
      offset = wordEnd;
      const int advance = renderer.getTextAdvanceX(fontId, text, block->wordStyle(i));
      for (size_t a = 0; a < annotations_.size(); ++a) {
        const auto& entry = annotations_[a];
        if (entry.spineIndex != static_cast<uint16_t>(currentSpineIndex)) continue;
        if (!annotations::overlaps(entry, wordStart, wordEnd)) continue;
        const int x = lineX + block->wordXpos(i);
        if (entry.isNote()) {
          // Notes carry a solid rule: the bubble already marks them.
          renderer.fillRect(x, lineY + ascender + 2, advance, 2, true);
        } else {
          // Highlights get a 25% dither wash so they read as "marked", clearly
          // different from the inverted glyphs of an active selection.
          for (int row = 0; row < lineHeight; row += 4) renderer.fillRect(x, lineY + row, advance, 1, true);
        }
        if (!entry.isNote() || entry.endOffset > wordEnd) continue;
        // Small bubble tucked into the line gap at the end of the range, so it
        // never covers the next word.
        int bx = x + advance - kBubbleW;
        if (bx < 2) bx = 2;
        const int by = lineY + lineHeight - 2;
        renderer.fillRect(bx, by, kBubbleW, kBubbleH, false);
        renderer.drawRect(bx, by, kBubbleW, kBubbleH, 1, true);
        for (int d = 0; d < 3; ++d) renderer.fillRect(bx + 3 + d * 4, by + kBubbleH / 2 - 1, 2, 2, true);
        annotationBubbles_.push_back({static_cast<int16_t>(bx), static_cast<int16_t>(by),
                                      static_cast<int16_t>(kBubbleW), static_cast<int16_t>(kBubbleH), a});
      }
    }
  }
}

int EpubReaderActivity::hitTestAnnotationBubble(const int x, const int y) const {
  for (size_t i = 0; i < annotationBubbles_.size(); ++i) {
    const auto& hit = annotationBubbles_[i];
    // A slightly larger target than the drawn bubble: 18x16 is small for a finger.
    if (x >= hit.x - 4 && x < hit.x + hit.w + 4 && y >= hit.y - 4 && y < hit.y + hit.h + 4) {
      return static_cast<int>(hit.index);
    }
  }
  return -1;
}

void EpubReaderActivity::showAnnotationCard(const size_t index) {
  if (index >= annotations_.size()) return;
  const auto& entry = annotations_[index];
  annotationCardIndex = index;
  annotationCardTitle = entry.chapterTitle;
  annotationCardBody = entry.note.empty() ? entry.quote : entry.note;
  annotationCardActive = true;
  LOG_DBG("ERS", "annotation card: %u bytes", static_cast<unsigned>(annotationCardBody.size()));
  requestUpdate();
}

void EpubReaderActivity::closeAnnotationCard() {
  if (!annotationCardActive) return;
  annotationCardActive = false;
  annotationCardBody.clear();
  annotationCardTitle.clear();
  requestUpdate();
}

void EpubReaderActivity::drawAnnotationCard() {
  if (!annotationCardActive) return;
  const int fontId = SETTINGS.getReaderFontId();
  const int lineHeight = renderer.getLineHeight(fontId);
  const int padding = 12;
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  const int cardW = std::min(screenW - 32, 460);
  const int textW = cardW - padding * 2;
  const int maxLines =
      std::max(1, (screenH * 7 / 10 - padding * 3 - kAnnotationCardButtonH) / std::max(1, lineHeight));

  // The quoted sentence first (context), then the note body.
  const std::string body = annotationCardTitle.empty() ? annotationCardBody
                                                       : annotationCardTitle + "\n" + annotationCardBody;
  std::vector<std::string> lines;
  lines.reserve(static_cast<size_t>(maxLines));
  size_t pos = 0;
  while (pos < body.size() && static_cast<int>(lines.size()) < maxLines) {
    if (body[pos] == '\n') {
      lines.emplace_back();
      ++pos;
      continue;
    }
    const size_t lineStart = pos;
    int width = 0;
    size_t lastFit = pos;
    while (pos < body.size() && body[pos] != '\n') {
      const size_t len = footnoteUtf8Length(body.c_str() + pos);
      char glyph[8] = {0};
      std::memcpy(glyph, body.c_str() + pos, std::min<size_t>(len, sizeof(glyph) - 1));
      const int advance = renderer.getTextAdvanceX(fontId, glyph, EpdFontFamily::REGULAR);
      if (width + advance > textW && pos > lineStart) break;
      width += advance;
      pos += len;
      lastFit = pos;
    }
    if (lastFit == lineStart) break;
    lines.emplace_back(body, lineStart, lastFit - lineStart);
  }

  int cardH = padding * 2 + static_cast<int>(lines.size()) * lineHeight + kAnnotationCardButtonH + padding;
  cardH = std::min(cardH, screenH * 7 / 10);
  const int cardX = (screenW - cardW) / 2;
  const int cardY = (screenH - cardH) / 2;
  annotationCardX = static_cast<int16_t>(cardX);
  annotationCardY = static_cast<int16_t>(cardY);
  annotationCardW = static_cast<int16_t>(cardW);
  annotationCardH = static_cast<int16_t>(cardH);

  // Editorial v2 modal card: paper, 2 px ink ring, 20 px radius and the
  // hard 7 px down-right offset shadow.
  constexpr int kCardRadius = 20;
  constexpr int kCardShadow = 7;
  renderer.fillRoundedRect(cardX + kCardShadow, cardY + kCardShadow, cardW, cardH, kCardRadius, Color::Black);
  renderer.fillRoundedRect(cardX, cardY, cardW, cardH, kCardRadius, Color::White);
  renderer.drawRoundedRect(cardX, cardY, cardW, cardH, 2, kCardRadius, true);
  int y = cardY + padding;
  for (const auto& line : lines) {
    renderer.drawText(fontId, cardX + padding, y, line.c_str(), true);
    y += lineHeight;
  }

  // Two actions side by side: secondary edit as an ink-outline capsule and
  // destructive delete as the primary black capsule.
  const int gap = 12;
  const int btnW = (cardW - padding * 2 - gap) / 2;
  const int btnY = cardY + cardH - kAnnotationCardButtonH - padding;
  const int editX = cardX + padding;
  const int delX = editX + btnW + gap;
  annotationCardButtonX = static_cast<int16_t>(editX);
  annotationCardButtonW = static_cast<int16_t>(btnW);
  annotationCardButtonY = static_cast<int16_t>(btnY);
  annotationCardDeleteX = static_cast<int16_t>(delX);
  annotationCardDeleteW = static_cast<int16_t>(btnW);
  const char* editLabel = tr(STR_EDIT);
  const char* delLabel = tr(STR_DELETE);
  const int labelY = btnY + (kAnnotationCardButtonH - lineHeight) / 2;
  const uint8_t btnRadius = static_cast<uint8_t>(kAnnotationCardButtonH / 2);
  renderer.fillRoundedRect(editX, btnY, btnW, kAnnotationCardButtonH, btnRadius, Color::White);
  renderer.drawRoundedRect(editX, btnY, btnW, kAnnotationCardButtonH, 2, btnRadius, true);
  renderer.fillRoundedRect(delX, btnY, btnW, kAnnotationCardButtonH, btnRadius, Color::Black);
  renderer.drawText(fontId, editX + (btnW - renderer.getTextAdvanceX(fontId, editLabel, EpdFontFamily::BOLD)) / 2,
                    labelY, editLabel, true, EpdFontFamily::BOLD);
  renderer.drawText(fontId, delX + (btnW - renderer.getTextAdvanceX(fontId, delLabel, EpdFontFamily::BOLD)) / 2,
                    labelY, delLabel, false, EpdFontFamily::BOLD);
}

bool EpubReaderActivity::handleAnnotationCardInput() {
  if (!annotationCardActive) return false;
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    closeAnnotationCard();
    return true;
  }
  int tx = 0;
  int ty = 0;
  if (!mappedInput.wasScreenTapped(tx, ty)) return true;  // modal
  const bool onEdit = tx >= annotationCardButtonX && tx < annotationCardButtonX + annotationCardButtonW &&
                      ty >= annotationCardButtonY && ty < annotationCardButtonY + kAnnotationCardButtonH;
  if (onEdit) {
    promptEditAnnotation(annotationCardIndex);
    return true;
  }
  const bool onDelete = tx >= annotationCardDeleteX && tx < annotationCardDeleteX + annotationCardDeleteW &&
                        ty >= annotationCardButtonY && ty < annotationCardButtonY + kAnnotationCardButtonH;
  if (onDelete) {
    if (annotationCardIndex < annotations_.size()) {
      annotations_.erase(annotations_.begin() + annotationCardIndex);
      saveAnnotations();
    }
    closeAnnotationCard();
    return true;
  }
  const bool inside = tx >= annotationCardX && tx < annotationCardX + annotationCardW && ty >= annotationCardY &&
                      ty < annotationCardY + annotationCardH;
  if (!inside) closeAnnotationCard();
  return true;
}

bool EpubReaderActivity::handleAnnotationBubbleTap() {
  if (annotationCardActive || annotationBubbles_.empty() || overlay != Overlay::None) return false;
  int tx = 0;
  int ty = 0;
  if (!mappedInput.wasScreenTapped(tx, ty)) return false;
  const int hit = hitTestAnnotationBubble(tx, ty);
  if (hit < 0) return false;
  showAnnotationCard(static_cast<size_t>(hit));
  return true;
}

std::vector<EpubReaderActivity::AnnoWordRect> EpubReaderActivity::layoutPageWords(const Page& page, const int fontId,
                                                                                 const int marginLeft,
                                                                                 const int marginTop) {
  std::vector<AnnoWordRect> words;
  const int lineHeight = renderer.getLineHeight(fontId);
  const bool vertical = SETTINGS.verticalText != 0;
  const int colW = vertical ? renderer.getLineHeight(fontId, SETTINGS.getReaderLineCompression()) : lineHeight;
  const int usableW = renderer.getScreenWidth() - marginLeft * 2;
  uint16_t lineIndex = 0;
  for (const auto& element : page.elements) {
    if (!element || element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    const auto* block = line.getBlock().get();
    if (!block) continue;
    uint32_t offset = block->getVisibleOffset();
    const uint16_t paragraph = block->getParagraphIndex();
    // Vertical columns start each line at its own depth; a word's depth grows by
    // its *character count*, not by its horizontal pixel advance (that mismatch is
    // what shifted Latin words out of place).
    int depth = line.xPos;
    const int col = colW > 0 ? line.yPos / colW : 0;
    const int columnX = marginLeft + usableW - (col + 1) * colW;
    // Where the previous word of this line ended, so a pixel gap can be turned
    // back into the separator the source had (see SelectionText::joinSelection).
    int previousEnd = 0;
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      const char* text = block->wordText(i);
      const uint32_t start = offset;
      const uint32_t chars = static_cast<uint32_t>(countUtf8Codepoints(text));
      offset += chars;
      const int advance = renderer.getTextAdvanceX(fontId, text, block->wordStyle(i));
      if (vertical) {
        const int wordH = static_cast<int>(chars) * colW;
        const int wordY = marginTop + depth;
        // A new line/column always behaves like a gap; within a line only a real
        // pixel gap does (rounded glyph advances can differ by a pixel).
        const bool gapBefore = i == 0 || wordY > previousEnd + 1;
        words.push_back({static_cast<int16_t>(columnX), static_cast<int16_t>(wordY), static_cast<int16_t>(colW),
                         static_cast<int16_t>(wordH), lineIndex, i, start, offset, text, paragraph, gapBefore});
        depth += wordH;
        previousEnd = wordY + wordH;
      } else {
        const int wordX = marginLeft + line.xPos + block->wordXpos(i);
        const bool gapBefore = i == 0 || wordX > previousEnd + 1;
        words.push_back({static_cast<int16_t>(wordX), static_cast<int16_t>(marginTop + line.yPos),
                         static_cast<int16_t>(advance), static_cast<int16_t>(lineHeight), lineIndex, i, start, offset,
                         text, paragraph, gapBefore});
        previousEnd = wordX + advance;
      }
    }
    ++lineIndex;
  }
  return words;
}

int EpubReaderActivity::wordIndexAt(const std::vector<AnnoWordRect>& words, const int x, const int y) const {
  // Single source of truth for the nearest-word rule, shared with the PDF
  // reader (src/activities/reader/SelectionGeometry.h).
  return selection_geom::nearest(words, x, y);
}

void EpubReaderActivity::updateSelectionDragTo(const int x, const int y) {
  if (!selectionActive || selectionDragHandle == 0) return;
  auto page = loadPageForSelection();
  if (!page) return;
  int unusedTop = 0;
  int mr = 0;
  int mb = 0;
  int ml = 0;
  renderer.getOrientedViewableTRBL(&unusedTop, &mr, &mb, &ml);
  ml += SETTINGS.screenMargin;
  const int mt = selectionMarginTop();
  const int fontId = SETTINGS.getReaderFontId();
  const auto words = layoutPageWords(*page, fontId, ml, mt);
  const int hit = wordIndexAt(words, x, y);
  if (hit < 0) return;
  const auto& w = words[static_cast<size_t>(hit)];
  // The clamp (never cross the other end) lives in the shared geometry so the
  // PDF reader drags by the same rule. The anchored end is whichever end the
  // finger is NOT moving.
  selection_geom::Range r{selectionStartLine, selectionStartWord, selectionEndLine, selectionEndWord};
  if (selectionDragHandle == 1) {
    if (!selection_geom::moveStartTo(r, w.line, w.word)) return;
    selectionStartLine = r.startLine;
    selectionStartWord = r.startWord;
    selectionAnchorLine = r.endLine;
    selectionAnchorWord = r.endWord;
  } else {
    if (!selection_geom::moveEndTo(r, w.line, w.word)) return;
    selectionEndLine = r.endLine;
    selectionEndWord = r.endWord;
    selectionAnchorLine = r.startLine;
    selectionAnchorWord = r.startWord;
  }
  selectionAnchorX = w.x + w.w / 2;
  // E-ink cannot follow a finger; the cap keeps a drag from queuing a repaint per
  // pixel while still showing the range grow.
  const uint32_t now = millis();
  if (!selection_hold::repaintDue(now, selectionLastRedrawMs)) return;
  selectionLastRedrawMs = now;
  requestUpdate();
}

bool EpubReaderActivity::handleSelectionTouch() {
  if (overlayPopup.isActive()) return false;
  // A selection that just closed must not start a new one under the same finger:
  // that is what made "delete highlight" appear to select a neighbouring word.
  if (millis() - selectionClosedMs < selection_hold::kClosedGuardMs) {
    selectionHold_.reset();
    return true;
  }
  if (selectionActive) {
    // A selection is open: handleSelectionInput() owns the touch (handles + keys).
    // This path is unreachable while selecting, but keep it explicit instead of
    // duplicating the drag logic here — that duplication is what made the handles
    // look "drag-less": the drag code sat behind an event that was always consumed
    // first.
    return true;
  }

  // One judgement, by the tracker the PDF reader shares: a real lift ends the press
  // (and a quick tap stays a tap), travel is a swipe, a gap too short for a lift is a
  // dropped sample, and a finger the panel stopped reporting still fires from its
  // last known point.  See SelectionHold.h for why each of those exists.
  int x = 0;
  int y = 0;
  int tapX = 0;
  int tapY = 0;
  const bool ended = mappedInput.wasScreenTouchReleased() || mappedInput.wasScreenTapped(tapX, tapY);
  const bool held = mappedInput.isScreenTouchHeld(x, y);
  const selection_hold::Contact contact{/*ended=*/ended, /*held=*/held, x, y};
  const uint32_t now = millis();
  const selection_hold::Verdict verdict = selectionHold_.update(contact, now);
  if (verdict == selection_hold::Verdict::CancelledLift) {
    LOG_DBG("ERS", "selection: press ended by release");
    return false;
  }
  if (verdict == selection_hold::Verdict::CancelledTravel) {
    LOG_DBG("ERS", "selection: press cancelled (travel)");
    return false;
  }
  if (verdict != selection_hold::Verdict::Firing) return false;
  LOG_DBG("ERS", "selection: hold fired %d,%d", selectionHold_.fireX(), selectionHold_.fireY());
  beginSelection(selectionHold_.fireX(), selectionHold_.fireY());
  // Consume the contact once the hold timer fired, even when no word was found:
  // otherwise the still-down finger restarts the timer and the "no word" path
  // repeats every kPressMs.  A deliberate hold on blank space doing nothing is
  // safer than a surprise page turn on the lift.
  mappedInput.suppressScreenTouch();
  selectionDragging = selectionActive;
  selectionLastRedrawMs = now;
  // The frame is consumed either way now that the contact is suppressed -- the PDF
  // reader always did, and routing a suppressed contact onwards buys nothing.
  return true;
}

std::unique_ptr<Page> EpubReaderActivity::loadPageForSelection() {
  if (!section) return nullptr;
  auto page = section->loadPage(section->currentPage);
  if (!page && nextPageNumber != section->currentPage) page = section->loadPage(nextPageNumber);
  if (!page) LOG_DBG("ERS", "selection: page %u unavailable", static_cast<unsigned>(section->currentPage));
  return page;
}

void EpubReaderActivity::beginSelection(const int x, const int y) {
  // Deliberately NOT gated on section->isBuilding(). On this board a chapter
  // build routinely stalls (the CSS parse wants ~64 KB while the reader has
  // ~48 KB), after which isBuilding() stays true for the whole session — the old
  // check therefore failed every single press with "section not ready", before
  // anything could be selected. Section::loadPage() is written to serve the pages
  // already laid out while a build is in flight, and the page on screen is always
  // one of those.
  if (!section) {
    LOG_DBG("ERS", "selection: no section");
    return;
  }
  auto page = loadPageForSelection();
  if (!page) {
    toast_.show(tr(STR_NOT_AVAILABLE), millis());
    toast_.paint(renderer, SMALL_FONT_ID, 24);
    return;
  }
  int unusedTop = 0;
  int mr = 0;
  int mb = 0;
  int ml = 0;
  renderer.getOrientedViewableTRBL(&unusedTop, &mr, &mb, &ml);
  ml += SETTINGS.screenMargin;
  const int mt = selectionMarginTop();
  const int fontId = SETTINGS.getReaderFontId();
  const auto words = layoutPageWords(*page, fontId, ml, mt);
  if (words.empty()) {
    LOG_DBG("ERS", "selection: page has no words");
    toast_.show(tr(STR_NOT_AVAILABLE), millis());
    toast_.paint(renderer, SMALL_FONT_ID, 24);
    return;
  }
  // A word under the finger is the natural anchor; a press on the gap between
  // words snaps to the nearest one so the gesture never silently does nothing.
  int best = -1;
  int bestDist = 0x7FFFFFFF;
  for (size_t i = 0; i < words.size(); ++i) {
    const auto& w = words[i];
    if (x >= w.x && x < w.x + w.w && y >= w.y && y < w.y + w.h) {
      best = static_cast<int>(i);
      break;
    }
    const int dx = x < w.x ? w.x - x : (x > w.x + w.w ? x - (w.x + w.w) : 0);
    const int dy = y < w.y ? w.y - y : (y > w.y + w.h ? y - (w.y + w.h) : 0);
    if (dx + dy < bestDist) {
      bestDist = dx + dy;
      best = static_cast<int>(i);
    }
  }
  if (best < 0) {
    LOG_DBG("ERS", "selection: no word near %d,%d", x, y);
    toast_.show(tr(STR_NOT_AVAILABLE), millis());
    toast_.paint(renderer, SMALL_FONT_ID, 24);
    return;
  }
  const auto& w = words[static_cast<size_t>(best)];
  selectionEditingIndex = -1;
  // Long-pressing inside an existing annotation re-selects its whole range and
  // turns the first action into Delete, which is the only way back to it once the
  // bubble has scrolled away.
  for (size_t a = 0; a < annotations_.size(); ++a) {
    const auto& entry = annotations_[a];
    if (entry.spineIndex != static_cast<uint16_t>(currentSpineIndex)) continue;
    if (!annotations::overlaps(entry, w.start, w.end)) continue;
    int firstIdx = -1;
    int lastIdx = -1;
    for (size_t i = 0; i < words.size(); ++i) {
      if (!annotations::overlaps(entry, words[i].start, words[i].end)) continue;
      if (firstIdx < 0) firstIdx = static_cast<int>(i);
      lastIdx = static_cast<int>(i);
    }
    if (firstIdx >= 0) {
      selectionStartLine = words[static_cast<size_t>(firstIdx)].line;
      selectionStartWord = words[static_cast<size_t>(firstIdx)].word;
      selectionEndLine = words[static_cast<size_t>(lastIdx)].line;
      selectionEndWord = words[static_cast<size_t>(lastIdx)].word;
      selectionEditingIndex = static_cast<int>(a);
      LOG_DBG("ERS", "selection: editing annotation %u", static_cast<unsigned>(a));
    }
    break;
  }
  if (selectionEditingIndex < 0) {
    selectionStartLine = selectionEndLine = w.line;
    selectionStartWord = selectionEndWord = w.word;
  }
  selectionAnchorLine = selectionStartLine;
  selectionAnchorWord = selectionStartWord;
  selectionAnchorX = w.x + w.w / 2;
  selectionActive = true;
  // Show the action bar right away: this device has no Confirm key, so a bar that
  // only opens on Confirm could never be reached at all.
  selectionMenuActive = true;
  selectionMenuChoice = 0;
  selectionMenuOpenedMs = millis();
  selectionMenuDrawLogged = false;
  LOG_DBG("ERS", "selection: line %u word %u (%u words)", w.line, w.word, static_cast<unsigned>(words.size()));
  requestUpdate();
}

void EpubReaderActivity::endSelection() {
  if (!selectionActive && !selectionMenuActive && !selectionDragging) return;
  selectionActive = false;
  selectionMenuActive = false;
  selectionDragging = false;
  selectionDragHandle = 0;
  // Cool-down: the tap that confirmed Delete/Highlight is still settling, and
  // without this the very next frame starts a fresh selection under the finger.
  selectionClosedMs = millis();
  requestUpdate();
}

bool EpubReaderActivity::selectionCovers(const uint16_t line, const uint16_t word) const {
  selection_geom::Range r{selectionStartLine, selectionStartWord, selectionEndLine, selectionEndWord};
  return selection_geom::covers(r, line, word);
}

void EpubReaderActivity::drawSelection(const Page& page, const int fontId, const int marginLeft,
                                       const int marginTop) {
  if (!selectionActive) return;
  const int lineHeight = renderer.getLineHeight(fontId);
  const int screenW = renderer.getScreenWidth();
  const bool vertical = SETTINGS.verticalText != 0;
  // First and last highlighted word, for the two drag handles.
  int firstX = -1;
  int firstY = 0;
  int firstW = 0;
  int firstH = 0;
  int lastX = 0;
  int lastY = 0;
  int lastW = 0;
  int lastH = 0;
  // One coordinate source for highlight, handles and hit-testing: the vertical
  // mapping lives in layoutPageWords(), so drawing must use the same rectangles.
  // Keeping a second copy of that math here is what made the selection land in the
  // wrong place in vertical mode.
  const auto words = layoutPageWords(page, fontId, marginLeft, marginTop);
  for (const auto& w : words) {
    if (!selectionCovers(w.line, w.word)) continue;
    if (firstX < 0) {
      firstX = w.x;
      firstY = w.y;
      firstW = w.w;
      firstH = w.h;
    }
    lastX = w.x;
    lastY = w.y;
    lastW = w.w;
    lastH = w.h;
    // Editorial v2 selection wash: dither the block and keep the ink glyphs black.
    renderer.fillRectDither(w.x, w.y, w.w, w.h, Color::LightGray);
    if (vertical) {
      int gy = w.y;
      for (const char* p = w.text; p && *p;) {
        const unsigned char c = static_cast<unsigned char>(*p);
        const int len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : 1;
        char glyph[5] = {0, 0, 0, 0, 0};
        for (int k = 0; k < len; ++k) glyph[k] = p[k];
        renderer.drawText(fontId, w.x, gy, glyph, true);
        p += len;
        gy += lineHeight;
      }
    } else {
      renderer.drawText(fontId, w.x, w.y, w.text, true);
    }
  }
  if (firstX < 0) return;
  selectionFirstTopY = static_cast<int16_t>(firstY);
  selectionLastBottomY = static_cast<int16_t>(vertical ? lastY + lastH : lastY + lineHeight);
  selectionFirstX = static_cast<int16_t>(firstX);
  selectionLastX = static_cast<int16_t>(lastX);
  selectionLastW = static_cast<int16_t>(lastW);

  // Two handles, one per end. They are the only way to change the range: tapping
  // inside the range no longer silently shortens it, which was the part that read
  // as arbitrary.  The placement rule is shared with the PDF reader.
  selection_geom::Ends ends;
  ends.found = true;
  ends.firstX = firstX;
  ends.firstY = firstY;
  ends.firstW = firstW;
  ends.firstH = firstH;
  ends.lastX = lastX;
  ends.lastY = lastY;
  ends.lastW = lastW;
  ends.lastH = lastH;
  const selection_geom::Handles handles =
      selection_geom::handleGeometry(ends, SETTINGS.verticalText != 0, screenW, lineHeight);
  for (int i = 0; i < 2; ++i) {
    renderer.fillRect(handles.x[i], handles.y[i], handles.w[i], handles.h[i], false);
    renderer.drawRect(handles.x[i], handles.y[i], handles.w[i], handles.h[i], 2, true);
    selectionHandleX[i] = handles.x[i];
    selectionHandleY[i] = handles.y[i];
    selectionHandleW[i] = handles.w[i];
    selectionHandleH[i] = handles.h[i];
  }
}

bool EpubReaderActivity::handleSelectionHandleTouch() {
  int hx = 0;
  int hy = 0;
  const bool held = mappedInput.isScreenTouchHeld(hx, hy);
  if (!held) {
    selectionDragging = false;
    selectionDragHandle = 0;
    return false;
  }
  if (!selectionDragging) {
    // Handles first: they are the only way to adjust the range. The hit box
    // (handle grown by the slop margin) is shared with the PDF reader.
    selection_geom::Handles handles;
    for (int i = 0; i < 2; ++i) {
      handles.x[i] = selectionHandleX[i];
      handles.y[i] = selectionHandleY[i];
      handles.w[i] = selectionHandleW[i];
      handles.h[i] = selectionHandleH[i];
    }
    const int hit = selection_geom::hitHandle(handles, hx, hy);
    if (hit >= 0) {
      selectionDragging = true;
      selectionDragHandle = hit + 1;
      dragLastX = static_cast<int16_t>(hx);
      dragLastY = static_cast<int16_t>(hy);
      LOG_DBG("ERS", "selection: drag handle %d at %d,%d", hit + 1, hx, hy);
      return true;
    }
    // Not on a handle: swallow the press. A tap away from the handles ends the
    // selection (see handleSelectionInput); dragging elsewhere does nothing.
    return true;
  }
  if (hx != dragLastX || hy != dragLastY) {
    dragLastX = static_cast<int16_t>(hx);
    dragLastY = static_cast<int16_t>(hy);
    updateSelectionDragTo(hx, hy);
  }
  return true;
}

bool EpubReaderActivity::handleSelectionInput() {
  if (!selectionActive) return false;

  // Handles first: dragging must keep working while the action bar is visible
  // (the bar opens as soon as a selection starts).
  if (handleSelectionHandleTouch()) return true;

  // --- Action bar owns every key while it is up ---
  if (selectionMenuActive) {
    // Back is checked before the anti-double-tap guard: cancelling must work on
    // the very first press, even if it lands within the opening gesture.
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      endSelection();
      return true;
    }
    // The shared window, so the two readers cannot drift apart on this again; the literal
    // used to live in this file only, which is why the PDF reader never had the guard.
    if (!selection_hold::barAcceptsInput(millis(), selectionMenuOpenedMs)) return true;
    const bool leftKey = mappedInput.wasReleased(MappedInputManager::Button::Left);
    const bool rightKey = mappedInput.wasReleased(MappedInputManager::Button::Right);
    if (leftKey || rightKey) {
      // A new selection has three chips, an annotation being edited two (its
      // first chip is Delete); left/right cycle within whatever is on screen.
      const int chipCount = selectionEditingIndex >= 0 ? 2 : 3;
      selectionMenuChoice = leftKey ? (selectionMenuChoice + chipCount - 1) % chipCount
                                    : (selectionMenuChoice + 1) % chipCount;
      requestUpdate();
      return true;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      activateSelectionMenuChoice(selectionMenuChoice);
      return true;
    }
    int tx = 0;
    int ty = 0;
    if (mappedInput.wasScreenTapped(tx, ty)) {
      const int chipCount = selectionEditingIndex >= 0 ? 2 : 3;
      for (int i = 0; i < chipCount; ++i) {
        if (tx >= selectionMenuHitX[i] && tx < selectionMenuHitX[i] + selectionMenuHitW[i] &&
            ty >= selectionMenuHitY[i] && ty < selectionMenuHitY[i] + selectionMenuHitH[i]) {
          activateSelectionMenuChoice(i);
          return true;
        }
      }
      selectionMenuActive = false;
      // Tapping away from the chips ends the selection, it does not keep it.
      endSelection();
      return true;
    }
    return true;
  }

  // Bar closed and the user tapped the page: end the selection. Adjusting the
  // range is the handles' job alone now, so a stray tap just cancels.
  {
    int tapX = 0;
    int tapY = 0;
    if (mappedInput.wasScreenTapped(tapX, tapY)) {
      endSelection();
      return true;
    }
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    showSelectionMenu();
    return true;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    // Back cancels the selection outright (no two-stage collapse).
    endSelection();
    return true;
  }

  auto page = loadPageForSelection();
  if (!page) {
    endSelection();
    return true;
  }
  int unusedTop = 0;
  int mr = 0;
  int mb = 0;
  int ml = 0;
  renderer.getOrientedViewableTRBL(&unusedTop, &mr, &mb, &ml);
  ml += SETTINGS.screenMargin;
  const int mt = selectionMarginTop();
  const int fontId = SETTINGS.getReaderFontId();
  const auto words = layoutPageWords(*page, fontId, ml, mt);
  if (words.empty()) {
    endSelection();
    return true;
  }

  // Tap: no longer changes the range — see the handle block above.
  int tx = 0;
  int ty = 0;
  if (mappedInput.wasScreenTapped(tx, ty)) return true;

  // Read every key once: wasReleased() is an edge query, so calling it twice in a
  // condition chain is not safe.
  const bool left = mappedInput.wasReleased(MappedInputManager::Button::Left);
  const bool right = mappedInput.wasReleased(MappedInputManager::Button::Right);
  const bool up = mappedInput.wasReleased(MappedInputManager::Button::Up);
  const bool down = mappedInput.wasReleased(MappedInputManager::Button::Down);
  if (!left && !right && !up && !down) return true;

  // The move itself is the shared rule (the PDF reader widens a selection with the
  // same arithmetic): left/right walk reading order, up/down keep the column.
  const int focus = selection_geom::indexOf(words, selectionEndLine, selectionEndWord);
  const selection_geom::KeyStep step = left   ? selection_geom::KeyStep::Left
                                       : right ? selection_geom::KeyStep::Right
                                       : up    ? selection_geom::KeyStep::Up
                                               : selection_geom::KeyStep::Down;
  const int next = selection_geom::stepWord(words, focus, step, selectionAnchorX);
  // -1 covers both page edges and a focus word that the page no longer has after a
  // rebuild. Doing nothing is the only safe answer there: extending to index 0 would
  // yank the selection to the first word of the page.
  if (next < 0) return true;
  extendSelectionTo(words[static_cast<size_t>(next)]);
  return true;
}

void EpubReaderActivity::showSelectionMenu() {
  selectionMenuActive = true;
  selectionMenuChoice = 0;
  selectionMenuDrawLogged = false;
  // The Confirm that opened the bar is still "released" for the next frame or two;
  // without this guard the bar would be dismissed by its own opening press.
  selectionMenuOpenedMs = millis();
  LOG_DBG("ERS", "selection: menu open");
  requestUpdate();
}

void EpubReaderActivity::activateSelectionMenuChoice(const int choice) {
  selectionMenuActive = false;
  if (selectionEditingIndex >= 0) {
    const size_t index = static_cast<size_t>(selectionEditingIndex);
    selectionEditingIndex = -1;
    if (choice == 0) {
      // Tapping an existing annotation makes the first chip Delete.
      if (index < annotations_.size()) {
        annotations_.erase(annotations_.begin() + index);
        saveAnnotations();
      }
      endSelection();
      return;
    }
    endSelection();  // drop the selection before the keyboard takes over
    promptEditAnnotation(index);
    return;
  }
  if (choice == 0) {
    startPhraseLookup();
    return;
  }
  commitSelection(choice == 2);
}

// One pass over the page that both the quote and the phrase are built from, so a
// highlight and a lookup can never disagree about what was selected. The returned
// page (in `out.page`) owns the word text the joined phrase was copied from.
bool EpubReaderActivity::snapshotSelection(SelectionSnapshot& out) {
  out = SelectionSnapshot{};
  if (!section) return false;
  out.page = loadPageForSelection();
  if (!out.page) return false;
  int unusedTop = 0;
  int mr = 0;
  int mb = 0;
  int ml = 0;
  renderer.getOrientedViewableTRBL(&unusedTop, &mr, &mb, &ml);
  ml += SETTINGS.screenMargin;
  const int mt = selectionMarginTop();
  const int fontId = SETTINGS.getReaderFontId();
  const auto words = layoutPageWords(*out.page, fontId, ml, mt);

  std::vector<selection_text::Token> tokens;
  tokens.reserve(words.size());
  size_t anchorToken = 0;
  bool anchorSeen = false;
  for (const auto& w : words) {
    if (!selectionCovers(w.line, w.word)) continue;
    if (!out.haveRange) {
      out.start = w.start;
      out.haveRange = true;
    }
    out.end = w.end;
    if (!anchorSeen && w.line == selectionAnchorLine && w.word == selectionAnchorWord) {
      anchorToken = tokens.size();
      anchorSeen = true;
    }
    tokens.push_back({w.text, w.paragraph, w.gapBefore});
  }
  if (!out.haveRange) return false;
  out.phrase = selection_text::joinSelection(tokens.data(), tokens.size());
  // Separator bytes only, so the prefix length maps 1:1 onto the full phrase.
  out.anchorPrefixBytes = selection_text::joinSelection(tokens.data(), anchorToken).size();
  return true;
}

void EpubReaderActivity::startPhraseLookup() {
  // Same precondition as the word picker: a configured-but-deleted dictionary
  // keeps its name in the settings, so ask the registry whether the folder still
  // holds a usable dictionary before opening a screen that can only fail.
  std::string dictionaryBase;
  if (!DictionaryRegistry::resolveBasePath(SETTINGS.dictionaryName, dictionaryBase)) {
    showDictionaryMessage = true;
    dictionaryMessageTime = millis();
    endSelection();
    return;
  }
  SelectionSnapshot snapshot;
  if (!snapshotSelection(snapshot)) {
    LOG_DBG("ERS", "phrase: no selection page");
    endSelection();
    return;
  }
  selection_text::PhraseQuery query;
  query.text = selection_text::normalizePhrase(snapshot.phrase);
  if (!selection_text::hasLookupContent(query.text)) {
    LOG_DBG("ERS", "phrase: selection has nothing to look up (%u bytes)",
            static_cast<unsigned>(snapshot.phrase.size()));
    toast_.show(tr(STR_NOT_AVAILABLE), millis());
    endSelection();
    return;
  }
  const std::string prefix =
      selection_text::normalizePhrase(std::string_view(snapshot.phrase).substr(0, snapshot.anchorPrefixBytes));
  query.anchorOffset = std::min(prefix.size(), query.text.size());
  // Never log the phrase itself: it is book text, not a diagnostic.
  LOG_DBG("ERS", "phrase: %u bytes, anchor at %u, joined %u bytes",
          static_cast<unsigned>(query.text.size()), static_cast<unsigned>(query.anchorOffset),
          static_cast<unsigned>(snapshot.phrase.size()));
  // Drop the overlay before the child takes the screen (same contract as the
  // word picker), so Back returns to a plain page at the same position.
  startPhraseLookupWithQuery(std::move(query));
}

bool EpubReaderActivity::startPhraseLookupWithQuery(selection_text::PhraseQuery&& query) {
  selectionRestore_ = SelectionRestore{};
  if (selectionActive && section) {
    selectionRestore_.valid = true;
    selectionRestore_.page = static_cast<uint16_t>(section->currentPage);
    selectionRestore_.startLine = selectionStartLine;
    selectionRestore_.startWord = selectionStartWord;
    selectionRestore_.endLine = selectionEndLine;
    selectionRestore_.endWord = selectionEndWord;
  }
  endSelection();
  const bool started = startActivityForResultWith<DictionaryWordSelectActivity>(
      [this](const ActivityResult& result) {
        READING_STATS.resumeSession();
        if (std::holds_alternative<DictionaryPickerRequest>(result.data)) {
          // The whole ladder missed: fall back to the page's word picker, which
          // is the same screen the dictionary menu opens.
          selectionRestore_.valid = false;
          openDictionaryWordSelect();
          return;
        }
        // Same page: put the highlight back so the reader can look another word
        // up or act on the same passage without selecting it again.
        if (selectionRestore_.valid && section && section->currentPage == selectionRestore_.page) {
          selectionStartLine = selectionRestore_.startLine;
          selectionStartWord = selectionRestore_.startWord;
          selectionEndLine = selectionRestore_.endLine;
          selectionEndWord = selectionRestore_.endWord;
          selectionAnchorLine = selectionStartLine;
          selectionAnchorWord = selectionStartWord;
          selectionEditingIndex = -1;
          selectionActive = true;
          selectionMenuActive = true;
          selectionMenuChoice = 0;
          selectionMenuOpenedMs = millis();
          selectionMenuDrawLogged = false;
          selectionClosedMs = 0;
        }
        selectionRestore_.valid = false;
        requestUpdate();
      },
      std::move(query));
  if (!started) {
    selectionRestore_.valid = false;
    toast_.show(tr(STR_NOT_AVAILABLE), millis());
    requestUpdate();
  }
  return started;
}

void EpubReaderActivity::debugLookupPhrase(const char* text) {
  // Serial-only (CMD:PHRASELOOKUP): the same ladder the selection chip runs, on a
  // caller-given word, so a real dictionary hit needs no long press.
  if (text == nullptr || *text == '\0') return;
  std::string dictionaryBase;
  if (!DictionaryRegistry::resolveBasePath(SETTINGS.dictionaryName, dictionaryBase)) {
    showDictionaryMessage = true;
    dictionaryMessageTime = millis();
    LOG_DBG("ERS", "phrase: debug lookup but no usable dictionary");
    requestUpdate();
    return;
  }
  selection_text::PhraseQuery query;
  query.text = selection_text::normalizePhrase(text);
  if (!selection_text::hasLookupContent(query.text)) return;
  LOG_DBG("ERS", "phrase: debug lookup of %u bytes", static_cast<unsigned>(query.text.size()));
  startPhraseLookupWithQuery(std::move(query));
}

void EpubReaderActivity::drawSelectionMenu() {
  if (!selectionMenuActive) return;
  const int fontId = SETTINGS.getReaderFontId();
  const bool editing = selectionEditingIndex >= 0;
  const int chipCount = editing ? 2 : 3;
  const char* labels[3] = {editing ? tr(STR_DELETE) : tr(STR_LOOKUP), editing ? tr(STR_NOTE) : tr(STR_HIGHLIGHT),
                           tr(STR_NOTE)};
  selection_bar::Hits hits{};
  selection_bar::draw(renderer, fontId, labels, chipCount, selectionMenuChoice,
                      SETTINGS.verticalText != 0, renderer.getScreenWidth(), renderer.getScreenHeight(),
                      selectionFirstTopY, selectionLastBottomY, selectionFirstX, selectionLastX,
                      selectionLastW, hits);
  for (int i = 0; i < chipCount; ++i) {
    selectionMenuHitX[i] = hits.x[i];
    selectionMenuHitY[i] = hits.y[i];
    selectionMenuHitW[i] = hits.w[i];
    selectionMenuHitH[i] = hits.h[i];
  }
  if (!selectionMenuDrawLogged) {
    selectionMenuDrawLogged = true;
    LOG_DBG("ERS", "selection: menu drawn h=%d chips=%d (sel %d..%d) vertical=%d",
            renderer.getLineHeight(fontId) + 10, chipCount, selectionFirstTopY, selectionLastBottomY,
            SETTINGS.verticalText != 0);
  }
}

void EpubReaderActivity::extendSelectionTo(const AnnoWordRect& word) {
  // The anchored end never slides: whichever side the target falls on grows, and
  // the anchor moves to the far (fixed) end so the next tap extends from it.
  // That rule lives in the shared geometry so the PDF reader extends identically.
  selection_geom::Range r{selectionStartLine, selectionStartWord, selectionEndLine, selectionEndWord};
  const bool growStart = selection_geom::before(word.line, word.word, selectionAnchorLine, selectionAnchorWord);
  selection_geom::extendTo(r, selectionAnchorLine, selectionAnchorWord, word.line, word.word);
  selectionStartLine = r.startLine;
  selectionStartWord = r.startWord;
  selectionEndLine = r.endLine;
  selectionEndWord = r.endWord;
  if (growStart) {
    selectionAnchorLine = selectionEndLine;
    selectionAnchorWord = selectionEndWord;
  } else {
    selectionAnchorLine = selectionStartLine;
    selectionAnchorWord = selectionStartWord;
  }
  selectionAnchorX = word.x + word.w / 2;
  requestUpdate();
}

void EpubReaderActivity::commitSelection(const bool asNote) {
  SelectionSnapshot snapshot;
  if (!snapshotSelection(snapshot) || snapshot.end <= snapshot.start) {
    endSelection();
    return;
  }
  annotations::Annotation entry;
  entry.spineIndex = static_cast<uint16_t>(currentSpineIndex);
  entry.startOffset = snapshot.start;
  entry.endOffset = snapshot.end;
  entry.kind = static_cast<uint8_t>(asNote ? annotations::Kind::Note : annotations::Kind::Highlight);
  // Joined with the same separators as a lookup phrase, so a Latin quote reads
  // "the quick brown" instead of "thequickbrown" (CJK was accidentally fine).
  entry.quote = annotations::clampUtf8(snapshot.phrase, annotations::kMaxQuoteBytes);
  entry.chapterTitle = currentChapterTitle();
  if (!asNote) {
    annotations_.push_back(std::move(entry));
    saveAnnotations();
    endSelection();
    return;
  }
  promptSelectionNote(entry);
}

void EpubReaderActivity::promptSelectionNote(const annotations::Annotation& base) {
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_NOTE), std::string(),
                                                          annotations::kMaxNoteBytes, InputType::Text);
  if (!keyboard) {
    LOG_ERR("ERS", "OOM: annotation keyboard");
    endSelection();
    return;
  }
  startActivityForResult(std::move(keyboard), [this, base](const ActivityResult& result) {
    if (result.isCancelled) {
      endSelection();
      return;
    }
    annotations::Annotation entry = base;
    entry.note = annotations::clampUtf8(std::get<KeyboardResult>(result.data).text, annotations::kMaxNoteBytes);
    annotations_.push_back(std::move(entry));
    saveAnnotations();
    endSelection();
  });
}

void EpubReaderActivity::promptEditAnnotation(const size_t index) {
  if (index >= annotations_.size()) return;
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_EDIT),
                                                          annotations_[index].note, annotations::kMaxNoteBytes,
                                                          InputType::Text);
  if (!keyboard) {
    LOG_ERR("ERS", "OOM: annotation edit keyboard");
    return;
  }
  annotationCardActive = false;  // the keyboard replaces the card, not sits over it
  startActivityForResult(std::move(keyboard), [this, index](const ActivityResult& result) {
    if (result.isCancelled) {
      requestUpdate();
      return;
    }
    if (index >= annotations_.size()) return;
    // Editing an underline-only highlight promotes it to a note: the text the
    // user just typed is the point of the entry from now on.
    annotations_[index].note =
        annotations::clampUtf8(std::get<KeyboardResult>(result.data).text, annotations::kMaxNoteBytes);
    annotations_[index].kind = static_cast<uint8_t>(annotations::Kind::Note);
    saveAnnotations();
    requestUpdate();
  });
}

void EpubReaderActivity::exportAnnotations() {
  if (!epub) return;
  // Everything but the toast is shared with the PDF reader: same file name (which the
  // cache-clear keep list also has to know), same date stamp, same formatting.
  std::string path;
  const auto result =
      annotation_export::write("ERS", epub->getCachePath(), epub->getTitle(), annotations_, path);
  if (result == annotation_export::Result::Written || result == annotation_export::Result::ShortWrite) {
    toast_.show(path.c_str(), millis());
  } else {
    toast_.show(tr(STR_NOT_AVAILABLE), millis());
  }
  requestUpdate();
}

void EpubReaderActivity::openFootnoteCard(const char* href) {
  if (!epub || !href || href[0] == '\0') return;
  const std::string hrefStr(href);
  // Same-file anchors carry no body of their own; the "note" is text on the
  // page the reader is already looking at, so jumping is still the right move.
  if (hrefStr[0] == '#') {
    navigateToHref(href, true);
    return;
  }
  std::string itemHref = hrefStr;
  const auto hash = itemHref.find('#');
  if (hash != std::string::npos) itemHref.resize(hash);

  BoundedCollector collector(4096);
  if (!epub->readItemContentsToStream(itemHref, collector, 512) || collector.data().empty()) {
    LOG_DBG("ERS", "footnote card: no body for %s", itemHref.c_str());
    navigateToHref(href, true);
    return;
  }

  const std::string plain = htmlToPlainText(collector.data());
  // Collapse HTML whitespace: the card is a glance, not a reproduction.
  std::string compact;
  compact.reserve(plain.size());
  bool pendingSpace = false;
  for (const char c : plain) {
    if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
      pendingSpace = !compact.empty();
      continue;
    }
    if (pendingSpace) {
      compact.push_back(' ');
      pendingSpace = false;
    }
    compact.push_back(c);
  }
  constexpr size_t kMaxBytes = 900;
  if (compact.size() > kMaxBytes) {
    size_t cut = kMaxBytes;
    while (cut > 0 && (static_cast<unsigned char>(compact[cut]) & 0xC0) == 0x80) --cut;
    compact.resize(cut);
    compact += "…";
  }
  if (compact.empty()) {
    navigateToHref(href, true);
    return;
  }

  footnoteCardText = std::move(compact);
  footnoteCardHref = hrefStr;
  footnoteCardHasPage = epub->resolveHrefToSpineIndex(itemHref) >= 0;
  footnoteCardActive = true;
  LOG_DBG("ERS", "footnote card: %u bytes, own page=%d", static_cast<unsigned>(footnoteCardText.size()),
          footnoteCardHasPage ? 1 : 0);
  requestUpdate();
}

void EpubReaderActivity::closeFootnoteCard() {
  if (!footnoteCardActive) return;
  footnoteCardActive = false;
  footnoteCardHasPage = false;
  footnoteCardText.clear();
  footnoteCardHref.clear();
  requestUpdate();
}

void EpubReaderActivity::drawFootnoteCard() {
  if (!footnoteCardActive) return;
  const int fontId = SETTINGS.getReaderFontId();
  const int lineHeight = renderer.getLineHeight(fontId);
  const int padding = 12;
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  const int cardW = std::min(screenW - 32, 460);
  const int textW = cardW - padding * 2;
  const int footerHeight = footnoteCardHasPage ? lineHeight + 8 : 0;
  const int maxLines = std::max(1, (screenH * 6 / 10 - padding * 2 - footerHeight) / std::max(1, lineHeight));

  std::vector<std::string> lines;
  lines.reserve(static_cast<size_t>(maxLines));
  size_t pos = 0;
  while (pos < footnoteCardText.size() && static_cast<int>(lines.size()) < maxLines) {
    const size_t lineStart = pos;
    int width = 0;
    size_t lastFit = pos;
    while (pos < footnoteCardText.size()) {
      const size_t len = footnoteUtf8Length(footnoteCardText.c_str() + pos);
      char glyph[8] = {0};
      std::memcpy(glyph, footnoteCardText.c_str() + pos, std::min<size_t>(len, sizeof(glyph) - 1));
      const int advance = renderer.getTextAdvanceX(fontId, glyph, EpdFontFamily::REGULAR);
      if (width + advance > textW && pos > lineStart) break;
      width += advance;
      pos += len;
      lastFit = pos;
    }
    if (lastFit == lineStart) break;  // A single glyph wider than the card.
    lines.emplace_back(footnoteCardText, lineStart, lastFit - lineStart);
  }

  const int contentHeight = static_cast<int>(lines.size()) * lineHeight;
  int cardH = padding * 2 + contentHeight + footerHeight;
  cardH = std::min(cardH, screenH * 6 / 10);
  const int cardX = (screenW - cardW) / 2;
  const int cardY = (screenH - cardH) / 2;
  footnoteCardX = static_cast<int16_t>(cardX);
  footnoteCardY = static_cast<int16_t>(cardY);
  footnoteCardW = static_cast<int16_t>(cardW);
  footnoteCardH = static_cast<int16_t>(cardH);
  footnoteCardButtonY = static_cast<int16_t>(cardY + cardH - footerHeight);

  constexpr int kCardRadius = 20;
  constexpr int kCardShadow = 7;
  renderer.fillRoundedRect(cardX + kCardShadow, cardY + kCardShadow, cardW, cardH, kCardRadius, Color::Black);
  renderer.fillRoundedRect(cardX, cardY, cardW, cardH, kCardRadius, Color::White);
  renderer.drawRoundedRect(cardX, cardY, cardW, cardH, 2, kCardRadius, true);
  int y = cardY + padding;
  for (const auto& line : lines) {
    renderer.drawText(fontId, cardX + padding, y, line.c_str(), true);
    y += lineHeight;
  }
  if (footnoteCardHasPage) {
    // Reuses the existing footnotes label: the footer row opens the full page.
    const char* label = I18N.get(StrId::STR_FOOTNOTES);
    const int labelW = renderer.getTextWidth(fontId, label);
    renderer.drawText(fontId, cardX + cardW - padding - labelW, footnoteCardButtonY + 4, label, true);
  }
}

bool EpubReaderActivity::handleFootnoteCardInput() {
  if (!footnoteCardActive) return false;
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    closeFootnoteCard();
    return true;
  }
  int tx = 0;
  int ty = 0;
  if (!mappedInput.wasScreenTapped(tx, ty)) return true;  // modal: swallow the rest
  const bool inside = tx >= footnoteCardX && tx < footnoteCardX + footnoteCardW && ty >= footnoteCardY &&
                      ty < footnoteCardY + footnoteCardH;
  if (!inside) {
    closeFootnoteCard();
    return true;
  }
  if (footnoteCardHasPage && ty >= footnoteCardButtonY) {
    const std::string href = footnoteCardHref;
    closeFootnoteCard();
    navigateToHref(href.c_str(), true);
  }
  return true;
}

void EpubReaderActivity::openFootnoteSelect(const bool reopenMenuOnCancel) {
  if (!section || currentPageFootnotes.empty()) return;
  if (currentPageFootnotes.size() == 1) {
    // Show the note in place; openFootnoteCard falls back to the old jump when
    // the target has no separate body (same-file anchor or unreadable item).
    openFootnoteCard(currentPageFootnotes[0].href);
    return;
  }

  auto page = section->loadPage(section->currentPage);
  if (!page) return;

  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);
  orientedMarginTop = selectionMarginTop();
  orientedMarginLeft += SETTINGS.screenMargin;
  auto selector = makeUniqueNoThrow<EpubReaderFootnoteSelectActivity>(renderer, mappedInput, std::move(page),
                                                                      orientedMarginLeft, orientedMarginTop);
  if (!selector) {
    LOG_ERR("ERA", "OOM: EpubReaderFootnoteSelectActivity");
    return;
  }
  startActivityForResult(std::move(selector), [this, reopenMenuOnCancel](const ActivityResult& result) {
    READING_STATS.resumeSession();
    if (result.isCancelled) {
      if (reopenMenuOnCancel) {
        openReaderMenu();
      } else {
        requestUpdate();
      }
      return;
    }
    const auto& footnoteResult = std::get<FootnoteResult>(result.data);
    navigateToHref(footnoteResult.href, true);
    requestUpdate();
  });
}

void EpubReaderActivity::loop() {
  if (toast_.tick(millis())) requestUpdate();
  if (loadFailurePopup.isActive()) {
    loadFailurePopup.handleInput(mappedInput, [this] { requestUpdate(); });
    return;
  }
  if (faultActive()) {
    // One automatic remount per fault episode. It runs here, on the UI task:
    // the recover path parks every descriptor and must not run under the render
    // lock. A second failure leaves the card up for an explicit Retry.
    if (!faultRecoveryTried_ && faultKind_ == FaultKind::StorageIo) {
      faultRecoveryTried_ = true;
      LOG_INF("ERS", "storage fault: remounting the card before retrying the %s", loadFault_ ? "open" : "build");
#if defined(SIMULATOR)
      // The simulator's host storage has no card to remount; the card still
      // offers Retry, which re-runs the open/build unchanged.
      const bool storageRecovered = false;
#else
      const bool storageRecovered = Storage.recoverAfterWriteFailure();
#endif
      if (storageRecovered) {
        LOG_INF("ERS", "storage recovered; retrying the same %s", loadFault_ ? "open" : "build");
        retryAfterFault(/*allowRecovery=*/false);
        return;
      }
      LOG_ERR("ERS", "storage recovery refused or failed; leaving the retry card up");
    }
    handleFaultInput();
    return;
  }
  if (!epub) {
    finish();
    return;
  }

#ifdef ENABLE_CHINESE_VERSION
  trackWeReadTime();
#endif

  // renderContents() marked the one-shot hint as seen on the render task; the
  // settings write has to happen here, on the UI task. Exactly one write per
  // device: the flag is consumed with exchange().
  if (hintPersistPending_.exchange(false)) {
    const bool persisted = SETTINGS.saveToFile();
    LOG_INF("ERS", "gesture hint marked seen; persisted=%d", persisted ? 1 : 0);
    if (!persisted) LOG_ERR("ERS", "gesture hint: could not persist seen flag");
  }

  // The first-run page owns input until dismissed: any tap or Confirm/Back
  // closes it, and that same tap must not also turn the page. The bottom note
  // is the one exception -- it opens Settings -> Controls first and still
  // counts as having read the page.
  if (gestureHintVisible) {
    int hintX = 0;
    int hintY = 0;
    const bool tapped = mappedInput.wasScreenTapped(hintX, hintY);
    const bool settingsTapped =
        tapped && gestureHintSettingsRect_.width > 0 && hintX >= gestureHintSettingsRect_.x &&
        hintX < gestureHintSettingsRect_.x + gestureHintSettingsRect_.width && hintY >= gestureHintSettingsRect_.y &&
        hintY < gestureHintSettingsRect_.y + gestureHintSettingsRect_.height;
    // Any deliberate input closes it. Only tap/Confirm/Back used to count, so a
    // reader who paged with the capacitive strip or swiped never dismissed it and
    // met the same page on every book. A short grace period keeps the release
    // that opened the book from swallowing the hint before it is seen.
    const bool anyInput = tapped || mappedInput.wasScreenTouchReleased() || mappedInput.wasAnyPressed() ||
                          mappedInput.wasAnyReleased();
    const bool dismiss = anyInput && millis() - gestureHintShownAt >= 300;
    if (dismiss) {
      gestureHintVisible = false;
      SETTINGS.readerGestureHintSeen = 1;
      // A full-screen page came and went; a FAST differential would leave its
      // frame on the glass. Force the clean base on the way back to the text.
      forcedRefreshPending = true;
      // Persist on the UI task: saveToFile() touches NVS, and the render task's
      // stack lives in PSRAM where an internal-flash write would panic.
      const bool persisted = SETTINGS.saveToFile();
      LOG_INF("ERS", "gesture hint dismissed; persisted=%d", persisted ? 1 : 0);
      if (!persisted) LOG_ERR("ERS", "gesture hint: could not persist dismissal");
      if (settingsTapped) {
        // Settings -> Controls is category 2 (the paging gestures live there).
        startActivityForResultWith<SettingsActivity>(
            [this](const ActivityResult&) { requestUpdate(); }, 2);
        return;
      }
      requestUpdate();
    }
    return;
  }

  if (fontPromptState != FontPromptState::Idle) {
    lastPageTurnTime = millis();
    handleFontPreloadPrompt();
    return;
  }
  // Child activities suspend this loop; their temporary Overlay::None is not
  // a return to reading. Panel/tool switches retain the same preview session.
  if (overlay == Overlay::None && fontPreview.active()) {
    lastPageTurnTime = millis();
    finishFontPreview();
    return;
  }

#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  // The shared gate is off by default and records today's prompt itself, so this
  // is safe to try once per reader entry. Menus, font prompts and the first-run
  // hint have already returned above; a popup must not fight them.
  if (!signInReminderChecked_ && overlay == Overlay::None) {
    signInReminderChecked_ = true;
    signInReminder_.maybeShow(renderer, mappedInput);
  }
  if (signInReminder_.handleInput(mappedInput, [this] { requestUpdate(); })) return;
#endif

  if (handleSelectionInput()) return;
  if (overlay == Overlay::None && handleSelectionTouch()) return;
  if (fontStepHintPointSize != 0 && static_cast<int32_t>(millis() - fontStepHintUntilMs) >= 0) {
    fontStepHintPointSize = 0;
    requestUpdate();
  }
  if (handleAnnotationCardInput()) return;
  if (overlay == Overlay::None && handleAnnotationBubbleTap()) return;
  if (handleFootnoteCardInput()) return;
  if (overlay == Overlay::None && handlePinchGesture()) return;

#ifdef ENABLE_CHINESE_VERSION
  if (maybeOfferCompleteChineseFont()) return;
#endif

  READING_STATS.tickActiveSession();
  rememberBookOnceRendered();

  // Someone else turned the screen while this reader was stacked (the control
  // center's orientation tile). Reflow before the next render, or the page
  // would be drawn with a layout built for the previous frame size.
  if (appliedOrientation != SETTINGS.orientation) {
    applyOrientation(SETTINGS.orientation);
    requestUpdate();
    return;
  }

#if FREEINK_DEVICE_READPICO
  // A2: tick the status-bar clock once a minute while the reader sits idle. It
  // pushes a windowed refresh of just the changed clock pixels, so the page is
  // never re-rendered for a clock update.
  refreshStatusBarClockIfDue();
#endif

#if !FREEINK_DEVICE_READPICO
  constexpr unsigned long IDLE_PREWARM_DEBOUNCE_MS = 400;
  auto* fcm = renderer.getFontCacheManager();
  {
    RenderLock lock(RenderLock::Mode::Try);
    if (lock.ownsLock() && section && !section->isBuilding() && renderer.hasFrameBuffer() &&
        lastRenderCompleteMs != 0 && millis() - lastRenderCompleteMs > IDLE_PREWARM_DEBOUNCE_MS &&
        ESP.getFreeHeap() > RENDER_MIN_FREE_HEAP && ESP.getMaxAllocHeap() > BACKGROUND_BUILD_MIN_MAX_ALLOC && fcm &&
        fcm->canIdlePrewarm(SETTINGS.getReaderFontId()) &&
        (idlePrewarmSpine != currentSpineIndex || idlePrewarmPage != section->currentPage)) {
      idlePrewarmSpine = currentSpineIndex;
      idlePrewarmPage = section->currentPage;
      const int nextPage = section->currentPage + 1;
      if (nextPage < static_cast<int>(section->pageCount)) {
        if (const auto p = section->loadPage(nextPage)) {
          const auto t0 = millis();
          auto scope = fcm->createPrewarmScope();
          p->render(renderer, SETTINGS.getReaderFontId(), 0, 0);
          scope.endScanAndPrewarm();
          LOG_DBG("ERS", "Idle prewarm: page %d in %lums", nextPage, millis() - t0);
        }
      }
    }
  }

#endif

  if (!updateChapterBuild()) return;

  const bool atEndOfBook = currentSpineIndex > 0 && currentSpineIndex >= epub->getSpineItemsCount();
  clearEndOfBookOptionsIfNeeded();

  if (SETTINGS.removeReadBooksFromRecents) {
    if (atEndOfBook && !recentsEntryRemoved) {
      recentsEntryRemoved = RECENT_BOOKS.removeByPath(epub->getSourcePath());
    } else if (!atEndOfBook && recentsEntryRemoved) {
      RECENT_BOOKS.addBook(epub->getSourcePath(), epub->getTitle(), epub->getAuthor(), epub->getThumbBmpPath());
      recentsEntryRemoved = false;
    }
  }

  if (atEndOfBook) {
    pendingReadFolderMove = SETTINGS.moveFinishedToReadFolder && !isInReadFolder(epub->getSourcePath());
  } else {
    pendingReadFolderMove = false;
  }

  const auto touch =
      ReaderUtils::detectTouchPageTurn(renderer, mappedInput, ReaderUtils::isRtlBookLanguage(epub->getLanguage()));

  // A tap-zone long-press action fires while the finger is still down (the
  // detection already suppressed the contact, so the lift cannot also tap).
  // Only explicitly configured zones produce one, so selection / annotation
  // hold gestures are unaffected on the default (all-NONE) grid. Overlays and
  // the end-of-book screen own their input.
  if (overlay == Overlay::None && !atEndOfBook && touch.longPress && touch.longAction != tapzones::LONG_NONE) {
    handleZoneLongAction(touch.longAction);
    requestUpdate();
    return;
  }

  if (showBookmarkMessage && (millis() - bookmarkMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showBookmarkMessage = false;
    requestUpdate();
  }

  if (showDictionaryMessage && (millis() - dictionaryMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showDictionaryMessage = false;
    requestUpdate();
  }

  // The toolbar reader menu owns all input while shown, ahead of the automatic page turn
  // below: the More panel's rate popup switches automatic turning on and leaves the panel
  // open, so the timer must neither flip the page under it nor eat the panel's next
  // Confirm/Back release.
  if (overlay != Overlay::None) {
    if (usesToolbarMenu()) {
      // Hold the interval at zero elapsed so closing the panel starts a fresh one.
      lastPageTurnTime = millis();
      handleOverlayInput();
      return;
    }
    // The style was switched off while an overlay was up (Settings reached via
    // the More panel); fall back to the clean page.
    overlay = Overlay::None;
    discardOverlayPage();
    requestUpdate();
    return;
  }

  switch (mappedInput.homeButtonAction()) {
    case HomeButtonAction::ReaderMenu:
    case HomeButtonAction::Bookmark:
    case HomeButtonAction::Sync:
    case HomeButtonAction::Dictionary:
    case HomeButtonAction::Footnotes:
      automaticPageTurnActive = false;
      break;
    default:
      break;
  }

  if (automaticPageTurnActive) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) ||
        mappedInput.wasReleased(MappedInputManager::Button::Back) ||
        ReaderUtils::isTouchMenuGesture(renderer, mappedInput)) {
      automaticPageTurnActive = false;
      requestUpdate();
      return;
    }

    if (!section) {
      requestUpdate();
      return;
    }

    if (RenderLock::peek()) {
      lastPageTurnTime = millis();
      return;
    }

    if ((millis() - lastPageTurnTime) >= pageTurnDuration) {
      const bool succeeded = pageTurn(true);
      notePageTurn(true, succeeded);
      requestUpdate();
      return;
    }
  }

  // While the end-of-book suggestion menu is up it owns Confirm/Back/navigation, so it
  // gets this tick's input first and the long-press shortcuts below stay inert behind it
  // -- a hold there must not drop a bookmark onto the suggestion screen or paint the
  // dictionary word picker over it. Anything the menu does not handle (long-press Back to
  // the file browser, say) still falls through to the regular handlers.
  if (handleEndOfBookMenu()) {
    return;
  }
  const bool endOfBookMenuOpen = endOfBookMenuActive();

  const unsigned long confirmHoldMs = confirmLongPressThreshold();
  // wasLongPressed() suppresses the release that follows it, so leave it unpolled while
  // the end-of-book menu owns Confirm -- otherwise the menu never sees that release.
  const bool confirmLongPressed = !endOfBookMenuOpen && confirmHoldMs != 0 &&
                                  mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, confirmHoldMs);
  const bool confirmReleased = mappedInput.wasReleased(MappedInputManager::Button::Confirm);
  if (confirmLongPressed) {
    switch (SETTINGS.longPressMenuFunction) {
      case CrossPointSettings::LP_MENU_BOOKMARK:
        addBookmark();
        showBookmarkMessage = true;
        bookmarkMessageTime = millis();
        requestUpdate();
        break;
      case CrossPointSettings::LP_MENU_KOSYNC:
#ifdef ENABLE_CHINESE_VERSION
        if (wereadBookId_[0] && mappedInput.getHeldTime() >= ReaderUtils::GO_HOME_MS && launchWeReadSync()) return;
#endif
        if (mappedInput.getHeldTime() >= ReaderUtils::GO_HOME_MS && launchKOReaderSync()) return;
        break;
      case CrossPointSettings::LP_MENU_DICTIONARY:
        if (mappedInput.getHeldTime() >= ReaderUtils::BOOKMARK_HOLD_MS) {
          openDictionaryWordSelect();
          return;
        }
        break;
      case CrossPointSettings::LP_MENU_READER_MENU:
      case CrossPointSettings::LP_MENU_DISABLED:
      default:
        break;
    }
  }

  if (!endOfBookMenuOpen) {
    switch (mappedInput.homeButtonAction()) {
      case HomeButtonAction::Bookmark:
        if (!showBookmarkMessage) {
          addBookmark();
          showBookmarkMessage = true;
          bookmarkMessageTime = millis();
          requestUpdate();
        }
        return;
      case HomeButtonAction::Sync:
#ifdef ENABLE_CHINESE_VERSION
        if (wereadBookId_[0]) {
          launchWeReadSync();
          return;
        }
#endif
        launchKOReaderSync();
        return;
      case HomeButtonAction::Dictionary:
        if (!showDictionaryMessage) openDictionaryWordSelect();
        return;
      case HomeButtonAction::ReaderMenu:
        if (usesToolbarMenu() && section)
          openOverlay(Overlay::Toolbar);
        else
          openReaderMenu();
        return;
      default:
        break;
    }
  }

  // Comment bubbles and link taps take priority over the reader-menu and
  // page-turn zones. Both read the same one-shot tap; wasScreenTapped() does not
  // consume it, so checking bubbles first cannot starve a link.
  if (!atEndOfBook && SETTINGS.touchReaderControls && mappedInput.hasTouch()) {
    int touchX = 0;
    int touchY = 0;
    if (mappedInput.wasScreenTapped(touchX, touchY)) {
#ifdef BOARD_HAS_PSRAM
      if (jjwxcActionActive_ && touchX >= jjwxcActionRect_.x &&
          touchX < jjwxcActionRect_.x + jjwxcActionRect_.width && touchY >= jjwxcActionRect_.y &&
          touchY < jjwxcActionRect_.y + jjwxcActionRect_.height) {
        openJjwxcChapterAction(jjwxcActionChapterId_, jjwxcActionPurchase_, jjwxcActionOrdinal_);
        return;
      }
      // The end-of-book pill: same one-shot tap, and it is the reason the last
      // page is not a dead end for a serialised book.
      if (jjwxcMoreActive_ && touchX >= jjwxcMoreRect_.x && touchX < jjwxcMoreRect_.x + jjwxcMoreRect_.width &&
          touchY >= jjwxcMoreRect_.y && touchY < jjwxcMoreRect_.y + jjwxcMoreRect_.height) {
        jjwxcMoreActive_ = false;
        openJjwxcUpdate(/*currentChapter=*/false);
        return;
      }
      for (int i = 0; i < commentBubbleCount_; ++i) {
        const auto& bubble = commentBubbles_[i];
        const int hitLeft = bubble.x - kCommentBubbleHitPadLeft;
        const int hitRight = bubble.x + bubble.w + kCommentBubbleHitPadRight;
        const int hitTop = bubble.y - kCommentBubbleHitPadY;
        const int hitBottom = bubble.y + bubble.h + kCommentBubbleHitPadY;
        if (touchX >= hitLeft && touchX < hitRight && touchY >= hitTop && touchY < hitBottom) {
          openCommentBubble(bubble);
          return;
        }
      }
#endif
      if (!currentPageLinks.empty()) {
        const auto* link = EpubReaderUtils::linkAtPoint(currentPageLinks, touchX, touchY, currentPageLinkMarginLeft,
                                                        currentPageLinkMarginTop);
        if (link) {
          navigateToHref(link->href, true);
          return;
        }
      }
      // Top-right corner: add/remove the bookmark for this page. Placed after
      // links so a link that reaches into the margin still wins, and before the
      // page-turn zones so the corner is not a "next page" tap.
      if (bookmarkCornerRect_.width > 0 && touchX >= bookmarkCornerRect_.x &&
          touchX < bookmarkCornerRect_.x + bookmarkCornerRect_.width && touchY >= bookmarkCornerRect_.y &&
          touchY < bookmarkCornerRect_.y + bookmarkCornerRect_.height) {
        addBookmark();
        showBookmarkMessage = true;
        bookmarkMessageTime = millis();
        requestUpdate();
        return;
      }
    }
  }

  // Tap-zone short actions run after the page's own hit targets above (comment
  // bubbles, links and the 56x60 bookmark corner therefore keep priority) and
  // before the menu / page-turn handling. An action this reader does not
  // support is swallowed rather than falling through to a page turn.
  if (!atEndOfBook && touch.action != tapzones::NONE) {
    handleZoneShortAction(touch.action);
    requestUpdate();
    return;
  }

  if (confirmReleased || ReaderUtils::isTouchMenuGesture(renderer, mappedInput)) {
    // Toolbar style: the page is on screen and in the framebuffer, so paint the
    // toolbar over it (one refresh) instead of pushing a full-screen menu.
    if (usesToolbarMenu() && section) {
      clearPendingTurns();
      openOverlay(Overlay::Toolbar);
    } else {
      openReaderMenu();
    }
  }

  if (footnoteDepth > 0 && mappedInput.wasReleased(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime() < ReaderUtils::GO_BACK_OR_HOME_MS) {
    restoreSavedPosition();
    return;
  }

  if (handleBackNavigation()) {
    return;
  }

  if ((!endOfBookMenuOpen && mappedInput.homeButtonAction() == HomeButtonAction::Footnotes) ||
      (SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::FOOTNOTES &&
       mappedInput.wasReleased(MappedInputManager::Button::Power) &&
       !mappedInput.wasReleased(MappedInputManager::Button::Down))) {
    if (footnoteDepth > 0) {
      restoreSavedPosition();
    } else {
      openFootnoteSelect(false);
    }
    return;
  }

  constexpr unsigned long kMinManualTurnGapMs = 200;
  const bool turnGuardActive = RenderLock::peek() || (millis() - lastPageTurnTime) < kMinManualTurnGapMs;
  if (pendingTurnDelta != 0 && !turnGuardActive) {
    if (!section) {
      clearPendingTurns();
      return;
    }
    // Coalesced drain: apply the whole net delta as state-only pageTurn steps,
    // then render once. A spine crossing resets `section`, so the leftover is
    // requeued and continues after the render task repaginates the new chapter
    // (the turn guard keeps this loop from racing that render).
    const bool forward = pendingTurnDelta > 0;
    const int total = pendingTurnDelta > 0 ? pendingTurnDelta : -pendingTurnDelta;
    pendingTurnDelta = 0;
    int consumed = 0;
    bool succeeded = false;
    while (consumed < total) {
      succeeded = pageTurn(forward);
      notePageTurn(forward, succeeded);
      ++consumed;
      if (!succeeded || !section) break;  // book boundary, or spine crossed
    }
    const int leftover = total - consumed;
    if (total > 1) {
      // A merged jump is not a sequential turn: no water-ripple animation.
      waterTurnDirection = 0;
      if (leftover > 0 && succeeded && !section) {
        pendingTurnDelta = static_cast<int8_t>(forward ? leftover : -leftover);
      }
      LOG_INF("ERS", "coalesced %d queued turns into %d rendered", total, consumed);
    }
    requestUpdate();
    return;
  }

  auto [prevTriggered, nextTriggered, fromMotion] = ReaderUtils::detectPageTurn(mappedInput);
  prevTriggered = prevTriggered || touch.prev;
  nextTriggered = nextTriggered || touch.next;
  if (!prevTriggered && !nextTriggered) {
    return;
  }

  if (handleEndOfBookPageTurn(prevTriggered, nextTriggered)) {
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Power) &&
      mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    return;
  }

  const unsigned long heldMs = (touch.prev || touch.next) ? touch.heldMs : mappedInput.getHeldTime();
  const bool longPress = !fromMotion && heldMs >= ReaderUtils::SKIP_HOLD_MS;
  if (longPress && SETTINGS.longPressButtonBehavior == SETTINGS.CHAPTER_SKIP) {
    const bool succeeded = skipPages(nextTriggered ? 1 : -1);
    notePageTurn(false, succeeded);
    requestUpdate();
    return;
  }

  if (longPress && SETTINGS.longPressButtonBehavior == SETTINGS.ORIENTATION_CHANGE) {
    const uint8_t newOrientation =
        nextTriggered ? (SETTINGS.orientation - 1 + SETTINGS.ORIENTATION_COUNT) % SETTINGS.ORIENTATION_COUNT
                      : (SETTINGS.orientation + 1) % SETTINGS.ORIENTATION_COUNT;
    applyOrientation(newOrientation);
    requestUpdate();
    return;
  }

  if (!section) {
    requestUpdate();
    return;
  }

  if (turnGuardActive) {
    activityManager.cancelIdleRender();
    queueManualTurn(prevTriggered ? -1 : 1);
    return;
  }

  if (prevTriggered) {
    const bool succeeded = pageTurn(false);
    notePageTurn(false, succeeded);
  } else {
    const bool succeeded = pageTurn(true);
    notePageTurn(true, succeeded);
  }
  requestUpdate();
}

bool EpubReaderActivity::jumpToFraction(const float fraction) {
  if (!epub || !std::isfinite(fraction)) return false;
  // Lands on linear content only: an auxiliary document has no progress weight,
  // so a percentage must never resolve to one.
  int targetSpineIndex = -1;
  float chapterFraction = 0.0f;
  if (!epub->findSpineForProgress(fraction, targetSpineIndex, chapterFraction)) return false;
  pendingSpineProgress = std::clamp(chapterFraction, 0.0f, 1.0f);

  {
    RenderLock lock;
    clearDeferredReposition();
    currentSpineIndex = targetSpineIndex;
    nextPageNumber = 0;
    pendingPercentJump = true;
    section.reset();
  }
  requestUpdate();
  return true;
}

void EpubReaderActivity::jumpToPercent(const int percent) {
  jumpToFraction(static_cast<float>(clampPercent(percent)) / 100.0f);
}

bool EpubReaderActivity::openZoneMenu() {
  if (usesToolbarMenu() && section) {
    // Same hand-off as the centre menu tap: drop coalesced turns so the panel
    // does not open over a page that is about to flip.
    clearPendingTurns();
    openOverlay(Overlay::Toolbar);
  } else {
    openReaderMenu();
  }
  return true;
}

void EpubReaderActivity::gotoNextZoneChapter() {
  // Route through the same navigation the toolbar uses. TXT/MD store their named
  // chapters as anchors inside a single spine, so stepping currentSpineIndex
  // would clamp back to the same chapter and the configured zone would look dead.
  if (gotoChapterIndex(currentChapterIndex() + 1)) lastPageTurnTime = millis();
}

bool EpubReaderActivity::handleZoneShortAction(const uint8_t action) {
  switch (action) {
    case tapzones::MENU:
      // A MENU zone mirrors the centre-tap menu: it only acts while "Show
      // reader menu" is set to Tap. Otherwise the detection already turned the
      // tap into NONE; this guard covers a grid edited while the menu mode was
      // swipe/off.
      if (SETTINGS.showReaderMenu != CrossPointSettings::READER_MENU_TAP) return false;
      return openZoneMenu();
    case tapzones::BOOKMARK:
      addBookmark();
      showBookmarkMessage = true;
      bookmarkMessageTime = millis();
      return true;
    case tapzones::DICTIONARY:
      openDictionaryWordSelect();
      return true;
    case tapzones::CHAPTER:
      gotoNextZoneChapter();
      return true;
    case tapzones::FOOTNOTE:
      openFootnoteSelect(false);
      return true;
    case tapzones::JUMP_PERCENT: {
      const int initialPercent = bookPercentFor(chapterPosition());
      startActivityForResultWith<EpubReaderPercentSelectionActivity>(
          [this](const ActivityResult& result) {
            READING_STATS.resumeSession();
            if (!result.isCancelled) jumpToPercent(std::get<PercentResult>(result.data).percent);
            requestUpdate();
          },
          initialPercent);
      return true;
    }
    case tapzones::KOREADER:
      return launchKOReaderSync();
    case tapzones::AUTO_TURN:
      // Toggle the automatic turn at the rate already in use (default 15/min).
      if (automaticPageTurnActive) {
        toggleAutoPageTurn(0);
        autoTurnOption = 0;
      } else {
        const uint8_t rate = pageTurnRate > 0 ? pageTurnRate : 3;
        toggleAutoPageTurn(rate);
        autoTurnOption = 0;
        for (size_t i = 0; i < std::size(PAGE_TURN_RATES); ++i) {
          if (PAGE_TURN_RATES[i] == rate) {
            autoTurnOption = static_cast<int>(i);
            break;
          }
        }
      }
      return true;
    default:
      return ReaderActivity::handleZoneShortAction(action);
  }
}

bool EpubReaderActivity::handleZoneLongAction(const uint8_t action) {
  switch (action) {
    case tapzones::LONG_BOOKMARK:
      addBookmark();
      showBookmarkMessage = true;
      bookmarkMessageTime = millis();
      return true;
    case tapzones::LONG_DICTIONARY:
      openDictionaryWordSelect();
      return true;
    case tapzones::LONG_CHAPTER:
      gotoNextZoneChapter();
      return true;
    case tapzones::LONG_MENU:
      if (SETTINGS.showReaderMenu != CrossPointSettings::READER_MENU_TAP) return false;
      return openZoneMenu();
    case tapzones::LONG_FOOTNOTE:
      openFootnoteSelect(false);
      return true;
    case tapzones::LONG_JUMP_PERCENT:
      return handleZoneShortAction(tapzones::JUMP_PERCENT);
    case tapzones::LONG_KOREADER:
      return launchKOReaderSync();
    case tapzones::LONG_AUTO_TURN:
      return handleZoneShortAction(tapzones::AUTO_TURN);
    default:
      return ReaderActivity::handleZoneLongAction(action);
  }
}

// Shared by the menu-child-activity result handler and the in-sheet
// bookmarks panel: jump the reader to a saved or computed progress point.
void EpubReaderActivity::applyProgressChange(const ProgressChangeResult& sync) {

      if (sync.hasVisibleTextOffset && sync.spineIndex >= 0 && sync.spineIndex < epub->getSpineItemsCount()) {
        RenderLock lock;
        clearDeferredReposition();
        if (section && currentSpineIndex == sync.spineIndex) {
          const auto page = section->getPageForVisibleTextOffset(sync.visibleTextOffset);
          section->currentPage = page.value_or(std::max(0, sync.page));
        } else {
          currentSpineIndex = sync.spineIndex;
          pendingOffsetJump = sync.visibleTextOffset;
          nextPageNumber = std::max(0, sync.page);
          section.reset();
        }
        requestUpdate();
        return;
      }

      int targetSpineIndex = sync.spineIndex;
      int targetPage = sync.page;
      const int activeTotalPages = section ? section->estimatedTotalPages() : 0;
      const bool cachedPageMatchesActiveSection = section && sync.totalPages > 0 &&
                                                  currentSpineIndex == sync.spineIndex && sync.page >= 0 &&
                                                  sync.page < sync.totalPages && activeTotalPages == sync.totalPages;

      if (!cachedPageMatchesActiveSection && sync.hasSavedProgress) {
        const int totalPages = section ? section->estimatedTotalPages() : cachedChapterTotalPageCount;
        CrossPointPosition fallback =
            ProgressMapper::toCrossPoint(epub, {sync.xpath, sync.percentage}, renderer, currentSpineIndex, totalPages);
        targetSpineIndex = fallback.spineIndex;
        targetPage = fallback.pageNumber;
      }

      RenderLock lock;
      clearDeferredReposition();

      if (currentSpineIndex != targetSpineIndex) {
        currentSpineIndex = targetSpineIndex;
        nextPageNumber = targetPage;
        section.reset();
      } else if (section && section->currentPage != targetPage) {
        const int clampedTargetPage = std::max(0, targetPage);
        section->currentPage = clampedTargetPage;
      } else if (!section) {
        nextPageNumber = targetPage;
      }
      requestUpdate();
}

void EpubReaderActivity::onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action) {
  auto progressChangeResultHandler = [this](const ActivityResult& result) {
    READING_STATS.resumeSession();
    loadCachedBookmarks();
    if (result.isCancelled) {
      openReaderMenu();
      return;
    }
    applyProgressChange(std::get<ProgressChangeResult>(result.data));
  };

  switch (action) {
#ifdef BOARD_HAS_PSRAM
    case EpubReaderMenuActivity::MenuAction::JJWXC_UPDATE_CURRENT:
      openJjwxcUpdate(/*currentChapter=*/true);
      return;
    case EpubReaderMenuActivity::MenuAction::JJWXC_UPDATE_LIST:
      openJjwxcUpdate(/*currentChapter=*/false);
      return;
    case EpubReaderMenuActivity::MenuAction::JJWXC_BOOK_DETAIL:
      openJjwxcBookDetail();
      return;
    case EpubReaderMenuActivity::MenuAction::JJWXC_CLOUD_PROGRESS:
      // The app's detail page reads 晋江's cloud position (and writes this
      // device's one back), which is why the row opens that page rather than
      // growing a second network path inside the reader.
      openJjwxcBookDetail();
      return;
    case EpubReaderMenuActivity::MenuAction::JJWXC_CHAPTER_COMMENTS:
      openJjwxcChapterComments();
      return;
#endif
    case EpubReaderMenuActivity::MenuAction::SELECT_CHAPTER: {
      const int spineIdx = currentSpineIndex;
      const int tocIdx = currentTocIndex();
      // Release the section while the chapter list is up (mirrors the
      // TEXT_SETTINGS path): picking a chapter resets it anyway, and its
      // tens-of-KB footprint is the difference between the chapter list
      // holding its CJK glyph arena (RAM-only repaints) and re-reading
      // glyphs from SD on every row step. Cancel restores via the same
      // cached-position rebuild TEXT_SETTINGS uses.
      {
        RenderLock lock;
        if (section) {
          rememberCurrentContentOffset();
          cachedSpineIndex = currentSpineIndex;
          cachedChapterTotalPageCount = section->pageCount;
          nextPageNumber = section->currentPage;
        }
        section.reset();
      }
      bool numberedChapters = false;
#ifdef BOARD_HAS_PSRAM
      resolveJjwxcBook();
      numberedChapters = jjwxcBook_;
#endif
      startActivityForResultWith<EpubReaderChapterSelectionActivity>(
          [this](const ActivityResult& result) {
            READING_STATS.resumeSession();
            if (result.isCancelled) {
              openReaderMenu();
              return;
            }
            const auto& chapterResult = std::get<ChapterResult>(result.data);
            RenderLock lock;
            clearDeferredReposition();
            currentSpineIndex = chapterResult.spineIndex;
            pendingAnchor = chapterResult.anchor;
            nextPageNumber = 0;
            section.reset();
            requestUpdate();
          },
          epub, spineIdx, tocIdx, numberedChapters);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::FOOTNOTES: {
      openFootnoteSelect(true);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::TEXT_SETTINGS: {
      startActivityForResultWith<TextSettingsActivity>(
          [this](const ActivityResult&) {
            READING_STATS.resumeSession();
            applyReaderTextSettings();
            openReaderMenu();
          },
          &sdFontSystem.registry(), TextSettingsActivity::Tab::Family);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::NIGHT_MODE:
      // Handled in-place by EpubReaderMenuActivity so its On/Off value updates
      // without closing the menu.
      break;
    case EpubReaderMenuActivity::MenuAction::FRONTLIGHT:
      // Handled in-place by EpubReaderMenuActivity using the live frontlight HAL.
      break;
    case EpubReaderMenuActivity::MenuAction::AUTO_PAGE_TURN:
    case EpubReaderMenuActivity::MenuAction::ROTATE_SCREEN:
      // Both open option popups inside EpubReaderMenuActivity and only reach
      // the result callback after another action closes the menu.
      break;
    case EpubReaderMenuActivity::MenuAction::GO_TO_PERCENT: {
      const int initialPercent = bookPercentFor(chapterPosition());
      startActivityForResultWith<EpubReaderPercentSelectionActivity>(
          [this](const ActivityResult& result) {
            READING_STATS.resumeSession();
            if (result.isCancelled) {
              openReaderMenu();
            } else {
              jumpToPercent(std::get<PercentResult>(result.data).percent);
            }
          },
          initialPercent);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::DICTIONARY: {
      openDictionaryWordSelect();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::DISPLAY_QR: {
      if (section && section->currentPage >= 0 && section->currentPage < section->pageCount) {
        std::string fullText = section->getTextFromSectionFile();
        if (!fullText.empty()) {
          startActivityForResultWith<QrDisplayActivity>(
              [this](const ActivityResult&) {
                READING_STATS.resumeSession();
                openReaderMenu();
              },
              fullText);
          break;
        }
      }
      requestUpdate();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::GO_HOME: {
      onGoHome();
      return;
    }
    case EpubReaderMenuActivity::MenuAction::DELETE_CACHE: {
      {
        RenderLock lock;
        if (epub && section) {
          uint16_t backupSpine = currentSpineIndex;
          uint16_t backupPage = section->currentPage;
          uint16_t backupPageCount = section->pageCount;
          section.reset();
          epub->clearCache();
          epub->setupCacheDir();
          if (!saveProgress(backupSpine, backupPage, backupPageCount)) {
            LOG_ERR("ERS", "Failed to save progress before cache clear");
          }
        }
      }
      onGoHome();
      return;
    }
    case EpubReaderMenuActivity::MenuAction::SCREENSHOT: {
      {
        RenderLock lock;
        pendingScreenshot = true;
      }
      requestUpdate();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::SYNC: {
#ifdef ENABLE_CHINESE_VERSION
      if (wereadBookId_[0]) {
        launchWeReadSync();
        break;
      }
#endif
      launchKOReaderSync();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::BOOKMARKS: {
      startActivityForResultWith<EpubReaderBookmarksActivity>(progressChangeResultHandler, epub, epub->getSourcePath());
      break;
    }
    case EpubReaderMenuActivity::MenuAction::TOGGLE_BOOKMARK: {
      addBookmark();
      showBookmarkMessage = true;
      bookmarkMessageTime = millis();
      break;
    }
  }
}

unsigned long EpubReaderActivity::confirmLongPressThreshold() const {
  switch (SETTINGS.longPressMenuFunction) {
    case CrossPointSettings::LP_MENU_BOOKMARK:
    case CrossPointSettings::LP_MENU_DICTIONARY:
      return ReaderUtils::BOOKMARK_HOLD_MS;
    case CrossPointSettings::LP_MENU_KOSYNC:
#ifdef ENABLE_CHINESE_VERSION
      if (wereadBookId_[0]) return ReaderUtils::GO_HOME_MS;
#endif
      return KOREADER_STORE.hasCredentials() ? ReaderUtils::GO_HOME_MS : 0;
    case CrossPointSettings::LP_MENU_READER_MENU:
    case CrossPointSettings::LP_MENU_DISABLED:
    default:
      return 0;
  }
}

bool EpubReaderActivity::launchKOReaderSync() {
  flushReaderSession();

  // Without a KOReader server the sync activity only brings the device online
  // and drains the reader-session outbox; a failed join exits back to the
  // reader with the events still queued. The epub is not released here because
  // that path never maps progress (no framebuffer loan) and the activity is
  // destroyed by the replace a moment later.
  if (!KOREADER_STORE.hasCredentials()) {
    return activityManager.replaceActivityWith<KOReaderSyncActivity>(
        epub->getSourcePath(), getCurrentPosition(), SavedProgressPosition{}, std::string{},
        /*pluginEventsOnly=*/true);
  }

  RenderLock renderLock;

  const int currentPage = section ? section->currentPage : nextPageNumber;
  const int totalPages = section ? section->estimatedTotalPages() : cachedChapterTotalPageCount;

  CrossPointPosition localPos = getCurrentPosition();
  SavedProgressPosition localKoPos;
  std::string localChapterName = currentChapterTitle();
  const std::string savedEpubPath = epub->getSourcePath();

  if (!saveProgress(currentSpineIndex, currentPage, totalPages)) {
    LOG_ERR("KOSync", "Aborting sync because current progress could not be saved");
    pendingSyncSaveError = true;
    requestUpdate();
    return true;
  }

  LOG_DBG("KOSync", "Releasing epub for sync (heap before: %u)", (unsigned)ESP.getFreeHeap());
  {
    if (section) {
      nextPageNumber = section->currentPage;
    }
    discardOverlayPage();
    ImageBlock::releaseRenderCache();
    ImageBlock::setExtractor(nullptr, nullptr);
    section.reset();
    if (auto* fcm = renderer.getFontCacheManager()) {
      fcm->releaseSdFontCaches();
    }
    // No rendering may run while the chapter mapper borrows the framebuffer.
    {
      GfxRenderer::FrameBufferLoan loan(renderer);
      localKoPos = ProgressMapper::toSavedProgress(epub, localPos);
    }
    // The destructor can no longer save the back-stack once epub is gone.
    if (footnoteDepth > 0) saveLinkStack();
    epub.reset();
  }
  LOG_DBG("KOSync", "Epub released (heap after: %u)", (unsigned)ESP.getFreeHeap());

  return activityManager.replaceActivityWith<KOReaderSyncActivity>(savedEpubPath, localPos, std::move(localKoPos),
                                                                   std::move(localChapterName));
}

#ifdef ENABLE_CHINESE_VERSION
namespace {
// Monotonic milliseconds for the reading clock. millis() wraps after ~49 days;
// the session counter is extended so a wrap cannot look like a huge gap.
uint64_t readerMonotonicMs() {
  static uint32_t last = 0;
  static uint64_t base = 0;
  const uint32_t now = millis();
  if (now < last) base += 0x100000000ULL;
  last = now;
  return base + now;
}
}  // namespace

void EpubReaderActivity::flushWeReadPendingSeconds() {
  if (!weReadTracking_ || !wereadBookId_[0]) return;
  const uint32_t seconds = weReadClock_.takeSeconds();
  if (seconds > 0) weread_time_sync::addPending(wereadBookId_, seconds);
}

void EpubReaderActivity::trackWeReadTime() {
  if (!weReadTracking_ || !wereadBookId_[0]) return;
  const uint64_t nowMs = readerMonotonicMs();
  if (nowMs - weReadLastSampleMs_ < 1000ULL) return;
  weReadLastSampleMs_ = nowMs;
  // Menus and the first-run map are not reading; move the cursor instead of
  // counting that gap as effective time.
  const bool reading = overlay == Overlay::None && !gestureHintVisible;
  if (reading) {
    weReadClock_.sample(nowMs);
  } else {
    weReadClock_.skipTo(nowMs);
  }
  if (!weReadClock_.tickDue(nowMs)) return;
  weReadClock_.markTick(nowMs);
  flushWeReadPendingSeconds();
  kickWeReadTimeSync();
}

void EpubReaderActivity::kickWeReadTimeSync() {
  if (!weReadTracking_ || !wereadBookId_[0] || !epub) return;
  if (WiFi.status() != WL_CONNECTED) return;
  if (weread_time_sync::busy()) return;
  const uint32_t pending = weread_time_sync::pendingSeconds(wereadBookId_);
  if (pending < weread_time_sync::kMinUploadSeconds) return;

  const int currentPage = section ? section->currentPage : nextPageNumber;
  const int totalPages = section ? section->estimatedTotalPages() : cachedChapterTotalPageCount;
  const float chapterFraction =
      totalPages > 1 ? static_cast<float>(currentPage) / static_cast<float>(totalPages - 1) : 0.0f;
  const float localFraction = epub->calculateProgress(currentSpineIndex, chapterFraction);
  const auto context =
      WeReadProgressSyncActivity::makeContext(*epub, wereadBookId_, localFraction, getCurrentPosition());
  WeReadClient::ProgressSyncInput input;
  input.localFraction = context.localFraction;
  input.localTocIndex = context.localTocIndex;
  input.localOffset = context.localOffset;
  input.localOffsetBasis = context.localOffsetBasis;
  input.readingSeconds = pending > 3600 ? 3600 : pending;
  if (weread_time_sync::kick(wereadBookId_, input)) {
    LOG_INF("WRSync", "time sync queued: %u second(s)", static_cast<unsigned>(input.readingSeconds));
  }
}

bool EpubReaderActivity::launchWeReadSync() {
  if (!wereadBookId_[0]) return false;

  const int currentPage = section ? section->currentPage : nextPageNumber;
  const int totalPages = section ? section->estimatedTotalPages() : cachedChapterTotalPageCount;
  const float chapterFraction =
      totalPages > 1 ? static_cast<float>(currentPage) / static_cast<float>(totalPages - 1) : 0.0f;
  const float localFraction = epub->calculateProgress(currentSpineIndex, chapterFraction);
  const CrossPointPosition localPosition = getCurrentPosition();
  std::string savedEpubPath = epub->getSourcePath();

  // Flush accumulated seconds first so the sync request can carry them.
  flushWeReadPendingSeconds();

  if (!saveProgress(currentSpineIndex, currentPage, totalPages)) {
    LOG_ERR("WRSync", "Aborting sync because current progress could not be saved");
    pendingSyncSaveError = true;
    requestUpdate();
    return true;
  }

  const auto context = WeReadProgressSyncActivity::makeContext(*epub, wereadBookId_, localFraction, localPosition);
  auto sync = makeUniqueNoThrow<WeReadProgressSyncActivity>(renderer, mappedInput, std::move(savedEpubPath),
                                                            wereadBookId_, context);
  if (!sync) {
    LOG_ERR("WRSync", "OOM: WeReadProgressSyncActivity (%u bytes)",
            static_cast<unsigned>(sizeof(WeReadProgressSyncActivity)));
    pendingSyncLaunchError = true;
    requestUpdate();
    return true;
  }

  {
    RenderLock lock;
    if (section) nextPageNumber = section->currentPage;
    ImageBlock::setExtractor(nullptr, nullptr);
    section.reset();
    epub.reset();
  }
  activityManager.replaceActivity(std::move(sync));
  return true;
}
#endif

void EpubReaderActivity::applyInitialOrientation() {
  ReaderActivity::applyInitialOrientation();
  appliedOrientation = SETTINGS.orientation;
}

void EpubReaderActivity::applyOrientation(const uint8_t orientation) {
  // Also runs when SETTINGS already holds the new value but this layout was
  // built for the old one — that is what an external change looks like here.
  if (SETTINGS.orientation == orientation && appliedOrientation == orientation) {
    return;
  }

  RenderLock lock(*this);
  if (section) {
    rememberCurrentContentOffset();
    cachedSpineIndex = currentSpineIndex;
    cachedChapterTotalPageCount = section->pageCount;
    nextPageNumber = section->currentPage;
  }

  if (SETTINGS.orientation != orientation) {
    SETTINGS.orientation = orientation;
    SETTINGS.saveToFile();
  }
  ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
  appliedOrientation = orientation;
  section.reset();
}

void EpubReaderActivity::toggleAutoPageTurn(const uint8_t requestedPageTurnRate) {
  if (requestedPageTurnRate == 0 || requestedPageTurnRate > MAX_PAGE_TURN_RATE) {
    automaticPageTurnActive = false;
    return;
  }

  pageTurnRate = requestedPageTurnRate;
  lastPageTurnTime = millis();
  pageTurnDuration = (1UL * 60 * 1000) / pageTurnRate;
  automaticPageTurnActive = true;

  const uint8_t statusBarHeight = UITheme::getInstance().getStatusBarHeight();
  if (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight()) {
    RenderLock lock;
    if (section) {
      rememberCurrentContentOffset();
      cachedSpineIndex = currentSpineIndex;
      cachedChapterTotalPageCount = section->pageCount;
      nextPageNumber = section->currentPage;
    }
    section.reset();
  }
}

bool EpubReaderActivity::pageTurn(bool isForwardTurn) {
  if (!section) return false;
  READING_STATS.noteActivity();
  // 水波纹请求随翻页动作记录；只有 renderContents 的顺序文字页提交会消费它，
  // 书末分支会清掉。没有该引擎的面板在 PanelDriver 默认实现里是 no-op。
  // / The water-ripple request is recorded with the turn itself; only the sequential
  // text-page commit in renderContents consumes it, and the end-of-book branch below
  // clears it. Panels without the engine no-op via the PanelDriver default.
  waterTurnDirection = SETTINGS.pageTurnEffect == 1 ? (isForwardTurn ? 1 : -1) : 0;
  {
    RenderLock lock;
    clearDeferredReposition();
  }
  if (isForwardTurn) {
    if (section->currentPage < section->pageCount - 1 || section->isBuilding()) {
      section->currentPage++;
      lastPageTurnTime = millis();
      return true;
    } else if (currentSpineIndex + 1 < epub->getSpineItemsCount()) {
      RenderLock lock;
      nextPageNumber = 0;
      currentSpineIndex++;
      section.reset();
      lastPageTurnTime = millis();
      return true;
    } else {
      currentSpineIndex = epub->getSpineItemsCount();
      waterTurnDirection = 0;  // 书末选项界面不是顺序翻页 / the end-of-book screen is not a turn
      lastPageTurnTime = millis();
      return true;
    }
  } else {
    if (section->currentPage > 0) {
      section->currentPage--;
      lastPageTurnTime = millis();
      return true;
    } else if (currentSpineIndex > 0) {
      RenderLock lock;
      nextPageNumber = 0;
      pendingPageJump = std::numeric_limits<uint16_t>::max();
      currentSpineIndex--;
      section.reset();
      lastPageTurnTime = millis();
      return true;
    }
  }
  return false;
}

bool EpubReaderActivity::skipPages(int amount) {
  if (!section) return false;
  READING_STATS.noteActivity();
  if (amount > 0) {
    RenderLock lock;
    nextPageNumber = 0;
    currentSpineIndex++;
    section.reset();
    return true;
  } else {
    if (section->currentPage > 0) {
      section->currentPage = 0;
      return true;
    } else if (currentSpineIndex > 0) {
      RenderLock lock;
      nextPageNumber = 0;
      currentSpineIndex--;
      section.reset();
      return true;
    }
  }
  return false;
}

// Failed protected open: show the standard option dialog (wrapped message)
// instead of silently falling back to the previous screen. Exact error
// strings are set by openProtectedBook (ContentProtection.cpp).
bool EpubReaderActivity::handleLoadFailure() {
  if (loadProtectionError.empty()) {
    // Not a protection refusal: keep the reader alive with a typed card instead
    // of finish()ing. Popping here lands on Home (goToReader replaced the whole
    // stack), which is what made a storage failure read as "the book bounced me
    // back to the shelf".
    loadFault_ = true;
    if (faultKind_ == FaultKind::None) faultKind_ = FaultKind::InvalidBook;
    // Deliberately do not reset faultRecoveryTried_ here: the automatic
    // remount+retry calls loadBook() again, and a second failure must leave the
    // card up for an explicit Retry instead of remounting in a loop.
    requestUpdate();
    return true;
  }
  const std::string& perr = loadProtectionError;
  StrId msg = StrId::STR_DRM_PROTECTED_FILE;
  bool offerSync = false;
  bool offerRecache = false;
  if (perr == "txt progress migration failed") {
    msg = StrId::STR_TXT_PROGRESS_MIGRATION_FAILED;
  } else if (perr == "access expired") {
    msg = StrId::STR_LOAN_EXPIRED;
  } else if (perr == "loan date unverified") {
    msg = StrId::STR_LOAN_TIME_UNVERIFIED;
    offerSync = true;
  } else if (perr == "book key not for this device") {
    // The book carries a key this device cannot unwrap -- what a full-erase
    // install of a previous key scheme leaves behind (BookKey.h explains why the
    // wrap is identity-bound). Unlike every other protection failure this one is
    // repairable by the app that owns the book, so say so instead of "DRM".
    msg = StrId::STR_BOOK_KEY_LOST;
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
    // The re-cache entry only exists in a build that carries the app, and only
    // for its own books; otherwise the option would be a dead button.
    offerRecache = bookPath.rfind("/JJWXC/", 0) == 0;
#endif
  }
  const char* firstOption = I18N.get(offerSync      ? StrId::STR_CLOCK_SYNC_NOW
                                     : offerRecache ? StrId::STR_WEREAD_RECACHE_BOOK  // value is generic ("Cache again")
                                                    : StrId::STR_OK_BUTTON);
  const char* options[2] = {firstOption, I18N.get(StrId::STR_OK_BUTTON)};
  loadFailurePopup.showMessage("", I18N.get(msg), options, (offerSync || offerRecache) ? 2 : 1, 0,
                               [this, offerSync, offerRecache](const int index) {
                                 if (index == 0 && offerSync) {
                                   beginLoanTimeSync();
                                   return;
                                 }
                                 if (index == 0 && offerRecache) {
                                   // Hand the book to the app that can regenerate its
                                   // key and repack it. The reader stays behind and
                                   // retries the open when the app returns, so a
                                   // successful re-cache lands straight in the book.
                                   // The member is PSRAM-only (the source app
                                   // needs it), and offerRecache is only set in
                                   // a build that carries that app.
#ifdef BOARD_HAS_PSRAM
                                   openJjwxcBookDetail();
#endif
                                   return;
                                 }
                                 finish();
                               });
  requestUpdate();
  return true;  // stay alive; the popup's Back dismiss lands in loop()'s !epub finish
}

void EpubReaderActivity::beginLoanTimeSync() {
  auto wifi = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput);
  if (!wifi) {
    LOG_ERR("ERS", "OOM: Wi-Fi selection for loan time sync");
    finish();
    return;
  }
  startActivityForResult(std::move(wifi), [this](const ActivityResult& result) {
    if (result.isCancelled || WiFi.status() != WL_CONNECTED) {
      finish();
      return;
    }
    status_card::showWait(renderer, tr(STR_SYNCING_TIME), nullptr, nullptr, -1, false, millis());
    NetworkStartup::ActivityGuard networkGuard;
    const bool synced = trustedtime::syncNow(5000);
    // The sync is the only reason this screen started the radio; hand it back on
    // both outcomes (a failed sync offers a retry that opens the picker again).
    NetworkStartup::releaseRadio();
    if (!synced) {
      // Reopening would hit the same unverified-time refusal: offer a retry.
      const char* options[2] = {I18N.get(StrId::STR_RETRY), I18N.get(StrId::STR_OK_BUTTON)};
      loadFailurePopup.showMessage("", I18N.get(StrId::STR_CLOCK_SYNC_FAIL), options, 2, 0, [this](const int index) {
        if (index == 0) {
          beginLoanTimeSync();
          return;
        }
        finish();
      });
      requestUpdate();
      return;
    }
    APP_STATE.openEpubPath = bookPath;
    APP_STATE.saveToFile();
    // Reboot straight back into this book with a clean heap (no-op on touch
    // boards, which fall through to the in-place relaunch below).
    silentRestartToReader();
    activityManager.goToReader(bookPath);
  });
}

bool EpubReaderActivity::isAtEndOfBook() const { return epub && currentSpineIndex >= epub->getSpineItemsCount(); }

void EpubReaderActivity::onReturnFromEndOfBook() {
  if (epub && epub->getSpineItemsCount() > 0) {
    currentSpineIndex = epub->getSpineItemsCount() - 1;
    nextPageNumber = 0;
    pendingPageJump = std::numeric_limits<uint16_t>::max();
  }
}

bool EpubReaderActivity::backgroundBuildWanted() const {
  return section && section->isBuilding() &&
         (section->isPartial() || static_cast<int>(section->pageCount) < section->currentPage + BUILD_WINDOW_AHEAD);
}

void EpubReaderActivity::render(RenderLock&& lock) {
  if (loadFailurePopup.isActive()) {
    renderer.clearScreen();
    loadFailurePopup.processRender(renderer, mappedInput);
    return;
  }
  if (loadFault_) {
    // The book never opened; renderBook() has no epub to draw. Keep the reader
    // on screen with a typed, retryable card instead of popping to Home.
    paintFaultCard();
    return;
  }
  if (fontPromptState == FontPromptState::TooLarge) {
    fontpreload::drawTooLargeNotice(renderer);
    renderer.displayBuffer();
    return;
  }
  ReaderActivity::render(std::move(lock));
  // Rebuild the page underneath, including after a global control-center visit.
  if (fontPromptState != FontPromptState::Idle) {
    overlayPopup.processRender(renderer, mappedInput);
  }
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  if (signInReminder_.processRender(renderer, mappedInput)) return;
#endif
}

bool EpubReaderActivity::skipLoopDelay() {
  // The main loop holds the render lock while querying this hint.
  return overlay == Overlay::None && !buildHeapPaused && backgroundBuildWanted();
}

void EpubReaderActivity::renderBook() {
  currentPageLinks.clear();
#ifdef BOARD_HAS_PSRAM
  // Cleared here rather than only in renderContents: the empty/out-of-bounds
  // early returns below never reach renderContents, and a stale rectangle must
  // not survive onto a page that has no bubbles.
  commentBubbleCount_ = 0;
#endif
  if (!epub) return;
  // Runs under the render task's RenderLock; catches every requestUpdate()
  // exit from the overlay while its deferred chrome refresh is still pending.
  settleOverlayRefresh();

  // Apply the reader's image-resampling choice before anything is drawn. The
  // setting can change from the reader menu, which does NOT reload the book, so
  // syncing only in loadBook() left the previous filter in force for the rest of
  // the session — the menu looked like it did nothing. The setter is a no-op
  // when the filter has not changed, so this costs a compare per render.
  ImageBlock::setBilinearScaling(SETTINGS.imageScaling == CrossPointSettings::IMAGE_SCALING_BILINEAR);

  const auto showPendingSyncSaveError = [this]() {
    if (pendingSyncSaveError) {
      pendingSyncSaveError = false;
      status_card::paintMessage(renderer, tr(STR_SAVE_PROGRESS_FAILED), nullptr);
    } else if (pendingSyncLaunchError) {
      pendingSyncLaunchError = false;
      status_card::paintMessage(renderer, tr(STR_SYNC_FAILED_MSG), nullptr);
    }
  };

  // A failed build owns the screen: paint the typed card and stop. Gate the
  // input side in loop() -- without that, a centre tap opened the reader menu
  // over this card and showed the previous session's cached page numbers as if
  // the chapter had loaded.
  if (faultActive()) {
    paintFaultCard();
    return;
  }
  failedBuildSpine_ = -1;

  if (currentSpineIndex < 0) currentSpineIndex = 0;
  if (currentSpineIndex > epub->getSpineItemsCount()) currentSpineIndex = epub->getSpineItemsCount();

  if (currentSpineIndex == epub->getSpineItemsCount()) {
    // No renderable spine item at all (a package with an empty spine reaches
    // here with 0 == 0). Returning silently left the previous frame on the glass,
    // which is its own "the reader did nothing" report.
    failedBuildSpine_ = currentSpineIndex;
    faultKind_ = FaultKind::InvalidBook;
    paintFaultCard();
    return;
  }

#ifdef BOARD_HAS_PSRAM
  // One SD read per chapter. Done here, under the render lock and before any
  // page is drawn, so the bubbles and their hit rectangles come from the same
  // sidecar state.
  resolveJjwxcBook();
  if (jjwxcBook_ && jjwxcTocMeta_.empty()) loadJjwxcTocMeta();
  if (jjwxcBook_ && currentSpineIndex != jjwxcCommentSpine_) loadJjwxcCommentCounts();
#endif

  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);
  orientedMarginTop += SETTINGS.screenMargin;
  orientedMarginLeft += SETTINGS.screenMargin;
  orientedMarginRight += SETTINGS.screenMargin;

  // refreshed UI chrome (frame 04): the header sits above the body and the wave +
  // page numbers below it, so the body reserves both bands instead of the old
  // bottom status strip.
  const ReaderChromeMetrics chromeUi = readerChromeMetricsUi();
  const auto uiVp = renderer.uiViewport();
  const int headerBottomNative = uiVp.lengthToNative(chromeUi.headerBottom);
  const int footerTopNative = uiVp.toNative(chromeUi.footerTop);
  orientedMarginTop += std::max(0, headerBottomNative + kChromeHeaderGap - orientedMarginTop);
  const int chromeBottom = renderer.getNativeHeight() - footerTopNative + kChromeFooterGap;
  orientedMarginBottom = std::max(orientedMarginBottom, chromeBottom);
#if FREEINK_DEVICE_EEGO_A4
  // The A4's status bar is lifted 4 px so the bezel does not cover it (see
  // BaseTheme::drawStatusBar); reserve the same space for the content.
  orientedMarginBottom += 4;
#endif

  const uint16_t viewportWidth = renderer.getScreenWidth() - orientedMarginLeft - orientedMarginRight;
  const uint16_t viewportHeight = renderer.getScreenHeight() - orientedMarginTop - orientedMarginBottom;
  buildViewportWidth = viewportWidth;
  buildViewportHeight = viewportHeight;

  const ReaderRenderSpec renderSpec = effectiveRenderSpec(viewportWidth, viewportHeight);

  if (!section) {
    const auto filepath = epub->getSpineItem(currentSpineIndex).href;
    LOG_DBG("ERS", "Loading file: %s, index: %d", filepath.c_str(), currentSpineIndex);
    section = makeUniqueNoThrow<Section>(epub, currentSpineIndex, renderer);
    if (!section) {
      LOG_ERR("ERS", "OOM: Section (%u bytes)", static_cast<unsigned>(sizeof(Section)));
      if (handleBuildFailure("section allocation", Section::BuildError::OutOfMemory)) return;
      paintFaultCard();
      return;
    }
    // CSS font-size at block level (layout M2). Created after the reader face is
    // loaded (ReaderActivity::onEnter) so it can tell the pack from an SD family.
    if (!blockFonts) {
      blockFonts = makeUniqueNoThrow<ReaderBlockFonts>(renderer);
    }
    section->setBlockFontProvider(blockFonts.get());

#if FREEINK_DEVICE_READPICO
    ++sectionGeneration_;
#endif
    const bool cacheLoaded = section->loadSectionFile(renderSpec);
    if (cacheLoaded) {
      cachedChapterTotalPageCount = 0;
    }
    const bool cacheComplete = cacheLoaded && !section->isPartial();
    if (Txt::isTxtOrMd(epub->getSourcePath()) && !pendingAnchor.empty()) {
      uint32_t visibleOffset = 0;
      if (!Txt::resolveChapterPosition(epub->getSourcePath(), epub->getCachePath(), pendingAnchor, visibleOffset)) {
        LOG_ERR("ERS", "Failed to resolve TXT chapter %s", pendingAnchor.c_str());
        paintFaultCard();
        return;
      }
      pendingOffsetJump = visibleOffset;
      pendingAnchor.clear();
    }
    const bool explicitOffsetJump = pendingOffsetJump.has_value();
    const std::optional<uint32_t> offsetJump =
        explicitOffsetJump ? pendingOffsetJump
        : (pendingPageJump.has_value() || !pendingAnchor.empty() || currentSpineIndex != cachedSpineIndex)
            ? std::nullopt
            : cachedVisibleTextOffset;
    if (!cacheComplete) {
      if (section->isPartial()) {
        LOG_DBG("ERS", "Partial cache found (%d pages), resuming build...", section->pageCount);
      } else {
        LOG_DBG("ERS", "Cache not found, building...");
      }

      const bool needsFullBuild = pendingPercentJump;
      if (needsFullBuild) {
        prepareChapterBuild();
        status_card::showWait(renderer, tr(STR_INDEXING), nullptr, nullptr, -1, false, millis());
        pagesUntilFullRefresh = 1;
        const auto popupFn = [this]() {
          if (renderer.hasFrameBuffer()) status_card::showWait(renderer, tr(STR_INDEXING), nullptr, nullptr, -1, false, millis());
        };
        GfxRenderer::FrameBufferLoan loan(renderer);
        if (!section->createSectionFile(renderSpec, popupFn)) {
          loan.end();
          if (handleBuildFailure("full build", section->buildError())) return;
          paintFaultCard();
          return;
        }
        loan.end();
      } else {
        const int target = pendingPageJump.has_value() ? *pendingPageJump : (nextPageNumber < 0 ? 0 : nextPageNumber);
        const bool anchorJump = !pendingAnchor.empty();

        if (section->isPartial() &&
            (anchorJump ? section->getPageForAnchor(pendingAnchor).has_value()
                        : target + PARTIAL_REBUILD_START_MARGIN < static_cast<int>(section->pageCount))) {
          LOG_DBG("ERS", "Partial covers target %d of %d; deferring extension build", target, section->pageCount);
        } else {
          const size_t spineBytes =
              epub->getCumulativeSpineItemSize(currentSpineIndex) -
              (currentSpineIndex > 0 ? epub->getCumulativeSpineItemSize(currentSpineIndex - 1) : 0);
          const bool willInflate = !section->hasHtmlCache();
          bool showPopup;
          if (anchorJump) {
            showPopup = !section->findAnchor(pendingAnchor).has_value() && spineBytes > BUILD_POPUP_BYTE_THRESHOLD;
          } else {
            const bool targetAvailable = target < static_cast<int>(section->pageCount);
            showPopup = !targetAvailable && ((spineBytes > BUILD_POPUP_BYTE_THRESHOLD && willInflate) ||
                                             target > BUILD_POPUP_PAGE_THRESHOLD);
          }
          if (showPopup) {
            status_card::showWait(renderer, tr(STR_INDEXING), nullptr, nullptr, -1, false, millis());
            pagesUntilFullRefresh = 1;
          }
          buildPopupPending = !showPopup;
          // Section (re)builds are the heap-hungriest path (per-word
          // allocations for the whole section). Under TTF heap pressure, shed
          // every rebuildable font cache first — dropped glyphs re-fault on
          // demand after the build. Skipped for cpfont/builtin reading: the
          // release drops the persistent advance table and mini tables, which
          // would force SD metric re-reads on every fresh chapter for no gain.
          if (!renderer.getTtfFonts().empty()) {
            if (auto* fcm = renderer.getFontCacheManager()) {
              fcm->releaseSdFontCaches();
            }
          }
          LOG_DBG("ERS", "Heap before section build: %u (max block %u)", (unsigned)ESP.getFreeHeap(),
                  (unsigned)ESP.getMaxAllocHeap());
          const unsigned long buildStartMs = millis();
          bool started;
          {
            prepareChapterBuild();
            GfxRenderer::FrameBufferLoan loan(renderer);
            started = section->startBuild(renderSpec, [this] { showBuildPopup(renderer, pagesUntilFullRefresh); });
          }
          if (!started) {
            if (handleBuildFailure("start", section->buildError())) return;
            paintFaultCard();
            return;
          }
          while (!section->isBuildComplete() &&
                 (anchorJump               ? !section->findAnchor(pendingAnchor)
                  : offsetJump.has_value() ? !section->buildReachedVisibleTextOffset(*offsetJump)
                                           : static_cast<int>(section->pageCount) <= target)) {
            if (buildPopupPending && millis() - buildStartMs >= BUILD_POPUP_DEADLINE_MS) {
              showBuildPopup(renderer, pagesUntilFullRefresh);
            }
            if (!section->buildSomeMore(BUILD_PAGES_PER_CHUNK)) {
              if (handleBuildFailure("foreground build", section->buildError())) return;
              paintFaultCard();
              return;
            }
          }
          buildPopupPending = false;
        }
      }
    } else {
      LOG_DBG("ERS", "Cache found, skipping build...");
    }

    if (pendingPageJump.has_value()) {
      section->currentPage = *pendingPageJump;
      pendingPageJump.reset();
    } else {
      section->currentPage = nextPageNumber;
      if (section->currentPage < 0) section->currentPage = 0;
    }

    if (offsetJump.has_value()) {
      if (const auto offsetPage = section->getPageForVisibleTextOffset(*offsetJump)) {
        section->currentPage = *offsetPage;
        legacyProgressPending = false;
        clearDeferredReposition();
      }
    }
    if (legacyProgressPending) {
      loadProtectionError = "txt progress migration failed";
      handleLoadFailure();
      return;
    }
    if (explicitOffsetJump) {
      clearDeferredReposition();
    }
    pendingOffsetJump.reset();

    if (!pendingAnchor.empty()) {
      const auto page = section->findAnchor(pendingAnchor);
      if (page) {
        section->currentPage = *page;
        LOG_DBG("ERS", "Resolved anchor '%s' to page %d", pendingAnchor.c_str(), *page);
      }
      pendingAnchor.clear();
    }

    if (pendingPercentJump && section->pageCount > 0) {
      int newPage = static_cast<int>(pendingSpineProgress * static_cast<float>(section->pageCount));
      if (newPage >= section->pageCount) newPage = section->pageCount - 1;
      section->currentPage = newPage;
      pendingPercentJump = false;
    }
    if (stylesDisabledForSession_) {
      LOG_INF("ERS", "Basic layout ready: spine=%d page=%d (free=%u, min=%u, maxAlloc=%u)", currentSpineIndex,
              section->currentPage, static_cast<unsigned>(ESP.getFreeHeap()),
              static_cast<unsigned>(ESP.getMinFreeHeap()), static_cast<unsigned>(ESP.getMaxAllocHeap()));
    }
  }

  if (section->isPartial() && section->currentPage >= static_cast<int>(section->pageCount)) {
    status_card::showWait(renderer, tr(STR_INDEXING), nullptr, nullptr, -1, false, millis());
    pagesUntilFullRefresh = 1;
  }
  while (section->isPartial() && section->currentPage >= static_cast<int>(section->pageCount)) {
    if (!section->isBuilding()) prepareChapterBuild();
    if (!section->isBuilding() && !section->startBuild(renderSpec)) {
      if (handleBuildFailure("partial start", section->buildError())) return;
      paintFaultCard();
      return;
    }
    while (!section->isBuildComplete() && section->currentPage >= static_cast<int>(section->pageCount)) {
      if (!section->buildSomeMore(BUILD_PAGES_PER_CHUNK)) {
        if (handleBuildFailure("extension build", section->buildError())) return;
        paintFaultCard();
        return;
      }
    }
  }
  if (section->isBuilding()) {
    while (!section->isBuildComplete() && section->currentPage >= static_cast<int>(section->pageCount)) {
      if (!section->buildSomeMore(BUILD_PAGES_PER_CHUNK)) {
        if (handleBuildFailure("extension build", section->buildError())) return;
        paintFaultCard();
        return;
      }
    }
  }

  if (!section->isBuilding() && section->pageCount > 0 &&
      section->currentPage >= static_cast<int>(section->pageCount)) {
    section->currentPage = section->pageCount - 1;
  }

  applyDeferredReposition();

#ifdef BOARD_HAS_PSRAM
  // A deferred reposition can move the spine after the load above; the counts
  // and the section must always describe the same chapter.
  if (jjwxcBook_ && currentSpineIndex != jjwxcCommentSpine_ &&
      currentSpineIndex < epub->getSpineItemsCount()) {
    loadJjwxcCommentCounts();
  }
#endif

  renderer.clearScreen();

  if (section->pageCount == 0) {
    LOG_DBG("ERS", "No pages to render");
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_EMPTY_CHAPTER), true, EpdFontFamily::BOLD);
    renderStatusBar();
    renderer.displayBuffer();
    pageBufferStale = false;
    automaticPageTurnActive = false;
    showPendingSyncSaveError();
    return;
  }

  if (section->currentPage < 0 || section->currentPage >= section->pageCount) {
    LOG_DBG("ERS", "Page out of bounds: %d (max %d)", section->currentPage, section->pageCount);
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_OUT_OF_BOUNDS), true, EpdFontFamily::BOLD);
    renderStatusBar();
    renderer.displayBuffer();
    pageBufferStale = false;
    automaticPageTurnActive = false;
    showPendingSyncSaveError();
    return;
  }

  updateBookmarkFlag();

  // Serialize SD access in this render path against the main task's SD writes
  // (progress, bookmarks, background build) so they cannot interleave mid-FAT-op.
#if FREEINK_DEVICE_EEGO_A4 && !defined(SIMULATOR)
  HalStorage::StorageLock storageLock;
#endif

  {
    auto p = section->loadPage(section->currentPage);
    if (!p) {
      LOG_ERR("ERS", "Failed to load page from SD - clearing section cache");
      automaticPageTurnActive = false;
      const bool giveUp = ++pageLoadRetryCount > MAX_PAGE_LOAD_RETRIES;
      section->abandonBuild();
      section->clearCache();
      section.reset();
      if (giveUp) {
        LOG_ERR("ERS", "Page load retry limit reached, aborting");
        pageLoadRetryCount = 0;
        renderer.clearScreen();
        renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_PAGE_LOAD_ERROR), true, EpdFontFamily::BOLD);
        renderer.displayBuffer();
        showPendingSyncSaveError();
        return;
      }
      requestUpdate();
      showPendingSyncSaveError();
      return;
    }
    pageLoadRetryCount = 0;

    currentPageVisibleOffset = p->visibleTextOffset;
    renderedSpineIndex_ = currentSpineIndex;
    currentPageFootnotes = std::move(p->footnotes);
    currentPageLinks = std::move(p->links);
    currentPageLinkMarginLeft = orientedMarginLeft;
    currentPageLinkMarginTop = orientedMarginTop;

    // The overlay and non-tiled grayscale renderer share the renderer's single
    // stored-BW slot. Release the old page snapshot before renderContents()
    // needs that slot, then snapshot the newly rendered page below.
    discardOverlayPage();

    // renderContents() puts the page back into the framebuffer: a loan taken by an
    // earlier background build step is no longer a reason to distrust it.
    pageBufferStale = false;
    const auto start = millis();
    renderContents(std::move(p), orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft);
    LOG_DBG("ERS", "Rendered page in %dms", millis() - start);
    lastRenderCompleteMs = millis();
    markPageRendered();
    // A page actually reached the glass: the reader is healthy again, so the
    // next storage fault gets one automatic remount. Resetting this at the top
    // of renderBook instead would make a retry that fails again remount forever.
    faultRecoveryTried_ = false;
  }

  if (currentSpineIndex != lastSavedSpineIndex || section->currentPage != lastSavedPage ||
      section->pageCount != lastSavedPageCount) {
    if (saveProgress(currentSpineIndex, section->currentPage, section->estimatedTotalPages())) {
      lastSavedSpineIndex = currentSpineIndex;
      lastSavedPage = section->currentPage;
      lastSavedPageCount = section->estimatedTotalPages();
    }
  }

  showPendingSyncSaveError();

  if (pendingScreenshot) {
    pendingScreenshot = false;
    ScreenshotUtil::takeScreenshot(renderer);
  }

  if (showBookmarkMessage) {
    // Acknowledgement, not a dialog: a bottom capsule instead of a blocking
    // card in the middle of the page the reader just turned to.
    toast_.show(bookmarkRemoved ? tr(STR_BOOKMARK_REMOVED) : tr(STR_BOOKMARK_ADDED), millis());
  }
  if (showDictionaryMessage) {
    toast_.show(tr(STR_DICT_NO_DICT_SET), millis());
  }
  // Every acknowledgement raised by this pass (or by a handler just before it)
  // leaves through the one capsule.
  if (!toast_.text().empty()) toast_.paint(renderer, SMALL_FONT_ID, 24);

  // Toolbar menu: overlay the toolbar / panel on top of the freshly rendered page.
  if (overlay != Overlay::None && usesToolbarMenu()) {
    // The page just re-rendered under the overlay: refresh the snapshot that
    // backs panel->toolbar restores (any previous copy is stale).
    overlayPageStored = renderer.storeBwBuffer();
    renderOverlay();
    // An open option picker rides on top of the freshly drawn panel.
    if (overlayPopup.isActive()) overlayPopup.render(renderer);
    // FAST, same as openOverlay: HALF's inverting pass flashes the sheet
    // (white, in night mode) on every repaint under an open panel. Any AA
    // residue a FAST differential leaves under the chrome has not shown in
    // practice; restore a HALF cleanup here if text ever visibly ghosts
    // through the sheet (see #2190 for the mechanism).
    pushOverlayRefresh();
  }
}

void EpubReaderActivity::onEndOfBookRendered() {
  automaticPageTurnActive = false;
  if (pendingSyncSaveError) {
    pendingSyncSaveError = false;
    status_card::showMessage(renderer, tr(STR_SAVE_PROGRESS_FAILED), nullptr);
  } else if (pendingSyncLaunchError) {
    pendingSyncLaunchError = false;
    status_card::showMessage(renderer, tr(STR_SYNC_FAILED_MSG), nullptr);
  }
}

bool EpubReaderActivity::applyDeferredReposition() {
  if ((!cachedVisibleTextOffset.has_value() && cachedChapterTotalPageCount == 0) || !section || section->isBuilding()) {
    return false;
  }
  bool changed = false;
  if (currentSpineIndex == cachedSpineIndex) {
    int newPage = section->currentPage;
    bool mappedOffset = false;
    if (cachedVisibleTextOffset.has_value()) {
      if (const auto offsetPage = section->getPageForVisibleTextOffset(*cachedVisibleTextOffset)) {
        newPage = *offsetPage;
        mappedOffset = true;
      } else {
        // The rebuilt section has not laid this offset out yet (the build is
        // incremental). Keep the request and retry on a later tick: falling back
        // to a proportional estimate here used currentPage == 0, which is exactly
        // why changing the font size jumped back to the top of the chapter.
        return false;
      }
    }
    if (!mappedOffset && cachedChapterTotalPageCount > 0 && section->pageCount != cachedChapterTotalPageCount) {
      const float progress = static_cast<float>(section->currentPage) / static_cast<float>(cachedChapterTotalPageCount);
      newPage = static_cast<int>(progress * static_cast<float>(section->pageCount));
    }
    if (newPage < 0) newPage = 0;
    if (section->pageCount > 0 && newPage >= static_cast<int>(section->pageCount)) {
      newPage = section->pageCount - 1;
    }
#if FREEINK_DEVICE_EEGO_A4
    // Suppress A4's duplicate grayscale flash when the deferred reposition
    // resolves to the page already on screen.
    if (mappedOffset && currentPageVisibleOffset.has_value()) {
      if (const auto newPageOffset = section->getVisibleTextOffsetForPage(static_cast<uint16_t>(newPage));
          newPageOffset == currentPageVisibleOffset) {
        cachedChapterTotalPageCount = 0;  // consumed; don't read cached progress again
        cachedVisibleTextOffset.reset();
        return false;
      }
    }
#endif
    if (newPage != section->currentPage) {
      section->currentPage = newPage;
      changed = true;
    }
  }
  clearDeferredReposition();
  return changed;
}

void EpubReaderActivity::clearDeferredReposition() {
  cachedChapterTotalPageCount = 0;
  cachedVisibleTextOffset.reset();
}

bool EpubReaderActivity::saveProgress(int spineIndex, int currentPage, int pageCount) {
  if (legacyProgressPending) return false;
  int progressPercent = 0;
  if (epub->getBookSize() > 0 && pageCount > 0) {
    const float chapterProgress = static_cast<float>(currentPage + 1) / static_cast<float>(pageCount);
    progressPercent =
        clampPercent(static_cast<int>(epub->calculateProgress(spineIndex, chapterProgress) * 100.0f + 0.5f));
  }

  std::optional<uint32_t> offset;
  if (footnoteDepth > 0 && savedPositions[0].spineIndex == spineIndex && savedPositions[0].pageNumber == currentPage) {
    offset = savedPositions[0].visibleTextOffset;
  } else if (section && spineIndex == currentSpineIndex && currentPage >= 0 && currentPage < section->pageCount) {
    offset = (currentPage == section->currentPage && currentPageVisibleOffset.has_value())
                 ? currentPageVisibleOffset
                 : section->getVisibleTextOffsetForPage(static_cast<uint16_t>(currentPage));
  }
  uint8_t chapterProgress = getStatsChapterProgressPercent(currentPage, pageCount);
  const std::string chapterTitle = getStatsChapterTitle(*epub, spineIndex, offset, &chapterProgress);
  READING_STATS.updateProgress(static_cast<uint8_t>(progressPercent), progressPercent >= 100, chapterTitle,
                               chapterProgress);
  const bool saved = EpubReaderUtils::saveProgress(*epub, spineIndex, currentPage, pageCount, offset);
#ifdef ENABLE_CHINESE_VERSION
  if (saved && clearInitialProgressAfterSave_ && WeReadStore::clearInitialProgress(wereadBookId_)) {
    clearInitialProgressAfterSave_ = false;
  }
#endif
  return saved;
}

void EpubReaderActivity::rememberCurrentContentOffset() {
  cachedVisibleTextOffset.reset();
  if (section && section->currentPage >= 0 && section->currentPage < section->pageCount) {
    cachedVisibleTextOffset = section->getVisibleTextOffsetForPage(static_cast<uint16_t>(section->currentPage));
  }
}

#if FREEINK_DEVICE_READPICO
bool EpubReaderActivity::pageCacheEligible() const {
  // No !section->isBuilding() here, deliberately. The page cache renders ONE page --
  // the current one or the next -- and Section::loadPage() is written to serve exactly
  // that while a build is in flight: it reads from the in-RAM build LUT, and returns
  // null for a page the build has not laid out yet. The caller already treats that null
  // as a clean skip. Gating the whole feature on the chapter being finished coupled two
  // independent things, and on this board the chapter build routinely does not finish:
  // the CSS parse needs 65,536 B and the device has ~48 KB free while reading, so the
  // build stalls (the log stops at "Page 8 processed" and never reports completion),
  // isBuilding() stays true for the rest of the session, and the cache then never
  // engages at all -- every turn is a full render instead of the cached one.
  return !pageCacheFailed_ && section && renderer.hasFrameBuffer() && !activityManager.isSwitchPending() &&
         overlay == Overlay::None && fontPromptState == FontPromptState::Idle && !renderer.isInverted() &&
         SETTINGS.textAntiAliasing && !SETTINGS.readingBackgroundEnabled && !renderer.supportsStripGrayscale() &&
         renderer.supportsTextOnlyCombinedBase();
}

ReaderPageCacheKey EpubReaderActivity::pageCacheKey(const int page, const int top, const int right, const int bottom,
                                                    const int left) const {
  return {
      .spec = effectiveRenderSpec(renderer.getScreenWidth() - left - right, renderer.getScreenHeight() - top - bottom),
      .sectionGeneration = sectionGeneration_,
      .renderEpoch = renderEpoch_,
      .commentGeneration = commentGeneration_,
      .spine = currentSpineIndex,
      .page = page,
      .top = top,
      .right = right,
      .bottom = bottom,
      .left = left,
      .orientation = SETTINGS.orientation,
      .fakeBold = SETTINGS.fakeBold,
      // A fast turn caches B/W pixels only; keep it a distinct key so switching
      // the setting cannot hand a base-only slot to the anti-aliased path.
      .antiAliasing = SETTINGS.textAntiAliasing != 0 && SETTINGS.fastPageTurn == 0,
      .inverted = renderer.isInverted(),
      .background = SETTINGS.readingBackgroundEnabled != 0,
      .guideLine = SETTINGS.readingGuideLineEnabled != 0,
      .guideStyle = SETTINGS.readingGuideLineStyle,
      .guideOffset = SETTINGS.readingGuideLineOffset};
}

// The forward slot is now built at the end of renderContents itself, so the
// scheduled idle pass would only duplicate work (and the old 10 ms window was
// still missed often). 0 means "never arm the idle pass" in the render loop.
uint32_t EpubReaderActivity::idleRenderDelayMs() const { return 0; }

void EpubReaderActivity::freePageCache() {
  for (int slot = 0; slot < kPageCacheSlots; ++slot) {
    pageCacheBase_[slot].reset();
    pageCacheLsb_[slot].reset();
    pageCacheMsb_[slot].reset();
    pageCacheStash_[slot].reset();
    pageCache_[slot].state = ReaderPageCache::State::Empty;
  }
  clockScratch_.reset();
}

void EpubReaderActivity::renderIdle(const uint32_t generation) {
  const auto cancelled = [&] { return activityManager.idleRenderCancelled(generation); };
  // Every exit below names the condition it took. Without that, "the cache never hits"
  // is indistinguishable from "the build was cancelled", "the layout moved since the
  // last render" and "the next page has images" -- and each of those needs a different
  // fix. The lines are cheap: this hook runs at most once between two renders.
  if (cancelled()) {
    LOG_DBG("ERS", "Page cache: skip, cancelled before start");
    return;
  }
  if (!pageCacheEligible()) {
    // Name every input to pageCacheEligible(), because "not eligible" is ten conditions
    // at once and only one of them is the one that fires. The display-capability pair at
    // the end is the reason this needs saying out loud: on readpico the panel is driven
    // row by row from an LCD_CAM path, so supportsStripGrayscale() and
    // supportsTextOnlyCombinedBase() can legitimately differ from the SSD1677 boards the
    // gate was written against.
    LOG_DBG("ERS",
            "Page cache: skip, not eligible (failed=%d section=%d building=%d fb=%d switch=%d ovl=%d prompt=%d "
            "inv=%d aa=%d bg=%d strip=%d combined=%d)",
            static_cast<int>(pageCacheFailed_), static_cast<int>(section != nullptr),
            static_cast<int>(section != nullptr && section->isBuilding()), static_cast<int>(renderer.hasFrameBuffer()),
            static_cast<int>(activityManager.isSwitchPending()), static_cast<int>(overlay != Overlay::None),
            static_cast<int>(fontPromptState != FontPromptState::Idle), static_cast<int>(renderer.isInverted()),
            static_cast<int>(SETTINGS.textAntiAliasing), static_cast<int>(SETTINGS.readingBackgroundEnabled),
            static_cast<int>(renderer.supportsStripGrayscale()),
            static_cast<int>(renderer.supportsTextOnlyCombinedBase()));
    return;
  }
  const auto& layout = renderedPageKey_;
  // A main-loop reflow/jump may have replaced the section since the last render.
  if (layout != pageCacheKey(section->currentPage, layout.top, layout.right, layout.bottom, layout.left)) {
    LOG_DBG("ERS", "Page cache: skip, layout moved since the last render");
    return;
  }

  // Forward only. Building both directions took ~1.4 s at ~700 ms per slot, so a
  // normal ~1 s turn cancelled the pass before either slot was ready and the cache
  // almost never hit (measured: one hit in dozens of turns). One forward slot fits
  // inside the gap between turns; a backward turn simply renders as before.
  auto forward = layout;
  ++forward.page;
  if (forward.page < static_cast<int>(section->pageCount)) buildPageCacheSlot(0, forward, generation);
}

// Build the page a forward turn lands on, right after the current page was pushed.
// The old idle pass started 10–400 ms later and was cancelled by the next tap in
// most turns (measured: one hit in 36). Cancellation still applies through the
// generation snapshot: input increments it or sets requestedUpdate.
void EpubReaderActivity::prebuildForwardSlot() {
  if (!pageCacheEligible()) return;
  const auto& layout = renderedPageKey_;
  if (layout != pageCacheKey(section->currentPage, layout.top, layout.right, layout.bottom, layout.left)) return;
  auto forward = layout;
  ++forward.page;
  if (forward.page >= static_cast<int>(section->pageCount)) return;
  buildPageCacheSlot(0, forward, activityManager.idleRenderGenerationNow());
}

// Build one page into one slot. Returns true when the slot ends up holding a finished
// page; every other exit leaves it Skipped and logs why. Runs on the render task while
// holding the render lock. Cancellation must be bounded.
bool EpubReaderActivity::buildPageCacheSlot(const int slot, const ReaderPageCacheKey& key, const uint32_t generation) {
  const auto cancelled = [&] { return activityManager.idleRenderCancelled(generation); };
  if (pageCache_[slot].attempted(key)) {
    LOG_DBG("ERS", "Page cache: slot %d skip, page %d already attempted (state=%d)", slot, key.page,
            static_cast<int>(pageCache_[slot].state));
    return false;
  }
  pageCache_[slot].key = key;
  pageCache_[slot].state = ReaderPageCache::State::Skipped;

  auto page = section->loadPage(key.page);
  if (!page) {
    LOG_ERR("ERS", "Page cache: slot %d, page %d failed to load", slot, key.page);
    return false;
  }
  if (cancelled()) {
    LOG_DBG("ERS", "Page cache: slot %d, page %d cancelled after the load", slot, key.page);
    return false;
  }
  if (page->hasImages()) {
    if (slot != 0 || !page->hasImagesNeedingDecode()) return false;
    const size_t bytes = renderer.getBufferSize();
    if (!bytes) return false;
    if (!pageCacheStash_[slot]) {
      if (!memory::psramHasHeadroom(bytes, bytes, 16 * 1024)) return false;
      pageCacheStash_[slot] = memory::makePsramByteBufferUninitializedNoThrow(bytes);
      if (!pageCacheStash_[slot]) return false;  // Optional work must not disable the text cache.
    }
    if (cancelled()) return false;
    auto* live = renderer.getFrameBuffer();
    memcpy(pageCacheStash_[slot].get(), live, bytes);
    const auto mode = renderer.getRenderMode();
    const ScopedCleanup restore{[&] {
      renderer.setRenderMode(mode);
      memcpy(live, pageCacheStash_[slot].get(), bytes);
      ImageBlock::releaseRenderCache();
    }};
    uint32_t idleGeneration = generation;
    const CancelCheck cancellation{&idleGeneration, [](void* context) {
                                     return activityManager.idleRenderCancelled(*static_cast<uint32_t*>(context));
                                   }};
    const auto started = millis();
    GfxRenderer::FrameBufferLoan loan(renderer);
    const bool ready = page->warmImages(renderer, key.left, key.top, cancellation);
    LOG_DBG("ERS", "Image prewarm: page=%d ready=%d cancelled=%d time=%lums", key.page, ready,
            cancellation.isCancelled(), millis() - started);
    return false;  // Only .pxc is warmed; foreground still renders the grayscale image.
  }

  const size_t bytes = renderer.getBufferSize();
  if (bytes == 0) return false;
  if (!pageCacheBase_[slot]) {
    constexpr size_t kContiguousReserve = 16 * 1024;
    // Reserve the slots still to allocate; the forward slot is already charged for slot 1.
    if (memory::psramHasHeadroom(static_cast<size_t>(kPageCacheSlots - slot) * 4 * bytes, bytes, kContiguousReserve)) {
      pageCacheBase_[slot] = memory::makePsramByteBufferUninitializedNoThrow(bytes);
      pageCacheLsb_[slot] = memory::makePsramByteBufferUninitializedNoThrow(bytes);
      pageCacheMsb_[slot] = memory::makePsramByteBufferUninitializedNoThrow(bytes);
      if (!pageCacheStash_[slot]) pageCacheStash_[slot] = memory::makePsramByteBufferUninitializedNoThrow(bytes);
    }
    if (!pageCacheBase_[slot] || !pageCacheLsb_[slot] || !pageCacheMsb_[slot] || !pageCacheStash_[slot]) {
      freePageCache();
      pageCacheFailed_ = true;
      LOG_ERR("ERS", "Page cache off: PSRAM allocation of %u B failed", static_cast<unsigned>(4 * bytes));
      return false;
    }
  }
  if (cancelled()) return false;

  uint8_t* const live = renderer.getFrameBuffer();
  auto* fcm = renderer.getFontCacheManager();
  const auto started = millis();
#ifdef ENABLE_CHINESE_VERSION
  if (fcm) fcm->consumeMissingChineseCodepoint();
#endif
  memcpy(pageCacheStash_[slot].get(), live, bytes);
  struct RestoreFrame {
    GfxRenderer& renderer;
    uint8_t* live;
    const uint8_t* stash;
    size_t bytes;
    GfxRenderer::RenderMode mode;
    ~RestoreFrame() {
      renderer.setRenderMode(mode);
      memcpy(live, stash, bytes);
      if (auto* cache = renderer.getFontCacheManager()) cache->clearCache();
    }
  } restore{renderer, live, pageCacheStash_[slot].get(), bytes, renderer.getRenderMode()};
  if (fcm) {
    fcm->clearCache();
    fcm->resetStats();
  }

  // Load glyphs on demand: a whole-page prewarm cannot be interrupted. Check
  // between elements instead; an individual SD read/glyph render must finish.
  const auto renderPlane = [&](const GfxRenderer::RenderMode mode, uint8_t* target) {
    if (cancelled()) return false;
    renderer.setRenderMode(mode);
    // clearScreen() reaches the HAL on Read Pico; this is scratch only.
    memset(live, mode == GfxRenderer::BW ? 0xFF : 0x00, bytes);
    GfxRenderer::SyntheticBoldScope syntheticBold(renderer, key.fakeBold);
    for (const auto& element : page->elements) {
      if (cancelled()) return false;
      // Cached-page rebuild bypasses Page::render(), so the writing mode has to be
      // pushed onto each line here too — otherwise a cached page renders sideways.
      if (element->getTag() == TAG_PageLine) {
        static_cast<PageLine*>(element.get())
            ->setVertical(key.spec.verticalText != 0, key.spec.viewportWidth,
                          renderer.getLineHeight(key.spec.fontId, key.spec.lineCompression));
      }
      element->render(renderer, key.spec.fontId, key.left, key.top);
    }
    // Match foreground ordering: all text first, then the guide lines, then the
    // JJWXC comment bubbles (the same order renderPageWithGuideLines uses, so a
    // cached page and a freshly rendered one are pixel-identical).
    for (const auto& element : page->elements) {
      if (cancelled()) return false;
      if (!key.guideLine || element->getTag() != TAG_PageLine) continue;
      const auto& line = static_cast<const PageLine&>(*element);
      if (line.getBlock()->isEmpty()) continue;
      const int lineHeight = renderer.getLineHeight(key.spec.fontId, key.spec.lineCompression) +
                             line.getBlock()->getRubyShift(renderer.getFontAscenderSize(key.spec.fontId));
      const int guideY = key.top + line.yPos + lineHeight + key.guideOffset;
      if (readingGuideLine::fitsVertically(key.guideStyle, guideY, key.top, renderer.getScreenHeight() - key.bottom)) {
        readingGuideLine::draw(renderer, key.left, guideY, renderer.getScreenWidth() - key.right - 1, key.guideStyle);
      }
    }
#ifdef BOARD_HAS_PSRAM
    {
      CommentBubble bubbles[kMaxCommentBubbles];
      const int bubbleCount = layoutCommentBubbles(*page, key.spec.fontId, key.top, key.right, key.bottom, key.left,
                                                   bubbles, kMaxCommentBubbles);
      drawCommentBubbleList(bubbles, bubbleCount);
    }
#endif
    if (cancelled()) return false;
    memcpy(target, live, bytes);
    return !cancelled();
  };

  if (!renderPlane(GfxRenderer::BW, pageCacheBase_[slot].get())) return false;
  // A fast turn never pushes the gray planes, so do not render them (~2/3 of the
  // build time). The key's antiAliasing flag keeps these slots apart.
  if (SETTINGS.fastPageTurn == 0) {
    if (!renderPlane(GfxRenderer::GRAYSCALE_LSB, pageCacheLsb_[slot].get()) ||
        !renderPlane(GfxRenderer::GRAYSCALE_MSB, pageCacheMsb_[slot].get()) || cancelled())
      return false;
  } else if (cancelled()) {
    return false;
  }
#ifdef ENABLE_CHINESE_VERSION
  pageCacheMissingCodepoint_[slot] = fcm ? fcm->consumeMissingChineseCodepoint() : 0;
#endif
  pageCache_[slot].state = ReaderPageCache::State::Ready;
  LOG_DBG("ERS", "Page cache: slot %d, page %d ready in %lums", slot, key.page, millis() - started);
  return true;
}
#endif

#ifdef BOARD_HAS_PSRAM
bool EpubReaderActivity::reopenBookAfterExternalChange() {
  if (!epub) return false;

  const int savedSpine = currentSpineIndex;
  int savedPage = nextPageNumber;
  std::optional<uint32_t> savedOffset = cachedVisibleTextOffset;
  if (section) {
    savedPage = section->currentPage;
    if (savedPage >= 0 && savedPage < section->pageCount) {
      savedOffset = section->getVisibleTextOffsetForPage(static_cast<uint16_t>(savedPage));
    }
  }

  section.reset();
  freePageCache();
  discardOverlayPage();
  currentPageLinks.clear();
  currentPageFootnotes.resize(0);
  overlay = Overlay::None;

  if (epub) {
    // The derived chapter text is plaintext and the repackaged EPUB is not; a
    // stale extraction would either mask the new body or fail to parse.
    const std::string cache = epub->getCachePath();
    Storage.removeDir((cache + "/sections").c_str());
    Storage.removeDir((cache + "/html").c_str());
  }
  releaseEmbeddedFont();

  // A repackage can move the artefact (a title change renames the file). The
  // source resolves its own path from its own store; with no component linked
  // this is a no-op and the current path is kept.
  resolveSourceBookPathAfterRepackage(bookPath);

  // A fresh Epub is required: the old object's `decryptor` was opened when the
  // file was still plaintext, so it would keep reading ciphertext as HTML.
  auto loaded = makeUniqueNoThrow<Epub>(bookPath, "/.crosspoint");
  if (!loaded) {
    LOG_ERR("ERS", "OOM: reopening EPUB after update");
    return false;
  }
  if (!loaded->load(/*buildIfMissing=*/true, SETTINGS.embeddedStyle == 0)) {
    LOG_ERR("ERS", "Reopen failed%s%s", loaded->getProtectionError().empty() ? "" : ": ",
            loaded->getProtectionError().c_str());
    return false;
  }
  epub = std::move(loaded);
  ImageBlock::setExtractor(epub.get(), [](void* ctx, const char* src, const char* dest, CancelCheck cancellation) {
    return static_cast<Epub*>(ctx)->extractItemToFile(src, dest, cancellation);
  });
  epub->setupCacheDir();
  loadEmbeddedFontIfPresent();

  currentSpineIndex = savedSpine;
  cachedSpineIndex = savedSpine;
  nextPageNumber = savedPage;
  cachedChapterTotalPageCount = 0;
  cachedVisibleTextOffset = savedOffset;
  pendingOffsetJump = savedOffset;
  pendingPageJump.reset();
  pendingAnchor.clear();
  pendingPercentJump = false;
  // Force the next page render to re-read this chapter's paragraph counts.
  jjwxcCommentSpine_ = -1;
  jjwxcChapterId_ = 0;
  loadJjwxcTocMeta();
  return true;
}
#endif

bool EpubReaderActivity::contentsFilterable() const {
#ifdef BOARD_HAS_PSRAM
  return jjwxcBook_ && epub != nullptr && !jjwxcTocMeta_.empty() &&
         static_cast<size_t>(epub->getTocItemsCount()) <= jjwxcTocMeta_.size();
#else
  return false;
#endif
}

void EpubReaderActivity::rebuildContentsRows() {
  contentsRows_.clear();
  if (!epub) return;
  const int n = epub->getTocItemsCount();
  if (n <= 0) return;
  bool filter = false;
#ifdef BOARD_HAS_PSRAM
  filter = contentsFilterable() && contentsFilter_ != 0;
#endif
  contentsRows_.reserve(static_cast<size_t>(n));
  for (int i = 0; i < n && i < 32000; ++i) {
#ifdef BOARD_HAS_PSRAM
    if (filter) {
      const bool cached =
          jjwxcTocMeta_[static_cast<size_t>(i)].state == static_cast<uint8_t>(booksource::TocState::Cached);
      if ((contentsFilter_ == 1 && !cached) || (contentsFilter_ == 2 && cached)) continue;
    }
#endif
    contentsRows_.push_back(static_cast<int16_t>(i));
  }
}

int EpubReaderActivity::contentsTocForRow(const int row) const {
  if (row < 0 || static_cast<size_t>(row) >= contentsRows_.size()) return -1;
  return contentsRows_[static_cast<size_t>(row)];
}

int EpubReaderActivity::contentsRowForToc(const int toc) const {
  for (size_t i = 0; i < contentsRows_.size(); ++i) {
    if (contentsRows_[i] == toc) return static_cast<int>(i);
  }
  return -1;
}

#ifdef BOARD_HAS_PSRAM
void EpubReaderActivity::openContentsPanel(const int focusTocIndex) {
  pendingContentsFocus_ = focusTocIndex;
  openOverlay(Overlay::Contents);
}
#endif

// First-run page (refreshed UI frame 16): "body text lives in three zones, the
// device only has three keys". It is a real page of its own -- white paper,
// no wash over the body -- and still appears exactly once. Every label comes
// from an existing StrId; the design's heading and its "no confirm key" line
// have no translation key yet, so the page leads with the touch-controls
// caption and the paging sentence instead.
// First-run page: the body is a full-page map, not a list of cards. Two hairlines
// cut the touch area into the same three regions detectTouchPageTurn() uses, and
// each region's action sits in its centre. Everything that is not a region tap
// (long-press selection, pinch, swipe, bubble/link taps) is a line below with an
// icon and a label, so the map stays readable instead of listing every gesture
// in the same visual weight.
void EpubReaderActivity::drawGestureHint() {
  const int w = renderer.getScreenWidth();
  const int h = renderer.getScreenHeight();
  renderer.fillRect(0, 0, w, h, false);

  const int lh10 = renderer.getLineHeight(UI_10_FONT_ID);
  const int lh12 = renderer.getLineHeight(UI_12_FONT_ID);
  const int lh18 = renderer.getLineHeight(NOTOSERIF_18_FONT_ID);
  const int margin = std::max(20, std::min(36, w / 24));
  const int contentW = w - margin * 2;
  const bool landscape = w > h;
  const bool compact = landscape && h < 640;
  const int gap = compact ? 8 : std::max(12, h / 48);

  const bool tapsPage = ReaderUtils::gestureAllowsTap(SETTINGS.pageTurnGesture) ||
                        ReaderUtils::gestureAllowsTap(SETTINGS.previousPageGesture);
  const char* pagingLine = tapsPage ? tr(STR_GESTURE_HINT_PAGING_TAP) : tr(STR_GESTURE_HINT_PAGING_SWIPE);

  // Header: title, the paging sentence, then a rule. The settings shortcut is a
  // small outlined capsule on the title line; tapping it is handled by loop().
  int y = std::max(12, margin / 2);
  renderer.drawText(NOTOSERIF_18_FONT_ID, margin, y, tr(STR_GESTURE_HINT_TITLE), true, EpdFontFamily::BOLD);
  {
    const std::string label = std::string(tr(STR_TOUCH_READER_CONTROLS)) + "  ›";
    const int sw = renderer.getTextWidth(UI_10_FONT_ID, label.c_str()) + 20;
    const int sh = lh10 + 12;
    const int sx = w - margin - sw;
    const int sy = y - 2;
    renderer.drawRoundedRect(sx, sy, sw, sh, 2, sh / 2, true);
    renderer.drawText(UI_10_FONT_ID, sx + 10, sy + (sh - lh10) / 2, label.c_str(), true);
    gestureHintSettingsRect_ = Rect{sx, sy, sw, sh};
  }
  y += lh18 + 4;
  renderer.drawText(UI_10_FONT_ID, margin, y, pagingLine, true);
  y += lh10 + 8;
  renderer.drawLine(margin, y, w - margin, y, 2, true);
  const int headerBottom = y + gap;

  // Bottom block is measured first so the map can take all remaining height.
  const int rowCount = 4;
  const int rowH = compact ? 30 : 36;
  const int rowGap = compact ? 4 : 6;
  const int rowsH = rowCount * rowH + (rowCount - 1) * rowGap;
  const int buttonH = compact ? 46 : 56;
  const int noteH = lh10 + 6;
  const int bottomGap = compact ? 10 : 16;
  const int rowToButtonGap = compact ? 6 : 12;
  const int bottomTotal = rowsH + bottomGap + rowToButtonGap + buttonH + 6 + noteH;
  const int frameTop = headerBottom;
  int frameBottom = h - margin - bottomTotal;
  if (frameBottom - frameTop < 120) frameBottom = frameTop + 120;
  const int frameH = frameBottom - frameTop;

  // The touch map: one hairline border, two vertical hairlines. The middle
  // region is left blank rather than filled so the labels read as one page.
  renderer.drawRect(margin, frameTop, contentW, frameH, 2, true);
  const int third = contentW / 3;
  const int lineTop = frameTop + 10;
  const int lineBottom = frameBottom - 10;
  renderer.drawLine(margin + third, lineTop, margin + third, lineBottom, 1, true);
  renderer.drawLine(margin + third * 2, lineTop, margin + third * 2, lineBottom, 1, true);

  // Small vector arrows/menu marks: no extra bitmap assets per direction.
  enum class Arrow { Left, Right, Up, Down };
  const auto drawArrow = [&](const int cx, const int cy, const Arrow direction, const bool ink) {
    constexpr int kReach = 12;
    constexpr int kHead = 6;
    switch (direction) {
      case Arrow::Left:
        renderer.drawLine(cx + kReach, cy, cx - kReach, cy, 2, ink);
        renderer.drawLine(cx - kReach, cy, cx - kReach + kHead, cy - kHead, 2, ink);
        renderer.drawLine(cx - kReach, cy, cx - kReach + kHead, cy + kHead, 2, ink);
        break;
      case Arrow::Right:
        renderer.drawLine(cx - kReach, cy, cx + kReach, cy, 2, ink);
        renderer.drawLine(cx + kReach, cy, cx + kReach - kHead, cy - kHead, 2, ink);
        renderer.drawLine(cx + kReach, cy, cx + kReach - kHead, cy + kHead, 2, ink);
        break;
      case Arrow::Up:
        renderer.drawLine(cx, cy + kReach, cx, cy - kReach, 2, ink);
        renderer.drawLine(cx, cy - kReach, cx - kHead, cy - kReach + kHead, 2, ink);
        renderer.drawLine(cx, cy - kReach, cx + kHead, cy - kReach + kHead, 2, ink);
        break;
      case Arrow::Down:
        renderer.drawLine(cx, cy - kReach, cx, cy + kReach, 2, ink);
        renderer.drawLine(cx, cy + kReach, cx - kHead, cy + kReach - kHead, 2, ink);
        renderer.drawLine(cx, cy + kReach, cx + kHead, cy + kReach - kHead, 2, ink);
        break;
    }
  };

  const int centerY = frameTop + frameH / 2;
  const int iconY = centerY - 36;
  const auto region = [&](const int index, const char* label, const bool menu) {
    const int cx = margin + third * index + third / 2;
    if (menu) {
      // Three stacked bars in a rounded plate: the same shape the middle zone
      // opens in the reader.
      renderer.drawRoundedRect(cx - 20, iconY - 4, 40, 32, 2, 6, true);
      for (int row = -1; row <= 1; ++row) {
        renderer.drawLine(cx - 12, iconY + 12 + row * 7, cx + 12, iconY + 12 + row * 7, 2, true);
      }
    } else {
      drawArrow(cx, iconY + 12, index == 0 ? Arrow::Left : Arrow::Right, true);
    }
    const std::string text = renderer.truncatedText(UI_12_FONT_ID, label, third - 16);
    const int tw = renderer.getTextWidth(UI_12_FONT_ID, text.c_str(), EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, cx - tw / 2, centerY + 12, text.c_str(), true, EpdFontFamily::BOLD);
  };
  region(0, tr(STR_GESTURE_HINT_PREV), false);
  region(1, tr(STR_GESTURE_HINT_MENU), true);
  region(2, tr(STR_GESTURE_HINT_NEXT), false);

  // Bookmark corner: a miniature of the real ribbon, flush with the map's top
  // right corner, so the corner tap is not hidden among the three regions.
  {
    constexpr int ribbonW = 16;
    constexpr int ribbonH = 28;
    const int rx = margin + contentW - ribbonW - 10;
    const int ry = frameTop + 10;
    renderer.fillRect(rx, ry, ribbonW, ribbonH - 6, true);
    for (int row = ribbonH - 6; row < ribbonH; ++row) {
      const int d = (row - (ribbonH - 6)) * (ribbonW / 2) / 6;
      renderer.fillRect(rx + d, ry + row, ribbonW - d * 2, 1, true);
    }
    const std::string label = renderer.truncatedText(UI_10_FONT_ID, tr(STR_GESTURE_HINT_BOOKMARK), 80);
    const int tw = renderer.getTextWidth(UI_10_FONT_ID, label.c_str());
    renderer.drawText(UI_10_FONT_ID, rx - 8 - tw, ry + (ribbonH - lh10) / 2, label.c_str(), true);
  }

  // Non-region gestures: icon in a fixed gutter, label on one baseline.
  int ry = frameBottom + bottomGap;
  const auto gestureRow = [&](const int index, const char* label) {
    const int y0 = ry + index * (rowH + rowGap);
    const int cx = margin + 14;
    const int cy = y0 + rowH / 2;
    switch (index) {
      case 0:  // long press: a press ring around a fill
        renderer.drawRoundedRect(cx - 12, cy - 12, 24, 24, 1, 12, true);
        renderer.drawRoundedRect(cx - 7, cy - 7, 14, 14, 1, 7, true);
        renderer.fillRect(cx - 3, cy - 3, 6, 6, true);
        break;
      case 1:  // pinch: two arrows facing a centre line
        drawArrow(cx - 10, cy, Arrow::Right, true);
        drawArrow(cx + 10, cy, Arrow::Left, true);
        renderer.drawLine(cx, cy - 8, cx, cy + 8, 2, true);
        break;
      case 2:  // swipe: a horizontal line with both arrow heads
        renderer.drawLine(cx - 12, cy, cx + 12, cy, 2, true);
        renderer.drawLine(cx - 12, cy, cx - 7, cy - 5, 2, true);
        renderer.drawLine(cx - 12, cy, cx - 7, cy + 5, 2, true);
        renderer.drawLine(cx + 12, cy, cx + 7, cy - 5, 2, true);
        renderer.drawLine(cx + 12, cy, cx + 7, cy + 5, 2, true);
        break;
      default:  // comment/link bubble with a small tail
        renderer.drawRoundedRect(cx - 12, cy - 9, 24, 16, 1, 5, true);
        renderer.drawLine(cx - 5, cy + 7, cx - 9, cy + 12, 2, true);
        renderer.drawLine(cx - 9, cy + 12, cx - 2, cy + 8, 2, true);
        renderer.drawLine(cx - 6, cy - 1, cx + 6, cy - 1, 1, true);
        break;
    }
    const std::string text = renderer.truncatedText(UI_12_FONT_ID, label, contentW - 40);
    renderer.drawText(UI_12_FONT_ID, margin + 36, y0 + (rowH - lh12) / 2, text.c_str(), true);
  };
  gestureRow(0, tr(STR_GESTURE_HINT_LONG_PRESS));
  gestureRow(1, tr(STR_GESTURE_HINT_PINCH));
  gestureRow(2, pagingLine);
  gestureRow(3, tr(STR_GESTURE_HINT_POINTS));

  // Start button: the same black pill the reader uses for primary actions.
  const int buttonY = h - margin - noteH - 6 - buttonH;
  gestureHintStartRect_ = Rect{margin, buttonY, contentW, buttonH};
  renderer.fillRoundedRect(margin, buttonY, contentW, buttonH, buttonH / 2, Color::Black);
  {
    const std::string label = renderer.truncatedText(UI_12_FONT_ID, tr(STR_START_READING), contentW - 24);
    const int tw = renderer.getTextWidth(UI_12_FONT_ID, label.c_str(), EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, margin + (contentW - tw) / 2, buttonY + (buttonH - lh12) / 2, label.c_str(),
                      false, EpdFontFamily::BOLD);
  }
  {
    const std::string label = renderer.truncatedText(UI_10_FONT_ID, tr(STR_GESTURE_HINT_DISMISS), contentW);
    const int tw = renderer.getTextWidth(UI_10_FONT_ID, label.c_str());
    renderer.drawText(UI_10_FONT_ID, (w - tw) / 2, h - margin - lh10, label.c_str(), true);
  }
}

void EpubReaderActivity::renderContents(std::unique_ptr<Page> page, const int orientedMarginTop,
                                        const int orientedMarginRight, const int orientedMarginBottom,
                                        const int orientedMarginLeft) {
  // Annotations are per book and tiny (a few hundred bytes): load once per
  // reader instance, on the first page render.
  if (!annotationsLoaded) loadAnnotations();
  const auto t0 = millis();
  // Page turns change the answer; the flag used to be refreshed only when the
  // bookmark file was loaded or toggled, so the status-bar mark (and the new
  // corner glyph) could describe the previous page.
  updateBookmarkFlag();
  // Fresh reader instance before the one-shot hint has been dismissed: show the
  // zone map over this first page.
  if (!SETTINGS.readerGestureHintSeen && !gestureHintVisible) {
    // Timestamp first: the UI task reads both fields, and it must never see
    // visible=true with a zero timestamp (which would defeat the grace period).
    gestureHintShownAt = millis();
    gestureHintVisible = true;
    // Showing it counts as seen. Persisting only on dismissal left the flag at 0
    // whenever the device was powered off or reflashed while the page was up, so
    // the "one-shot" hint returned on the next boot. The write itself is deferred
    // to loop(): this runs on the render task, whose PSRAM stack must not touch
    // internal flash.
    SETTINGS.readerGestureHintSeen = 1;
    hintPersistPending_ = true;
    LOG_INF("ERS", "gesture hint shown (seen flag=0)");
    forcedRefreshPending = true;  // the hint page is a full-screen frame
  }
  const int fontId = SETTINGS.getReaderFontId();
#ifdef BOARD_HAS_PSRAM
  jjwxcActionActive_ = false;
  // Recompute the hit geometry for this page even on a page-cache hit: the cache
  // holds finished pixels, but taps still need the rectangles. The identical
  // layout ran when the slot was built, so the pixels and the rectangles agree.
  commentBubbleCount_ =
      layoutCommentBubbles(*page, fontId, orientedMarginTop, orientedMarginRight, orientedMarginBottom,
                           orientedMarginLeft, commentBubbles_, kMaxCommentBubbles);
#endif
  const auto renderPage = [&] {
    GfxRenderer::SyntheticBoldScope syntheticBold(renderer, SETTINGS.fakeBold);
    // Vertical writing: columns are counted from the right edge of the usable
    // width, so the page must know that width before rendering.
    page->setVertical(SETTINGS.verticalText != 0,
                      renderer.getScreenWidth() - orientedMarginLeft - orientedMarginRight,
                      renderer.getLineHeight(fontId, SETTINGS.getReaderLineCompression()));
    page->render(renderer, fontId, orientedMarginLeft, orientedMarginTop);
  };

  struct PxcSlotGuard {
    ~PxcSlotGuard() { ImageBlock::releaseRenderCache(); }
  } pxcSlotGuard;

  auto* fcm = renderer.getFontCacheManager();
  const bool pageHasImages = page->hasImages();
  // Black & White images: the page is laid out exactly like Display, but the
  // images are drawn as a B/W dither in the base pass, so it turns like a text
  // page (no extra grayscale refresh). Decode/logging above still see the real
  // page; only the grayscale decisions switch on this flag.
  const bool imageGrayscalePage = pageHasImages && SETTINGS.imageRendering != CrossPointSettings::IMAGES_DISPLAY_BW;
  // The images themselves dither in the base pass. Scoped so every return path
  // (cache hit, error) restores the renderer for the next screen.
  struct DitherScope {
    GfxRenderer& renderer;
    ~DitherScope() { renderer.setDitherImagesInBw(false); }
  } ditherScope{renderer};
  renderer.setDitherImagesInBw(pageHasImages && !imageGrayscalePage);
  const bool pageHasImagesNeedingDecode = pageHasImages && page->hasImagesNeedingDecode();
  if (pageHasImagesNeedingDecode) {
    // Lend the fixed framebuffer to the large JPEG/PNG decoder while it streams
    // the cold image into .pxc. Formal rendering happens after the loan ends.
    fcm->clearCache();
    fcm->releaseSdFontCaches();
    {
      GfxRenderer::FrameBufferLoan loan(renderer);
      page->extractImagesNeedingDecode();
      page->cacheImagesNeedingDecode(renderer, orientedMarginLeft, orientedMarginTop);
    }
    ImageBlock::releaseRenderCache();
    renderer.clearScreen();
  }
  if (pageHasImages) {
    LOG_DBG("ERS", "Image predecode=%lums cold=%u", millis() - t0, static_cast<unsigned>(pageHasImagesNeedingDecode));
  }

#ifdef ENABLE_CHINESE_VERSION
  fcm->consumeMissingChineseCodepoint();
#endif
  struct RawFontCacheGuard {
    FontCacheManager* manager = nullptr;
    ~RawFontCacheGuard() {
      if (manager) manager->clearCache();
    }
  } rawFontCacheGuard;
#if FREEINK_DEVICE_READPICO
  const auto key = pageCacheKey(section ? section->currentPage : -1, orientedMarginTop, orientedMarginRight,
                                orientedMarginBottom, orientedMarginLeft);
  // Either slot may hold this page: slot 0 was built for it as a forward turn, slot 1
  // as a backward one. Whichever matched is recorded, because the three plane copies
  // below must read that slot and not assume one of them.
  bool pageCacheHit = false;
  if (pageCacheEligible()) {
    for (int slot = 0; slot < kPageCacheSlots; ++slot) {
      if (pageCache_[slot].ready(key)) {
        pageCacheLiveSlot_ = slot;
        pageCacheHit = true;
        break;
      }
    }
  }
  ++renderEpoch_;
  renderedPageKey_ = key;
  renderedPageKey_.renderEpoch = renderEpoch_;
#else
  [[maybe_unused]] constexpr bool pageCacheHit = false;
#endif
  std::optional<FontCacheManager::PrewarmScope> prewarmScope;
  // A hit copies finished pixels; it does not need reader glyphs or a scan pass.
  if (!pageCacheHit && fcm->needsPrewarmScan(fontId)) {
    // Font prewarm reads glyph/kern data from SD, or from internal flash for a
    // flash-cached .cpfont. Internal-flash reads disable the caches, which must
    // never overlap a panel scan, and the prewarm's rasterisation would also
    // widen ISR latency. Join the previous scan first; this runs once per font
    // switch, so it does not cost the ordinary page turn its overlap.
    renderer.waitRefreshComplete();
    prewarmScope.emplace(*fcm);
    // Scan pass records the page text only (status bar glyphs are flash-resident
    // UI fonts and would otherwise shadow the reader font in the prewarm).
    renderPage();
    prewarmScope->endScanAndPrewarm();
  } else if (!pageCacheHit) {
    fcm->clearCache();
    fcm->resetStats();
    rawFontCacheGuard.manager = fcm;
  }
  const auto tPrewarm = millis();

  const bool manualRefreshPending = forcedRefreshPending;
  forcedRefreshPending = false;
  const bool cleanImageBasePending = manualRefreshPending || pagesUntilFullRefresh <= 1;
  // Night mode renders crisp B/W; the SDK disables every grayscale display path.
  const bool grayscaleEnabled = !renderer.isInverted();
  // Fast page turn: B/W only, pushed with the single-phase DU waveform. Text pages
  // skip the two gray-plane passes and the AA waveform; image pages keep their own
  // grayscale path.
  const bool fastPageTurn = SETTINGS.fastPageTurn != 0 && !imageGrayscalePage;
  // Fast turn is the one reader path that remains 1-bit. Restore its old 25%
  // weight (the owner preferred it to the 50% UI threshold); normal pages use
  // 16-level AA and never read these thresholds.
  GfxRenderer::setBwGlyphThreshold(fastPageTurn ? 1 : 2);
  GfxRenderer::setBwGlyphThreshold4(fastPageTurn ? 7 : 10);
  // Fast turn (B/W, no gray planes) is the only reader page that keeps the DU
  // profile: 150 ms of panel time instead of 360 ms (GL16), and ~40% less drive.
  // The latch that banned DU was the double frame start, fixed in this tree; the
  // remaining residue is the faint left-edge shadow the owner accepted on
  // 2026-10-30. Any other screen still promotes FAST to GL16.
  GfxRenderer::setExperimentalReaderDu(fastPageTurn);
  // Fast turn used to cap the cadence at 5 pages because DU drives less charge
  // than GL16. On hardware the residue at 9-10 pages was faint and acceptable,
  // and the owner asked for one control instead of two, so the profile's reader
  // cadence (Display -> Refresh frequency: 1/15/30/off) governs fast turn too.
  // Do not add a fast-turn-only cap back: it made the setting silently lie.
  // Modal chrome (action chips, annotation card, footnote card) is painted as
  // plain BW. On a 16-level page a white plate only writes the base plane, so a
  // card drawn over grayscale text came out as a black slab with invisible text.
  const bool hasModalChrome = selectionMenuActive || annotationCardActive || footnoteCardActive;
  // A Black & White image page is presented as a plain B/W frame: its images are
  // dithered in that pass, so a gray pass would drive the panel a second time and
  // repaint them as gray. Text on such a page keeps the B/W weight, not AA.
  const bool imageBwPage = pageHasImages && !imageGrayscalePage;
  const bool needsTextGrayscale =
      !hasModalChrome && grayscaleEnabled && SETTINGS.textAntiAliasing && !fastPageTurn && !imageBwPage;
  // The 16-level path needs a 4-bit glyph cache. Embedded fonts and the system
  // pack both load 4-bit on a 16-level panel, but readerFaceIsFourBit() only
  // knows about SD families. Resolve the live reader id instead of guessing.
  bool readerFaceFourBit = false;
  if (embeddedFontId_ != 0) {
    readerFaceFourBit = embeddedFontFourBit_;
  } else {
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
    const int readerId = SETTINGS.getReaderFontId();
    if (system_font_pack::ready() && system_font_pack::ownsFontId(readerId)) {
      readerFaceFourBit = system_font_pack::faceIsFourBit();
    } else
#endif
    {
      readerFaceFourBit = sdFontSystem.readerFaceIsFourBit();
    }
  }
  // Images write the BW buffer directly; keep them, backgrounds and faux bold on the existing path.
  // Synthetic bold no longer rules 16-level text out: the glyph renderer applies
  // the bold offset to the same 4-bit coverage the 16-level path consumes, so a
  // reader no longer has to choose between bold and 16 gray levels.
  // Images write their pixels into the 2-bit planes too, so a page with images
  // never goes through the 16-level text commit; the B/W dither is a 1-bit
  // operation by definition.
  const bool use16LevelText = needsTextGrayscale && !pageHasImages && renderer.getGrayscaleLevels() == 16 &&
                              readerFaceFourBit && !SETTINGS.readingBackgroundEnabled;
  if (!loggedReaderFaceMode_) {
    // One line per reader session: proves which coverage depth was actually
    // loaded and whether the 16-level branch is live on this device.
    LOG_INF("ERS", "reader face %s; 16-level text %s", readerFaceFourBit ? "4-bit" : "2-bit",
            use16LevelText ? "ON" : "off");
    loggedReaderFaceMode_ = true;
  }
#if FREEINK_DEVICE_EEGO_A4
  // A4 single-refresh design: displayGrayBuffer() replaces the B/W base on the
  // panel, so whatever the gray pass draws IS the final frame. With text AA
  // off, the gray pass would render only the page's images (see
  // renderGrayscalePass) and wipe the text the base frame just showed —
  // reported as "image pages show only the image, no text". When there is no
  // AA to render, skip the grayscale pipeline entirely: image pages fall back
  // to the plain B/W frame, which keeps text and image together.
  const bool needsAnyGrayscale = grayscaleEnabled && SETTINGS.textAntiAliasing;
#else
  // needsTextGrayscale already excludes fast page turns; images keep their own path.
  const bool needsAnyGrayscale = grayscaleEnabled && (needsTextGrayscale || imageGrayscalePage);
#endif
  const bool absoluteImageGrayscale = grayscaleEnabled && imageGrayscalePage && !gpio.deviceIsX3() &&
                                      display.getController() == HalDisplay::Controller::UC8279 &&
                                      renderer.grayscaleCapabilities(HalDisplay::GrayscaleMode::Absolute).supported();
  const auto grayscale = renderer.grayscaleCapabilities(absoluteImageGrayscale ? HalDisplay::GrayscaleMode::Absolute
                                                                               : HalDisplay::GrayscaleMode::Overlay);
  const bool tiledGrayscale = needsAnyGrayscale && grayscale.stripUploads;
  // Combined text AA: defer the B/W base activation so
  // the gray planes join it in a single waveform. Displaying the base
  // separately makes the gray pass re-drive the whole text body — a visible
  // flash on every AA page.
  const bool combinedGrayscaleBase =
#if FREEINK_DEVICE_READPICO
      // Read Pico has no strip uploads (whole-plane grayscale) but its panel CAN join
      // the base and the grey planes into a single waveform, so it must not be gated
      // behind tiledGrayscale. This is what removes the extra full panel refresh per
      // anti-aliased page: the base is stashed and displayGrayBuffer() presents both.
      //
      // Image pages are included here, unlike the shared branch below. Its
      // !pageHasImages exists because a strip-upload driver has to re-send the
      // affected strip to build the base; this whole-plane path stashes the entire
      // framebuffer, illustration and all, so displayGrayBuffer() composes the page
      // from it either way and the panel is still driven exactly once.
      needsAnyGrayscale && !SETTINGS.readingBackgroundEnabled && renderer.supportsTextOnlyCombinedBase();
#else
      tiledGrayscale && !imageGrayscalePage && !SETTINGS.readingBackgroundEnabled && renderer.supportsTextOnlyCombinedBase();
#endif
#if FREEINK_DEVICE_EEGO_A4
  const bool overlapRefresh =
      tiledGrayscale && renderer.supportsAsyncRefresh() && !imageGrayscalePage && !needsTextGrayscale;
#elif FREEINK_DEVICE_READPICO
  // Read Pico 没有 strip upload（tiledGrayscale 为假），但 epdiy 驱动在
  // displayStart() 返回前就把帧缓冲拷进自己的 4bpp 差分缓冲，扫描期间宿主可以
  // 立刻重画。所以普通翻页都能把 ~415ms 的扫描与下一页的排版重叠起来。
  // / Read Pico has no strip uploads (tiledGrayscale is false), but the epdiy
  // driver copies the frame into its own 4 bpp difference buffer before
  // displayStart() returns, so the host may redraw while the panel scans. Every
  // plain page turn therefore overlaps the ~415 ms scan with the next layout.
  const bool overlapRefresh = renderer.supportsAsyncRefresh() && !imageGrayscalePage;
#else
  const bool overlapRefresh = tiledGrayscale && renderer.supportsAsyncRefresh() && !imageGrayscalePage;
#endif
  const auto drawGuideLines = [&] {
    if (!SETTINGS.readingGuideLineEnabled) return;
    const int x1 = orientedMarginLeft;
    const int x2 = renderer.getScreenWidth() - orientedMarginRight - 1;
    const int contentBottom = renderer.getScreenHeight() - orientedMarginBottom;
    const int baseLineHeight = renderer.getLineHeight(fontId, SETTINGS.getReaderLineCompression());
    const int ascender = renderer.getFontAscenderSize(fontId);
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& line = static_cast<const PageLine&>(*element);
      if (line.getBlock()->isEmpty()) continue;
      const int lineHeight = baseLineHeight + line.getBlock()->getRubyShift(ascender);
      const int guideY = orientedMarginTop + line.yPos + lineHeight + SETTINGS.readingGuideLineOffset;
      if (readingGuideLine::fitsVertically(SETTINGS.readingGuideLineStyle, guideY, orientedMarginTop, contentBottom)) {
        readingGuideLine::draw(renderer, x1, guideY, x2, SETTINGS.readingGuideLineStyle);
      }
    }
  };
  const auto renderPageWithGuideLines = [&] {
    renderPage();
    drawGuideLines();
#ifdef BOARD_HAS_PSRAM
    // After the text and its guide lines: the bubble sits on top of both. This
    // runs in every pass (base, LSB, MSB, 16-level) so the bubble reaches the
    // framebuffer that pass will push.
    drawCommentBubbles();
    // Same rule for the placeholder action: it must reach every pass too.
    drawJjwxcPlaceholderAction(fontId, orientedMarginBottom);
    drawJjwxcMoreChapters(orientedMarginBottom);
#endif
    // Footnote card rides the same rule as the bubbles: it must reach whichever
    // framebuffer the pass will push (base, LSB, MSB, 16-level).
    if (footnoteCardActive) drawFootnoteCard();
    // Annotations ride the same pass: underline + note bubble land in whichever
    // framebuffer this pass pushes (base, LSB, MSB, 16-level).
    if (!annotations_.empty()) drawAnnotations(*page, fontId, orientedMarginLeft, orientedMarginTop);
    if (selectionActive) drawSelection(*page, fontId, orientedMarginLeft, orientedMarginTop);
    if (selectionMenuActive) drawSelectionMenu();
    // The card was never called from any render path, which is why tapping a
    // bubble inverted the word but showed no popup at all.
    if (annotationCardActive) drawAnnotationCard();
    if (fontStepHintPointSize != 0 && static_cast<int32_t>(millis() - fontStepHintUntilMs) < 0) {
      // White plate + black frame + black text: a bare label collided with the
      // first line of body text at some densities.
      char label[24];
      snprintf(label, sizeof(label), "%u pt", static_cast<unsigned>(fontStepHintPointSize));
      constexpr int kPadX = 18;
      constexpr int kPadY = 8;
      const int textW = renderer.getTextAdvanceX(fontId, label, EpdFontFamily::BOLD);
      const int hintW = textW + kPadX * 2;
      const int hintH = renderer.getLineHeight(fontId) + kPadY * 2;
      const int hintX = std::max<int>(orientedMarginLeft, (renderer.getScreenWidth() - hintW) / 2);
      const int hintY = std::max(2, orientedMarginTop - hintH - 2);
      renderer.fillRect(hintX, hintY, hintW, hintH, false);
      renderer.drawRect(hintX, hintY, hintW, hintH, 2, true);
      renderer.drawText(fontId, hintX + kPadX, hintY + kPadY, label, true, EpdFontFamily::BOLD);
    }
  };
  auto renderGrayscalePass = [&]() {
    if (absoluteImageGrayscale || needsTextGrayscale) {
      renderPageWithGuideLines();
    } else {
      page->renderImages(renderer, fontId, orientedMarginLeft, orientedMarginTop);
    }
    if (absoluteImageGrayscale) renderStatusBar();
#if FREEINK_DEVICE_EEGO_A4
    // A4: include the status bar in the gray pass so the final anti-aliased
    // frame keeps the bottom UI. Without this the gray pass only re-renders
    // the body and wipes the status bar that the earlier BW frame drew.
    // (Other devices keep the upstream gray-pass contents.)
    renderStatusBar();
#endif
  };

  unsigned long cacheBaseMs = 0;
  // A 16-level page clears the frame in beginGrayscale16() and renders the whole
  // page again; the base pass below would be discarded, so skip it. The cost is
  // that the missing-codepoint prompt is detected one page later.
  // / 16 级会清屏后整页重渲，下面这遍会被丢弃，跳过。代价是缺字提示延后一页。
  if (!use16LevelText) {
    if (SETTINGS.readingBackgroundEnabled && !readingBackground::load(renderer)) renderer.clearScreen();
#if FREEINK_DEVICE_READPICO
    if (pageCacheHit) {
      const auto tBase = millis();
      // The cache is the finished page, cleared margins and all, so no clearScreen
      // is needed on this path.
      memcpy(renderer.getFrameBuffer(), pageCacheBase_[pageCacheLiveSlot_].get(), renderer.getBufferSize());
      cacheBaseMs = millis() - tBase;
#ifdef BOARD_HAS_PSRAM
      // The cached pixels are the text page; the action button is chrome and is
      // intentionally not part of the cache, so paint it on this path too.
      drawJjwxcPlaceholderAction(fontId, orientedMarginBottom);
      drawJjwxcMoreChapters(orientedMarginBottom);
#endif
    } else
#endif
    {
      renderPageWithGuideLines();
    }
#ifdef ENABLE_CHINESE_VERSION
#if defined(CROSSPOINT_SYSTEM_FONT_PACK) && defined(BOARD_HAS_PSRAM)
    uint32_t missingCodepoints[4] = {};
    uint8_t missingCount = 0;
    if (pageCacheHit) {
      missingCodepoints[0] = pageCacheMissingCodepoint_[pageCacheLiveSlot_];
      missingCount = missingCodepoints[0] != 0 ? 1 : 0;
    } else {
      missingCount = fcm->consumeMissingCodepoints(missingCodepoints, 4);
    }
    if (missingCount != 0 && !FontExtrasActivity::wasPromptShownThisBoot()) {
      uint32_t expected = 0;
      pendingMissingChineseCodepoint_.compare_exchange_strong(expected, missingCodepoints[0],
                                                              std::memory_order_relaxed);
    }
#else
#if FREEINK_DEVICE_READPICO
    const uint32_t missingCodepoint =
        pageCacheHit ? pageCacheMissingCodepoint_[pageCacheLiveSlot_] : fcm->consumeMissingChineseCodepoint();
#else
    const uint32_t missingCodepoint = fcm->consumeMissingChineseCodepoint();
#endif
    if (missingCodepoint != 0 && !FontDownloadActivity::wasChineseFontPromptShownThisBoot()) {
      uint32_t expected = 0;
      pendingMissingChineseCodepoint_.compare_exchange_strong(expected, missingCodepoint, std::memory_order_relaxed);
    }
#endif
#endif
    renderStatusBar();
    drawBookmarkCorner(orientedMarginTop, orientedMarginRight);
    if (gestureHintVisible) drawGestureHint();
  }
  const auto tBwRender = millis();

  // 水波纹翻页只对顺序文字页生效：图片页、绝对灰阶图片页与清屏周期保持现有路径。
  // 请求交给显示层后由下一次推帧消费一次（pushFrame 内部还有 mode==Full 的第二道
  // 闸门），这里消费后立即清零，重排/换字体等非顺序渲染不会误触发动画。
  // / Water-ripple turns are for sequential text pages only: image pages, absolute
  // grayscale image pages and due cleans keep the existing path. The display layer
  // consumes the request on its next frame push (pushFrame gates on mode==Full as a
  // second check); clearing it here keeps reflows and font changes unanimated.
  const bool waterTurnOk = waterTurnDirection != 0 && !absoluteImageGrayscale && !imageGrayscalePage &&
                           !cleanImageBasePending;
  renderer.setPageTurnDirection(waterTurnOk ? waterTurnDirection : 0);
  waterTurnDirection = 0;

  if (absoluteImageGrayscale) {
    const auto baseMode = cleanImageBasePending ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH;
    if (!renderer.displayGrayscaleBase(HalDisplay::GrayscaleMode::Absolute, baseMode)) {
      LOG_ERR("ERS", "Could not start absolute image page; displaying B/W");
      ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
      return;
    }
    LOG_DBG("ERS", "UC8279 image page: absolute quality waveform");
    pagesUntilFullRefresh = 1;
  } else if (use16LevelText) {
    // 16 级文字：下面那一趟 commitGrayscale16() 自己把整帧推给面板，所以这里**不**推底图。
    // 多推一次会变成两次面板驱动（更闪、更慢），而 16 级用的本身就是整屏波形，残影照清。
    // / 16-level text: the single commitGrayscale16() below drives the panel with the whole
    // frame, so the base is deliberately NOT pushed here. Pushing it would drive the panel
    // twice (more flash, more time), and the 16-level waveform is a full-screen one anyway,
    // so ghosting is still cleared.
  } else if (combinedGrayscaleBase) {
    ReaderUtils::displayBaseWithRefreshCycle(renderer, pagesUntilFullRefresh, manualRefreshPending);
  } else if (imageGrayscalePage) {
    // Image pages use one base refresh before the grayscale pass. FAST leaves
    // the panel receptive to the gray waveform; pending cleanup still honors
    // the scheduled/manual HALF refresh.
    if (renderer.supportsContinuousImageReading()) {
      renderer.displayBuffer(ReaderUtils::consumeRefreshMode(pagesUntilFullRefresh),
                             DisplayRefreshContext::ImageReading);
    } else {
      renderer.displayBuffer(cleanImageBasePending ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH,
                             DisplayRefreshContext::ImageReading);
      pagesUntilFullRefresh = 1;
    }
  } else {
#if FREEINK_DEVICE_EEGO_A4
    if (needsTextGrayscale) {
      const auto mode = ReaderUtils::consumeRefreshMode(pagesUntilFullRefresh);
      if (mode == HalDisplay::HALF_REFRESH) renderer.displayGrayscaleBase(mode);
    } else {
      ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh, overlapRefresh);
    }
#else
    ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh, overlapRefresh);
#endif
  }
  const auto tDisplay = millis();

  if (use16LevelText) {
    // Consume the same refresh cadence as every other path: a due (or manual)
    // clean goes out as GC16, ordinary pages as GL16. The old code reset the
    // counter to 1 after every page, so periodic and manual cleans never ran.
    const auto grayMode = ReaderUtils::consumeRefreshMode(pagesUntilFullRefresh);
    const bool clean = grayMode == HalDisplay::FULL_REFRESH;
    // Native begin clears the frame, so render the complete page again.
    if (renderer.beginGrayscale16()) {
      renderPageWithGuideLines();
      renderStatusBar();
      drawBookmarkCorner(orientedMarginTop, orientedMarginRight);
      if (gestureHintVisible) drawGestureHint();
      if (activityManager.isSwitchPending()) {
        renderer.cancelGrayscale16();
        return;
      }
      if (renderer.commitGrayscale16(clean)) {
        const auto tEnd = millis();
        LOG_DBG("ERS", "Page render: 16-level text total=%lums clean=%d", tEnd - t0, clean ? 1 : 0);
        // consumeRefreshMode() already advanced/reset the cadence.
        return;
      }
      LOG_ERR("ERS", "16-level text commit failed; displaying B/W");
    } else {
      LOG_ERR("ERS", "Could not start the 16-level text pass; displaying B/W");
    }
    renderer.cancelGrayscale16();
    renderer.setRenderMode(GfxRenderer::BW);
    renderer.clearScreen();
    renderPageWithGuideLines();
    renderStatusBar();
    renderer.displayBuffer(HalDisplay::FULL_REFRESH);
    pagesUntilFullRefresh = 1;
    return;
  } else if (tiledGrayscale) {
    constexpr int STRIP_ROWS = 80;
    const int gh = renderer.getDisplayHeight();
    const int gwBytes = renderer.getDisplayWidthBytes();
    const size_t planeBytes = static_cast<size_t>(gwBytes) * gh;
    const auto abandonGrayscale = [&] {
      renderer.setRenderMode(GfxRenderer::BW);
      if (combinedGrayscaleBase)
        renderer.cancelGrayscale();
      else
        renderer.cleanupGrayscaleWithFrameBuffer();
    };

    auto renderPlaneToBuffer = [&](const bool lsbPlane, uint8_t* buf) {
      renderer.setRenderMode(lsbPlane ? GfxRenderer::GRAYSCALE_LSB : GfxRenderer::GRAYSCALE_MSB);
      for (int y = 0; y < gh; y += STRIP_ROWS) {
        const int rows = (gh - y < STRIP_ROWS) ? (gh - y) : STRIP_ROWS;
        renderer.beginStripTarget(buf + static_cast<size_t>(y) * gwBytes, y, rows);
        renderer.clearScreen(0x00);
        renderGrayscalePass();
        renderer.endStripTarget();
      }
    };

    constexpr size_t PLANE_BUF_HEADROOM = 60000;
    constexpr size_t PLANE_BUF_MAX_ALLOC_RESERVE = 16 * 1024;
    const auto planeBufFits = [planeBytes] {
      return memory::hasAllocationHeadroom(ESP.getFreeHeap(), ESP.getMaxAllocHeap(), planeBytes, planeBytes,
                                           PLANE_BUF_HEADROOM, PLANE_BUF_MAX_ALLOC_RESERVE);
    };
    const auto allocatePlane = [&] {
      if (planeBufFits()) {
        auto buffer = memory::makeInternalByteBufferNoThrow(planeBytes);
        if (buffer) return buffer;
      }
      if (memory::psramHasHeadroom(planeBytes, planeBytes, PLANE_BUF_MAX_ALLOC_RESERVE)) {
        auto buffer = memory::makePsramByteBufferNoThrow(planeBytes);
        if (buffer) return buffer;
      }
      return memory::ByteBuffer{};
    };
    auto lsbPlaneBuf = overlapRefresh ? allocatePlane() : memory::ByteBuffer{};
    auto msbPlaneBuf = lsbPlaneBuf ? allocatePlane() : memory::ByteBuffer{};

    if (lsbPlaneBuf) {
      renderPlaneToBuffer(true, lsbPlaneBuf.get());
      if (msbPlaneBuf) renderPlaneToBuffer(false, msbPlaneBuf.get());
      const auto tGrayRender = millis();

      renderer.waitRefreshComplete();
      const auto tWait = millis();

      // Abort before expensive grayscale display if a push/pop is pending
      if (activityManager.isSwitchPending()) {
        abandonGrayscale();
        return;
      }

      renderer.writeGrayscalePlaneStrip(true, lsbPlaneBuf.get(), 0, gh);
      if (msbPlaneBuf) {
        renderer.writeGrayscalePlaneStrip(false, msbPlaneBuf.get(), 0, gh);
      } else {
        renderPlaneToBuffer(false, lsbPlaneBuf.get());
        renderer.writeGrayscalePlaneStrip(false, lsbPlaneBuf.get(), 0, gh);
      }
      const auto tGrayWrite = millis();

      renderer.setRenderMode(GfxRenderer::BW);
      renderer.displayGrayBuffer();
      const auto tGrayDisplay = millis();

      renderer.cleanupGrayscaleWithFrameBuffer();
      const auto tEnd = millis();

      LOG_DBG("ERS",
              "Page render (tiled async): prewarm=%lums bw_render=%lums display=%lums gray_render=%lums "
              "wait=%lums gray_write=%lums gray_display=%lums cleanup=%lums total=%lums (planes buffered: %d)",
              tPrewarm - t0, tBwRender - tPrewarm, tDisplay - tBwRender, tGrayRender - tDisplay, tWait - tGrayRender,
              tGrayWrite - tWait, tGrayDisplay - tGrayWrite, tEnd - tGrayDisplay, tEnd - t0, msbPlaneBuf ? 2 : 1);
    } else {
      auto scratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(gwBytes) * STRIP_ROWS);
      renderer.waitRefreshComplete();
      if (!scratch) {
        LOG_ERR("ERS", "OOM: grayscale strip scratch (%d bytes); skipping AA this page", gwBytes * STRIP_ROWS);
        if (overlapRefresh || combinedGrayscaleBase) {
          // The BW refresh ran the shadow-free async path, so controller RAM's
          // differential baseline was never rebuilt. Even with AA skipped it must
          // be re-synced from the intact BW framebuffer, or the next differential
          // update diffs against stale contents. On the combined-base path the
          // base activation is still deferred; this cleanup commits it so the
          // page reaches the panel even without its grays.
          if (combinedGrayscaleBase && activityManager.isSwitchPending()) {
            abandonGrayscale();
          } else {
            renderer.cleanupGrayscaleWithFrameBuffer();
          }
        }
      } else {
        renderer.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
        for (int y = 0; y < gh; y += STRIP_ROWS) {
          if (activityManager.isSwitchPending()) {
            abandonGrayscale();
            return;
          }
          const int rows = (gh - y < STRIP_ROWS) ? (gh - y) : STRIP_ROWS;
          renderer.beginStripTarget(scratch.get(), y, rows);
          renderer.clearScreen(0x00);
          renderGrayscalePass();
          renderer.endStripTarget();
          renderer.writeGrayscalePlaneStrip(true, scratch.get(), y, rows);
        }
        const auto tGrayLsb = millis();

        renderer.setRenderMode(GfxRenderer::GRAYSCALE_MSB);
        for (int y = 0; y < gh; y += STRIP_ROWS) {
          if (activityManager.isSwitchPending()) {
            abandonGrayscale();
            return;
          }
          const int rows = (gh - y < STRIP_ROWS) ? (gh - y) : STRIP_ROWS;
          renderer.beginStripTarget(scratch.get(), y, rows);
          renderer.clearScreen(0x00);
          renderGrayscalePass();
          renderer.endStripTarget();
          renderer.writeGrayscalePlaneStrip(false, scratch.get(), y, rows);
        }
        const auto tGrayMsb = millis();

        if (combinedGrayscaleBase && activityManager.isSwitchPending()) {
          abandonGrayscale();
          return;
        }
        renderer.setRenderMode(GfxRenderer::BW);
        renderer.displayGrayBuffer();
        const auto tGrayDisplay = millis();

        renderer.cleanupGrayscaleWithFrameBuffer();
        const auto tCleanup = millis();

        const auto tEnd = millis();
        LOG_DBG("ERS",
                "Page render (tiled): prewarm=%lums bw_render=%lums display=%lums gray_lsb=%lums "
                "gray_msb=%lums gray_display=%lums cleanup=%lums total=%lums",
                tPrewarm - t0, tBwRender - tPrewarm, tDisplay - tBwRender, tGrayLsb - tDisplay, tGrayMsb - tGrayLsb,
                tGrayDisplay - tGrayMsb, tCleanup - tGrayDisplay, tEnd - t0);
      }
    }
  } else {
    if (needsAnyGrayscale) {
      if (!renderer.storeBwBuffer()) {
        LOG_ERR("ERS", "Failed to store BW buffer for grayscale render; skipping grayscale this page");
        if (absoluteImageGrayscale) renderer.setRenderMode(GfxRenderer::BW);
        return;
      }
      const auto tBwStore = millis();

#if FREEINK_DEVICE_READPICO
      if (pageCacheHit) {
        // Both planes were rendered at idle; putting them in place is one copy
        // each instead of a full page render each.
        memcpy(renderer.getFrameBuffer(), pageCacheLsb_[pageCacheLiveSlot_].get(), renderer.getBufferSize());
        renderer.copyGrayscaleLsbBuffers();
      } else
#endif
      {
        renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
        renderer.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
        renderGrayscalePass();
        renderer.copyGrayscaleLsbBuffers();
      }
      const auto tGrayLsb = millis();

      // Abort early if a push/pop is pending (e.g. user opened menu)
      if (activityManager.isSwitchPending()) {
        renderer.setRenderMode(GfxRenderer::BW);
        // A combined base was only stashed, so it has to be flushed, not restored.
        if (combinedGrayscaleBase)
          renderer.cancelGrayscale();
        else
          renderer.restoreBwBuffer();
        return;
      }

#if FREEINK_DEVICE_READPICO
      if (pageCacheHit) {
        memcpy(renderer.getFrameBuffer(), pageCacheMsb_[pageCacheLiveSlot_].get(), renderer.getBufferSize());
        renderer.copyGrayscaleMsbBuffers();
      } else
#endif
      {
        renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
        renderer.setRenderMode(GfxRenderer::GRAYSCALE_MSB);
        renderGrayscalePass();
        renderer.copyGrayscaleMsbBuffers();
      }
      const auto tGrayMsb = millis();

      // Abort before the expensive grayscale display if a push/pop is pending
      if (activityManager.isSwitchPending()) {
        renderer.setRenderMode(GfxRenderer::BW);
        // A combined base was only stashed, so it has to be flushed, not restored.
        if (combinedGrayscaleBase)
          renderer.cancelGrayscale();
        else
          renderer.restoreBwBuffer();
        return;
      }
      renderer.displayGrayBuffer();
      const auto tGrayDisplay = millis();
      renderer.setRenderMode(GfxRenderer::BW);
      renderer.restoreBwBuffer();
      const auto tBwRestore = millis();

      const auto tEnd = millis();
      if (pageCacheHit) {
        LOG_DBG("ERS", "Page render: page-cache hit (base_copy=%lums)", cacheBaseMs);
      }
      LOG_DBG("ERS",
              "Page render: prewarm=%lums bw_render=%lums display=%lums bw_store=%lums "
              "gray_lsb=%lums gray_msb=%lums gray_display=%lums bw_restore=%lums total=%lums",
              tPrewarm - t0, tBwRender - tPrewarm, tDisplay - tBwRender, tBwStore - tDisplay, tGrayLsb - tBwStore,
              tGrayMsb - tGrayLsb, tGrayDisplay - tGrayMsb, tBwRestore - tGrayDisplay, tEnd - t0);
    } else {
      const auto tEnd = millis();
      LOG_DBG("ERS", "Page render: prewarm=%lums bw_render=%lums display=%lums total=%lums", tPrewarm - t0,
              tBwRender - tPrewarm, tDisplay - tBwRender, tEnd - t0);
    }
  }
#if FREEINK_DEVICE_READPICO
  prebuildForwardSlot();
#endif
}

int EpubReaderActivity::selectionMarginTop() const {
  int top = 0, right = 0, bottom = 0, left = 0;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  top += SETTINGS.screenMargin;
  const ReaderChromeMetrics chromeUi = readerChromeMetricsUi();
  const int headerBottomNative = renderer.uiViewport().lengthToNative(chromeUi.headerBottom);
  return std::max(top, headerBottomNative + kChromeHeaderGap);
}

EpubReaderActivity::ReaderChromeMetrics EpubReaderActivity::readerChromeMetricsUi() const {
  const GfxRenderer::ScopedCoordSpace uiSpace(renderer, GfxRenderer::CoordSpace::Ui);
  return readerChromeMetrics();
}

EpubReaderActivity::ReaderChromeMetrics EpubReaderActivity::readerChromeMetrics() const {
  ReaderChromeMetrics m;
  int viewTop = 0, viewRight = 0, viewBottom = 0, viewLeft = 0;
  renderer.getOrientedViewableTRBL(&viewTop, &viewRight, &viewBottom, &viewLeft);
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  m.left = viewLeft + SETTINGS.screenMargin;
  m.right = screenW - viewRight - SETTINGS.screenMargin;
  m.top = viewTop + std::max(6, SETTINGS.screenMargin / 2);
  m.lineH = renderer.getLineHeight(kChromeTextFont);
  m.titleY = m.top + 2;
  // One header line: the progress percentage moved onto the footer wave and
  // the font size is no longer status-bar chrome, so the rule sits directly
  // under the title and the page gains a full text line.
  m.ruleY = m.titleY + m.lineH + 8;
  m.headerBottom = m.ruleY + 1;
  m.pageH = renderer.getLineHeight(kChromeTextFont);
  m.pageY = screenH - viewBottom - 8 - m.pageH;
  // The footer's lowest ink row (the page numbers) is what can reach the
  // panel's bottom corners: its depth from the bottom edge decides how much
  // width a rounded aperture steals there. sideClearance keeps the straight
  // edge margins when they are wider, and at radius 0 the cut is 0, so a
  // square panel's chrome is unchanged.
  const int footerDepth = std::max(0, screenH - (m.pageY + m.pageH));
  const int bottomRadius = UITheme::getInstance().getBottomCornerRadius();
  m.left = panel_insets::sideClearance(m.left, bottomRadius, footerDepth);
  m.right = std::min(m.right, screenW - panel_insets::cornerCut(bottomRadius, footerDepth));
  m.waveH = kChromeWaveHeight;
  m.waveY = m.pageY - kChromeWaveToPages - m.waveH;
  m.footerTop = m.waveY - kChromeFooterGap;
  m.footerHeight = screenH - m.footerTop;
  return m;
}

// Top line: book/chapter title on the left, clock + battery on the right.
// Second line: the real reading position (book percent and the live font
// size). Both obey the existing status-bar settings, so a user who hid the
// title or the clock keeps them hidden.
void EpubReaderActivity::drawReaderHeader() const {
  const GfxRenderer::ScopedCoordSpace uiSpace(renderer, GfxRenderer::CoordSpace::Ui);
  const auto m = readerChromeMetrics();
  const auto sb = SETTINGS.statusBarSpec();
  // The bookmark ribbon hangs below the header rule (design), so the
  // clock/battery cluster uses the header's full width.
  int clusterRight = m.right;

  const auto& metrics = UITheme::getInstance().getMetrics();
  if (sb.showBattery) {
    const int batteryW = metrics.batteryWidth;
    GUI.drawStatusBarBattery(renderer, clusterRight - batteryW, m.titleY, sb.showBatteryPercent);
    clusterRight -= batteryW + 10;
  }
  if (sb.showsClock()) {
    char timeBuf[9];
    if (!TimeUtils::formatCurrentTime(timeBuf, sizeof(timeBuf), sb.clock12h)) {
      snprintf(timeBuf, sizeof(timeBuf), "--:--");
    }
    const int clockW = renderer.getTextWidth(kChromeNumericFont, timeBuf);
    const int clockY = m.titleY + renderer.getFontAscenderSize(kChromeTextFont) -
                       renderer.getFontAscenderSize(kChromeNumericFont);
    renderer.drawText(kChromeNumericFont, clusterRight - clockW, clockY, timeBuf, true);
    clusterRight -= clockW + 10;
  }

  if (sb.showsTitle() && epub) {
    std::string title;
    if (sb.titleMode == CrossPointSettings::STATUS_BAR_TITLE::BOOK_TITLE) {
      title = epub->getTitle();
    } else {
      const std::string chapter = currentChapterTitle();
      const std::string book = epub->getTitle();
      title = (book.empty() || book == chapter) ? chapter : book + " · " + chapter;
    }
    const int available = clusterRight - m.left - 12;
    if (available > 0) {
      std::string shown = renderer.truncatedText(kChromeTextFont, title.c_str(), available);
      // A truncated "book · chapter" used to cut inside the chapter's bracket
      // ("怪谈鬼村（…"). Prefer a clean book-title truncation when the composed
      // title does not fit.
      if (shown != title && sb.titleMode != CrossPointSettings::STATUS_BAR_TITLE::BOOK_TITLE) {
        const std::string bookOnly = epub->getTitle();
        if (!bookOnly.empty()) {
          shown = renderer.truncatedText(kChromeTextFont, bookOnly.c_str(), available);
        }
      }
      renderer.drawText(kChromeTextFont, m.left, m.titleY, shown.c_str(), true);
    }
  }

  // No second header line: the book percentage now rides on the footer wave
  // (drawReaderFooter) and the font size is a setting, not status chrome. This
  // returns one full text line to the page.
  const int ruleW = m.right - m.left;
  // Mock hairline: 1 px at 20 % ink (rgba(20,20,20,.20)). On the 16-level
  // canvas draw it as a continuous light tone (level 11 ≈ 27 % ink); on 1-bit
  // fall back to a 1-in-4 dot run.
  if (ruleW > 0) {
    if (renderer.isGrayscale16Active()) {
      for (int x = m.left; x < m.left + ruleW; ++x) renderer.drawGrayscale16Pixel(x, m.ruleY, 136);
    } else {
      for (int x = m.left; x < m.left + ruleW; x += 4) renderer.drawPixel(x, m.ruleY, true);
    }
  }
}

// Foot: one full-width shallow wave whose filled part is the read portion,
// with the chapter/page counters on the line below it.
void EpubReaderActivity::drawReaderFooter() const {
  const GfxRenderer::ScopedCoordSpace uiSpace(renderer, GfxRenderer::CoordSpace::Ui);
  const auto m = readerChromeMetrics();
  const auto sb = SETTINGS.statusBarSpec();
  const int width = m.right - m.left;
  if (width <= 0) return;

  int permille = 0;
  if (epub && section) {
    const int pageCount = section->estimatedTotalPages();
    const float chapterProgress =
        pageCount > 0 ? static_cast<float>(section->currentPage + 1) / static_cast<float>(pageCount) : 0.0f;
    const float bookProgress = epub->calculateProgress(currentSpineIndex, chapterProgress);
    permille = std::clamp(static_cast<int>(bookProgress * 1000.0f + 0.5f), 0, 1000);
  }
  // The book percentage is the wave's own value, so it belongs on the bar: keep
  // a small right-hand gap for the label instead of printing it in the header.
  char pctText[8] = {};
  int pctW = 0;
  const bool showPct = sb.showBookProgressPercent && epub && section;
  if (showPct) {
    // Design prints one decimal ("42.8%"); the wave split uses the same finer
    // value so the buoy sits exactly on the printed number.
    snprintf(pctText, sizeof(pctText), "%d.%d%%", permille / 10, permille % 10);
    pctW = renderer.getTextWidth(kChromeNumericFont, pctText);
  }
  const int waveRight = showPct ? std::max(m.left + 24, m.right - pctW - 18) : m.right;
  const int fillW = (waveRight - m.left) * permille / 1000;
  const int stripW = waveRight - m.left;
  // Design readerWaveFooter (280x18 viewBox): the sine rides the upper half
  // (42 % of the bar height), a faint water floor sits at 86 %, and the read
  // band is the dithered water *between the wave and the floor* — not a
  // rectangle under the whole bar. The mock's 20-unit period over 280 units is
  // 14 cycles, so the period scales with the strip instead of staying fixed.
  const int barY = m.waveY + (m.waveH - kChromeWaveBarH) / 2;
  const int waveCenter = barY + 14;
  const int floorY = barY + 28;
  constexpr int kAmplitude = 5;
  const int period = std::max(20, stripW / 14);
  const auto waveYAt = [&](const int x) {
    const double phase = static_cast<double>(x - m.left) * 2.0 * 3.141592653589793 / period;
    return waveCenter + static_cast<int>(std::lround(std::sin(phase) * kAmplitude));
  };

  // Faint water floor (0.6 px at 22 %): a sparse dot rule.
  for (int x = m.left; x < waveRight; x += 3) renderer.fillRect(x, floorY, 1, 1, true);
  // Seven chapter micro-ticks crossing the floor at the design's fractions,
  // inked once the read band has passed them.
  constexpr int kTickPct[] = {12, 25, 38, 52, 66, 80, 91};
  for (const int pct : kTickPct) {
    const int tx = m.left + stripW * pct / 100;
    if (tx <= m.left + fillW) {
      renderer.drawLine(tx, floorY - 4, tx, floorY + 2, 2, true);
    } else {
      for (int y = floorY - 4; y <= floorY + 2; y += 2) renderer.fillRect(tx, y, 1, 1, true);
    }
  }
  // Read side: dither water from the wave down to the floor. The mock's
  // 25 %-geometry pattern at fill-opacity .72 is ~11 % ink, so two 2x2 dots per
  // 8 px cell.
  for (int x = m.left; x < m.left + fillW; ++x) {
    const int top = waveYAt(x) + 2;
    for (int y = top; y < floorY; ++y) {
      if (((x - m.left) % 8 == 1 && (y - barY) % 8 == 1) ||
          ((x - m.left) % 8 == 5 && (y - barY) % 8 == 5)) {
        renderer.fillRect(x, y, 2, 2, true);
      }
    }
  }
  // Unread part: the mock's stroke-dasharray 2 2.2 in an 18-unit box ≈ 4 on /
  // 4 off device px at 1.8 px (round to 2); read part: the solid main wave.
  int prevX = m.left;
  int prevY = waveYAt(prevX);
  for (int x = m.left + 2; x <= waveRight; x += 2) {
    const int y = waveYAt(x);
    if (x <= m.left + fillW) {
      renderer.drawLine(prevX, prevY, x, y, 3, true);
    } else if (((x - m.left) % 8) < 4) {
      renderer.drawLine(prevX, prevY, x, y, 2, true);
    }
    prevX = x;
    prevY = y;
  }
  if (fillW > 0) {
    // Double-ring buoy handle: r=4.6 of the 18-unit box (≈8 px), 1.9 ring,
    // 1.6 ink centre — the mock's "float" on the split.
    constexpr int kBuoyR = 8;
    const int buoyX = std::clamp(m.left + fillW, m.left + kBuoyR, waveRight - kBuoyR);
    const int buoyY = waveYAt(buoyX);
    renderer.fillRoundedRect(buoyX - kBuoyR, buoyY - kBuoyR, kBuoyR * 2, kBuoyR * 2, kBuoyR, Color::White);
    renderer.drawRoundedRect(buoyX - kBuoyR, buoyY - kBuoyR, kBuoyR * 2, kBuoyR * 2, 3, kBuoyR, true);
    renderer.fillRoundedRect(buoyX - 3, buoyY - 3, 6, 6, 3, Color::Black);
  }
  if (showPct) {
    const int pctLineH = renderer.getLineHeight(kChromeNumericFont);
    renderer.drawText(kChromeNumericFont, m.right - pctW, m.waveY + (m.waveH - pctLineH) / 2, pctText, true);
  }

  // Auto page turn used to live in the removed header line; keep its state
  // visible on the counter line instead of a second header row.
  const std::string autoText =
      automaticPageTurnActive ? tr(STR_AUTO_TURN_ENABLED) + std::to_string(60 * 1000 / pageTurnDuration) : std::string();
  if (!autoText.empty()) {
    renderer.drawText(kChromeTextFont, m.left, m.pageY, autoText.c_str(), true);
  }
  if (!sb.showChapterPageCount) return;
  const int pageCount = section ? section->estimatedTotalPages() : 1;
  const int totalPages = pageCount > 0 ? pageCount : 1;
  const int page = section ? section->currentPage + 1 : 1;
  char pageText[32];
  snprintf(pageText, sizeof(pageText), "%d/%d", page, totalPages);
  const int pageW = renderer.getTextWidth(kChromeNumericFont, pageText);

  // Design footer line: 「第 n/m 章 · p/q 页」 on the left, 「本章约 X 分钟」 on
  // the right. Nominal 15 s per page is the only per-page figure the firmware
  // has for a chapter it has not measured; the wording says 约.
  const int tocIndex = currentTocIndex();
  if (autoText.empty() && tocIndex >= 0 && epub) {
    const int chapterMinutes = std::max(1, (totalPages * 15 + 59) / 60);
    char timeText[48];
    snprintf(timeText, sizeof(timeText), tr(STR_READER_CHAPTER_TIME), static_cast<unsigned>(chapterMinutes));
    const int timeW = renderer.getTextWidth(kChromeTextFont, timeText);
    char counterText[64];
    snprintf(counterText, sizeof(counterText), tr(STR_READER_FOOTER_COUNTER), tocIndex + 1,
             static_cast<int>(epub->getTocItemsCount()), page, totalPages);
    const int counterW = renderer.getTextWidth(kChromeTextFont, counterText);
    if (counterW + timeW + 12 <= m.right - m.left) {
      renderer.drawText(kChromeTextFont, m.right - timeW, m.pageY, timeText, true);
      renderer.drawText(kChromeTextFont, m.left, m.pageY, counterText, true);
    } else {
      // At 125 % with the XL face the two halves collide and the counter would
      // shrink to "Cha…". The chapter/page position is the reading anchor, so
      // the minute estimate yields the line first.
      renderer.drawText(kChromeTextFont, m.left, m.pageY, counterText, true);
    }
  } else {
    renderer.drawText(kChromeNumericFont, m.right - pageW, m.pageY, pageText, true);
  }
}

void EpubReaderActivity::renderStatusBar() const {
  drawReaderHeader();
  drawReaderFooter();
#if FREEINK_DEVICE_READPICO
  // Remember which minute this paint shows, so the per-minute tick (A2) fires on
  // the minute boundary instead of immediately after every render.
  const uint32_t clockNow = TimeUtils::getCurrentValidTimestamp();
  lastClockMinute_ = TimeUtils::isClockValid(clockNow) ? static_cast<int64_t>(clockNow) / 60 : -1;
#endif
}

#if FREEINK_DEVICE_READPICO
void EpubReaderActivity::refreshStatusBarClockIfDue() {
  if (!section || !epub) return;
  // Default: the clock follows page redraws. The per-minute option costs a panel
  // scan every minute on this board, so it is opt-in (Setting -> status bar).
  if (SETTINGS.statusBarClockUpdate != CrossPointSettings::STATUS_BAR_CLOCK_UPDATE_MINUTE) return;
  if (!SETTINGS.statusBarSpec().showsClock()) return;
  if (renderer.isInverted()) return;
  // A reading background paints under the bar; clearing the strip would erase it.
  if (SETTINGS.readingBackgroundEnabled) return;
  if (section->isBuilding()) return;
  if (overlay != Overlay::None || fontPreview.active()) return;
  if (automaticPageTurnActive || showBookmarkMessage || showDictionaryMessage) return;
  if (loadFailurePopup.isActive() || endOfBookMenuActive()) return;
  if (activityManager.isSwitchPending()) return;
  // Only tick a page the panel already shows: the framebuffer must match the
  // differential baseline, or a windowed diff would compare against stale pixels.
  if (lastRenderCompleteMs == 0 || millis() - lastRenderCompleteMs < 900) return;
  if (currentSpineIndex != renderedPageKey_.spine || section->currentPage != renderedPageKey_.page) return;

  const uint32_t now = TimeUtils::getCurrentValidTimestamp();
  if (!TimeUtils::isClockValid(now)) return;
  const int64_t minute = static_cast<int64_t>(now) / 60;
  if (minute == lastClockMinute_) return;

  // Opportunistic: never block the render task; retry on a later loop tick.
  RenderLock lock(RenderLock::Mode::Try);
  if (!lock.ownsLock()) return;
  // Input may have moved the page between the test above and taking the lock.
  if (activityManager.isSwitchPending() || overlay != Overlay::None || section->isBuilding() ||
      currentSpineIndex != renderedPageKey_.spine || section->currentPage != renderedPageKey_.page) {
    return;
  }

  const size_t bufferSize = renderer.getBufferSize();
  if (!clockScratch_) {
    // The panel geometry is fixed for the life of the device, so one allocation
    // covers every tick.
    clockScratch_ = memory::makePsramByteBufferNoThrow(bufferSize);
    if (!clockScratch_) return;
  }
  uint8_t* fb = renderer.getFrameBuffer();
  memcpy(clockScratch_.get(), fb, bufferSize);

  HalPowerManager::Lock powerLock;
  renderer.setRenderMode(GfxRenderer::BW);
  // The clock lives in the top header band now. Repaint that band and the
  // bookmark ribbon (the ribbon hangs just below the header rule) and leave
  // the body alone: the page layout reserved the band, so no glyph can sit
  // there. The clear has to reach the ribbon's notch or a toggled state would
  // leave stale ink under it.
  const auto chromeUi = readerChromeMetricsUi();
  const int headerBottomNative = renderer.uiViewport().lengthToNative(chromeUi.headerBottom);
  const int ribbonBottomNative = renderer.uiViewport().lengthToNative(chromeUi.ruleY + 1 + 40 + 2);
  const int clearBottom =
      std::min(renderer.getNativeHeight(), std::max(headerBottomNative + 2, ribbonBottomNative));
  renderer.fillRect(0, 0, renderer.getScreenWidth(), clearBottom, false);
  drawReaderHeader();
  drawBookmarkCorner(0, 0);
  lastClockMinute_ = minute;

  // The clock paint is the only change, so the bounding box of the differences
  // stays inside the status strip and never reaches the body. Report it in
  // physical panel coords (framebuffer row bytes) for displayWindow().
  const auto region = readerutil::changedRegion(clockScratch_.get(), fb, renderer.getDisplayHeight(),
                                                renderer.getDisplayWidthBytes());
  if (!region.valid) return;  // nothing actually changed

  // ContinuousReading: the clock tick belongs to the reader's own cadence, not
  // the system-UI GC16 sweep. Without this an idle read flashed black/white
  // every Nth minute (N = the refresh interval) with no user action -- the most
  // jarring possible moment. The reader's page-turn cadence still sweeps.
  // Exact windowed push: only the clock strip is driven, the body stays off. The
  // rect is the difference bbox over the reserved header band, so no glyph can
  // sit inside it, and the page on glass is the differential baseline. Verified
  // by the bounded area harness (50 pushes) before being wired here; the watchdog
  // arms around it so a stuck scan restarts instead of hanging the device.
  armScanWatchdog(3000);
  renderer.displayPanelWindow(region.x, region.y, region.width, region.height,
                              DisplayRefreshContext::ContinuousReading);
  disarmScanWatchdog();
  LOG_DBG("ERS", "Clock tick: minute=%lld window=%d,%d %dx%d", static_cast<long long>(minute), region.x, region.y,
          region.width, region.height);
}
#endif

// ---------------------------------------------------------------------------
// Toolbar reader menu
// ---------------------------------------------------------------------------

namespace {
// refreshed UI frame 05: the type panel is a strict 2x4 grid. Every cell maps to a
// setting that already exists; "paragraph spacing" is the reader's extra
// paragraph spacing, and "page margin" is screenMargin.
constexpr StrId kTextRowNames[] = {StrId::STR_FONT,          StrId::STR_FONT_SIZE,      StrId::STR_LINE_SPACING,
                                   StrId::STR_EXTRA_SPACING_SHORT, StrId::STR_SCREEN_MARGIN,  StrId::STR_FAST_PAGE_TURN,
                                   StrId::STR_TURN_EFFECT_WATER, StrId::STR_DEFAULT_VALUE};
constexpr StrId kSpacingIds[] = {StrId::STR_TIGHT, StrId::STR_NORMAL, StrId::STR_WIDE, StrId::STR_EXTRA_WIDE};
constexpr StrId kExtraSpacingIds[] = {StrId::STR_EXTRA_SPACING_OFF,  StrId::STR_EXTRA_SPACING_0_5,
                                      StrId::STR_EXTRA_SPACING_0_75, StrId::STR_EXTRA_SPACING_1,
                                      StrId::STR_EXTRA_SPACING_1_25, StrId::STR_EXTRA_SPACING_1_5};
constexpr int kTextRowCount = static_cast<int>(std::size(kTextRowNames));
static_assert(std::size(kSpacingIds) == CrossPointSettings::LINE_COMPRESSION_COUNT, "line spacing labels");
static_assert(std::size(kExtraSpacingIds) == 6, "extra paragraph spacing labels");
static_assert(kTextRowCount == 8, "text panel is a 2x4 grid");
}  // namespace

bool EpubReaderActivity::usesToolbarMenu() const {
  // Both board classes drive the same chrome: touch through the FreeInkUI tap
  // targets, buttons through the focused-tool pill and the panel cursor.
  return SETTINGS.readerMenuStyle == CrossPointSettings::READER_MENU_TOOLBAR;
}

int EpubReaderActivity::currentTocIndex() const {
  if (!epub) return -1;
  const auto offset = section ? currentPageVisibleOffset : cachedVisibleTextOffset;
  // TXT/Markdown chapters come from the visible offset; keep that path as-is.
  if (Txt::isTxtOrMd(epub->getSourcePath())) {
    return getChapterTocIndex(*epub, currentSpineIndex, offset);
  }
  // An aggregated EPUB can put several TOC entries in one XHTML, where the
  // spine's first TOC entry is only an upper bound. Resolve the real boundary
  // from the page's anchor position. The lookup reads the section's anchor map,
  // so memoise it against the exact (spine, page) pair it answers for.
  const int page = section ? section->currentPage : nextPageNumber;
  if (tocMemoSpine == currentSpineIndex && tocMemoPage == page) return tocMemoValue;
  int index;
  if (section) {
    index = section->getTocIndexForPage(page);
  } else {
    // Child screens may have released the section; its saved anchor map remains readable.
    const Section cachedSection(epub, currentSpineIndex, renderer);
    index = cachedSection.getTocIndexForPage(page);
  }
  if (index < 0) index = getChapterTocIndex(*epub, currentSpineIndex, offset);
  tocMemoSpine = currentSpineIndex;
  tocMemoPage = page;
  tocMemoValue = index;
  return index;
}

int EpubReaderActivity::currentChapterIndex() const {
  if (!epub) return 0;
  return Txt::isTxtOrMd(epub->getSourcePath()) ? std::max(0, currentTocIndex()) : currentSpineIndex;
}

bool EpubReaderActivity::gotoChapterIndex(const int target) {
  if (!epub) return false;
  const bool textBook = Txt::isTxtOrMd(epub->getSourcePath());
  const int chapterCount = textBook ? epub->getTocItemsCount() : epub->getSpineItemsCount();
  // A TXT whose headings were never detected has no TOC at all; clamp() with an
  // empty range is undefined, so there is nothing to step to.
  if (chapterCount <= 0) return false;
  const int chapterIndex = currentChapterIndex();
  const int clamped = std::clamp(target, 0, chapterCount - 1);
  if (clamped == chapterIndex) return false;
  RenderLock lock;
  clearDeferredReposition();
  nextPageNumber = 0;
  if (textBook) {
    const auto item = epub->getTocItem(clamped);
    currentSpineIndex = item.spineIndex;
    pendingAnchor = item.anchor;
  } else {
    currentSpineIndex = clamped;
  }
  section.reset();
  return true;
}

std::string EpubReaderActivity::currentChapterTitle() const {
  if (!epub) return "";
  const int tocIndex = currentTocIndex();
  if (tocIndex != -1) {
    return epub->getTocItem(tocIndex).title;
  }
  return tr(STR_UNNAMED);
}

std::string EpubReaderActivity::textRowName(int row) const {
  return row >= 0 && row < kTextRowCount ? I18N.get(kTextRowNames[row]) : "";
}

std::string EpubReaderActivity::textRowValue(int row) const {
  static constexpr StrId kFamily[] = {StrId::STR_NOTO_SERIF, StrId::STR_NOTO_SANS};
  const auto onOff = [](const bool on) { return std::string(I18N.get(on ? StrId::STR_YES : StrId::STR_NO)); };
  switch (row) {
    case 0:
      if (SETTINGS.sdFontFamilyName[0] != '\0') return SETTINGS.sdFontFamilyName;
      return I18N.get(kFamily[SETTINGS.fontFamily % CrossPointSettings::FONT_FAMILY_COUNT]);
    // Value rows keep the inline stepper affordance the panel strips for its
    // own minus/plus buttons (see stepValueText() in ReaderToolbarUi).
    case 1: {
      const bool native =
          readerFontPointSizeIsNative(&sdFontSystem.registry(), SETTINGS.sdFontFamilyName, SETTINGS.fontPointSize);
      return "- " + std::to_string(SETTINGS.fontPointSize) + " pt" +
             (native ? "" : tr(STR_FONT_SYSTEM_SUFFIX)) + " ＋";
    }
    case 2:
      return std::string("- ") +
             I18N.get(kSpacingIds[SETTINGS.lineSpacing % CrossPointSettings::LINE_COMPRESSION_COUNT]) + " +";
    case 3:
      return std::string("- ") +
             I18N.get(kExtraSpacingIds[std::min<uint8_t>(SETTINGS.extraParagraphSpacing,
                                                         static_cast<uint8_t>(std::size(kExtraSpacingIds) - 1))]) +
             " +";
    case 4:
      return "- " + std::to_string(SETTINGS.screenMargin) + " ＋";
    case 5:
      return onOff(SETTINGS.fastPageTurn != 0);
    case 6:
      return onOff(SETTINGS.pageTurnEffect != 0);
    default:
      return "";
  }
}

// Live apply: persist, re-paginate, and let renderBook() redraw the page with
// the open panel back on top -- the book itself is the preview.
void EpubReaderActivity::applyTextSettingLive() {
  applyReaderTextSettings();
  discardOverlayPage();  // the stored page is laid out with the old settings
  requestUpdate();
}

// D5: the panel's inline steppers. Font size walks the shipped sizes (the
// same list the picker shows); line spacing / paragraph spacing / page margin
// step through their ranges. Each step applies live -- no dialog, the page
// behind the sheet is the preview.
void EpubReaderActivity::stepTextRow(const int row, const int delta) {
  if (delta == 0) return;
  switch (row) {
    case 1: {
      const auto sizes = readerFontPointSizes(&sdFontSystem.registry(), SETTINGS.sdFontFamilyName);
      if (sizes.size() < 2) return;
      const uint8_t current = snapToNearestPointSize(sizes, SETTINGS.fontPointSize);
      size_t index = 0;
      while (index < sizes.size() && sizes[index] != current) ++index;
      if (index >= sizes.size()) index = 0;
      const int next = std::clamp(static_cast<int>(index) + delta, 0, static_cast<int>(sizes.size()) - 1);
      const uint8_t nextPt = sizes[static_cast<size_t>(next)];
      if (nextPt == SETTINGS.fontPointSize) return;
      if (!readerFontPointSizeIsNative(&sdFontSystem.registry(), SETTINGS.sdFontFamilyName, nextPt)) {
        SETTINGS.useBuiltinReaderFontAt(nextPt);
      } else {
        SETTINGS.fontPointSize = nextPt;
      }
      applyTextSettingLive();
      return;
    }
    case 2: {
      constexpr int wrap = CrossPointSettings::LINE_COMPRESSION_COUNT;
      const uint8_t next = static_cast<uint8_t>((SETTINGS.lineSpacing + delta % wrap + wrap) % wrap);
      if (next == SETTINGS.lineSpacing) return;
      SETTINGS.lineSpacing = next;
      applyTextSettingLive();
      return;
    }
    case 3: {
      const int wrap = static_cast<int>(std::size(kExtraSpacingIds));
      const int next = std::clamp(static_cast<int>(SETTINGS.extraParagraphSpacing) + delta, 0, wrap - 1);
      if (next == SETTINGS.extraParagraphSpacing) return;
      SETTINGS.extraParagraphSpacing = static_cast<uint8_t>(next);
      applyTextSettingLive();
      return;
    }
    case 4: {
      constexpr int kMin = CrossPointSettings::SCREEN_MARGIN_MIN;
      constexpr int kMax = CrossPointSettings::SCREEN_MARGIN_MAX;
      constexpr int kStep = CrossPointSettings::SCREEN_MARGIN_STEP;
      const int next = std::clamp(static_cast<int>(SETTINGS.screenMargin) + delta * kStep, kMin, kMax);
      if (next == SETTINGS.screenMargin) return;
      SETTINGS.screenMargin = static_cast<uint8_t>(next);
      applyTextSettingLive();
      return;
    }
    default:
      return;
  }
}

// Switch cells of the type grid (fast page turn / water ripple). Toggles do
// not re-paginate: both change the push path, not the text layout.
void EpubReaderActivity::toggleReaderSwitch(const int cell) {
  if (cell == 5) {
    SETTINGS.fastPageTurn = SETTINGS.fastPageTurn ? 0 : 1;
  } else if (cell == 6) {
    SETTINGS.pageTurnEffect = SETTINGS.pageTurnEffect ? 0 : 1;
  } else {
    return;
  }
  SETTINGS.saveToFile();
  discardOverlayPage();  // the snapshot was built with the old effect
}

// Cell 7: every value the grid exposes goes back to the shipped default. The
// font family returns to the built-in face; the full text-settings screen still
// owns alignment / indent / vertical text, which the grid does not surface.
void EpubReaderActivity::restoreReaderDefaults() {
  SETTINGS.clearSdFontFamily();
  SETTINGS.fontPointSize = CrossPointSettings::DEFAULT_FONT_POINT_SIZE;
  SETTINGS.lineSpacing = CrossPointSettings::NORMAL;
  SETTINGS.paragraphAlignment = CrossPointSettings::JUSTIFIED;
  SETTINGS.firstLineIndent = 0;
  SETTINGS.extraParagraphSpacing = 0;
  SETTINGS.screenMargin =
      UiHighDpiProfile::enabled ? 25 : CrossPointSettings::SCREEN_MARGIN_MIN;
  SETTINGS.fastPageTurn = 0;
  SETTINGS.pageTurnEffect = 0;
  SETTINGS.saveToFile();
  applyTextSettingLive();
}

// Settings-style option pickers for the Text panel's value rows. Every
// selection applies immediately to the page under the sheet.
void EpubReaderActivity::showTextRowPopup(const int row) {
  switch (row) {
    case 1: {
      // The point sizes the active family actually ships.
      const auto sizes = readerFontPointSizes(&sdFontSystem.registry(), SETTINGS.sdFontFamilyName);
      if (sizes.empty()) return;
      std::vector<std::string> labels;
      labels.reserve(sizes.size());
      for (const uint8_t size : sizes) {
        const bool native = readerFontPointSizeIsNative(&sdFontSystem.registry(), SETTINGS.sdFontFamilyName, size);
        labels.push_back(std::to_string(size) + " pt" + (native ? "" : tr(STR_FONT_SYSTEM_SUFFIX)));
      }
      const uint8_t cur = snapToNearestPointSize(sizes, SETTINGS.fontPointSize);
      int curIdx = 0;
      for (size_t i = 0; i < sizes.size(); ++i) {
        if (sizes[i] == cur) curIdx = static_cast<int>(i);
      }
      overlayPopup.show(StrId::STR_FONT_SIZE, labels, curIdx, [this, sizes](int idx) {
        if (idx < 0 || idx >= static_cast<int>(sizes.size())) return;
        const uint8_t nextPt = sizes[idx];
        if (SETTINGS.fontPointSize == nextPt) return;
        if (!readerFontPointSizeIsNative(&sdFontSystem.registry(), SETTINGS.sdFontFamilyName, nextPt)) {
          SETTINGS.useBuiltinReaderFontAt(nextPt);
        } else {
          SETTINGS.fontPointSize = nextPt;
        }
        SETTINGS.sdFontFlashPreload = 0;
        applyTextSettingLive();
      });
      break;
    }
    case 2:
      overlayPopup.show(StrId::STR_LINE_SPACING, kSpacingIds, static_cast<int>(std::size(kSpacingIds)),
                        SETTINGS.lineSpacing % CrossPointSettings::LINE_COMPRESSION_COUNT, [this](int idx) {
                          SETTINGS.lineSpacing = static_cast<uint8_t>(idx);
                          applyTextSettingLive();
                        });
      break;
    case 3:
      overlayPopup.show(StrId::STR_EXTRA_SPACING, kExtraSpacingIds, static_cast<int>(std::size(kExtraSpacingIds)),
                        std::min<uint8_t>(SETTINGS.extraParagraphSpacing,
                                          static_cast<uint8_t>(std::size(kExtraSpacingIds) - 1)),
                        [this](int idx) {
                          SETTINGS.extraParagraphSpacing = static_cast<uint8_t>(idx);
                          applyTextSettingLive();
                        });
      break;
    case 4: {
      std::vector<std::string> labels;
      constexpr int kMin = CrossPointSettings::SCREEN_MARGIN_MIN;
      constexpr int kMax = CrossPointSettings::SCREEN_MARGIN_MAX;
      constexpr int kStep = CrossPointSettings::SCREEN_MARGIN_STEP;
      for (int value = kMin; value <= kMax; value += kStep) labels.push_back(std::to_string(value));
      const int current = (std::clamp<int>(SETTINGS.screenMargin, kMin, kMax) - kMin) / kStep;
      overlayPopup.show(StrId::STR_SCREEN_MARGIN, labels, current, [this](int idx) {
        SETTINGS.screenMargin =
            static_cast<uint8_t>(CrossPointSettings::SCREEN_MARGIN_MIN + idx * CrossPointSettings::SCREEN_MARGIN_STEP);
        applyTextSettingLive();
      });
      break;
    }
    default:
      return;
  }
  paintOverlayPopup();
}

void EpubReaderActivity::discardOverlayPage() {
  if (!overlayPageStored) return;
  renderer.discardStoredBwBuffer();
  overlayPageStored = false;
}

// Push freshly painted overlay chrome. Where the panel supports it the refresh
// is fired deferred: the loop keeps polling input while the waveform runs, so
// the chrome answers taps and buttons the moment it is visible instead of only
// after a blocking displayBuffer() returns. Caller must hold the RenderLock.
void EpubReaderActivity::pushOverlayRefresh() {
  // Toolbar/panel moves are transient: they must not feed the periodic UI GC16
  // sweep, or six taps in the reader land a full black/white flash mid-page.
  // Closing the overlay goes through displayBuffer() with the default Normal
  // context below, which is the deliberate cleanup point.
  if (renderer.supportsAsyncRefresh()) {
    renderer.displayBufferAsync(HalDisplay::FAST_REFRESH, DisplayRefreshContext::TransientUi);
    overlayRefreshPending = true;
  } else {
    renderer.displayBuffer(HalDisplay::FAST_REFRESH, DisplayRefreshContext::TransientUi);
  }
}

// Wait out a pending deferred overlay refresh and reseed the panel's
// differential baseline from the framebuffer: the shadow-free async path skips
// the post-refresh resync, so without this the next FAST diff would run
// against the frame from before the chrome and leave stale pixels on the
// glass. Caller must hold the RenderLock.
void EpubReaderActivity::settleOverlayRefresh() {
  if (!overlayRefreshPending) return;
  overlayRefreshPending = false;
  renderer.cleanupGrayscaleWithFrameBuffer();  // waits, then reseeds the baseline
}

// ★ TEMP diagnostic (CMD:AREATEST): exercise the exact area push in a bounded
// way. The caller (main.cpp) arms a watchdog before each call and disarms after;
// if the call never returns the watchdog restarts the device, so an area-path
// hang costs a reboot instead of a manual power cycle.
void EpubReaderActivity::debugAreaTest(const int iterations) {
  if (!section || !renderer.hasFrameBuffer()) return;
  // Physical panel coords: the framebuffer is 1216 px wide, 684 rows. A rect here
  // is written straight into the framebuffer, because GfxRenderer::fillRect takes
  // LOGICAL (rotated) coordinates and would clip outside the 684-wide portrait.
  // The rect MOVES between iterations on purpose: the quarantined windowed scan
  // crashed under varying rects, and a fixed rect never reproduced it.
  const int baseX = 1144;  // multiple of 8: keep the harness inside the band invariant
  const int baseY = 150;
  const int baseW = 66;
  const int baseH = 90;
  const int rowBytes = renderer.getDisplayWidthBytes();
  uint8_t* fb = renderer.getFrameBuffer();
  const int total = iterations > 0 ? iterations : 1;
  RenderLock lock;
  renderer.setRenderMode(GfxRenderer::BW);
  GfxRenderer::setAreaPushAllowed(true);
  // Save a band tall enough for every position the rect takes.
  const int maxH = baseH + 0;
  auto saved = std::make_unique<uint8_t[]>(static_cast<size_t>(rowBytes) * maxH);
  if (!saved) {
    GfxRenderer::setAreaPushAllowed(false);
    return;
  }
  for (int i = 0; i < total; ++i) {
    // Walk the rect up/down inside the header band so each push has a new y.
    const int y = baseY + ((i * 10) % 120);
    for (int row = 0; row < baseH; ++row) {
      memcpy(saved.get() + static_cast<size_t>(row) * rowBytes, fb + static_cast<size_t>(y + row) * rowBytes, rowBytes);
    }
    const bool black = (i & 1) == 0;
    for (int row = 0; row < baseH; ++row) {
      uint8_t* rp = fb + static_cast<size_t>(y + row) * rowBytes;
      for (int col = baseX; col < baseX + baseW; ++col) {
        const uint8_t mask = static_cast<uint8_t>(0x80u >> (col & 7));
        if (black) rp[col >> 3] &= static_cast<uint8_t>(~mask);
        else rp[col >> 3] |= mask;
      }
    }
    armScanWatchdog(3000);
    LOG_ERR("AREA", "areatest %d/%d start %d,%d %dx%d", i + 1, total, baseX, y, baseW, baseH);
    const long t0 = static_cast<long>(millis());
    renderer.displayPanelWindow(baseX, y, baseW, baseH, DisplayRefreshContext::ContinuousReading);
    disarmScanWatchdog();
    LOG_ERR("AREA", "areatest %d/%d done in %ldms", i + 1, total, static_cast<long>(millis()) - t0);
    for (int row = 0; row < baseH; ++row) {
      memcpy(fb + static_cast<size_t>(y + row) * rowBytes, saved.get() + static_cast<size_t>(row) * rowBytes, rowBytes);
    }
  }
  GfxRenderer::setAreaPushAllowed(false);
  // Resync the page and the panel baseline after the experiment.
  renderer.displayBuffer(HalDisplay::HALF_REFRESH, DisplayRefreshContext::ContinuousReading);
}

void EpubReaderActivity::debugCloseOverlay() {
  // Serial soak hook: the same path Back takes out of a sheet, so closing can be
  // counted (it must repaint the page exactly once and never sweep the cadence).
  if (overlay == Overlay::None) return;
  closeOverlayToPage();
}

void EpubReaderActivity::debugMoveRing(const int delta) {
  if (overlay == Overlay::None || !toolbarUi) return;
  const int count = overlay == Overlay::Contents
                        ? (contentsFilter_ != 0 && contentsRows_.empty() ? 1
                                                                        : static_cast<int>(contentsRows_.size()))
                    : overlay == Overlay::Text      ? kTextRowCount
                    : overlay == Overlay::Bookmarks ? static_cast<int>(cachedBookmarks.size())
                                                    : static_cast<int>(moreItems.size());
  if (count <= 0) return;
  panelIndex = std::clamp(panelIndex + delta, 0, count - 1);
  panelCursorShown = true;
  RenderLock lock;
  settleOverlayRefresh();
  renderOverlay();
  pushOverlayRefresh();
}

void EpubReaderActivity::debugOpenPanel(const int tool) {
  focusedTool = tool == 1 ? 0 : tool == 2 ? 1 : 3;
  // openOverlay() already paints and pushes the chrome over the live page.
  // requestUpdate() here would re-render the whole page first (and on an AA
  // page re-commit the gray frame), which is both slow and not what the real
  // touch/key path does.
  openOverlay(tool == 1 ? Overlay::Contents : tool == 2 ? Overlay::Text : Overlay::More);
}


void EpubReaderActivity::debugOpenPhraseSelection() {
  if (!section) return;
  // Serial-only (CMD:PHRASE): open the selection bar on the word nearest the
  // middle of the page, which is exactly what a long press produces.
  beginSelection(renderer.getScreenWidth() / 2, renderer.getScreenHeight() / 2);
}

void EpubReaderActivity::debugPageTurn(const bool forward) {
  if (!section) return;
  if (pageTurn(forward)) requestUpdate();
}

void EpubReaderActivity::debugDumpPage() {
  if (!section) {
    LOG_INF("ERS", "PAGEDUMP no section");
    return;
  }
  const int pageIndex = section->currentPage;
  auto page = section->loadPage(static_cast<uint16_t>(pageIndex));
  if (!page) {
    LOG_INF("ERS", "PAGEDUMP no page");
    return;
  }
#ifdef BOARD_HAS_PSRAM
  LOG_INF("ERS", "PAGEDUMP spine=%d page=%d/%u chapter=%lu", currentSpineIndex, pageIndex, section->pageCount,
          static_cast<unsigned long>(jjwxcChapterId_));
#else
  LOG_INF("ERS", "PAGEDUMP spine=%d page=%d/%u chapter=0", currentSpineIndex, pageIndex, section->pageCount);
#endif
  int lastPara = -1;
  for (const auto& element : page->elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    const TextBlock& block = *line.getBlock();
    const uint16_t para = block.getParagraphIndex();
    if (para != 0xFFFF) lastPara = para;
#ifdef BOARD_HAS_PSRAM
    LOG_INF("ERS", "  line y=%d para=%u final=%d words=%u total=%u", line.yPos, (unsigned)para,
            block.isParagraphFinal() ? 1 : 0, (unsigned)block.wordCount(), (unsigned)commentTotalFor(para));
#else
    LOG_INF("ERS", "  line y=%d para=%u final=%d words=%u total=0", line.yPos, (unsigned)para,
            block.isParagraphFinal() ? 1 : 0, (unsigned)block.wordCount());
#endif
  }
  const auto next = section->getParagraphIndexForPage(static_cast<uint16_t>(pageIndex + 1));
  LOG_INF("ERS", "  lastPara=%d nextPageStarts=%d", lastPara, next ? static_cast<int>(*next) : -1);
#ifdef BOARD_HAS_PSRAM
  LOG_INF("ERS", "  bubbles=%d", commentBubbleCount_);
  for (int i = 0; i < commentBubbleCount_; ++i) {
    const auto& b = commentBubbles_[i];
    LOG_INF("ERS", "    bubble para=%u style=%u rect=%d,%d %dx%d total=%u", static_cast<unsigned>(b.paragraphIndex),
            static_cast<unsigned>(b.style), b.x, b.y, b.w, b.h, static_cast<unsigned>(b.total));
  }
#endif
}

void EpubReaderActivity::debugDismissHint() {
  if (!gestureHintVisible) return;
  gestureHintVisible = false;
  SETTINGS.readerGestureHintSeen = 1;
  SETTINGS.saveToFile();
  requestUpdate();
}

void EpubReaderActivity::debugSetContentsFilter(const int filter) {
  contentsFilter_ = std::clamp(filter, 0, 2);
  if (overlay != Overlay::Contents) {
    debugOpenPanel(1);
    return;
  }
  rebuildContentsRows();
  panelIndex = std::max(0, contentsRowForToc(currentTocIndex()));
  if (toolbarUi) {
    toolbarUi->nav().reset(panelIndex);
    toolbarUi->nav().top = panelIndex;
  }
  requestUpdate();
}

void EpubReaderActivity::debugActivateContentsRow(const int row) {
  if (overlay != Overlay::Contents || !epub) return;
  const int tocIndex = contentsTocForRow(row);
  if (tocIndex < 0) return;
  const auto item = epub->getTocItem(tocIndex);
  if (item.spineIndex != -1) {
    RenderLock lock;
    clearDeferredReposition();
    currentSpineIndex = item.spineIndex;
    pendingAnchor = item.anchor;
    nextPageNumber = 0;
    section.reset();
  }
  overlay = Overlay::None;
  discardOverlayPage();
  requestUpdate();
}

void EpubReaderActivity::debugConfirm() {
  // Selection bar: CMD:PHRASE opens it, and a second Confirm activates the
  // focused chip -- the only way to reach the dictionary from the host, since a
  // 650 ms long press and a touch cannot be produced over serial.
  if (selectionMenuActive) {
    activateSelectionMenuChoice(selectionMenuChoice);
    return;
  }
  // Text grid: cells 1..4 open their value picker on Confirm, which is the
  // same path the device takes; nothing else is reproducible from serial.
  if (overlay == Overlay::Text && panelIndex >= 1 && panelIndex <= 4) {
    showTextRowPopup(panelIndex);
    requestUpdate();
  }
}

void EpubReaderActivity::debugSync() {
  if (!launchKOReaderSync()) {
    LOG_ERR("KOSync", "debug sync ignored: no credentials configured");
  }
}

void EpubReaderActivity::openOverlay(Overlay target) {
  mappedInput.resetHomeButtonInput();
  const Overlay previous = overlay;
  overlay = target;
  if (!toolbarUi) toolbarUi = makeUniqueNoThrow<ReaderToolbarUi>(renderer);
  if (!toolbarUi) {
    LOG_ERR("ERS", "OOM allocating reader toolbar");
    overlay = Overlay::None;
    return;
  }
  if (previous == Overlay::None) toolbarUi->begin();
  // Buttons show a cursor from the start; touch boards only once a button moves it.
  panelCursorShown = !mappedInput.hasTouch();
  switch (target) {
    case Overlay::Toolbar:
      focusedTool = 0;
      break;
    case Overlay::Contents: {
      focusedTool = 0;
      int focus = currentTocIndex();
      rebuildContentsRows();
#ifdef BOARD_HAS_PSRAM
      resolveJjwxcBook();
      if (jjwxcBook_ && jjwxcTocMeta_.empty()) {
        // renderOverlay() reads this vector on the render task; loading it here
        // must not overlap a frame that is still drawing the panel.
        RenderLock lock;
        loadJjwxcTocMeta();
      }
      if (pendingContentsFocus_ >= 0) focus = pendingContentsFocus_;
      pendingContentsFocus_ = -1;
#endif
      const int filteredRow = contentsRowForToc(focus);
      focus = filteredRow >= 0 ? filteredRow : 0;
      panelIndex = std::max(0, focus);
      // Fresh viewport opening on the current chapter, cursor shown or not.
      toolbarUi->nav().reset(panelIndex);
      toolbarUi->nav().top = panelIndex;
      break;
    }
    case Overlay::Text:
      static_assert(sizeof(SETTINGS.sdFontFamilyName) == 32);
      fontPreview.begin(SETTINGS.sdFontFamilyName, SETTINGS.fontPointSize, SETTINGS.sdFontFlashPreload != 0);
      panelIndex = 0;
      toolbarUi->nav().reset();
      break;
    case Overlay::Bookmarks:
      loadCachedBookmarks();
      if (!annotationsLoaded) loadAnnotations();
      panelIndex = 0;
      toolbarUi->nav().reset();
      break;
    case Overlay::More:
      panelIndex = 0;
      buildMoreActions();
      toolbarUi->nav().reset();
      break;
    default:
      break;
  }
  panelHoldJumped = false;

  // The page is already on screen and still in the framebuffer, so paint the
  // chrome straight onto it and push one refresh. requestUpdate() would
  // re-render the whole page first: slow, and visibly wrong, since that repaint
  // lands before the overlay does.
  if (section && !pageBufferStale) {
    // Serialize against the render task: renderBook may be mid-page (status
    // bar included) in the shared framebuffer, and painting the chrome from
    // the loop task at the same time interleaves the two frames.
    RenderLock lock;
    settleOverlayRefresh();
    if (previous == Overlay::None) {
      // Snapshot the clean page so stepping back from a panel to the toolbar
      // (and closing, where supported) can restore it without a re-render.
      overlayPageStored = renderer.storeBwBuffer();
#if FREEINK_DEVICE_EEGO_A4
      // The page under the chrome is a grayscale AA frame: its gray MSB plane
      // (DTM1) survives in the controller RAM and ghosts through the overlay
      // even after a full waveform (only DTM2 is rewritten). Write the BW page
      // into both planes so the chrome opens over a clean B/W state — the
      // frontlight panel's "refresh and become B/W" handoff. The close path
      // re-renders the AA page to restore the gray look.
      renderer.cleanupGrayscaleWithFrameBuffer();
#endif
    } else if (overlayPageStored) {
      // Overlay -> overlay: wipe the previous chrome (toolbar header, sheet,
      // progress row) back to the clean page so none of it shows around or
      // through the new sheet; re-store for the next transition. No baseline
      // resync: the glass still shows the old chrome, and the differential
      // must keep diffing against it to erase it.
      renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
      overlayPageStored = renderer.storeBwBuffer();
    }
    renderOverlay();
    // The snapshot/restore and chrome repaint leave 100+ KB of framebuffer
    // dirty in the PSRAM cache. The scan's feeder reads PSRAM too; flushing now
    // keeps those write-backs out of the scan (core-1 feeder starvation seen as
    // a line-queue underrun at prefill+queue depth).
    pushOverlayRefresh();
  } else {
    requestUpdate();  // no page in the framebuffer: renderBook() draws the overlay once it is
  }
}

// Close the overlay back to the reading page. Boards without the Xteink
// grayscale-AA pass restore the page snapshot and push one FAST refresh -- no
// re-render, no flash; Xteink boards re-render to restore the AA planes.
void EpubReaderActivity::closeOverlayToPage() {
  mappedInput.resetHomeButtonInput();
  overlay = Overlay::None;
  overlayPopup.dismiss();  // an option picker cannot outlive its panel
  toolbarUi.reset();       // ~1 KB of interaction table + props, only needed while open
  // A panel row toggled in place (image scaling) applies here and only here:
  // the snapshot below holds pixels decoded with the old filter, so drop it to
  // fall through to the re-render path instead of restoring them.
  if (imageScalingDirty) {
    imageScalingDirty = false;
    discardOverlayPage();
  }
#if FREEINK_DEVICE_EEGO_A4
  // The AA page return sits on top of the B/W chrome frame (openOverlay's
  // cleanup wrote both planes); force the reader's next render onto the full
  // waveform so the AA pass comes back clean — the frontlight panel's onExit
  // handoff.
  renderer.requestNextFullRefresh();
#endif
  if (!xteinkClassPanel() && overlayPageStored) {
    RenderLock lock;  // the render task shares the framebuffer
    settleOverlayRefresh();
    // No baseline resync: the glass shows the chrome, and erasing it needs
    // the differential to keep diffing against the last pushed frame.
    renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
    overlayPageStored = false;
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    return;
  }
  discardOverlayPage();
  requestUpdate();  // redraw the clean page
}

void EpubReaderActivity::renderOverlay() {
  if (!epub || !section || !toolbarUi) return;

  ReaderToolbarUi::Model model;
  model.screenWidth = static_cast<int16_t>(renderer.getScreenWidth());
  // The toolbar's tool pill is the button-navigation cursor: tap-first (same
  // convention as the panel lists), it only shows once a button has moved it.
  // Panels override below: there the pill marks the open panel on every board.
  model.activeTool = (overlay == Overlay::Toolbar && !panelCursorShown) ? -1 : focusedTool;
  // Strings the model points at live here until render() returns.
  std::string chapterTitle, pageInfo;

  // The scrub row heads both states (toolbar and every panel), so the chapter
  // title, the page/percent readout and the book progress are always set.
  chapterTitle = currentChapterTitle();
  {
    const int pageCount = section->estimatedTotalPages();
    const float chapterProgress =
        pageCount > 0 ? static_cast<float>(section->currentPage + 1) / static_cast<float>(pageCount) : 0.0f;
    const float bookProgress = epub->calculateProgress(currentSpineIndex, chapterProgress);
    pageInfo = std::to_string(section->currentPage + 1) + "/" + std::to_string(pageCount) + "   " +
               std::to_string(clampPercent(static_cast<int>(bookProgress * 100.0f + 0.5f))) + "%";
    model.chapterTitle = chapterTitle.c_str();
    model.pageInfo = pageInfo.c_str();
    model.progressPermille = static_cast<int>(bookProgress * 1000.0f + 0.5f);
  }

  if (overlay == Overlay::Toolbar) {
    toolbarUi->setModel(model);
    toolbarUi->render();
    return;
  }

  // Panels (Contents / Text / More): a bottom sheet over the page.
  model.panel = true;
  if (!mappedInput.hasTouch()) {
    model.denseRows = true;
  }
  // Tap-first: the cursor is only drawn once a button has moved it, so a
  // tapped row does not stay inverted after its action.
  model.selectedIndex = panelCursorShown ? panelIndex : -1;
  if (overlay == Overlay::Contents) {
    model.panelTitle = tr(STR_TOOL_CONTENTS);
    const bool emptyFiltered = contentsFilter_ != 0 && contentsRows_.empty();
    const int contentsCount = emptyFiltered ? 1 : static_cast<int>(contentsRows_.size());
    model.itemCount = contentsCount;
    model.contentsFilters = contentsFilterable();
    model.contentsFilterIndex = contentsFilter_;
#ifdef BOARD_HAS_PSRAM
    // JJWXC catalogs carry bare titles ("午夜便利店（二）"); the reader's own
    // nav is the only place every chapter is listed, so number the rows to
    // make a 300–1500-entry catalog scannable. Display-only: the EPUB's nav
    // titles stay untouched, so bookmarks and search do not inherit numbers.
    const bool numbered = jjwxcBook_;
#else
    const bool numbered = false;
#endif
    model.rowText = [this, numbered, emptyFiltered](int i) {
      if (emptyFiltered) return std::string(tr(STR_JJWXC_FILTER_EMPTY));
      const int toc = contentsTocForRow(i);
      if (toc < 0) return std::string();
      const auto item = epub->getTocItem(toc);
      const int depth = item.level > 1 ? (item.level - 1) * 2 : 0;
      std::string label = std::string(depth, ' ') + item.title;
      if (numbered) {
        char prefix[12];
        snprintf(prefix, sizeof(prefix), "%d. ", toc + 1);
        label.insert(0, prefix);
      }
      return label;
    };
    // The current chapter is the leading bar now; the old tail "current
    // chapter" text would collide with the state/action chip.
    model.rowValue = [](int) { return std::string(); };
    model.currentChapterIndex = contentsRowForToc(currentTocIndex());
#ifdef BOARD_HAS_PSRAM
    if (jjwxcBook_) {
      model.contentsUpdateAction = true;
      model.rowTail = [this](int row) -> ReaderToolbarUi::RowTail {
        const int tocIndex = contentsTocForRow(row);
        if (tocIndex < 0 || static_cast<size_t>(tocIndex) >= jjwxcTocMeta_.size()) return {};
        const auto& meta = jjwxcTocMeta_[static_cast<size_t>(tocIndex)];
        static constexpr ReaderToolbarUi::TailBadge kBadge[] = {
            ReaderToolbarUi::TailBadge::None, ReaderToolbarUi::TailBadge::Free, ReaderToolbarUi::TailBadge::Vip,
            ReaderToolbarUi::TailBadge::VipYen, ReaderToolbarUi::TailBadge::Lock};
        static constexpr ReaderToolbarUi::TailAction kAction[] = {
            ReaderToolbarUi::TailAction::None, ReaderToolbarUi::TailAction::Download,
            ReaderToolbarUi::TailAction::Refresh, ReaderToolbarUi::TailAction::None};
        const booksource::RowTail tail = booksource::rowTailFor(meta.state, meta.isVip != 0);
        return {kBadge[static_cast<size_t>(tail.badge)], kAction[static_cast<size_t>(tail.action)]};
      };
    }
#endif
  } else if (overlay == Overlay::Text) {
    model.panelTitle = tr(STR_TOOL_TEXT);
    model.itemCount = kTextRowCount;
    model.rowText = [this](int i) { return textRowName(i); };
    model.rowValue = [this](int i) { return textRowValue(i); };
  } else if (overlay == Overlay::Bookmarks) {
    // One panel, two chips. Bookmarks and annotations share the row layout, the
    // fixed action strip and the tail delete button; only the content differs,
    // which is what keeps the two lists visually identical.
    const int bookmarkCount = static_cast<int>(cachedBookmarks.size());
    const int annotationCount = static_cast<int>(annotations_.size());
    model.bookmarkChips = true;
    model.annotationsChip = bookmarksPanelAnnotations;
    model.bookmarkCount = bookmarkCount;
    model.annotationCount = annotationCount;
    if (bookmarksPanelAnnotations) {
      model.panelTitle = tr(STR_ANNOTATIONS);
      model.annotationExportAction = true;
      model.itemCount = annotationCount > 0 ? annotationCount : 1;
      model.rowText = [this, annotationCount](int i) {
        if (annotationCount == 0) return std::string(tr(STR_NO_ANNOTATIONS));
        const auto& entry = annotations_[static_cast<size_t>(i)];
        return entry.note.empty() ? entry.quote : entry.note;
      };
      model.rowValue = [this, annotationCount](int i) {
        if (annotationCount == 0) return std::string();
        // An annotation is keyed to a spine position, not to a page in the
        // current section, so the value names the chapter instead of a percent.
        return std::string("#") + std::to_string(annotations_[static_cast<size_t>(i)].spineIndex + 1);
      };
      model.rowTail = [annotationCount](int i) -> ReaderToolbarUi::RowTail {
        return {ReaderToolbarUi::TailBadge::None, i < annotationCount ? ReaderToolbarUi::TailAction::Delete
                                                                     : ReaderToolbarUi::TailAction::None};
      };
      model.currentChapterIndex = -1;
    } else {
      model.panelTitle = tr(STR_BOOKMARKS);
      // The page action is the fixed strip above the list (the same chrome the
      // JJWXC Contents panel uses for "update chapter list"), not a fake first
      // row. Every row below it is a bookmark and only jumps; its tail carries
      // the delete button. An empty list still gets one "No bookmarks" row so
      // the panel is never blank.
      model.bookmarkAction = true;
      model.bookmarkActionRemove = currentPageBookmarked;
      model.itemCount = bookmarkCount > 0 ? bookmarkCount : 1;
      model.rowText = [this, bookmarkCount](int i) {
        if (bookmarkCount == 0) return std::string(tr(STR_NO_BOOKMARKS));
        const auto& bookmark = cachedBookmarks[static_cast<size_t>(i)];
        return bookmark.name.empty() ? bookmark.summary : bookmark.name;
      };
      model.rowValue = [this, bookmarkCount](int i) {
        if (bookmarkCount == 0) return std::string();
        char percent[8];
        snprintf(percent, sizeof(percent), "%d%%",
                 static_cast<int>(cachedBookmarks[static_cast<size_t>(i)].percentage * 100.0f + 0.5f));
        return std::string(percent);
      };
      model.rowTail = [bookmarkCount](int i) -> ReaderToolbarUi::RowTail {
        return {ReaderToolbarUi::TailBadge::None, i < bookmarkCount ? ReaderToolbarUi::TailAction::Delete
                                                                   : ReaderToolbarUi::TailAction::None};
      };
      model.currentChapterIndex = currentBookmarkIndex();
    }
  } else {
    model.panelTitle = tr(STR_TOOL_MORE);
    model.itemCount = static_cast<int>(moreItems.size());
    model.rowText = [this](int i) { return moreRowName(i); };
    model.rowValue = [this](int i) { return moreRowValue(i); };
    model.rowCheckboxContext = this;
    model.rowCheckbox = [](void* ctx, int i, freeink::ui::ListItem& item) {
      const auto* self = static_cast<EpubReaderActivity*>(ctx);
      using MA = EpubReaderMenuActivity::MenuAction;
      const auto action = self->moreItems[i].action;
      if (action == MA::NIGHT_MODE) GUI.setCheckboxRow(item, SETTINGS.screenInverted);
      if (action == MA::FRONTLIGHT) GUI.setCheckboxRow(item, Frontlight.isOn());
    };
  }
  toolbarUi->setModel(model);
  toolbarUi->render();
}

void EpubReaderActivity::handleOverlayInput() {
  if (!toolbarUi) return;

  // A modal option picker over the panel owns all input while open.
  if (overlayPopup.isActive()) {
    overlayPopup.handleInput(mappedInput, [this] {
      if (overlayPopup.isActive()) {
        paintOverlayPopup();  // highlight moved
        return;
      }
      // Dismissed or selected: erase the dialog -- clean page back, then the
      // panel over it (the dialog can overhang the sheet onto the page).
      RenderLock lock;
      settleOverlayRefresh();
      if (overlayPageStored) {
        renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
        overlayPageStored = renderer.storeBwBuffer();
        renderOverlay();
        pushOverlayRefresh();
      } else {
        requestUpdate();
      }
    });
    return;
  }
  const auto fastRedraw = [this] {
    RenderLock lock;  // the render task shares the framebuffer
    settleOverlayRefresh();
    renderOverlay();
    pushOverlayRefresh();
  };

  const bool textBook = Txt::isTxtOrMd(epub->getSourcePath());
  const int chapterCount = textBook ? epub->getTocItemsCount() : epub->getSpineItemsCount();
  const int chapterIndex = currentChapterIndex();
  const auto gotoChapter = [this](int target) {
    // Shared with the tap zones (gotoChapterIndex): TXT/MD chapters are anchors
    // inside one spine, so they cannot be reached by stepping the spine.
    gotoChapterIndex(target);
    requestUpdate();
  };
  const auto toolOverlay = [](int tool) {
    return tool == 0   ? Overlay::Contents
           : tool == 1 ? Overlay::Text
           : tool == 2 ? Overlay::Bookmarks
                       : Overlay::More;
  };

  // Touch first: FreeInkUI routes the frame against the tap targets the last
  // render registered and hands back the action it mapped to.
  const auto routed = toolbarUi->route(mappedInput);

  // Grabber gestures: up on the toolbar's grabber opens the chapter list, down
  // on a panel's grabber collapses to the toolbar. Other swipes remain list
  // scrolling. (Device feedback: Back now leaves the reading surface entirely.)
  int swipeSx = 0;
  int swipeSy = 0;
  int swipeEx = 0;
  int swipeEy = 0;
  const bool hasSwipeGeometry = mappedInput.wasSwipeGeometry(swipeSx, swipeSy, swipeEx, swipeEy);
  const auto swipeDir = mappedInput.wasSwipe();
  const bool grabberSwipe =
      hasSwipeGeometry && swipeSy >= toolbarUi->sheetTop() && swipeSy < toolbarUi->grabberZoneBottom();

  // --- Toolbar ---
  if (overlay == Overlay::Toolbar) {
    if (grabberSwipe && swipeDir == MappedInputManager::SwipeDir::Up) {
      focusedTool = 0;
      openOverlay(Overlay::Contents);
      return;
    }
    switch (routed.event) {
      case ReaderToolbarUi::Event::Dismiss:
        closeOverlayToPage();
        return;
      case ReaderToolbarUi::Event::Tool:
        focusedTool = routed.value;
        openOverlay(toolOverlay(focusedTool));
        return;
      case ReaderToolbarUi::Event::PrevChapter:
        gotoChapter(chapterIndex - 1);
        return;
      case ReaderToolbarUi::Event::NextChapter:
        gotoChapter(chapterIndex + 1);
        return;
      case ReaderToolbarUi::Event::Scrub:
        gotoChapter(static_cast<int>(
            (static_cast<float>(routed.permille) / 1000.0f) * static_cast<float>(chapterCount - 1) + 0.5f));
        return;
      default:
        break;
    }
    if (routed.routed) return;  // a touch frame the chrome consumed (or dead space)

    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      closeOverlayToPage();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Left)) {
      focusedTool = (focusedTool + 3) % 4;
      panelCursorShown = true;
      fastRedraw();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Right)) {
      focusedTool = (focusedTool + 1) % 4;
      panelCursorShown = true;
      fastRedraw();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      openOverlay(toolOverlay(focusedTool));
      return;
    }
    const bool prev = mappedInput.wasReleased(MappedInputManager::Button::Up);
    const bool next = mappedInput.wasReleased(MappedInputManager::Button::Down);
    if (prev || next) {
      gotoChapter(chapterIndex + (next ? 1 : -1));
    }
    return;
  }

  // --- Panels (Contents / Text / More) ---
  const int count = overlay == Overlay::Contents
                        ? (contentsFilter_ != 0 && contentsRows_.empty()
                               ? 1
                               : static_cast<int>(contentsRows_.size()))
                    : overlay == Overlay::Text    ? kTextRowCount
                    : overlay == Overlay::Bookmarks ? static_cast<int>(cachedBookmarks.size())
                                                  : static_cast<int>(moreItems.size());
  const int pageRows = std::max(1, toolbarUi->visibleRows());

  // Activate the highlighted row: change a value / jump to a chapter / run an
  // action. Shared by the Confirm button and a row tap.
  const auto activateRow = [this, count, &fastRedraw] {
    if (panelIndex < 0 || panelIndex >= count) return;
    if (overlay == Overlay::Text) {
      if (panelIndex == 0) {
        // Full font picker (built-in + SD fonts, live preview) -- the same
        // screen Settings uses; a popup cannot scroll a long font list.
        overlay = Overlay::None;
        overlayPopup.dismiss();
        discardOverlayPage();
        {
          RenderLock lock;
          settleOverlayRefresh();
        }
        auto textSettings = makeUniqueNoThrow<TextSettingsActivity>(
            renderer, mappedInput, &sdFontSystem.registry(), TextSettingsActivity::Tab::Family,
            TextSettingsActivity::InitialFontState::Unchanged, TextSettingsActivity::StartMode::PreviewOnly);
        if (!textSettings) {
          LOG_ERR("ERS", "OOM allocating text settings");
          overlay = Overlay::Text;
          return;
        }
        startActivityForResult(std::move(textSettings), [this](const ActivityResult&) {
          applyReaderTextSettings();
          overlay = Overlay::Text;  // back to the Text panel
          panelIndex = 0;
          if (toolbarUi) toolbarUi->begin();  // the picker drew its own FUI screen
          requestUpdate();                    // re-render page + Text panel
        });
      } else {
        // Value cells open the Settings-style picker; the grid's own 56x56
        // step buttons (ACTION_STEP_MINUS/PLUS) are the fast path. Switch
        // cells toggle in place, and the last cell restores the defaults.
        if (panelIndex >= 1 && panelIndex <= 4) {
          showTextRowPopup(panelIndex);
        } else if (panelIndex == 5 || panelIndex == 6) {
          toggleReaderSwitch(panelIndex);
          fastRedraw();
        } else if (panelIndex == 7) {
          restoreReaderDefaults();
        }
      }
    } else if (overlay == Overlay::Contents) {
      const int tocIndex = contentsTocForRow(panelIndex);
      if (tocIndex < 0) return;
      const auto item = epub->getTocItem(tocIndex);
      if (item.spineIndex != -1) {
        RenderLock lock;
        clearDeferredReposition();
        currentSpineIndex = item.spineIndex;
        pendingAnchor = item.anchor;
        nextPageNumber = 0;
        section.reset();
      }
      overlay = Overlay::None;
      discardOverlayPage();
      requestUpdate();
    } else if (overlay == Overlay::Bookmarks) {
      if (bookmarksPanelAnnotations) {
        if (panelIndex < 0 || static_cast<size_t>(panelIndex) >= annotations_.size()) return;
        const auto& entry = annotations_[static_cast<size_t>(panelIndex)];
        ProgressChangeResult sync{};
        sync.hasSavedProgress = true;
        sync.hasVisibleTextOffset = true;
        sync.visibleTextOffset = entry.startOffset;
        sync.spineIndex = entry.spineIndex;
        overlay = Overlay::None;
        discardOverlayPage();
        applyProgressChange(sync);
        return;
      }
      // The page action is the fixed strip above the list, so a row index is
      // the bookmark index again (the old +1 offset is what made taps land on
      // the wrong entry).
      const size_t bookmarkIndex = static_cast<size_t>(panelIndex);
      if (panelIndex < 0 || bookmarkIndex >= cachedBookmarks.size()) return;
      const auto& bookmark = cachedBookmarks[bookmarkIndex];
      ProgressChangeResult sync{};
      sync.xpath = bookmark.xpath;
      sync.percentage = bookmark.percentage;
      sync.hasSavedProgress = true;
      sync.hasVisibleTextOffset = bookmark.hasVisibleTextOffset;
      sync.visibleTextOffset = bookmark.visibleTextOffset;
      // The offset is spine-relative, so carry its spine even when the legacy
      // page hints are stale. The jump validates the index.
      sync.spineIndex = bookmark.computedSpineIndex;
      if (bookmark.computedChapterPageCount > 0 && bookmark.computedChapterProgress < bookmark.computedChapterPageCount &&
          bookmark.computedSpineIndex < epub->getSpineItemsCount()) {
        sync.page = bookmark.computedChapterProgress;
        sync.totalPages = bookmark.computedChapterPageCount;
      }
      overlay = Overlay::None;
      discardOverlayPage();
      applyProgressChange(sync);
    } else if (overlay == Overlay::More) {
      activateMoreRow(panelIndex);
    }
  };

  // Steps up to the toolbar -- the Back button and a tap on the page above
  // the sheet.
  const auto dismissPanel = [this, &fastRedraw] {
    overlay = Overlay::Toolbar;
    // Restore the snapshotted page under the toolbar instead of re-rendering
    // it (2+ refreshes -> one FAST). Re-store right away so another panel
    // round-trip can restore again.
    if (overlayPageStored) {
      {
        RenderLock lock;  // the render task shares the framebuffer
        settleOverlayRefresh();
        // No baseline resync: the glass shows the panel, and erasing it needs
        // the differential to keep diffing against the last pushed frame.
        renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
        overlayPageStored = renderer.storeBwBuffer();
      }
      fastRedraw();  // takes its own RenderLock
      return;
    }
    requestUpdate();
  };

  // Pages the list by one screen of rows through the nav (measured page size,
  // no-op at the ends). A shown cursor rides along so the buttons continue
  // from what is visible; on touch boards only the viewport moves.
  const auto pageList = [this, count, pageRows, &fastRedraw](int direction) {
    if (count <= 0) return;
    const bool moved = toolbarUi->nav().scrollBy(direction * pageRows, count);
    if (panelCursorShown) {
      panelIndex = std::clamp(panelIndex + direction * pageRows, 0, count - 1);
      fastRedraw();
      return;
    }
    if (moved) fastRedraw();
  };

  switch (routed.event) {
    case ReaderToolbarUi::Event::Dismiss:
      dismissPanel();
      return;
    case ReaderToolbarUi::Event::ContentsFilter:
      if (overlay == Overlay::Contents) {
        contentsFilter_ = std::clamp(routed.value, 0, 2);
        rebuildContentsRows();
        const int currentRow = contentsRowForToc(currentTocIndex());
        panelIndex = currentRow >= 0 ? currentRow : 0;
        if (toolbarUi) {
          toolbarUi->nav().reset(panelIndex);
          toolbarUi->nav().top = panelIndex;
        }
        requestUpdate();
      }
      return;
    case ReaderToolbarUi::Event::TextStepMinus:
    case ReaderToolbarUi::Event::TextStepPlus:
      if (overlay == Overlay::Text) {
        stepTextRow(routed.value, routed.event == ReaderToolbarUi::Event::TextStepMinus ? -1 : 1);
      }
      return;
    case ReaderToolbarUi::Event::TextDone:
      if (overlay == Overlay::Text) closeOverlayToPage();
      return;
    case ReaderToolbarUi::Event::UpdateList:
      // Fixed Contents strip: fetch the catalogue, then always repackage so
      // new chapters appear as placeholders and old nav suffixes disappear.
#ifdef BOARD_HAS_PSRAM
      // PSRAM-only entry: the JJWXC app is compiled out without PSRAM (C3).
      openJjwxcUpdate(/*currentChapter=*/false, /*returnToContents=*/true);
#endif
      return;
    case ReaderToolbarUi::Event::Tool: {
      // Sheet-bottom tool switcher: hop straight to another panel.
      const Overlay target = toolOverlay(routed.value);
      if (target != overlay) {
        focusedTool = routed.value;
        openOverlay(target);
      }
      return;
    }
    case ReaderToolbarUi::Event::BookmarkAction:
      if (overlay == Overlay::Bookmarks) {
        addBookmark();
        loadCachedBookmarks();  // refresh rows, the page flag and the strip label
        panelIndex = 0;
        panelCursorShown = false;
      }
      return;
    case ReaderToolbarUi::Event::BookmarkChip:
      if (overlay == Overlay::Bookmarks && bookmarksPanelAnnotations) {
        bookmarksPanelAnnotations = false;
        panelIndex = 0;
        panelCursorShown = false;
        requestUpdate();
      }
      return;
    case ReaderToolbarUi::Event::AnnotationChip:
      if (overlay == Overlay::Bookmarks && !bookmarksPanelAnnotations) {
        bookmarksPanelAnnotations = true;
        panelIndex = 0;
        panelCursorShown = false;
        requestUpdate();
      }
      return;
    case ReaderToolbarUi::Event::ExportAnnotations:
      if (overlay == Overlay::Bookmarks && bookmarksPanelAnnotations) exportAnnotations();
      return;
    case ReaderToolbarUi::Event::ChapterAction:
      if (overlay == Overlay::Bookmarks && bookmarksPanelAnnotations) {
        // Row-tail delete in the annotation list: same one-tap contract as a
        // bookmark's, and the file is rewritten atomically.
        if (routed.value >= 0 && static_cast<size_t>(routed.value) < annotations_.size()) {
          annotations_.erase(annotations_.begin() + routed.value);
          saveAnnotations();
          panelIndex = std::min(panelIndex, std::max(0, static_cast<int>(annotations_.size()) - 1));
          requestUpdate();
        }
        return;
      }
      if (overlay == Overlay::Bookmarks) {
        // Row-tail delete: no confirmation, the bookmark is one tap from being
        // re-added and the popup reports it.
        if (routed.value >= 0 && static_cast<size_t>(routed.value) < cachedBookmarks.size()) {
          cachedBookmarks.erase(cachedBookmarks.begin() + routed.value);
          if (!BookmarkFile::save(epub->getSourcePath(), cachedBookmarks)) LOG_ERR("ERS", "Failed to save bookmarks");
          bookmarkRemoved = true;
          showBookmarkMessage = true;
          bookmarkMessageTime = millis();
          loadCachedBookmarks();
          panelIndex = std::min(panelIndex, std::max(0, static_cast<int>(cachedBookmarks.size()) - 1));
          requestUpdate();
        }
        return;
      }
#ifdef BOARD_HAS_PSRAM
      if (overlay == Overlay::Contents) activateJjwxcChapterChip(contentsTocForRow(routed.value));
#endif
      return;
    case ReaderToolbarUi::Event::Row:
      // A tap on the right-edge strip pages the sheet instead (upper half =
      // previous page, lower half = next): swipes are unreliable on etched
      // glass, and a long contents list needs a fast way through.
      if (routed.x >= renderer.getScreenWidth() - 44) {
        pageList(routed.y >= renderer.getScreenHeight() - (renderer.getScreenHeight() * 62) / 200 ? 1 : -1);
        return;
      }
      panelIndex = routed.value;
      panelCursorShown = false;
      // The type grid's steppers are their own 56x56 hits (ACTION_STEP_*);
      // a tap on the cell body opens the picker / toggles, not a step.
      activateRow();
      return;
    default:
      break;
  }
  // Swipe up/down pages the list, unless the gesture started on the grabber:
  // dragging that down collapses this panel back to the toolbar.
  if (grabberSwipe && swipeDir == MappedInputManager::SwipeDir::Down) {
    dismissPanel();
    return;
  }
  // Checked before the routed-frame return: FUI routes every touch frame over
  // the sheet, so a swipe's frames count as routed (without dispatching -- too
  // much travel for a tap) and the gesture would otherwise never be seen.
  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
    pageList(swipe == MappedInputManager::SwipeDir::Up ? 1 : -1);
    return;
  }
  if (routed.routed) return;  // consumed by the chrome (title band, dead space)

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    closeOverlayToPage();
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateRow();
    return;
  }

  // Up/Down (side) and Left/Right (front) move the cursor: a tap steps one
  // row, holding past PANEL_HOLD_MS jumps PANEL_HOLD_STEP rows in one go, which
  // is how you cross a hundreds-of-chapters contents list without a press per
  // row. The jump fires once on the hold and swallows the release that ends it,
  // so it never doubles up with the tap step.
  // D5: in the Text panel, Left/Right are the value steppers (press fires,
  // holding repeats); Up/Down still move the cursor. The releases are
  // consumed here so the cursor block below never double-fires.
  if (overlay == Overlay::Text && count > 0 && panelIndex >= 1 && panelIndex <= 4) {
    const auto heldStep = [this](const MappedInputManager::Button button, const int direction) {
      if (mappedInput.wasPressed(button)) {
        lastTextStepMs = millis();
        stepTextRow(panelIndex, direction);
        return true;
      }
      if (mappedInput.isPressed(button) && millis() - lastTextStepMs >= kTextStepRepeatMs) {
        lastTextStepMs = millis();
        stepTextRow(panelIndex, direction);
        return true;
      }
      return false;
    };
    if (heldStep(MappedInputManager::Button::Right, 1)) return;
    if (heldStep(MappedInputManager::Button::Left, -1)) return;
    if (mappedInput.wasReleased(MappedInputManager::Button::Left) ||
        mappedInput.wasReleased(MappedInputManager::Button::Right)) {
      return;
    }
  }

  if (count > 0) {
    const bool up = mappedInput.isPressed(MappedInputManager::Button::Up) ||
                    mappedInput.isPressed(MappedInputManager::Button::Left);
    const bool down = mappedInput.isPressed(MappedInputManager::Button::Down) ||
                      mappedInput.isPressed(MappedInputManager::Button::Right);
    if (!panelHoldJumped && (up || down) && mappedInput.getHeldTime() >= PANEL_HOLD_MS) {
      const int step = down ? PANEL_HOLD_STEP : -PANEL_HOLD_STEP;
      panelIndex = std::clamp(panelIndex + step, 0, count - 1);
      panelHoldJumped = true;
      panelCursorShown = true;
      fastRedraw();
      return;
    }

    const bool releasedUp = mappedInput.wasReleased(MappedInputManager::Button::Up) ||
                            mappedInput.wasReleased(MappedInputManager::Button::Left);
    const bool releasedDown = mappedInput.wasReleased(MappedInputManager::Button::Down) ||
                              mappedInput.wasReleased(MappedInputManager::Button::Right);
    if (releasedUp || releasedDown) {
      if (!panelHoldJumped) {
        panelIndex = releasedUp ? ButtonNavigator::previousIndex(panelIndex, count)
                                : ButtonNavigator::nextIndex(panelIndex, count);
        panelCursorShown = true;
        fastRedraw();
      }
      panelHoldJumped = false;
    }
  }
}

// First paint of the option picker over the panel (and highlight repaints).
// The dialog draws over the current framebuffer without clearing; erasing it
// on dismissal is the popup gate's restore in handleOverlayInput().
void EpubReaderActivity::paintOverlayPopup() {
  RenderLock lock;
  settleOverlayRefresh();
  overlayPopup.render(renderer);
  // Dialog-only presentation: if a 16-level text pass is still open it commits
  // that front (no GC16 under the dialog, no full-refresh flash); otherwise a
  // TransientUi push that never inherits a pending GC16 promotion.
  renderer.presentOverlay();
}

void EpubReaderActivity::applyReaderTextSettings() {
  {
    RenderLock lock;
    if (section) {
      rememberCurrentContentOffset();
      cachedSpineIndex = currentSpineIndex;
      cachedChapterTotalPageCount = section->pageCount;
      nextPageNumber = section->currentPage;
    }
    // Release the old parser and page table before settings serialization needs heap.
    section.reset();  // force re-pagination with the new settings
  }
  SETTINGS.saveToFile();
  // (Re)load or unload the selected SD-card font for the current family/size.
  // The reader otherwise only loads SD fonts on book open, so without this an
  // in-reader font change wouldn't take effect until re-opening the book.
  // Locked because the render task can load or unload SD font variants too.
  RenderLock lock;
  sdFontSystem.ensureLoaded(renderer);
  emoji_font::setPointSize(renderer, SETTINGS.fontPointSize);
  // The section's cached per-line font ids were resolved against the old reader
  // face; the next section build must resolve against the new one.
  blockFonts.reset();
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
  // Drop the old block-size pins so the configure() below can release those faces;
  // the next section build re-pins the sizes it actually needs.
  system_font_pack::releasePinnedPointSizes();
  // A new point size needs its vector face before the page is laid out.
  typography::apply(renderer, SETTINGS.uiFontScale);
#endif
}

void EpubReaderActivity::finishFontPreview() {
  const auto* family = sdFontSystem.registry().findFamily(SETTINGS.sdFontFamilyName);
  const auto* file = family ? family->findNearestSize(SETTINGS.fontPointSize) : nullptr;
  const bool supportsPreload = !family || !family->vector;
  char fontPath[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
  const bool havePath = file && family && family->filePath(*file, fontPath, sizeof(fontPath));
  const auto check =
      havePath && supportsPreload ? SdCardFontCache::preflight(fontPath) : SdCardFontCache::Result::InvalidFont;
  const auto decision = fontPreview.finish(SETTINGS.sdFontFamilyName, SETTINGS.fontPointSize,
                                           check == SdCardFontCache::Result::AlreadyCached, supportsPreload);
  switch (decision) {
    case ReaderFontPreview::Decision::Keep:
      return;
    case ReaderFontPreview::Decision::Enable: {
      RenderLock lock;
      const bool reload = SETTINGS.sdFontFlashPreload == 0;
      SETTINGS.sdFontFlashPreload = 1;
      // ensureLoaded's same-family/size fast path does not change the source.
      if (reload) sdFontSystem.releaseLoadedFont(renderer);
      sdFontSystem.ensureLoaded(renderer);
      break;
    }
    case ReaderFontPreview::Decision::Disable:
    case ReaderFontPreview::Decision::Ask:
      SETTINGS.sdFontFlashPreload = 0;
      break;
  }
  SETTINGS.saveToFile();
  if (decision != ReaderFontPreview::Decision::Ask) return;

  if (check == SdCardFontCache::Result::TooLarge) {
    {
      RenderLock lock;
      fontPromptState = FontPromptState::TooLarge;
    }
    requestUpdateAndWait();
    fontNoticeStartedAt = millis();
    return;
  }
  {
    RenderLock lock;
    fontPromptState = FontPromptState::Asking;
    fontPromptWaitForBackRelease = mappedInput.isPressed(MappedInputManager::Button::Back);
    if (check == SdCardFontCache::Result::Ok) {
      constexpr StrId options[] = {StrId::STR_FONT_PRELOAD_START, StrId::STR_FONT_PRELOAD_SKIP};
      overlayPopup.show(StrId::STR_FONT_PRELOAD_CONFIRM, options, static_cast<int>(std::size(options)), 0,
                        [this](int index) {
                          RenderLock lock;
                          if (index == 0) fontPromptState = FontPromptState::Accepted;
                        },
                        true);
    } else {
      constexpr StrId options[] = {StrId::STR_OK_BUTTON};
      overlayPopup.show(fontpreload::failureMessage(check), options, static_cast<int>(std::size(options)), 0, {});
    }
  }
  requestUpdate();
}

void EpubReaderActivity::handleFontPreloadPrompt() {
  if (fontPromptState == FontPromptState::TooLarge) {
    if (millis() - fontNoticeStartedAt >= fontpreload::NOTICE_DURATION_MS) {
      for (uint8_t button = 0; button < MappedInputManager::kButtonCount; ++button) {
        if (mappedInput.isPressed(static_cast<MappedInputManager::Button>(button))) return;
      }
      int x = 0, y = 0;
      if (mappedInput.isScreenTouchHeld(x, y)) return;
      {
        RenderLock lock;
        fontPromptState = FontPromptState::Idle;
      }
      requestUpdate();
    }
    return;
  }
  if (fontPromptWaitForBackRelease) {
    fontPromptWaitForBackRelease = mappedInput.isPressed(MappedInputManager::Button::Back);
    return;  // Consume the inherited release as well as the hold.
  }
  overlayPopup.handleInput(mappedInput, [this] { requestUpdate(); });
  if (overlayPopup.isActive()) return;

  const bool accepted = fontPromptState == FontPromptState::Accepted;
  {
    RenderLock lock;
    fontPromptState = FontPromptState::Idle;
    overlayPopup.dismiss();
  }
  if (!accepted) {
    requestUpdate();
    return;
  }

  // ActivityManager owns this existing progress activity across loop frames;
  // stack storage cannot outlive this call. No second font/cache buffer is added.
  auto preload = makeUniqueNoThrow<TextSettingsActivity>(
      renderer, mappedInput, &sdFontSystem.registry(), TextSettingsActivity::Tab::Family,
      TextSettingsActivity::InitialFontState::Changed, TextSettingsActivity::StartMode::PreloadThenExit);
  if (!preload) {
    LOG_ERR("ERS", "OOM allocating font preload activity (%zu bytes)", sizeof(TextSettingsActivity));
    SETTINGS.sdFontFlashPreload = 0;
    SETTINGS.saveToFile();
    requestUpdate();
    return;
  }
  startActivityForResult(std::move(preload), [this](const ActivityResult&) {
    {
      RenderLock lock;
      // Also covers a cache that became valid between the prompt and preload.
      sdFontSystem.releaseLoadedFont(renderer);
      sdFontSystem.ensureLoaded(renderer);
    }
    lastPageTurnTime = millis();
    requestUpdate();
  });
}

// The More panel carries everything the classic list menu offers except the
// two entries that have their own tool (chapters -> Contents, text -> Text).
void EpubReaderActivity::buildMoreActions() {
  using MA = EpubReaderMenuActivity::MenuAction;
#ifdef BOARD_HAS_PSRAM
  resolveJjwxcBook();
  const bool isJjwxc = jjwxcBook_;
#else
  const bool isJjwxc = false;
#endif
  EpubReaderMenuActivity::buildMenuItems(moreItems, !currentPageFootnotes.empty(), !cachedBookmarks.empty(), isJjwxc);
  // "Toggle Bookmark" never said whether the tap would add or remove one. Name
  // the action the row will actually perform on this page.
  for (auto& item : moreItems) {
    if (item.action == MA::TOGGLE_BOOKMARK) {
      item.labelId = currentPageBookmarked ? StrId::STR_REMOVE_BOOKMARK : StrId::STR_ADD_BOOKMARK;
    }
  }
  moreItems.erase(std::remove_if(moreItems.begin(), moreItems.end(),
                                 [](const auto& item) {
                                   return item.action == MA::SELECT_CHAPTER || item.action == MA::TEXT_SETTINGS ||
                                          item.action == MA::JJWXC_UPDATE_CURRENT ||
                                          item.action == MA::JJWXC_UPDATE_LIST;
                                 }),
                  moreItems.end());
}

std::string EpubReaderActivity::moreRowName(int row) const {
  return row >= 0 && row < static_cast<int>(moreItems.size()) ? I18N.get(moreItems[row].labelId) : "";
}

std::string EpubReaderActivity::moreRowValue(int row) const {
  using MA = EpubReaderMenuActivity::MenuAction;
  static constexpr StrId kOrient[] = {StrId::STR_PORTRAIT, StrId::STR_LANDSCAPE_CW, StrId::STR_ORIENTATION_INVERTED,
                                      StrId::STR_LANDSCAPE_CCW};
  static_assert(std::size(kOrient) == CrossPointSettings::ORIENTATION_COUNT, "orientation labels");
  if (row < 0 || row >= static_cast<int>(moreItems.size())) return "";
  switch (moreItems[row].action) {
    case MA::ROTATE_SCREEN:
      return I18N.get(kOrient[SETTINGS.orientation % CrossPointSettings::ORIENTATION_COUNT]);
    case MA::AUTO_PAGE_TURN:
      return (autoTurnOption == 0 || autoTurnOption >= static_cast<int>(std::size(PAGE_TURN_RATES)))
                 ? std::string(tr(STR_STATE_OFF))
                 : std::to_string(PAGE_TURN_RATES[autoTurnOption]);
    case MA::NIGHT_MODE:
      return SETTINGS.screenInverted ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
    case MA::FRONTLIGHT:
      return Frontlight.isOn() ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
    case MA::IMAGE_SCALING: {
      // Same labels the reader menu's option popup offers, so the row's value
      // and the popup's highlighted entry always agree.
      static constexpr StrId kScaling[] = {StrId::STR_IMAGE_SCALING_NEAREST, StrId::STR_IMAGE_SCALING_BILINEAR};
      static_assert(std::size(kScaling) == CrossPointSettings::IMAGE_SCALING_COUNT, "image scaling labels");
      const size_t mode = SETTINGS.imageScaling < CrossPointSettings::IMAGE_SCALING_COUNT ? SETTINGS.imageScaling : 0;
      return I18N.get(kScaling[mode]);
    }
    default:
      return "";
  }
}

void EpubReaderActivity::activateMoreRow(int row) {
  using MA = EpubReaderMenuActivity::MenuAction;
  if (row < 0 || row >= static_cast<int>(moreItems.size())) return;
  {
    RenderLock lock;  // several actions launch screens that paint the framebuffer
    settleOverlayRefresh();
  }
  const auto action = moreItems[row].action;
  // In-place toggles keep the panel open and re-render the page beneath it.
  switch (action) {
    case MA::ROTATE_SCREEN: {
      static constexpr StrId kOrientIds[] = {StrId::STR_PORTRAIT, StrId::STR_LANDSCAPE_CW,
                                             StrId::STR_ORIENTATION_INVERTED, StrId::STR_LANDSCAPE_CCW};
      static_assert(std::size(kOrientIds) == CrossPointSettings::ORIENTATION_COUNT, "orientation options");
      overlayPopup.show(StrId::STR_ORIENTATION, kOrientIds, static_cast<int>(std::size(kOrientIds)),
                        SETTINGS.orientation % CrossPointSettings::ORIENTATION_COUNT, [this](int idx) {
                          if (idx == SETTINGS.orientation) return;
                          applyOrientation(static_cast<uint8_t>(idx));
                          // The stored page is laid out for the old orientation.
                          discardOverlayPage();
                          requestUpdate();
                        });
      paintOverlayPopup();
      return;
    }
    case MA::AUTO_PAGE_TURN: {
      std::vector<std::string> labels;
      labels.reserve(std::size(PAGE_TURN_RATES));
      labels.emplace_back(tr(STR_STATE_OFF));
      for (size_t i = 1; i < std::size(PAGE_TURN_RATES); ++i) labels.push_back(std::to_string(PAGE_TURN_RATES[i]));
      overlayPopup.show(StrId::STR_AUTO_TURN_PAGES_PER_MIN, labels, autoTurnOption, [this](int idx) {
        autoTurnOption = idx;
        toggleAutoPageTurn(static_cast<uint8_t>(PAGE_TURN_RATES[idx]));
      });
      paintOverlayPopup();
      return;
    }
    case MA::IMAGE_SCALING: {
      // A plain on/off-style row like the frontlight one: one tap cycles, no
      // picker. The value only reaches the page when the overlay closes, so the
      // row repaints the panel over the page snapshot instead of re-rendering
      // the page (which would decode the image twice in a row).
      const uint8_t current =
          SETTINGS.imageScaling < CrossPointSettings::IMAGE_SCALING_COUNT ? SETTINGS.imageScaling : 0;
      const uint8_t next = static_cast<uint8_t>((current + 1) % CrossPointSettings::IMAGE_SCALING_COUNT);
      SETTINGS.imageScaling = next;
      SETTINGS.saveToFile();
      imageScalingDirty = true;
      LOG_INF("ERS", "Image scaling -> %s",
              next == CrossPointSettings::IMAGE_SCALING_BILINEAR ? "bilinear" : "nearest");
      RenderLock lock;  // the render task shares the framebuffer
      if (overlayPageStored) {
        // Clean page back first (the sheet's old value text is not
        // background-filled), then re-snapshot it and lay the panel on top.
        renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
        overlayPageStored = renderer.storeBwBuffer();
      }
      renderOverlay();
      renderer.displayBuffer(HalDisplay::FAST_REFRESH);
      return;
    }
    case MA::NIGHT_MODE:
      SETTINGS.screenInverted = SETTINGS.screenInverted == 0 ? 1 : 0;
      SETTINGS.saveToFile();
      discardOverlayPage();
      requestUpdate();
      return;
    case MA::FRONTLIGHT: {
      const bool lightOn = !Frontlight.isOn();
      Frontlight.setOn(lightOn);
      SETTINGS.frontlightOn = lightOn ? 1 : 0;
      SETTINGS.saveToFile();
      {
        RenderLock lock;  // the render task shares the framebuffer
        renderOverlay();
        renderer.displayBuffer(HalDisplay::FAST_REFRESH);
      }
      return;
    }
    default:
      break;
  }
  // Leaf actions open their own screen / perform the action; close the overlay first.
  overlay = Overlay::None;
  if (action == MA::GO_TO_PERCENT && overlayPageStored) {
    // The percent dialog is a popup over the current frame: wipe the toolbar
    // chrome back to the clean page first so the dialog draws over the page,
    // not the sheet. No refresh push — the dialog's first frame carries it.
    RenderLock lock;
    settleOverlayRefresh();
    renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
    overlayPageStored = false;
  } else {
    discardOverlayPage();
  }
  if (action == MA::TOGGLE_BOOKMARK) {
    // No child activity here to trigger the re-render the list menu relies on:
    // show the same confirmation popup the long-press path does.
    addBookmark();
    showBookmarkMessage = true;
    bookmarkMessageTime = millis();
    requestUpdate();
    return;
  }
  onReaderMenuConfirm(action);
  // Actions that neither open a screen nor leave the reader (a sync with no
  // credentials, say) would otherwise leave the closed panel on screen.
  if (action != MA::GO_HOME && action != MA::DELETE_CACHE) requestUpdate();
}

void EpubReaderActivity::navigateToHref(const std::string& hrefStr, const bool savePosition) {
  if (!epub) return;

  if (savePosition && section && footnoteDepth < MAX_FOOTNOTE_DEPTH) {
    savedPositions[footnoteDepth] = {currentSpineIndex, section->currentPage, currentPageVisibleOffset};
    footnoteDepth++;
    LOG_DBG("ERS", "Saved position [%d]: spine %d, page %d", footnoteDepth, currentSpineIndex, section->currentPage);
  }

  std::string anchor;
  const auto hashPos = hrefStr.find('#');
  if (hashPos != std::string::npos && hashPos + 1 < hrefStr.size()) {
    anchor = hrefStr.substr(hashPos + 1);
  }

  bool sameFile = !hrefStr.empty() && hrefStr[0] == '#';
  int targetSpineIndex = sameFile ? currentSpineIndex : epub->resolveHrefToSpineIndex(hrefStr);

  if (targetSpineIndex < 0) {
    LOG_DBG("ERS", "Could not resolve href: %s", hrefStr.c_str());
    return;
  }

  if (savePosition) {
    // Full: drop the oldest entry so Back always returns from the newest jump.
    if (footnoteDepth == MAX_FOOTNOTE_DEPTH) {
      std::copy(savedPositions + 1, savedPositions + MAX_FOOTNOTE_DEPTH, savedPositions);
      footnoteDepth--;
    }
    // A child screen (menu, footnote list) may have released the section;
    // nextPageNumber then holds the page it was on.
    const int page = section ? section->currentPage : nextPageNumber;
    savedPositions[footnoteDepth] = {currentSpineIndex, page};
    footnoteDepth++;
    LOG_DBG("ERS", "Saved position [%d]: spine %d, page %d", footnoteDepth, currentSpineIndex, page);
  }

  {
    RenderLock lock;
    clearDeferredReposition();
    pendingAnchor = std::move(anchor);
    currentSpineIndex = targetSpineIndex;
    nextPageNumber = 0;
    section.reset();
  }
  requestUpdate();
  LOG_DBG("ERS", "Navigated to spine %d for href: %s", targetSpineIndex, hrefStr.c_str());
}

void EpubReaderActivity::saveLinkStack() const {
  // [depth] then depth x (spine u16 LE, page u16 LE)
  uint8_t data[1 + MAX_FOOTNOTE_DEPTH * 4];
  size_t size = 0;
  data[size++] = static_cast<uint8_t>(footnoteDepth);
  for (int i = 0; i < footnoteDepth; i++) {
    const SavedPosition& pos = savedPositions[i];
    data[size++] = pos.spineIndex & 0xFF;
    data[size++] = (pos.spineIndex >> 8) & 0xFF;
    data[size++] = pos.pageNumber & 0xFF;
    data[size++] = (pos.pageNumber >> 8) & 0xFF;
  }
  HalFile f;
  if (!Storage.openFileForWrite("ERS", epub->getCachePath() + "/links.bin", f)) return;
  if (f.write(data, size) != size) LOG_ERR("ERS", "Failed to write link stack");
}

void EpubReaderActivity::loadLinkStack() {
  const std::string path = epub->getCachePath() + "/links.bin";
  if (!Storage.exists(path.c_str())) return;
  {
    HalFile f;
    uint8_t data[1 + MAX_FOOTNOTE_DEPTH * 4];
    if (Storage.openFileForRead("ERS", path, f)) {
      const int size = f.read(data, sizeof(data));
      const int depth = size > 0 ? data[0] : 0;
      if (depth >= 1 && depth <= MAX_FOOTNOTE_DEPTH && size == 1 + depth * 4) {
        const int spineCount = epub->getSpineItemsCount();
        bool valid = true;
        for (int i = 0; i < depth; i++) {
          const uint8_t* p = data + 1 + i * 4;
          savedPositions[i] = {p[0] | (p[1] << 8), p[2] | (p[3] << 8)};
          valid = valid && savedPositions[i].spineIndex < spineCount;
        }
        if (valid) {
          footnoteDepth = depth;
          LOG_DBG("ERS", "Loaded link stack, depth %d", depth);
        }
      }
    }
  }
  // Consumed once: a later exit rewrites it, and an unclean shutdown must not
  // resurrect a stale stack.
  Storage.remove(path.c_str());
}

void EpubReaderActivity::restoreSavedPosition() {
  if (footnoteDepth <= 0) return;
  footnoteDepth--;
  const auto& pos = savedPositions[footnoteDepth];
  LOG_DBG("ERS", "Restoring position [%d]: spine %d, page %d", footnoteDepth, pos.spineIndex, pos.pageNumber);

  {
    RenderLock lock;
    clearDeferredReposition();
    currentSpineIndex = pos.spineIndex;
    nextPageNumber = pos.pageNumber;
    pendingAnchor.clear();
    pendingPercentJump = false;
    pendingPageJump.reset();
    pendingOffsetJump = pos.visibleTextOffset;
    section.reset();
  }
  requestUpdate();
}

void EpubReaderActivity::loadCachedBookmarks() {
  cachedBookmarks.clear();
  if (!epub) {
    currentPageBookmarked = false;
    return;
  }

  BookmarkFile::load(epub->getSourcePath(), cachedBookmarks);
  updateBookmarkFlag();
}

void EpubReaderActivity::addBookmark() {
  if (!section || !epub) return;
  LOG_DBG("ERS", "Toggle bookmark at spine %d, page %d", currentSpineIndex, section ? section->currentPage : -1);
  int currentPage;
  int pageCount;
  {
    RenderLock lock;
    pageCount = section->estimatedTotalPages();
    currentPage = section->currentPage;
  }

  SavedProgressPosition progress = ProgressMapper::toSavedProgress(epub, getCurrentPosition());
  const ProgressRange pageRange = getPageProgressRange(epub, currentSpineIndex, currentPage, pageCount);

  const size_t bookmarkCountBeforeToggle = cachedBookmarks.size();
  cachedBookmarks.erase(std::remove_if(cachedBookmarks.begin(), cachedBookmarks.end(),
                                       [&](const BookmarkEntry& b) {
                                         return bookmarkMatchesProgress(b, currentSpineIndex, currentPage, pageCount,
                                                                        pageRange);
                                       }),
                        cachedBookmarks.end());
  if (cachedBookmarks.size() != bookmarkCountBeforeToggle) {
    bookmarkRemoved = true;
    currentPageBookmarked = false;
  } else {
    std::string pageText;
    if (currentPage >= 0 && currentPage < pageCount) {
      pageText = section->getTextFromSectionFile();
    }
    BookmarkEntry entry;
    entry.percentage = progress.percentage;
    entry.xpath = progress.xpath;
    entry.summary = BookmarkUtil::sanitizeBookmarkSummary(pageText);
    entry.computedSpineIndex = currentSpineIndex;
    entry.computedChapterPageCount = pageCount;
    entry.computedChapterProgress = currentPage;
    const std::optional<uint32_t> offset =
        currentPageVisibleOffset.has_value() ? currentPageVisibleOffset
        : (currentPage >= 0 && currentPage < section->pageCount)
            ? section->getVisibleTextOffsetForPage(static_cast<uint16_t>(currentPage))
            : std::nullopt;
    if (offset.has_value()) {
      entry.visibleTextOffset = *offset;
      entry.hasVisibleTextOffset = true;
    }
    cachedBookmarks.insert(cachedBookmarks.begin(), entry);
    bookmarkRemoved = false;
    currentPageBookmarked = true;
  }

  if (!BookmarkFile::save(epub->getSourcePath(), cachedBookmarks)) {
    LOG_ERR("ERS", "Failed to save bookmarks");
  }
  requestUpdate();
}

void EpubReaderActivity::updateBookmarkFlag() {
  if (!section || !epub || cachedBookmarks.empty()) {
    currentPageBookmarked = false;
    return;
  }
  const int pageCount = section->estimatedTotalPages();
  const ProgressRange pageRange = getPageProgressRange(epub, currentSpineIndex, section->currentPage, pageCount);
  currentPageBookmarked = std::any_of(cachedBookmarks.begin(), cachedBookmarks.end(), [&](const BookmarkEntry& b) {
    return bookmarkMatchesProgress(b, currentSpineIndex, section->currentPage, pageCount, pageRange);
  });
}

int EpubReaderActivity::currentBookmarkIndex() const {
  if (!section || !epub || cachedBookmarks.empty()) return -1;
  const int pageCount = section->estimatedTotalPages();
  const ProgressRange pageRange = getPageProgressRange(epub, currentSpineIndex, section->currentPage, pageCount);
  for (size_t i = 0; i < cachedBookmarks.size(); ++i) {
    if (bookmarkMatchesProgress(cachedBookmarks[i], currentSpineIndex, section->currentPage, pageCount, pageRange)) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

void EpubReaderActivity::drawBookmarkCorner(const int top, const int rightMargin) {
  (void)top;
  (void)rightMargin;
  // Design ribbon: 28x40 hanging from the header rule, right-aligned with the
  // header's battery. Unmarked = 2 px outline; marked = solid ink with the
  // paper stitch line showing through (design 15x22 css, fill + 1 px stitch).
  const auto m = readerChromeMetricsUi();
  constexpr int kW = 28;
  constexpr int kH = 40;
  constexpr int kNotch = 9;
  constexpr int kHitPadX = 8;
  constexpr int kHitH = kH + 12;
  const int x = m.right - kW;
  const int y = m.ruleY + 1;
  bookmarkCornerRect_ = Rect{std::max(0, x - kHitPadX), std::max(0, y - 4), kW + kHitPadX * 2, kHitH};

  if (currentPageBookmarked) {
    renderer.fillRect(x, y, kW, kH - kNotch, true);
    for (int row = kH - kNotch; row < kH; ++row) {
      const int d = (row - (kH - kNotch)) * (kW / 2) / kNotch;
      renderer.fillRect(x + d, y + row, kW - d * 2, 1, true);
    }
    renderer.fillRect(x + 7, y + 8, kW - 14, 1, false);
  } else {
    renderer.drawLine(x, y, x, y + kH - kNotch, 2, true);
    renderer.drawLine(x + kW, y, x + kW, y + kH - kNotch, 2, true);
    renderer.drawLine(x, y, x + kW, y, 2, true);
    renderer.drawLine(x, y + kH - kNotch, x + kW / 2, y + kH, 2, true);
    renderer.drawLine(x + kW / 2, y + kH, x + kW, y + kH - kNotch, 2, true);
  }
}

ScreenshotInfo EpubReaderActivity::getScreenshotInfo() const {
  ScreenshotInfo info;
  info.readerType = ScreenshotInfo::ReaderType::Epub;
  if (epub) {
    snprintf(info.title, sizeof(info.title), "%s", epub->getTitle().c_str());
    info.spineIndex = currentSpineIndex;
  }
  // With the section released (reader left from the chapter list), the cached position stands in.
  const ChapterPosition position = chapterPosition();
  if (section || position.hasTotal()) {
    info.currentPage = position.displayPage();
    info.totalPages = position.totalPages;
    if (epub && epub->getBookSize() > 0 && position.hasTotal()) {
      info.progressPercent = bookPercentFor(position);
      // 100 only on the last page of a fully laid-out chapter: rounding must not
      // report a long book finished early. Without the section that is unknown.
      const bool lastPage = section && currentSpineIndex == epub->getSpineItemsCount() - 1 && !section->isBuilding() &&
                            !section->isPartial() && position.displayPage() >= position.totalPages;
      const float chapterEnd = static_cast<float>(position.displayPage()) / static_cast<float>(position.totalPages);
      const int endPct = static_cast<int>(epub->calculateProgress(currentSpineIndex, chapterEnd) * 100.0f);
      info.endProgressPercent = lastPage ? 100 : std::clamp(endPct, 0, 99);
    }
  }
  if (isAtEndOfBook()) info.endProgressPercent = 100;
  return info;
}

int EpubReaderActivity::getProgressBasisPoints() const {
  if (isAtEndOfBook()) return 10000;
  if (!epub || !section || epub->getBookSize() == 0) return getProgressPercent() * 100;
  const int totalPages = section->estimatedTotalPages();
  if (totalPages <= 0) return getProgressPercent() * 100;
  const float chapterProgress = static_cast<float>(section->currentPage) / static_cast<float>(totalPages);
  const int basisPoints =
      static_cast<int>(epub->calculateProgress(currentSpineIndex, chapterProgress) * 10000.0f + 0.5f);
  return std::clamp(basisPoints, 0, 10000);
}

CrossPointPosition EpubReaderActivity::getCurrentPosition() const {
  const int currentPage = section ? section->currentPage : nextPageNumber;
  const int totalPages = section ? section->estimatedTotalPages() : cachedChapterTotalPageCount;
  std::optional<uint16_t> paragraphIndex;
  if (section && currentPage >= 0 && currentPage < section->pageCount) {
    const uint16_t paragraphPage =
        currentPage > 0 ? static_cast<uint16_t>(currentPage - 1) : static_cast<uint16_t>(currentPage);
    if (const auto pIdx = section->getParagraphIndexForPage(paragraphPage)) {
      paragraphIndex = *pIdx;
    }
  }

  CrossPointPosition localPos = {currentSpineIndex, currentPage, totalPages};
  localPos.hasResolvedSpineIndex = true;
  localPos.hasMappedPage = true;
  if (section && currentPage >= 0 && currentPage < section->pageCount) {
    if (const auto offset = section->getVisibleTextOffsetForPage(static_cast<uint16_t>(currentPage))) {
      localPos.visibleTextOffset = *offset;
      localPos.hasVisibleTextOffset = true;
    }
  }
  if (paragraphIndex.has_value()) {
    localPos.paragraphIndex = *paragraphIndex;
    localPos.hasParagraphIndex = true;
  }
  return localPos;
}

#if defined(BOARD_HAS_PSRAM) && !defined(CROSSPOINT_BOOKSOURCE_JJWXC)
// No book-source component is linked. The reader keeps its source hooks as
// declarations (they are part of its own state machine), but every one of them
// is inert: no book is recognised, no chrome is drawn and no child activity is
// started. Behaviour is the same as a firmware built without the feature.
bool parseJjwxcNovelIdFromPath(const std::string&, char*, size_t) { return false; }

void EpubReaderActivity::resolveJjwxcBook() { jjwxcBookResolved_ = true; }
void EpubReaderActivity::resolveSourceBookPathAfterRepackage(std::string&) {}
void EpubReaderActivity::loadJjwxcTocMeta() {}
void EpubReaderActivity::loadJjwxcCommentCounts() {
  jjwxcCommentSpine_ = currentSpineIndex;
  ++commentGeneration_;
}
uint16_t EpubReaderActivity::commentTotalFor(uint32_t) const { return 0; }
int EpubReaderActivity::layoutCommentBubbles(const Page&, int, int, int, int, int, CommentBubble*, int) const {
  return 0;
}
void EpubReaderActivity::drawCommentBubbles() const {}
void EpubReaderActivity::drawCommentBubbleList(const CommentBubble*, int) const {}
void EpubReaderActivity::openCommentBubble(const CommentBubble&) {}
void EpubReaderActivity::openJjwxcChapterComments() {}
void EpubReaderActivity::drawJjwxcPlaceholderAction(int, int) {
  jjwxcActionActive_ = false;
  jjwxcMoreActive_ = false;
}
void EpubReaderActivity::drawJjwxcMoreChapters(int) { jjwxcMoreActive_ = false; }
void EpubReaderActivity::openJjwxcUpdate(bool, bool) {}
void EpubReaderActivity::openJjwxcBookDetail() {}
void EpubReaderActivity::activateJjwxcChapterChip(int) {}
void EpubReaderActivity::openJjwxcChapterAction(uint32_t, bool, int) {}
void EpubReaderActivity::prepareForJjwxcChild() {}
void EpubReaderActivity::debugOpenFakeJjwxcComment() {}
void EpubReaderActivity::debugOpenJjwxcComment() {}
void EpubReaderActivity::debugOpenJjwxcChapterComments() {}
void EpubReaderActivity::debugOpenStressComment() {}
#endif

#if !defined(BOARD_HAS_PSRAM)
// These virtual debug hooks are declared unconditionally (main.cpp dispatches
// them from the serial console). The JJWXC implementation is PSRAM-only, so the
// no-PSRAM target needs inert definitions or the link fails.
void EpubReaderActivity::debugOpenFakeJjwxcComment() {}
void EpubReaderActivity::debugOpenJjwxcComment() {}
void EpubReaderActivity::debugOpenJjwxcChapterComments() {}
void EpubReaderActivity::debugOpenStressComment() {}
#endif
