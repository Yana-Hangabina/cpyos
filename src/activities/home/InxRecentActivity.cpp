#include "InxRecentActivity.h"

#include <Bitmap.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <I18nPack.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
#include "JjwxcSignInReminderPopup.h"
#endif
#include "MappedInputManager.h"
#include "ReadingStatsStore.h"
#include "activities/settings/OtaUpdateActivity.h"
#include "util/TimeUtils.h"
#include "components/PaperCover.h"
#include "components/SubpageLayout.h"
#include "components/UITheme.h"
#include "components/icons/cover.h"
#include "components/icons/cpyV2ChromeIcons.h"
#include "components/icons/listIcons48.h"
#include "fontIds.h"
#include "util/BookCoverLoader.h"
#include "util/ReadingStatsAnalytics.h"
#ifdef BOARD_HAS_PSRAM
#include "booksource/BookSource.h"
#endif

namespace {
// Draws a fui Mask1 icon (0 bit = ink) at an arbitrary size. The older
// drawIcon() rotates its input; these 48px Lucide assets are already upright
// and are used unscaled-by-rotation throughout the settings UI.
void drawMaskIcon(const GfxRenderer& renderer, const freeink::Icon& icon, const int x, const int y, const int size) {
  renderer.drawMaskAA(icon.bits, icon.w, icon.h, x, y, size, size, true, true);
}

// The mock's hairlines are rgba(20,20,20,.20) 1 px rules. On the 16-level
// canvas take a continuous tone there (level 11 ≈ 27 % ink, one notch darker so
// it holds up on e-ink); on a 1-bit canvas fall back to a 1-in-4 dot run.
constexpr uint8_t kHairlineGray = 136;
void drawHairline(const GfxRenderer& renderer, const int x0, const int x1, const int y) {
  if (renderer.isGrayscale16Active()) {
    for (int x = x0; x < x1; ++x) renderer.drawGrayscale16Pixel(x, y, kHairlineGray);
    return;
  }
  for (int x = x0; x < x1; x += 4) renderer.drawPixel(x, y, true);
}

void drawVHairline(const GfxRenderer& renderer, const int x, const int y0, const int y1) {
  if (renderer.isGrayscale16Active()) {
    for (int y = y0; y < y1; ++y) renderer.drawGrayscale16Pixel(x, y, kHairlineGray);
    return;
  }
  for (int y = y0; y < y1; y += 4) renderer.drawPixel(x, y, true);
}

// Two-stroke chevron (the mock's ›). A font glyph for U+203A is not in every
// face, and '>' draws a full-height angle that reads as a text character.
void drawChevron(const GfxRenderer& renderer, const int x, const int y, const int size, const bool ink) {
  const int half = size / 2;
  renderer.drawLine(x, y, x + half, y + half, 2, ink);
  renderer.drawLine(x + half, y + half, x, y + size, 2, ink);
}

// Paper & Ink book cover frame (mock .book-cover-frame). The shared painter
// owns the border radii, the right/bottom offset ink shadow and the spine
// crease; the generative interior lives in PaperCover too.
void drawPaperCoverFrame(const GfxRenderer& renderer, const Rect& b) { papercover::drawFrame(renderer, b); }

std::string firstUtf8Glyph(const char* s) {
  if (s == nullptr || *s == '\0') return {};
  const auto* p = reinterpret_cast<const unsigned char*>(s);
  const int n = *p < 0x80 ? 1 : (*p < 0xE0 ? 2 : (*p < 0xF0 ? 3 : 4));
  return std::string(reinterpret_cast<const char*>(p), static_cast<size_t>(n));
}

const char* sourceLabelForPath(const std::string& path) {
  if (booksource::badgeForPath(path.c_str()) != nullptr) return I18N.get(StrId::STR_SOURCE_JJWXC);
  if (path.rfind("/WeRead/", 0) == 0 || path.rfind("/WEREAD/", 0) == 0) return I18N.get(StrId::STR_SOURCE_WEREAD);
  return I18N.get(StrId::STR_SOURCE_LOCAL);
}

std::string relativeDayLabel(const uint32_t timestamp) {
  if (timestamp == 0) return {};
  const time_t now = time(nullptr);
  if (now <= 1700000000 || timestamp <= 1700000000 || timestamp > static_cast<uint32_t>(now)) return {};
  const uint32_t days = (static_cast<uint32_t>(now) - timestamp) / 86400U;
  if (days == 0) return tr(STR_DASH_TODAY);
  if (days == 1) return tr(STR_YESTERDAY);
  char buf[32];
  std::snprintf(buf, sizeof(buf), I18N.get(StrId::STR_DAYS_AGO_FMT), static_cast<unsigned>(days));
  return buf;
}

// Home wave progress, straight from the mock's waveProgressWithDuck(): the
// wave is a 220x16 viewBox with a 22-unit period (ten cycles across the
// strip), a 1.75 px solid read wave over a dither wash, a 1 px dashed unread
// wave, and the swimmer 6 px above the strip bottom, centred on the split.
void drawWaveProgress(const GfxRenderer& renderer, const Rect rect, const int percent) {
  if (rect.width <= 0 || rect.height <= 0) return;
  constexpr float kTwoPi = 6.2831853f;
  const int mid = rect.y + rect.height / 2;
  // The mock's quadratic crest tops out at y=5.5 of its 16-unit box: 2.5 units
  // of amplitude, not the 5 of the control point.
  const int amplitude = std::max(2, rect.height * 5 / 32);
  // The mock clamps the split (not the printed number) to 10..92 %.
  const int split = std::clamp(percent, 10, 92);
  const int fillWidth = rect.width * split / 100;
  const int period = std::max(24, rect.width / 10);
  const auto waveY = [&](const int x) {
    return mid + static_cast<int>(std::lround(static_cast<float>(amplitude) *
                                             std::sin(static_cast<float>(x) * kTwoPi / period)));
  };
  // Read side: dither water under the wave. The mock's 4-unit pattern is two
  // r0.8 circles (25 % geometry) at fill-opacity .52, i.e. ~13 % ink; two 2x2
  // dots per 8 px cell is the one-bit equivalent.
  const int bottom = rect.y + rect.height;
  for (int x = 0; x < fillWidth; ++x) {
    const int top = std::max(rect.y, waveY(x) + 2);
    for (int y = top; y < bottom; ++y) {
      if ((x % 8 == 1 && y % 8 == 1) || (x % 8 == 5 && y % 8 == 5)) {
        renderer.fillRect(rect.x + x, y, 2, 2, true);
      }
    }
  }
  for (int x = 0; x + 1 < rect.width; ++x) {
    const int y0 = waveY(x);
    const int y1 = waveY(x + 1);
    if (x < fillWidth) {
      renderer.drawLine(rect.x + x, y0 - 1, rect.x + x + 1, y1 - 1, true);
      renderer.drawLine(rect.x + x, y0, rect.x + x + 1, y1, true);
      renderer.drawLine(rect.x + x, y0 + 1, rect.x + x + 1, y1 + 1, true);
    } else if (((x - fillWidth) / 4) % 2 == 0) {
      renderer.drawLine(rect.x + x, y0, rect.x + x + 1, y1, true);
    }
  }
  // The 39x29 swim art carries its body bottom ~22 px down; the mock floats
  // it 6 css above the strip bottom, i.e. about 4 px above the wave centre.
  constexpr int kDuckW = 39;
  constexpr int kWaterline = 22;
  const int splitX = rect.width * split / 100;
  const int duckX = std::clamp(splitX - kDuckW / 2, 0, std::max(0, rect.width - kDuckW));
  renderer.drawMaskAA(cpy2_duck_swim_39x29.bits, 39, 29, rect.x + duckX, mid - kWaterline - 4, 39, 29, true,
                      true);
}

}  // namespace

