#include "InxRecentActivity.h"

#include <Bitmap.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>

#include <algorithm>
#include <cstdio>
#include <string>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "ReadingStatsStore.h"
#include "util/TimeUtils.h"
#include "components/SubpageLayout.h"
#include "components/UITheme.h"
#include "components/icons/cover.h"
#include "components/icons/inx_apps.h"
#include "components/themes/inx/InxTheme.h"
#include "fontIds.h"
#include "util/BookCoverLoader.h"
#include "util/ReadingStatsAnalytics.h"

namespace {
constexpr int kGap = UiHighDpiProfile::enabled ? UiHighDpiProfile::controlGap : 8;
constexpr int kPagePadding = UiHighDpiProfile::enabled ? UiHighDpiProfile::contentPadding : 18;
constexpr int kProgressHeight = 6;

const char* titleOf(const RecentBook& book) { return book.title.empty() ? book.path.c_str() : book.title.c_str(); }

void drawMiniProgress(const GfxRenderer& renderer, const Rect rect, const uint8_t percent) {
  renderer.fillRect(rect.x, rect.y, rect.width, rect.height, false);
  renderer.drawRect(rect.x, rect.y, rect.width, rect.height);
  const int innerWidth = std::max(0, rect.width - 2);
  const int fillWidth = innerWidth * std::min<int>(percent, 100) / 100;
  if (fillWidth > 0) renderer.fillRect(rect.x + 1, rect.y + 1, fillWidth, std::max(0, rect.height - 2));
}

uint8_t progressOf(const ReadingBookStats* stats) { return stats ? stats->lastProgressPercent : 0; }

void drawSparseInk(const GfxRenderer& renderer, const Rect rect) {
  for (int y = rect.y; y < rect.y + rect.height; y += 2) {
    for (int x = rect.x; x < rect.x + rect.width; x += 2) renderer.drawPixel(x, y, true);
  }
}

void drawDottedSeparator(const GfxRenderer& renderer, const int x, const int y, const int width) {
  for (int px = x; px < x + width; px += 3) renderer.drawPixel(px, y, true);
}

Rect fitCoverRect(const Rect bounds) {
  const auto size = InxCoverGeometry::fit(bounds.width, bounds.height);
  return Rect{bounds.x + (bounds.width - size.width) / 2, bounds.y + (bounds.height - size.height) / 2, size.width,
              size.height};
}

void drawThickFrame(const GfxRenderer& renderer, const Rect rect, const int thickness = 3) {
  for (int inset = 0; inset < thickness; ++inset) {
    renderer.drawRect(rect.x - inset, rect.y - inset, rect.width + inset * 2, rect.height + inset * 2, true);
  }
}

void drawProgressBadge(const GfxRenderer& renderer, const Rect cover, const uint8_t progress) {
  char label[8];
  snprintf(label, sizeof(label), "%u%%", static_cast<unsigned>(progress));
  const int textWidth = renderer.getTextWidth(SMALL_FONT_ID, label);
  const int textHeight = renderer.getLineHeight(SMALL_FONT_ID);
  const int width = std::max(24, textWidth + 8);
  const int height = textHeight + 4;
  const int x = cover.x + cover.width - width - 2;
  const int y = cover.y + 2;
  renderer.fillRect(x, y, width, height, true);
  renderer.drawText(SMALL_FONT_ID, x + (width - textWidth) / 2, y + 2, label, false, EpdFontFamily::BOLD);
}

void drawMetric(const GfxRenderer& renderer, const int x, const int y, const char* value, const char* label,
                const int width) {
  const std::string shownValue = renderer.truncatedText(UI_12_FONT_ID, value, width, EpdFontFamily::BOLD);
  const std::string shownLabel = renderer.truncatedText(SMALL_FONT_ID, label, width);
  renderer.drawText(UI_12_FONT_ID, x, y, shownValue.c_str(), true, EpdFontFamily::BOLD);
  renderer.drawText(SMALL_FONT_ID, x, y + renderer.getLineHeight(UI_12_FONT_ID) + 4, shownLabel.c_str());
}

void drawBookText(const GfxRenderer& renderer, const RecentBook& book, const int x, const int y, const int width,
                  const bool author) {
  const std::string title = renderer.truncatedText(UI_10_FONT_ID, titleOf(book), width, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, x, y, title.c_str(), true, EpdFontFamily::BOLD);
  if (author && !book.author.empty()) {
    const std::string subtitle = renderer.truncatedText(SMALL_FONT_ID, book.author.c_str(), width);
    renderer.drawText(SMALL_FONT_ID, x,
                      y + (UiHighDpiProfile::enabled ? renderer.getLineHeight(UI_10_FONT_ID) + 6 : 27),
                      subtitle.c_str());
  }
}
}  // namespace

