#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "InxRecentLayout.h"
#include "RecentBooksStore.h"
#include "activities/Activity.h"

#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
#include <cstddef>

#include "Memory.h"
#endif

struct ReadingBookStats;
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
class HalFile;
#endif

class InxRecentActivity final : public Activity {
  enum class CoverCacheState : uint8_t { Unchecked, Ready, Missing, Unavailable };
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
  enum class CoverCacheLoadResult : uint8_t { Loaded, Stream, Invalid };

  struct CoverRamCache {
    memory::ByteBuffer bytes;
    size_t size = 0;
    bool attempted = false;
  };

  static constexpr size_t MAX_CACHED_COVER_FILE_BYTES = 64 * 1024;
  static constexpr size_t MAX_COVER_CACHE_BYTES = 512 * 1024;
  static constexpr size_t COVER_CACHE_MAX_ALLOC_RESERVE = 8 * 1024;
#endif

  const std::vector<RecentBook>* books = nullptr;
  std::array<const ReadingBookStats*, RecentBooksStore::MAX_RECENT_BOOKS> bookStats{};
  std::array<CoverCacheState, RecentBooksStore::MAX_RECENT_BOOKS> targetCoverStates{};
  std::array<CoverCacheState, RecentBooksStore::MAX_RECENT_BOOKS> fallbackCoverStates{};
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
  std::array<CoverRamCache, RecentBooksStore::MAX_RECENT_BOOKS> targetCoverCaches{};
  std::array<CoverRamCache, RecentBooksStore::MAX_RECENT_BOOKS> fallbackCoverCaches{};
  size_t cachedCoverBytes = 0;
#endif
  int selected = 0;
  // Continue-card carousel position (most recent three; swipe left/right).
  int dashRecent_ = 0;
  int thumbnailHeight = 0;

  Rect contentRect() const;
  const ReadingBookStats* statsAt(int index) const;
  void openSelected();
  void setThumbnailHeight(int displayHeight);
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && !defined(CROSSPOINT_EMULATED)
  void clearCoverCaches();
  CoverCacheLoadResult tryLoadCoverCache(HalFile& file, CoverRamCache& cache);
  bool tryDrawBookCover(const std::string& path, const Rect& bounds, CoverCacheState& state, CoverRamCache& cache);
#else
  bool tryDrawBookCover(const std::string& path, const Rect& bounds, CoverCacheState& state);
#endif
  bool drawBookCover(int bookIndex, const Rect& bounds);
  bool prepareNextMissingCover();
  // One progress push while covers are generated, then a single final push:
  // the old code pushed a full refresh per missing cover (N covers = N scans).
  bool coverProgressPushed_ = false;


  // CPY home dashboard: continue-reading card, last-7-days chart, quick tiles.
  // Six ring slots: 0 = the first card, 1 = the chart, 2..5 = the tiles.
  struct DashLayout {
    Rect firstCard;
    Rect sectionHeader;  // bare "近7天阅读 / 累计" row above the chart card
    Rect statsCard;
    Rect tiles[4];
  };
  static constexpr int kDashSlots = 6;
  DashLayout dashboardLayout(const Rect& content) const;
  int dashboardIndexFromPoint(int x, int y) const;
  void loopDashboard();
  void dashboardActivate(int index);
  void drawDashboard(const Rect& content, bool drawCoverArt);
  Rect dashboardCoverRect(const Rect& content) const;
  void dashboardTileIconRects(const Rect& content, Rect out[4]) const;
  void cycleDashRecent(int delta);
  int dashRecentMax() const;

 public:
  explicit InxRecentActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("InxRecent", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  MainTab mainTab() const override { return MainTab::Recent; }
  void selectMainTabContentEdge(MainTabContentEdge edge) override;
};