void InxRecentActivity::selectMainTabContentEdge(const MainTabContentEdge edge) {
  // Key navigation from the tab strip lands on the first/last dashboard slot,
  // not on a book index the dashboard does not use.
  selected = MainTabs::contentEdgeIndex(edge, kDashSlots);
}

Rect InxRecentActivity::contentRect() const {
  Rect content = pageContentRect();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int topInset = mainTabsAtBottom() && !hasMainTabStatusBar() ? metrics.batteryBarHeight : 0;
  content.y += topInset + metrics.verticalSpacing;
  content.height -= topInset + metrics.verticalSpacing * 2;
  if (!mainTabsAtBottom()) {
    content.height -= std::max(0, InxRecentGeometry::footerReservedHeight - metrics.buttonHintsHeight);
  }
  return content;
}

const ReadingBookStats* InxRecentActivity::statsAt(const int index) const {
  return index >= 0 && index < static_cast<int>(bookStats.size()) ? bookStats[index] : nullptr;
}

void InxRecentActivity::onEnter() {
  Activity::onEnter();
  if (RECENT_BOOKS.pruneMissing()) RECENT_BOOKS.saveToFile();
  books = &RECENT_BOOKS.getBooks();
  bookStats.fill(nullptr);
  for (size_t i = 0; i < std::min(books->size(), bookStats.size()); ++i) {
    const RecentBook& book = (*books)[i];
    bookStats[i] = READING_STATS.findMatchingBookForPath(book.path, book.title, book.author);
  }
  // The home geometry is the first page with a compact/standard split; logging
  // the resolved mode makes a build-only QA pass able to confirm it on the
  // serial console without a photograph.
  {
    const Rect content = contentRect();
    const DashLayout layout = dashboardLayout(content);
    LOG_INF("UI", "home dashboard: %s content=%dx%d first=%d today=%d recent=%d sync=%d",
            layout.compact ? "compact" : "standard", content.width, content.height,
            layout.firstCard.height, layout.todayCard.height, layout.recentCard.height,
            layout.syncRow.height);
  }
  selected = 0;
  chapterInfo_.fill({});
  for (size_t i = 0; i < std::min<size_t>(books->size(), chapterInfo_.size()); ++i) {
    chapterInfo_[i] = readChapterInfo((*books)[i]);
  }
  thumbnailHeight = 0;
  coverLoadingSinceMs_ = 0;
  targetCoverStates.fill(CoverCacheState::Unchecked);
  fallbackCoverStates.fill(CoverCacheState::Unchecked);
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
  clearCoverCaches();
#endif
  const bool packPrompted = maybePromptPackUpdate();
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  if (!packPrompted) signInReminder_.maybeShow(renderer, mappedInput);
#endif
  requestUpdate();
}

bool InxRecentActivity::maybePromptPackUpdate() {
#if defined(CROSSPOINT_I18N_PACK)
  if (packRetryPrompted_) return false;
  packRetryPrompted_ = true;
  // English and Chinese are image-resident; only a packed UI language can show
  // the fallback. Do not interrupt readers who would see no difference.
  if (!i18n_pack::isPacked(static_cast<Language>(SETTINGS.language))) return false;
  if (!i18n_pack::needsUpdate()) return false;

  const char* options[] = {I18N.get(StrId::STR_CANCEL), I18N.get(StrId::STR_UPDATE)};
  packRetryPopup_.showMessage(I18N.get(StrId::STR_UPDATE_PACKS), I18N.get(StrId::STR_PACKS_RETRY_HINT), options, 2,
                              0,
                              [this](const int index) {
                                if (index == 1) {
                                  auto ota =
                                      makeUniqueNoThrow<OtaUpdateActivity>(renderer, mappedInput, /*autoCheck=*/true);
                                  if (ota) activityManager.pushActivity(std::move(ota));
                                }
                                requestUpdate();
                              },
                              true);
  return true;
#else
  return false;
#endif
}

void InxRecentActivity::onExit() {
  packRetryPopup_.dismiss();
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  signInReminder_.dismiss();
#endif
  books = nullptr;
  bookStats.fill(nullptr);
  targetCoverStates.fill(CoverCacheState::Unchecked);
  fallbackCoverStates.fill(CoverCacheState::Unchecked);
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
  clearCoverCaches();
#endif
  thumbnailHeight = 0;
  Activity::onExit();
}

InxRecentActivity::CachedChapterInfo InxRecentActivity::readChapterInfo(const RecentBook& book) const {
  CachedChapterInfo info;
#ifdef BOARD_HAS_PSRAM
  bool readable = false;
  if (!booksource::cachedChapterSummary(book.path.c_str(), info.total, readable)) return info;
  info.cached = readable ? 1u : 0u;
#endif
  return info;
}

void InxRecentActivity::openSelected() {
  if (!books || books->empty()) return;
  // The continue card is books[0]; the recent row owns books[1..3].
  onSelectBook((*books)[0].path);
}