void InxRecentActivity::selectMainTabContentEdge(const MainTabContentEdge edge) {
  if (layout() == InxRecentLayout::Dashboard) {
    // Key navigation from the tab strip lands on the first/last dashboard
    // slot, not on a book index the dashboard does not use.
    selected = MainTabs::contentEdgeIndex(edge, kDashSlots);
    return;
  }
  selected = MainTabs::contentEdgeIndex(edge, books ? static_cast<int>(books->size()) : 0);
}

InxRecentLayout InxRecentActivity::layout() const {
  // The CPY home is a fixed dashboard; the InxRecentLayout setting only drives
  // the INX theme's five pickable variants.
  if (UITheme::getInstance().usesCpyLayout()) return InxRecentLayout::Dashboard;
  const auto value = static_cast<InxRecentLayout>(SETTINGS.inxRecentLayout);
  return value < InxRecentLayout::Count && value != InxRecentLayout::Dashboard ? value : InxRecentLayout::Flow;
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
  selected = 0;
  thumbnailHeight = 0;
  targetCoverStates.fill(CoverCacheState::Unchecked);
  fallbackCoverStates.fill(CoverCacheState::Unchecked);
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
  clearCoverCaches();
#endif
  requestUpdate();
}

void InxRecentActivity::onExit() {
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

void InxRecentActivity::openSelected() {
  if (!books || selected < 0 || selected >= static_cast<int>(books->size())) return;
  onSelectBook((*books)[selected].path);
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

#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
bool InxRecentActivity::tryDrawBookCover(const std::string& path, const Rect& bounds, CoverCacheState& state,
                                         CoverRamCache& cache) {
#else
bool InxRecentActivity::tryDrawBookCover(const std::string& path, const Rect& bounds, CoverCacheState& state) {
#endif
  switch (state) {
    case CoverCacheState::Unchecked:
      if (!Storage.exists(path.c_str())) {
        state = CoverCacheState::Missing;
        return false;
      }
      state = CoverCacheState::Ready;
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
      if (book.coverBmpPath.find("[HEIGHT]") != std::string::npos &&
          thumbnailHeight != InxMetrics::values.homeCoverHeight) {
        path = UITheme::getCoverThumbPath(book.coverBmpPath, InxMetrics::values.homeCoverHeight);
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
        if (tryDrawBookCover(path, bounds, fallbackCoverStates[bookIndex], fallbackCoverCaches[bookIndex])) return true;
#else
        if (tryDrawBookCover(path, bounds, fallbackCoverStates[bookIndex])) return true;
#endif
      }
    }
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
  const size_t count = std::min(books->size(), RecentBooksStore::MAX_RECENT_BOOKS);
  for (size_t index = 0; index < count; ++index) {
    CoverCacheState& state = targetCoverStates[index];
    switch (state) {
      case CoverCacheState::Unchecked: {
        const std::string& templatePath = (*books)[index].coverBmpPath;
        if (templatePath.empty()) {
          state = CoverCacheState::Unavailable;
          continue;
        }
        state = Storage.exists(UITheme::getCoverThumbPath(templatePath, thumbnailHeight).c_str())
                    ? CoverCacheState::Ready
                    : CoverCacheState::Missing;
        if (state == CoverCacheState::Ready) continue;
        break;
      }
      case CoverCacheState::Ready:
      case CoverCacheState::Unavailable:
        continue;
      case CoverCacheState::Missing:
        break;
    }

    renderer.displayBuffer();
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

int InxRecentActivity::indexFromPoint(const int x, const int y) const {
  return InxRecentGeometry::indexFromPoint(contentRect(), x, y, selected, books ? static_cast<int>(books->size()) : 0,
                                           layout());
}

void InxRecentActivity::loop() {
  if (layout() == InxRecentLayout::Dashboard) {
    loopDashboard();
    return;
  }
  if (!books || books->empty()) return;

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    openSelected();
    return;
  }

  int x = 0;
  int y = 0;
  if (mappedInput.wasScreenTouchDown(x, y)) {
    const int touched = indexFromPoint(x, y);
    if (touched >= 0 && touched != selected) {
      selected = touched;
      requestUpdate();
    }
    return;
  }
  if (mappedInput.wasScreenTapped(x, y)) {
    const int touched = indexFromPoint(x, y);
    if (touched >= 0) {
      selected = touched;
      openSelected();
    }
    return;
  }

  const int count = static_cast<int>(books->size());
  const auto swipe = mappedInput.wasSwipe();
  if (mappedInput.wasReleased(MappedInputManager::Button::NavNext) || swipe == MappedInputManager::SwipeDir::Up ||
      swipe == MappedInputManager::SwipeDir::Left) {
    selected = (selected + 1) % count;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::NavPrevious) || swipe == MappedInputManager::SwipeDir::Down ||
      swipe == MappedInputManager::SwipeDir::Right) {
    selected = (selected + count - 1) % count;
    requestUpdate();
    return;
  }
}

void InxRecentActivity::drawFlow(const Rect& content) {
  const bool showSelection = showMainTabContentSelection();
  const int count = static_cast<int>(books->size());
  const RecentBook& book = (*books)[selected];
  const int carouselHeight = std::max(1, content.height * 50 / 100);
  const Rect carousel{content.x, content.y + 5, content.width, carouselHeight};
  drawSparseInk(renderer, carousel);

  const auto centerSize = InxCoverGeometry::fit(carousel.width, std::max(1, carousel.height * 94 / 100));
  const Rect center{carousel.x + (carousel.width - centerSize.width) / 2,
                    carousel.y + (carousel.height - centerSize.height) / 2, centerSize.width, centerSize.height};
  setThumbnailHeight(center.height);
  const auto sideSize = InxCoverGeometry::fit(carousel.width, std::max(1, center.height * 90 / 100));
  const int sideTop = center.y + (center.height - sideSize.height) / 2;
  const int sideGap = std::max(kGap, content.width * 4 / 100);
  // The render scope clips side covers and all following text to the content area.
  if (selected > 0) {
    drawBookCover(selected - 1, Rect{center.x - sideSize.width - sideGap, sideTop, sideSize.width, sideSize.height});
  }
  if (selected + 1 < count) {
    drawBookCover(selected + 1, Rect{center.x + center.width + sideGap, sideTop, sideSize.width, sideSize.height});
  }
  drawBookCover(selected, center);
  if (showSelection) drawThickFrame(renderer, center);

  const int dividerY = carousel.y + carousel.height + 10;
  renderer.drawLine(content.x, dividerY, content.x + content.width - 1, dividerY, true);
  const int textY = dividerY + 15;
  const int textX = content.x + kPagePadding;
  drawBookText(renderer, book, textX, textY, content.width - kPagePadding * 2, true);

  const ReadingBookStats* stats = statsAt(selected);
  const uint8_t progress = progressOf(stats);
  const int progressY = textY + (UiHighDpiProfile::enabled ? renderer.getLineHeight(UI_10_FONT_ID) +
                                                                 renderer.getLineHeight(SMALL_FONT_ID) + 24
                                                           : 58);
  const int progressWidth = std::max(24, (content.width - kPagePadding * 2) / 2);
  drawMiniProgress(renderer, Rect{textX, progressY, progressWidth, kProgressHeight}, progress);
  char percent[8];
  snprintf(percent, sizeof(percent), "%u%%", static_cast<unsigned>(progress));
  renderer.drawText(SMALL_FONT_ID, textX + progressWidth + 12,
                    progressY - (renderer.getLineHeight(SMALL_FONT_ID) - kProgressHeight) / 2, percent);

  const int metricsTop = progressY + (UiHighDpiProfile::enabled ? 48 : 34);
  const int metricWidth = (content.width - kPagePadding * 2 - kGap) / 2;
  const int metricHeight = std::max(1, (content.y + content.height - metricsTop) / 2);
  const std::string total = stats ? ReadingStatsAnalytics::formatDurationHm(stats->totalReadingMs) : "0m";
  const std::string last = stats ? ReadingStatsAnalytics::formatDurationHm(stats->lastSessionMs) : "0m";
  char sessions[16];
  char chapter[8];
  snprintf(sessions, sizeof(sessions), "%u", stats ? static_cast<unsigned>(stats->sessions) : 0U);
  snprintf(chapter, sizeof(chapter), "%u%%", stats ? static_cast<unsigned>(stats->chapterProgressPercent) : 0U);
  drawMetric(renderer, textX, metricsTop, total.c_str(), tr(STR_TOTAL_TIME), metricWidth);
  drawMetric(renderer, textX + metricWidth + kGap, metricsTop, sessions, tr(STR_SESSIONS), metricWidth);
  drawMetric(renderer, textX, metricsTop + metricHeight, last.c_str(), tr(STR_LAST_SESSION), metricWidth);
  drawMetric(renderer, textX + metricWidth + kGap, metricsTop + metricHeight, chapter, tr(STR_CHAPTER_PROGRESS),
             metricWidth);
}

void InxRecentActivity::drawGrid(const Rect& content) {
  const bool showSelection = showMainTabContentSelection();
  const int start = InxRecentGeometry::pageStart(selected, static_cast<int>(books->size()), layout());
  const int cellWidth = content.width / 2;
  const int cellHeight = content.height / 2;
  for (int slot = 0; slot < 4 && start + slot < static_cast<int>(books->size()); ++slot) {
    const int index = start + slot;
    const int column = slot % 2;
    const int row = slot / 2;
    const Rect cell{content.x + column * cellWidth + kGap / 2, content.y + row * cellHeight + kGap / 2,
                    cellWidth - kGap, cellHeight - kGap};
    if (showSelection && index == selected) drawSparseInk(renderer, cell);
    const Rect cover = fitCoverRect(Rect{cell.x + kGap, cell.y + kGap, cell.width - kGap * 2, cell.height - kGap * 2});
    if (slot == 0) setThumbnailHeight(cover.height);
    drawBookCover(index, cover);
    if (showSelection && index == selected) drawThickFrame(renderer, cover);
    const int barWidth = std::max(24, cover.width - 30);
    const int barX = cover.x + (cover.width - barWidth) / 2;
    const int barY = cover.y + cover.height - 18;
    renderer.fillRect(barX - 2, barY - 2, barWidth + 4, kProgressHeight + 4, false);
    drawMiniProgress(renderer, Rect{barX, barY, barWidth, kProgressHeight}, progressOf(statsAt(index)));
  }
}

void InxRecentActivity::drawList(const Rect& content) {
  const bool showSelection = showMainTabContentSelection();
  const int start = InxRecentGeometry::pageStart(selected, static_cast<int>(books->size()), layout());
  const int rowHeight = content.height / 5;
  for (int slot = 0; slot < 5 && start + slot < static_cast<int>(books->size()); ++slot) {
    const int index = start + slot;
    const Rect row{content.x, content.y + slot * rowHeight, content.width, rowHeight};
    if (showSelection && index == selected) drawSparseInk(renderer, row);
    const Rect cover = fitCoverRect(Rect{row.x + kPagePadding, row.y + 5, 88, row.height - 10});
    if (slot == 0) setThumbnailHeight(cover.height);
    drawBookCover(index, cover);
    const int textX = cover.x + cover.width + 14;
    const int textWidth = row.x + row.width - kPagePadding - textX;
    drawBookText(renderer, (*books)[index], textX, row.y + 14, textWidth, true);
    drawMiniProgress(renderer,
                     Rect{textX, row.y + row.height - 15, std::max(24, textWidth * 80 / 100), kProgressHeight},
                     progressOf(statsAt(index)));
    if (slot + 1 < 5 && start + slot + 1 < static_cast<int>(books->size())) {
      drawDottedSeparator(renderer, row.x + kGap, row.y + row.height - 1, row.width - kGap * 2);
    }
  }
}

void InxRecentActivity::drawIcons(const Rect& content) {
  const bool showSelection = showMainTabContentSelection();
  const int start = InxRecentGeometry::pageStart(selected, static_cast<int>(books->size()), layout());
  const int cellWidth = content.width / 3;
  const int cellHeight = content.height / 3;
  for (int slot = 0; slot < 9 && start + slot < static_cast<int>(books->size()); ++slot) {
    const int index = start + slot;
    const int column = slot % 3;
    const int row = slot / 3;
    const Rect cell{content.x + column * cellWidth + 5, content.y + row * cellHeight + 5, cellWidth - 10,
                    cellHeight - 10};
    const Rect cover = fitCoverRect(Rect{cell.x + 4, cell.y + 4, cell.width - 8, cell.height - 8});
    if (slot == 0) setThumbnailHeight(cover.height);
    drawBookCover(index, cover);
    drawProgressBadge(renderer, cover, progressOf(statsAt(index)));
    if (showSelection && index == selected)
      drawThickFrame(renderer, Rect{cover.x - 2, cover.y - 2, cover.width + 4, cover.height + 4});
  }
}

void InxRecentActivity::drawCover(const Rect& content) {
  const bool showSelection = showMainTabContentSelection();
  constexpr int progressGap = 10;
  const int progressBlockHeight = progressGap + 8;
  const int targetWidth = std::max(1, content.width * 78 / 100);
  const Rect cover = fitCoverRect(Rect{content.x + (content.width - targetWidth) / 2, content.y + 6, targetWidth,
                                       std::max(1, content.height - progressBlockHeight - 12)});
  setThumbnailHeight(cover.height);
  drawBookCover(selected, cover);
  if (showSelection) drawThickFrame(renderer, cover);
  const int barWidth = std::max(24, cover.width * 80 / 100);
  drawMiniProgress(renderer,
                   Rect{cover.x + (cover.width - barWidth) / 2, cover.y + cover.height + progressGap, barWidth, 8},
                   progressOf(statsAt(selected)));
}

InxRecentActivity::DashLayout InxRecentActivity::dashboardLayout(const Rect& content) const {
  const int pad = UITheme::getInstance().getMetrics().contentSidePadding;
  const int x = content.x + pad;
  const int w = std::max(1, content.width - pad * 2);
  DashLayout out;
  out.firstCard = Rect{x, content.y + 8, w, 272};
  // Frame 02: "近7天阅读 / 累计 X" is a bare section row above the card; the
  // card itself carries "每天阅读时长 / 日均 Y" over the bars.
  out.sectionHeader = Rect{x, out.firstCard.y + out.firstCard.height + 8, w, 52};
  out.statsCard = Rect{x, out.sectionHeader.y + out.sectionHeader.height + 4, w, 262};
  constexpr int gap = 16;
  const int tw = std::max(1, (w - gap * 3) / 4);
  for (int i = 0; i < 4; ++i) {
    out.tiles[i] = Rect{x + i * (tw + gap), out.statsCard.y + out.statsCard.height + 24, tw, 146};
  }
  return out;
}

int InxRecentActivity::dashboardIndexFromPoint(const int x, const int y) const {
  const DashLayout rects = dashboardLayout(contentRect());
  const auto hit = [x, y](const Rect& r) {
    return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
  };
  if (hit(rects.firstCard)) return 0;
  if (hit(rects.statsCard)) return 1;
  for (int i = 0; i < 4; ++i) {
    if (hit(rects.tiles[i])) return 2 + i;
  }
  return -1;
}

void InxRecentActivity::loopDashboard() {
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
  // Left/right cycles the continue card's recent books (swipe affordance the
  // user asked for); up/down keeps moving between dashboard slots.
  if (swipe == MappedInputManager::SwipeDir::Left ||
      mappedInput.wasReleased(MappedInputManager::Button::Right)) {
    cycleDashRecent(1);
    return;
  }
  if (swipe == MappedInputManager::SwipeDir::Right ||
      mappedInput.wasReleased(MappedInputManager::Button::Left)) {
    cycleDashRecent(-1);
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::NavNext) || swipe == MappedInputManager::SwipeDir::Up) {
    selected = (selected + 1) % kDashSlots;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::NavPrevious) ||
      swipe == MappedInputManager::SwipeDir::Down) {
    selected = (selected + kDashSlots - 1) % kDashSlots;
    requestUpdate();
    return;
  }
}

int InxRecentActivity::dashRecentMax() const {
  if (!books || books->empty()) return 0;
  return std::min<int>(3, static_cast<int>(books->size()));
}

void InxRecentActivity::cycleDashRecent(const int delta) {
  const int count = dashRecentMax();
  if (count <= 0) return;
  dashRecent_ = ((dashRecent_ + delta) % count + count) % count;
  requestUpdate();
}

void InxRecentActivity::dashboardActivate(const int index) {
  switch (index) {
    case 0:
      openSelected();  // opens the first recent book; no-op when the list is empty
      return;
    case 1:
    case 4:
      activityManager.goToReadingStats();
      return;
    case 2:
      activityManager.goToFileTransfer();
      return;
    case 3:
      activityManager.goToJoinNetwork();
      return;
    case 5:
      activityManager.goToFileBrowser();
      return;
    default:
      return;
  }
}

void InxRecentActivity::drawDashboard(const Rect& content) {
  const DashLayout rects = dashboardLayout(content);
  const bool hasBook = books != nullptr && !books->empty();

  // Slot 0: continue reading, or the empty-state card.
  GUI.drawCardFrame(renderer, rects.firstCard, selected == 0);
  if (!hasBook) {
    GUI.drawEmptyState(renderer,
                       Rect{rects.firstCard.x + 2, rects.firstCard.y + 2, rects.firstCard.width - 4,
                            rects.firstCard.height - 4},
                       tr(STR_NO_RECENT_BOOKS));
  } else {
    const int recentCount = dashRecentMax();
    if (dashRecent_ >= recentCount) dashRecent_ = 0;
    const Rect cover{rects.firstCard.x + 24, rects.firstCard.y + 24, 168, 224};
    // Without this the dashboard ran with thumbnailHeight == 0: drawBookCover
    // fell to the placeholder and prepareNextMissingCover refused to generate
    // (device feedback: the continue card never showed a real cover).
    setThumbnailHeight(cover.height);
    drawBookCover(dashRecent_, cover);
    const int textX = cover.x + cover.width + 24;
    const int cardRight = rects.firstCard.x + rects.firstCard.width - 24;
    const int textW = std::max(1, cardRight - textX);
    const RecentBook& book = (*books)[dashRecent_];
    const std::string title = renderer.truncatedText(
        UI_12_FONT_ID, book.title.empty() ? book.path.c_str() : book.title.c_str(), textW, EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, textX, rects.firstCard.y + 32, title.c_str(), true, EpdFontFamily::BOLD);
    const std::string author = renderer.truncatedText(UI_10_FONT_ID, book.author.c_str(), textW);
    renderer.drawText(UI_10_FONT_ID, textX, rects.firstCard.y + 84, author.c_str());

    const ReadingBookStats* stats = statsAt(dashRecent_);
    const int pct = stats != nullptr ? static_cast<int>(stats->lastProgressPercent) : 0;
    // One row: the "已读 N%" label, then the wave bar stretched across the
    // remaining width (user feedback, 2026-10-16 — the stacked layout left a
    // stubby 260px bar with the label orphaned on its own row). The row keeps
    // clear of the author line so the swim duck's head (drawn above the
    // waterline) cannot touch it.
    char pctValue[16];
    std::snprintf(pctValue, sizeof(pctValue), "%d%%", pct);
    char pctText[48];
    std::snprintf(pctText, sizeof(pctText), I18N.get(StrId::STR_CPY_READ_PERCENT), pctValue);
    constexpr int kProgressRowTop = 148;
    constexpr int kBarHeight = 24;
    const int labelW = renderer.getTextWidth(UI_10_FONT_ID, pctText);
    const int barX = textX + labelW + 16;
    const int barW = std::max(24, cardRight - barX);
    renderer.drawText(UI_10_FONT_ID, textX,
                      rects.firstCard.y + kProgressRowTop + kBarHeight / 2 - renderer.getLineHeight(UI_10_FONT_ID) / 2,
                      pctText);
    GUI.drawProgressBar(renderer, Rect{barX, rects.firstCard.y + kProgressRowTop, barW, kBarHeight},
                        static_cast<size_t>(pct), 100, false);

    // "继续阅读" is the card's primary action: a black filled pill (the
    // design's button language) instead of the old bold text link that read
    // as static copy (user feedback, 2026-10-16).
    // Outlined capsule: an unfocused action must not read as inverted/pressed
    // (device feedback, 2026-10-17); black fill is reserved for the focused
    // state language used elsewhere (chips, disclosure pills).
    const std::string resume = std::string(tr(STR_RESUME)) + " >";
    const int resumeW = renderer.getTextWidth(UI_12_FONT_ID, resume.c_str(), EpdFontFamily::BOLD);
    constexpr int kPillH = 52;
    const int pillW = resumeW + 56;
    const int pillY = rects.firstCard.y + rects.firstCard.height - 24 - kPillH;
    renderer.fillRoundedRect(textX, pillY, pillW, kPillH, kPillH / 2, Color::White);
    renderer.drawRoundedRect(textX, pillY, pillW, kPillH, 2, kPillH / 2, true);
    renderer.drawText(UI_12_FONT_ID, textX + (pillW - resumeW) / 2,
                      pillY + (kPillH - renderer.getLineHeight(UI_12_FONT_ID)) / 2, resume.c_str(), true,
                      EpdFontFamily::BOLD);
    // Carousel position dots (recent three): filled = shown book; swipe
    // left/right on the card cycles (user request, 2026-10-16).
    if (recentCount > 1) {
      constexpr int kDot = 10;
      constexpr int kDotGap = 12;
      const int dotsW = recentCount * kDot + (recentCount - 1) * kDotGap;
      int dotX = cardRight - dotsW;
      const int dotY = pillY + (kPillH - kDot) / 2;
      for (int i = 0; i < recentCount; ++i) {
        if (i == dashRecent_) {
          renderer.fillRoundedRect(dotX, dotY, kDot, kDot, kDot / 2, Color::Black);
        } else {
          renderer.drawRoundedRect(dotX, dotY, kDot, kDot, 2, kDot / 2, true);
        }
        dotX += kDot + kDotGap;
      }
    }
  }

  // Slot 1: last-7-days chart.
  GUI.drawCardFrame(renderer, rects.statsCard, selected == 1);
  auto days = ReadingStatsAnalytics::buildTimelineEntries(7);  std::sort(days.begin(), days.end(),
            [](const ReadingStatsAnalytics::TimelineDayEntry& a, const ReadingStatsAnalytics::TimelineDayEntry& b) {
              return a.dayOrdinal < b.dayOrdinal;
            });
  // The design's week strip (frame 02): a fixed today-6..today window with
  // zero days included, weekday labels and a baseline hairline. The sparse
  // entries alone used to stretch a single day across the whole card. Without
  // a plausible clock there is no calendar to project, so the sparse days
  // draw as-is.
  const time_t now = time(nullptr);
  const bool weekWindow = now > 1700000000;
  std::array<uint64_t, 7> weekMs{};
  uint32_t todayOrdinal = 0;
  int columnCount = static_cast<int>(days.size());
  uint64_t totalMs = 0;
  uint64_t maxMs = 1;
  if (weekWindow) {
    todayOrdinal = TimeUtils::getLocalDayOrdinal(static_cast<uint32_t>(now));
    for (const auto& day : READING_STATS.getReadingDays()) {
      if (day.dayOrdinal <= todayOrdinal && todayOrdinal - day.dayOrdinal < weekMs.size()) {
        weekMs[todayOrdinal - day.dayOrdinal] += day.readingMs;
      }
    }
    for (const uint64_t ms : weekMs) {
      totalMs += ms;
      maxMs = std::max(maxMs, ms);
    }
    columnCount = static_cast<int>(weekMs.size());
  } else {
    for (const auto& day : days) {
      totalMs += day.totalReadingMs;
      maxMs = std::max(maxMs, day.totalReadingMs);
    }
  }
  // Frame 02: the section row ("近7天阅读 / 累计 X") is bare, above the card.
  {
    const int lineH = renderer.getLineHeight(UI_10_FONT_ID);
    const int rowX = rects.sectionHeader.x;
    const int rowRight = rects.sectionHeader.x + rects.sectionHeader.width;
    const int textY = rects.sectionHeader.y + (rects.sectionHeader.height - lineH) / 2;
    renderer.drawText(UI_10_FONT_ID, rowX, textY, tr(STR_DASH_LAST7), true, EpdFontFamily::BOLD);
    const std::string totalText =
        std::string(tr(STR_DASH_TOTAL)) + " " + ReadingStatsAnalytics::formatDurationHm(totalMs);
    const int totalW = renderer.getTextWidth(UI_10_FONT_ID, totalText.c_str());
    renderer.drawText(UI_10_FONT_ID, rowRight - totalW, textY, totalText.c_str());
  }
  // Card header: "每天阅读时长 / 日均 Y" over the bars (frame 02).
  const std::string avgValue = ReadingStatsAnalytics::formatDurationHm(totalMs / 7);
  const std::string avgText = std::string(I18N.get(StrId::STR_DASH_AVG)) + " " + avgValue;
  const int avgW = renderer.getTextWidth(UI_10_FONT_ID, avgText.c_str());
  renderer.drawText(UI_10_FONT_ID, rects.statsCard.x + 24, rects.statsCard.y + 22, I18N.get(StrId::STR_DASH_DAILY), true,
                    EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, rects.statsCard.x + rects.statsCard.width - 24 - avgW, rects.statsCard.y + 22,
                    avgText.c_str());
  const int barAreaX = rects.statsCard.x + 24;
  const int barAreaW = rects.statsCard.width - 48;
  const int baseline = rects.statsCard.y + 208;
  constexpr int maxBarH = 130;
  if (columnCount > 0) {
    // Frame 02's week strip is slim columns with air between them, not a
    // continuous slab: fixed 36px bars, the rest spread evenly.
    constexpr int kBarW = 36;
    const int barW = kBarW < barAreaW / std::max(1, columnCount) ? kBarW : std::max(8, barAreaW / columnCount / 2);
    const int barGap =
        columnCount > 1 ? std::max(6, (barAreaW - columnCount * barW) / (columnCount - 1)) : 0;
    renderer.drawLine(barAreaX, baseline, barAreaX + barAreaW - 1, baseline, true);
    int bx = barAreaX + (columnCount > 1 ? 0 : (barAreaW - barW) / 2);
    for (int i = 0; i < columnCount; ++i) {
      // Oldest column left, today right (the mockup's week strip); weekMs is
      // indexed by days-ago, so the column order flips against it.
      const size_t daysAgo = weekWindow ? weekMs.size() - 1 - static_cast<size_t>(i) : 0;
      const uint64_t ms = weekWindow ? weekMs[daysAgo] : days[static_cast<size_t>(i)].totalReadingMs;
      const int barH = ms == 0 ? 10 : 10 + static_cast<int>(ms * static_cast<uint64_t>(maxBarH - 10) / maxMs);
      renderer.fillRoundedRect(bx, baseline - barH, barW, barH, 8, Color::Black);
      std::string shown;
      if (weekWindow) {
        // Day-of-month numbers (the title band's language-neutral date口径):
        // the almanac's weekday words ("星期四") do not fit a 70px column in
        // the high-DPI UI face and truncated to "星…", which says nothing.
        const uint32_t ordinal = todayOrdinal - static_cast<uint32_t>(daysAgo);
        int year = 0;
        unsigned month = 0;
        unsigned dayOfMonth = 0;
        if (TimeUtils::getDateFromDayOrdinal(ordinal, year, month, dayOfMonth)) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "%u", dayOfMonth);
          shown = buf;
        }
      } else {
        shown = ReadingStatsAnalytics::formatDayOrdinalLabel(days[static_cast<size_t>(i)].dayOrdinal);
      }
      const std::string truncated = renderer.truncatedText(UI_10_FONT_ID, shown.c_str(), barW + 8);
      UITheme::drawCenteredText(renderer, Rect{bx - 4, baseline + 6, barW + 8, 24}, UI_10_FONT_ID, baseline + 8,
                                truncated.c_str());
      bx += barW + barGap;
    }
  }

  // Slots 2..5: quick tiles.
  static constexpr UIIcon kTileIcons[4] = {UIIcon::Transfer, UIIcon::Wifi, UIIcon::ReadingStats, UIIcon::File};
  static constexpr StrId kTileLabels[4] = {StrId::STR_FILE_TRANSFER, StrId::STR_JOIN_NETWORK,
                                           StrId::STR_READING_STATS, StrId::STR_BROWSE_FILES};
  for (int i = 0; i < 4; ++i) {
    const Rect& tile = rects.tiles[i];
    GUI.drawCardFrame(renderer, tile, selected == 2 + i);
    // 2x (64px): at the native 32px the glyphs read as specks and two of them
    // (Wi-Fi, file) were close to invisible (device feedback, 2026-10-16).
    constexpr int kIconScale = 2;
    const int iconPx = InxAppIcons::size * kIconScale;
    InxAppIcons::draw(renderer, kTileIcons[i], tile.x + (tile.width - iconPx) / 2, tile.y + 16, kIconScale, false);
    const int labelH = renderer.getLineHeight(UI_10_FONT_ID);
    const int labelY = tile.y + tile.height - 22 - labelH;
    UITheme::drawCenteredText(renderer, Rect{tile.x, labelY, tile.width, labelH}, UI_10_FONT_ID, labelY,
                              I18N.get(kTileLabels[i]));
  }
}

void InxRecentActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  const Rect safeArea = UITheme::getInstance().getScreenSafeArea(renderer, false, false);
  // The band title is the page name, not the underlying activity's old name:
  // CPY's home is the dashboard (frame 02 titles it 首页, matching the tab).
  drawPageHeader(Rect{0, metrics.topPadding, width, metrics.headerHeight}, tr(STR_HOME_SHORTCUT));
  const Rect content = contentRect();

  if (content.width > 0 && content.height > 0) {
    const GfxRenderer::ClipScope clip(renderer, content.x, content.y, content.width, content.height);
    if (layout() == InxRecentLayout::Dashboard) {
      drawDashboard(content);
    } else if (!books || books->empty()) {
      GUI.drawEmptyState(renderer, content, tr(STR_NO_RECENT_BOOKS));
    } else {
      switch (layout()) {
        case InxRecentLayout::Flow:
          drawFlow(content);
          break;
        case InxRecentLayout::Grid:
          drawGrid(content);
          break;
        case InxRecentLayout::List:
          drawList(content);
          break;
        case InxRecentLayout::Icons:
          drawIcons(content);
          break;
        case InxRecentLayout::Cover:
          drawCover(content);
          break;
        case InxRecentLayout::Dashboard:
        case InxRecentLayout::Count:
          break;
      }
    }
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
  if (prepareNextMissingCover()) return;
  renderer.displayBuffer();
}