void InxRecentActivity::setThumbnailHeight(const int displayHeight) {
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
  const int height = std::max(0, displayHeight);
#else
  const int height = InxCoverGeometry::thumbnailHeightForCropFill(displayHeight);
#endif
  if (thumbnailHeight == height) return;
  thumbnailHeight = height;
  targetCoverStates.fill(CoverCacheState::Unchecked);
  fallbackCoverStates.fill(CoverCacheState::Unchecked);
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
  clearCoverCaches();
#endif
}

#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
void InxRecentActivity::clearCoverCaches() {
  std::for_each(targetCoverCaches.begin(), targetCoverCaches.end(), [](auto& cache) { cache = {}; });
  std::for_each(fallbackCoverCaches.begin(), fallbackCoverCaches.end(), [](auto& cache) { cache = {}; });
  cachedCoverBytes = 0;
}

InxRecentActivity::CoverCacheLoadResult InxRecentActivity::tryLoadCoverCache(HalFile& file, CoverRamCache& cache) {
  if (cache.attempted) return CoverCacheLoadResult::Stream;
  cache.attempted = true;

  const size_t fileSize = file.fileSize();
  if (fileSize == 0 || fileSize > MAX_CACHED_COVER_FILE_BYTES || cachedCoverBytes > MAX_COVER_CACHE_BYTES ||
      fileSize > MAX_COVER_CACHE_BYTES - cachedCoverBytes) {
    return CoverCacheLoadResult::Stream;
  }
  if (!memory::psramHasHeadroom(fileSize, fileSize, COVER_CACHE_MAX_ALLOC_RESERVE)) {
    return CoverCacheLoadResult::Stream;
  }

  // A cover is up to 64 KB, so it cannot live on the task stack. Allocate once
  // on first use and retain it for this Activity.
  auto bytes = memory::makePsramByteBufferNoThrow(fileSize);
  if (!bytes) return CoverCacheLoadResult::Stream;
  if (!file.seek(0) || file.read(bytes.get(), fileSize) != static_cast<int>(fileSize)) {
    LOG_ERR("INX", "Short read loading cover into PSRAM (%u bytes)", static_cast<unsigned>(fileSize));
    file.seek(0);
    return CoverCacheLoadResult::Stream;
  }

  Bitmap bitmap(bytes.get(), fileSize);
  if (bitmap.parseHeaders() != BmpReaderError::Ok || bitmap.getWidth() <= 0 || bitmap.getHeight() <= 0) {
    return CoverCacheLoadResult::Invalid;
  }

  cache.bytes = std::move(bytes);
  cache.size = fileSize;
  cachedCoverBytes += fileSize;
  return CoverCacheLoadResult::Loaded;
}
#endif

InxRecentActivity::CoverCacheState InxRecentActivity::probeThumbState(const std::string& thumbPath) const {
  // A cached thumbnail is only Ready when the file holds every pixel row: a
  // header-only or truncated stub must be regenerated, not drawn. A 0-byte file is
  // the persistent "no supported cover" marker (EPUBs without a cover) and stays
  // Unavailable so it is never regenerated on every repaint.
  switch (BookCoverLoader::checkCachedCover(thumbPath, true)) {
    case BookCoverLoader::CachedCoverState::Ready:
      return CoverCacheState::Ready;
    case BookCoverLoader::CachedCoverState::Terminal:
      return CoverCacheState::Unavailable;
    default:
      return CoverCacheState::Missing;
  }
}

#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
bool InxRecentActivity::tryDrawBookCover(const std::string& path, const Rect& bounds, CoverCacheState& state,
                                         CoverRamCache& cache) {
#else
bool InxRecentActivity::tryDrawBookCover(const std::string& path, const Rect& bounds, CoverCacheState& state) {
#endif
  switch (state) {
    case CoverCacheState::Unchecked:
      state = probeThumbState(path);
      if (state != CoverCacheState::Ready) return false;
      break;
    case CoverCacheState::Ready:
      break;
    case CoverCacheState::Missing:
    case CoverCacheState::Unavailable:
      return false;
  }

#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
  const auto drawCached = [this, &bounds, &state, &cache] {
    Bitmap bitmap(cache.bytes.get(), cache.size);
    if (bitmap.parseHeaders() != BmpReaderError::Ok || bitmap.getWidth() <= 0 || bitmap.getHeight() <= 0) {
      cachedCoverBytes -= cache.size;
      cache = {};
      state = CoverCacheState::Missing;
      return false;
    }
    return renderer.drawBitmapCropToFill(bitmap, bounds.x, bounds.y, bounds.width, bounds.height);
  };

  if (cache.bytes) return drawCached();
#endif

  HalFile file;
  if (!Storage.openFileForRead("INX", path, file)) {
    state = CoverCacheState::Missing;
    return false;
  }

#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
  switch (tryLoadCoverCache(file, cache)) {
    case CoverCacheLoadResult::Loaded:
      return drawCached();
    case CoverCacheLoadResult::Invalid:
      state = CoverCacheState::Missing;
      return false;
    case CoverCacheLoadResult::Stream:
      break;
  }
#endif

  Bitmap bitmap(file);
  if (bitmap.parseHeaders() != BmpReaderError::Ok || bitmap.getWidth() <= 0 || bitmap.getHeight() <= 0) {
    state = CoverCacheState::Missing;
    return false;
  }
  return renderer.drawBitmapCropToFill(bitmap, bounds.x, bounds.y, bounds.width, bounds.height);
}

bool InxRecentActivity::drawBookCover(const int bookIndex, const Rect& bounds) {
  renderer.fillRect(bounds.x, bounds.y, bounds.width, bounds.height, false);

  if (books && bookIndex >= 0 && bookIndex < static_cast<int>(books->size()) &&
      bookIndex < static_cast<int>(RecentBooksStore::MAX_RECENT_BOOKS) && thumbnailHeight > 0) {
    const RecentBook& book = (*books)[bookIndex];
    if (!book.coverBmpPath.empty()) {
      std::string path = UITheme::getCoverThumbPath(book.coverBmpPath, thumbnailHeight);
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
      if (tryDrawBookCover(path, bounds, targetCoverStates[bookIndex], targetCoverCaches[bookIndex])) return true;
#else
      if (tryDrawBookCover(path, bounds, targetCoverStates[bookIndex])) return true;
#endif
      // Frozen value: the INX layout's cover thumbnail height (InxMetrics used
      // to provide it; the INX layouts are retired and this constant keeps the
      // remaining fallback path behaving identically until they are cut too).
      constexpr int kInxHomeCoverHeight = 226;
      if (book.coverBmpPath.find("[HEIGHT]") != std::string::npos && thumbnailHeight != kInxHomeCoverHeight) {
        path = UITheme::getCoverThumbPath(book.coverBmpPath, kInxHomeCoverHeight);
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
        if (tryDrawBookCover(path, bounds, fallbackCoverStates[bookIndex], fallbackCoverCaches[bookIndex])) return true;
#else
        if (tryDrawBookCover(path, bounds, fallbackCoverStates[bookIndex])) return true;
#endif
      }
    }
  }

  // CPY: the mock's generative paper cover instead of the retired generic
  // glyph placeholder. The frame is layered on by the caller (shared with
  // real thumbnails).
  if (UITheme::getInstance().usesCpyLayout()) {
    const RecentBook* book = nullptr;
    if (books && bookIndex >= 0 && bookIndex < static_cast<int>(books->size())) book = &(*books)[bookIndex];
    std::string title = book != nullptr ? book->title : std::string();
    if (title.empty() && book != nullptr) {
      const size_t slash = book->path.find_last_of('/');
      title = slash == std::string::npos ? book->path : book->path.substr(slash + 1);
    }
    const std::string author = book != nullptr ? book->author : std::string();
    papercover::drawArt(renderer, bounds, title, author, papercover::styleFor(title + author, title));
    return false;
  }

  const auto size = InxCoverGeometry::fit(bounds.width, bounds.height);
  const int x = bounds.x + (bounds.width - size.width) / 2;
  const int y = bounds.y + (bounds.height - size.height) / 2;
  renderer.drawRect(x, y, size.width, size.height, 2, true);
  renderer.fillRect(x, y + size.height / 3, size.width, size.height * 2 / 3);
  constexpr int iconSize = 32;
  renderer.drawIcon(CoverIcon, x + (size.width - iconSize) / 2, y + size.height / 6 - iconSize / 2, iconSize);
  return false;
}

bool InxRecentActivity::prepareNextMissingCover() {
  if (!books || thumbnailHeight <= 0) return false;
  // Home only shows the continue book and three recent covers; generating
  // thumbnails for the other seven recents would delay the first paint.
  const size_t count = std::min<size_t>(books->size(), 4);
  for (size_t index = 0; index < count; ++index) {
    CoverCacheState& state = targetCoverStates[index];
    switch (state) {
      case CoverCacheState::Unchecked: {
        const std::string& templatePath = (*books)[index].coverBmpPath;
        if (templatePath.empty()) {
          state = CoverCacheState::Unavailable;
          continue;
        }
        state = probeThumbState(UITheme::getCoverThumbPath(templatePath, thumbnailHeight));
        if (state != CoverCacheState::Missing) continue;
        break;
      }
      case CoverCacheState::Ready:
      case CoverCacheState::Unavailable:
        continue;
      case CoverCacheState::Missing:
        break;
    }

    // Do not push a progress frame on the pass that follows onEnter(): that pass
    // draws the page with placeholder covers, and render() pushes the real page once
    // every cover has settled — two panel refreshes for one screen, which is the
    // double flash. Staying silent costs nothing (the page is already in the
    // framebuffer); the deadline below only bounds how long a slow generator may
    // leave the previous screen up.
    if (coverLoadingSinceMs_ == 0) coverLoadingSinceMs_ = millis();
    if (!coverProgressPushed_ && millis() - coverLoadingSinceMs_ > 700) {
      renderer.displayBuffer();
      coverProgressPushed_ = true;
    }
    {
      GfxRenderer::FrameBufferLoan loan(renderer);
      state = BookCoverLoader::ensureThumbnail((*books)[index].path, thumbnailHeight).empty()
                  ? CoverCacheState::Unavailable
                  : CoverCacheState::Ready;
    }
    requestUpdate();
    return true;
  }
  return false;
}


void InxRecentActivity::loop() { loopDashboard(); }

InxRecentActivity::DashLayout InxRecentActivity::dashboardLayout(const Rect& content) const {
  return home_dashboard::compute(content, syncRowVisible(), renderer.getLineHeight(SMALL_FONT_ID),
                                 renderer.getLineHeight(UI_12_FONT_ID),
                                 renderer.getLineHeight(NOTOSERIF_14_FONT_ID));
}

bool InxRecentActivity::syncRowVisible() const {
#ifdef BOARD_HAS_PSRAM
  return booksource::sessionPresent();
#else
  return false;
#endif
}

int InxRecentActivity::dashboardIndexFromPoint(const int x, const int y) const {
  const DashLayout rects = dashboardLayout(contentRect());
  const auto hit = [x, y](const Rect& r) {
    return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
  };
  if (hit(rects.firstCard)) return 0;
  if (hit(rects.todayCard)) return 1;
  for (int i = 0; i < 3; ++i) {
    if (hit(rects.recentItems[i])) return 2 + i;
  }
  if (hit(rects.recentAll)) return 5;
  if (syncRowVisible() && hit(rects.syncRow)) return 6;
  return -1;
}

void InxRecentActivity::loopDashboard() {
  if (packRetryPopup_.handleInput(mappedInput, [this] { requestUpdate(); })) return;
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  if (signInReminder_.handleInput(mappedInput, [this] { requestUpdate(); })) return;
#endif
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    dashboardActivate(selected);
    return;
  }
  int x = 0;
  int y = 0;
  if (mappedInput.wasScreenTouchDown(x, y)) {
    const int touched = dashboardIndexFromPoint(x, y);
    if (touched >= 0 && touched != selected) {
      selected = touched;
      requestUpdate();
    }
    return;
  }
  if (mappedInput.wasScreenTapped(x, y)) {
    const int touched = dashboardIndexFromPoint(x, y);
    if (touched >= 0) {
      selected = touched;
      dashboardActivate(touched);
    }
    return;
  }
  const auto swipe = mappedInput.wasSwipe();
  // Left/right no longer cycle a duplicate carousel; the recent row below is
  // the one place to pick another book. Up/down keeps moving dashboard slots.
  const int slotCount = syncRowVisible() ? kDashSlots : kDashSlots - 1;
  if (selected >= slotCount) selected = slotCount - 1;
  if (mappedInput.wasReleased(MappedInputManager::Button::NavNext) || swipe == MappedInputManager::SwipeDir::Up) {
    selected = (selected + 1) % slotCount;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::NavPrevious) ||
      swipe == MappedInputManager::SwipeDir::Down) {
    selected = (selected + slotCount - 1) % slotCount;
    requestUpdate();
    return;
  }
}

void InxRecentActivity::dashboardActivate(const int index) {
  switch (index) {
    case 0:
      openSelected();  // opens the selected recent book; no-op when the list is empty
      return;
    case 1:
      // The stats strip is the entrance to 我的 · 记录 (weekly overview, density
      // calendar, book breakdown), the editorial replacement for the old
      // full-page reading-stats activity.
      activityManager.goToMy(0);
      return;
    case 2:
    case 3:
    case 4: {
      // Recent covers: slot 2..4 map to books 1..3. The continue card owns
      // books[0]; slot 2's "全部 N 本" header is handled in the touch path so
      // the whole card header opens the full recent list.
      const int bookIndex = index - 1;
      if (books != nullptr && bookIndex >= 0 && bookIndex < static_cast<int>(books->size())) {
        onSelectBook((*books)[bookIndex].path);
      }
      return;
    }
    case 5:
      activityManager.goToRecentBooks();
      return;
    case 6:
      checkJjwxcUpdates();
      return;
    default:
      return;
  }
}

void InxRecentActivity::checkJjwxcUpdates() {
#ifdef BOARD_HAS_PSRAM
  if (syncInFlight_ || !booksource::sessionPresent()) return;
  // Same constraint as the shelf's sync button: the online shelf walk may only
  // run in the app's PSRAM-stacked worker (a failed handshake on this task can
  // freeze it for ~60 s), so the app is started as a child and returns here.
  syncInFlight_ = true;
  booksource::ISource* source = booksource::active();
  if (source == nullptr) {
    syncInFlight_ = false;
    return;
  }
  source->requestAppLink({booksource::AppAction::RefreshUpdates});
  std::unique_ptr<Activity> app = source->newAppActivity(renderer, mappedInput);
  if (!app) {
    syncInFlight_ = false;
    source->requestAppLink({booksource::AppAction::None});
    LOG_ERR("HOME", "OOM: source update check activity");
    return;
  }
  startActivityForResult(std::move(app), [this](const ActivityResult& result) {
    syncInFlight_ = false;
    booksource::invalidateUpdates();
    const auto* sourceResult = std::get_if<booksource::AppResult>(&result.data);
    const bool completed = sourceResult != nullptr && sourceResult->completed;
    LOG_INF("HOME", "source update check %s", completed ? "ok" : "failed");
    requestUpdate(true);
  });
#endif
}

Rect InxRecentActivity::dashboardCoverRect(const Rect& content) const {
  return dashboardLayout(content).firstCover;
}

void InxRecentActivity::drawDashboard(const Rect& content, const bool drawCoverArt) {
  const DashLayout rects = dashboardLayout(content);
  const bool hasBook = books != nullptr && !books->empty();
  const int smallLine = renderer.getLineHeight(SMALL_FONT_ID);

  // ---- 01 hero card (the only outlined card on the page) -------------------
  const Rect card = rects.firstCard;
  GUI.drawCardFrame(renderer, card, selected == 0);
  if (!hasBook) {
    GUI.drawEmptyState(renderer,
                       Rect{card.x + 2, card.y + 2, card.width - 4, card.height - 4},
                       tr(STR_NO_RECENT_BOOKS));
  } else {
    constexpr int kContinueIndex = 0;
    const Rect cover = dashboardCoverRect(content);
    setThumbnailHeight(cover.height);
    if (drawCoverArt) {
      drawBookCover(kContinueIndex, cover);
    } else {
      renderer.fillRect(cover.x, cover.y, cover.width, cover.height, false);
    }
    if (UITheme::getInstance().usesCpyLayout()) {
      drawPaperCoverFrame(renderer, cover);
    }

    const int edge = rects.compact ? 16 : 20;
    const int textX = rects.firstTextX;
    const int textW = rects.firstTextW;
    const int cardRight = card.x + card.width - edge;
    const RecentBook& book = (*books)[kContinueIndex];
    const ReadingBookStats* stats = statsAt(kContinueIndex);
    const int pct = stats != nullptr ? static_cast<int>(stats->lastProgressPercent) : 0;
    const char* source = sourceLabelForPath(book.path);

    // Header row: the source pill on the left, 详情 › underlined at the far
    // right. The mock shows the link for every book; it is only tappable when
    // the book really has a source detail page, but its absence on a local
    // book left the pill row visibly unfinished.
    const int pillH = rects.firstPillH;
    const int pillTextW = renderer.getTextWidth(SMALL_FONT_ID, source);
    const int pillW = pillTextW + 14;
    const int headerY = rects.firstHeaderY;
    renderer.fillRoundedRect(textX, headerY, pillW, pillH, pillH / 2, Color::White);
    renderer.drawRoundedRect(textX, headerY, pillW, pillH, 2, pillH / 2, true);
    renderer.drawText(SMALL_FONT_ID, textX + 7, headerY + (pillH - smallLine) / 2, source);
    const char* details = tr(STR_MORE_DETAILS);
    const int detailsW = renderer.getTextWidth(SMALL_FONT_ID, details);
    constexpr int kDetailsChevW = 10;
    if (textX + pillW + 20 + detailsW + kDetailsChevW + 6 <= cardRight) {
      const int detailsY = headerY + (pillH - smallLine) / 2;
      const int detailsX = cardRight - detailsW - kDetailsChevW - 2;
      renderer.drawText(SMALL_FONT_ID, detailsX, detailsY, details);
      drawChevron(renderer, cardRight - kDetailsChevW, detailsY + (smallLine - 10) / 2, 10, true);
      // The mock underlines the label only; running it under the chevron read
      // as a single long rule at this size.
      renderer.drawLine(detailsX, detailsY + smallLine + 2, detailsX + detailsW, detailsY + smallLine + 2, true);
    }

    const std::string title = renderer.truncatedText(
        NOTOSERIF_16_FONT_ID, book.title.empty() ? book.path.c_str() : book.title.c_str(), textW,
        EpdFontFamily::BOLD);
    renderer.drawText(NOTOSERIF_16_FONT_ID, textX, rects.firstTitleY, title.c_str(), true, EpdFontFamily::BOLD);

    // Byline: author · chapter (the design's second line); a local book without
    // a chapter falls back to its source so the row never goes empty.
    std::string byline = book.author;
    if (stats != nullptr && !stats->chapterTitle.empty()) {
      if (!byline.empty()) byline += " · ";
      byline += stats->chapterTitle;
    } else {
      if (!byline.empty()) byline += " · ";
      byline += source;
    }
    const std::string bylineShown = renderer.truncatedText(SMALL_FONT_ID, byline.c_str(), textW);
    renderer.drawText(SMALL_FONT_ID, textX, rects.firstAuthorY, bylineShown.c_str());

    // Progress as the duck wave with the percentage at the right end, as in
    // the mock (the read part is solid + dithered, the mascot rides the edge).
    if (rects.firstWaveH > 0) {
      char pctText[8];
      std::snprintf(pctText, sizeof(pctText), "%d%%", pct);
      const int pctW = renderer.getTextWidth(SMALL_FONT_ID, pctText, EpdFontFamily::BOLD);
      const int waveW = std::max(40, textW - pctW - 12);
      drawWaveProgress(renderer, Rect{textX, rects.firstWaveY, waveW, rects.firstWaveH}, pct);
      const int pctY = rects.firstWaveY + (rects.firstWaveH - renderer.getLineHeight(SMALL_FONT_ID)) / 2;
      renderer.drawText(SMALL_FONT_ID, textX + textW - pctW, pctY, pctText, true, EpdFontFamily::BOLD);
    }

    // Bottom-right ink capsule: the single continue affordance. The mock is
    // px-4 py-1 with an 11.5 px label (16 css ≈ 29 device side pads) and gap-1
    // to the chevron.
    const char* resumeLabel = tr(STR_CONTINUE_READING);
    constexpr int kResumePadX = 29;
    constexpr int kResumeGap = 7;
    constexpr int kResumeChevW = 9;
    const int labelW = renderer.getTextWidth(UI_12_FONT_ID, resumeLabel, EpdFontFamily::BOLD);
    const int capsuleH = rects.firstActionH;
    const int capsuleW = labelW + kResumeGap + kResumeChevW + kResumePadX * 2;
    const int capsuleX = textX + textW - capsuleW;
    const int capsuleY = rects.firstActionY;
    renderer.fillRoundedRect(capsuleX, capsuleY, capsuleW, capsuleH, capsuleH / 2, Color::Black);
    const int resumeLineH = renderer.getLineHeight(UI_12_FONT_ID);
    const int resumeY = capsuleY + (capsuleH - resumeLineH) / 2;
    renderer.drawText(UI_12_FONT_ID, capsuleX + kResumePadX, resumeY, resumeLabel, false, EpdFontFamily::BOLD);
    drawChevron(renderer, capsuleX + kResumePadX + labelW + kResumeGap, resumeY + (resumeLineH - 9) / 2, 9, false);
  }

  // ---- 02 today strip: three stats between hairlines + seven micro bars ----
  {
    const Rect strip = rects.todayCard;
    drawHairline(renderer, strip.x, strip.x + strip.width, strip.y);
    drawHairline(renderer, strip.x, strip.x + strip.width, strip.y + strip.height);
    if (selected == 1) renderer.drawRoundedRect(strip.x, strip.y, strip.width, strip.height, 2, 10, true);

    const uint64_t todayMs = READING_STATS.getTodayReadingMs();
    const uint64_t weekMs = READING_STATS.getRecentReadingMs(7);
    const uint32_t streak = READING_STATS.getCurrentStreakDays();
    const uint64_t todayMinutes = todayMs / 60000;
    const uint64_t weekMinutes = weekMs / 60000;
    char numbers[3][16];
    char units[3][8];
    std::snprintf(numbers[0], sizeof(numbers[0]), "%llu", static_cast<unsigned long long>(todayMinutes));
    std::snprintf(units[0], sizeof(units[0]), "m");
    std::snprintf(numbers[1], sizeof(numbers[1]), "%u", static_cast<unsigned>(streak));
    std::snprintf(units[1], sizeof(units[1]), "d");
    if (weekMinutes >= 60) {
      std::snprintf(numbers[2], sizeof(numbers[2]), "%llu.%llu",
                    static_cast<unsigned long long>(weekMinutes / 60),
                    static_cast<unsigned long long>((weekMinutes % 60) / 6));
      std::snprintf(units[2], sizeof(units[2]), "h");
    } else {
      std::snprintf(numbers[2], sizeof(numbers[2]), "%llu", static_cast<unsigned long long>(weekMinutes));
      std::snprintf(units[2], sizeof(units[2]), "m");
    }
    const StrId labels[3] = {StrId::STR_DASH_TODAY, StrId::STR_STREAK_SHORT, StrId::STR_DASH_WEEK};

    const int colW = rects.todayColW;
    for (int i = 0; i < 3; ++i) {
      // Mock: cell 1 is flush with the strip, cells 2-3 take px-2 (≈8 device).
      const int cx = strip.x + i * colW + (i == 0 ? 0 : 8);
      if (i > 0) {
        drawVHairline(renderer, strip.x + i * colW, strip.y + 12, strip.y + strip.height - 12);
      }
      renderer.drawText(SMALL_FONT_ID, cx, rects.todayLabelY, I18N.get(labels[i]));
      renderer.drawText(NOTOSERIF_16_FONT_ID, cx, rects.todayValueY, numbers[i], true, EpdFontFamily::BOLD);
      const int numW = renderer.getTextWidth(NOTOSERIF_16_FONT_ID, numbers[i], EpdFontFamily::BOLD);
      renderer.drawText(SMALL_FONT_ID, cx + numW + 3, rects.todayValueY + renderer.getLineHeight(NOTOSERIF_16_FONT_ID) - smallLine,
                        units[i]);
    }

    if (rects.todayShowBars) {
      const int baseline = rects.todayBaselineY;
      constexpr int kBarW = 10;
      constexpr int kGap = 6;
      // The bars keep their own column, separated by the design's left rule.
      drawVHairline(renderer, rects.todayBarX - 10, strip.y + 12, strip.y + strip.height - 12);
      std::array<uint64_t, 7> days{};
      const time_t now = time(nullptr);
      const bool window = now > 1700000000;
      uint32_t todayOrdinal = 0;
      uint64_t maxMs = 1;
      if (window) {
        todayOrdinal = TimeUtils::getLocalDayOrdinal(static_cast<uint32_t>(now));
        for (const auto& day : READING_STATS.getReadingDays()) {
          if (day.dayOrdinal <= todayOrdinal && todayOrdinal - day.dayOrdinal < days.size()) {
            days[todayOrdinal - day.dayOrdinal] += day.readingMs;
          }
        }
        for (const uint64_t ms : days) maxMs = std::max(maxMs, ms);
      }
      for (int i = 0; i < 7; ++i) {
        const size_t daysAgo = window ? days.size() - 1 - static_cast<size_t>(i) : 0;
        const uint64_t ms = window ? days[daysAgo] : 0;
        const int h = ms == 0 ? 4 : std::clamp(static_cast<int>(ms * 44 / maxMs), 6, 44);
        const int bx = rects.todayBarX + i * (kBarW + kGap);
        // Mock micro bars: rounded top only, square foot on the baseline, a
        // 1 px outline (2 px left only 6 px of a 10 px bar, reading as two
        // strokes) and a mid dither for the historical days.
        if (i == 6) {
          renderer.fillRoundedRect(bx, baseline - h, kBarW, h, 2, true, true, false, false, Color::Black);
        } else {
          renderer.fillRoundedRect(bx, baseline - h, kBarW, h, 2, true, true, false, false, Color::LightGray);
        }
        renderer.drawRoundedRect(bx, baseline - h, kBarW, h, 1, 2, true, true, false, false, true);
      }
    }
  }

  // ---- 03 recent grid (no card): heading + three covers --------------------
  {
    const Rect section = rects.recentCard;
    renderer.drawText(NOTOSERIF_14_FONT_ID, section.x, rects.recentHeaderY, tr(STR_HOME_RECENT_READING), true,
                      EpdFontFamily::BOLD);
    const int total = books != nullptr ? static_cast<int>(books->size()) : 0;
    char all[48];
    std::snprintf(all, sizeof(all), I18N.get(StrId::STR_ALL_BOOKS_FMT), static_cast<unsigned>(total));
    // The link sits on the heading's baseline: its top is the heading top plus
    // the difference between the two ascents (a fixed +4 read as top-aligned
    // once the heading grew at 125% + extra-large type).
    const int allY = rects.recentHeaderY + renderer.getFontAscenderSize(NOTOSERIF_14_FONT_ID) -
                     renderer.getFontAscenderSize(SMALL_FONT_ID);
    const int allW = renderer.getTextWidth(SMALL_FONT_ID, all);
    const int allX = rects.recentChevron.x - 10 - allW;
    renderer.drawText(SMALL_FONT_ID, allX, allY, all);
    drawChevron(renderer, rects.recentChevron.x, allY + (smallLine - 10) / 2, 10, true);
    if (selected == 5) {
      renderer.drawLine(allX - 2, allY + smallLine, rects.recentChevron.x + 8, allY + smallLine, true);
    }

    bool anyExtra = false;
    for (int i = 0; i < 3; ++i) {
      const int bookIndex = i + 1;
      if (books == nullptr || bookIndex >= static_cast<int>(books->size())) continue;
      anyExtra = true;
      const Rect item = rects.recentItems[i];
      const Rect cover = rects.recentCovers[i];
      if (drawCoverArt) {
        drawBookCover(bookIndex, cover);
      } else {
        renderer.fillRect(cover.x, cover.y, cover.width, cover.height, false);
      }
      if (UITheme::getInstance().usesCpyLayout()) {
        drawPaperCoverFrame(renderer, cover);
      }
      const RecentBook& recent = (*books)[bookIndex];
      const ReadingBookStats* stats = statsAt(bookIndex);
      const int pct = stats != nullptr ? static_cast<int>(stats->lastProgressPercent) : 0;

      // Source seal bottom-left (the mock's single 晋/微/本 character), update
      // badge top-right.
      const char* source = sourceLabelForPath(recent.path);
      const std::string seal = firstUtf8Glyph(source);
      const int sealTextW = renderer.getTextWidth(SMALL_FONT_ID, seal.c_str(), EpdFontFamily::BOLD);
      const int sealW = sealTextW + 10;
      const int sealH = smallLine + 6;
      const int sealX = cover.x + 5;
      const int sealY = cover.y + cover.height - sealH - 5;
      renderer.fillRect(sealX, sealY, sealW, sealH, false);
      renderer.drawRect(sealX, sealY, sealW, sealH, 1, true);
      renderer.drawText(SMALL_FONT_ID, sealX + 5, sealY + (sealH - smallLine) / 2, seal.c_str(), true,
                        EpdFontFamily::BOLD);
#ifdef BOARD_HAS_PSRAM
      const auto gap = booksource::updateGapForPath(recent.path.c_str());
      if (gap.known && gap.newChapters > 0) {
        char badge[8];
        std::snprintf(badge, sizeof(badge), "+%u",
                      static_cast<unsigned>(std::min<uint32_t>(gap.newChapters, 99)));
        const int badgeTextW = renderer.getTextWidth(SMALL_FONT_ID, badge, EpdFontFamily::BOLD);
        const int badgeW = badgeTextW + 10;
        const int badgeH = smallLine + 4;
        const int badgeX = cover.x + cover.width - badgeW - 5;
        renderer.fillRoundedRect(badgeX, cover.y + 5, badgeW, badgeH, 4, Color::Black);
        renderer.drawText(SMALL_FONT_ID, badgeX + 5, cover.y + 5 + (badgeH - smallLine) / 2, badge, false,
                          EpdFontFamily::BOLD);
      }
#endif

      const std::string title = renderer.truncatedText(
          SMALL_FONT_ID, recent.title.empty() ? recent.path.c_str() : recent.title.c_str(), item.width,
          EpdFontFamily::BOLD);
      renderer.drawText(SMALL_FONT_ID, item.x, cover.y + rects.recentTitleDY, title.c_str(), true,
                        EpdFontFamily::BOLD);

      // Progress rail + percent on one line, as in the mock: the rail is a
      // 4 px track vertically centred on the percentage text.
      char pctText[8];
      std::snprintf(pctText, sizeof(pctText), "%d%%", pct);
      const int pctW = renderer.getTextWidth(SMALL_FONT_ID, pctText);
      const int metaY = cover.y + rects.recentMetaDY;
      const int pctLineH = renderer.getLineHeight(SMALL_FONT_ID);
      const int railH = 4;
      const int railY = metaY + (pctLineH - railH) / 2;
      const int barW = std::max(16, item.width - pctW - 8);
      renderer.fillRoundedRect(item.x, railY, barW, railH, 2, Color::LightGray);
      const int fillW = barW * std::clamp(pct, 0, 100) / 100;
      if (fillW > 0) renderer.fillRoundedRect(item.x, railY, fillW, railH, 2, Color::Black);
      renderer.drawText(SMALL_FONT_ID, item.x + item.width - pctW, metaY, pctText);
      if (selected == 2 + i) {
        renderer.drawRoundedRect(item.x - 4, cover.y - 4, item.width + 8, cover.height + 8, 2, 8, true);
      }
    }
    if (!anyExtra) {
      const int emptyY = section.y + 40 + 60;
      UITheme::drawCenteredText(renderer, Rect{section.x, emptyY - 8, section.width, 40}, SMALL_FONT_ID, emptyY,
                                tr(STR_NO_RECENT_BOOKS));
    }
  }

  // ---- 04 sync band at the page foot ---------------------------------------
  if (syncRowVisible()) {
    const Rect& row = rects.syncRow;
    drawHairline(renderer, row.x, row.x + row.width, row.y);
    if (selected == 6) renderer.drawRoundedRect(row.x, row.y, row.width, row.height, 2, 10, true);
    const int iconSize = rects.syncIconSize;
    drawMaskIcon(renderer, icon_refresh_cw_48, row.x + rects.syncPad, row.y + (row.height - iconSize) / 2, iconSize);
    const int textX = row.x + rects.syncPad + iconSize + 14;
    const int lineH = renderer.getLineHeight(UI_10_FONT_ID);
    renderer.drawText(UI_10_FONT_ID, textX, row.y + (row.height - lineH) / 2,
                      I18N.get(StrId::STR_JJWXC_CHECK_UPDATES_ACTION), true);
    const std::string action = tr(STR_CHECK_SHORT);
    const int actionW = renderer.getTextWidth(SMALL_FONT_ID, action.c_str(), EpdFontFamily::BOLD);
    const int pillH = rects.syncPillH;
    // The mock's info chip is snug: px-2 (≈4 device) on each side, not a
    // px-2 (8 css ≈ 15 device) each side, not a capsule-wide 4: the mock's
    // outline never hugs the label (4.7" capture 2026-12-16).
    constexpr int kPillPadX = 14;
    const int pillW = actionW + kPillPadX * 2;
    const int pillX = row.x + row.width - rects.syncPad - pillW;
    const int pillY = row.y + (row.height - pillH) / 2;
    renderer.fillRoundedRect(pillX, pillY, pillW, pillH, pillH / 2, Color::White);
    renderer.drawRoundedRect(pillX, pillY, pillW, pillH, 2, pillH / 2, true);
    renderer.drawText(SMALL_FONT_ID, pillX + kPillPadX,
                      pillY + (pillH - renderer.getLineHeight(SMALL_FONT_ID)) / 2, action.c_str(), true,
                      EpdFontFamily::BOLD);
  }
}

void InxRecentActivity::render(RenderLock&&) {
  // One full-page 16-level pass. The cover keeps its Gray2 tones and the tile
  // icons get their four levels in the same canvas. Partial-area scans are
  // deliberately not used: on this raw LCD panel a partial scan can latch the
  // source/gate driver state and produce a horizontal smear that only a reboot
  // clears.
  const bool gray16 = renderer.beginGrayscale16();
  if (!gray16) renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  const Rect safeArea = UITheme::getInstance().getScreenSafeArea(renderer, false, false);
  // The band title is the page name, not the underlying activity's old name:
  // CPY's home is the dashboard (frame 02 titles it 首页, matching the tab).
  drawPageHeader(Rect{0, metrics.topPadding, width, metrics.headerHeight}, tr(STR_HOME_SHORTCUT));
  const Rect content = contentRect();

  if (content.width > 0 && content.height > 0) {
    const GfxRenderer::ClipScope clip(renderer, content.x, content.y, content.width, content.height);
    drawDashboard(content, /*drawCoverArt=*/true);
  }

  const auto labels = mainTabButtonLabels(SETTINGS.standbyShortcutEnabled ? tr(STR_STANDBY_TITLE) : "", tr(STR_OPEN),
                                          books && books->size() > 1, false);
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  if (usesMainTabBar() && mappedInput.hasTouch() && !mainTabsAtBottom()) {
    int top, right, bottom, left;
    renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
    const int footerTop = renderer.getScreenHeight() - InxRecentGeometry::footerReservedHeight;
    GUI.drawMainTabStatusBar(renderer, Rect{left, footerTop, std::max(0, width - left - right),
                                            std::max(0, renderer.getScreenHeight() - bottom - footerTop)});
  } else if (!hasMainTabStatusBar()) {
    Rect battery = InxRecentGeometry::batteryRect(safeArea);
    if (mainTabsAtBottom()) battery.y = safeArea.y + metrics.topPadding + 5;
    GUI.drawBatteryRight(renderer, battery,
                         SETTINGS.hideBatteryPercentage != CrossPointSettings::HIDE_BATTERY_PERCENTAGE::HIDE_ALWAYS);
  }
  if (prepareNextMissingCover()) {
    // Do not push a half-built cover page; the next pass re-begins the canvas.
    if (gray16) renderer.cancelGrayscale16();
    return;
  }
  if (packRetryPopup_.processRender(renderer, mappedInput)) return;
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  if (signInReminder_.processRender(renderer, mappedInput)) return;
#endif
  // A tap that already queued another screen makes this frame dead on arrival:
  // paying its ~0.4 s panel scan would be pure latency on the way to the one the
  // user asked for (rapid Home <-> Library switching).
  if (activityManager.isSwitchPending()) {
    if (gray16) renderer.cancelGrayscale16();
    return;
  }
  if (gray16) {
    renderer.commitGrayscale16(false);
  } else {
    renderer.displayBuffer();
  }
  coverProgressPushed_ = false;  // next pass gets its own single progress push
  coverLoadingSinceMs_ = 0;      // and its own deadline
}
