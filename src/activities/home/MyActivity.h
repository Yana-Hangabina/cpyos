#pragma once

#include <I18n.h>

#include <string>
#include <utility>
#include <vector>

#include "activities/Activity.h"
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
#include "JjwxcSignInReminderPopup.h"
#endif

struct ReadingBookStats;

namespace freeink {
struct Icon;
}

// Fourth main tab, refreshed UI frames 09/10/11: three tabs (记录 / 工具 / 设置).
// 记录 is the printed reading chart, 工具 is the 4 x 3 icon drawer, and 设置 is
// the 2 x 2 card dashboard whose rows open the existing category pages.
class MyActivity final : public Activity {
 public:
  // `initialTab` lets the app launcher open the tool drawer directly; the
  // default lands on 记录, the page the design's 我的 tab opens with. 设置 is
  // a link chip at the row's right edge (design 09), not a third tab.
  MyActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, int initialTab = -1)
      : Activity("My", renderer, mappedInput), initialTab_(initialTab) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  MainTab mainTab() const override { return MainTab::Settings; }
  // The tool drawer is the only tab with a movable cursor; the other two
  // repaint a large area, so the renderer falls back to a full page push there.
  bool wantsBandUpdates() const override { return true; }
  void debugSetTab(int tab) override {
    if (tab < 0 || tab >= kTabCount) return;
    tab_ = static_cast<Tab>(tab);
    requestUpdate();
  }
  void debugMoveRing(int delta) override;
  void debugSelect(int index) override;
  void debugScroll(int delta) override;
  void debugConfirm() override;

 private:
  enum class Tab : uint8_t { Records = 0, Tools = 1 };
  static constexpr int kTabCount = 2;
  // Two page chips plus the 设置 › link.
  static constexpr int kChipCount = 3;
  // Two local tools (join network, file browser) + the compiled app catalog +
  // the plugin-directory tile. The drawer is a 4-column grid.
  static constexpr int kToolMax = 2 + 32;
  // Three columns, not four: a 136 px cell could not show a 5-character app
  // name ("晋江文学城") at 14 pt, so the drawer truncated it. Three 187 px
  // columns fit every current app name and still show nine tiles in three rows.
  static constexpr int kToolColumns = 3;

  Rect tabRect(int index) const;
  Rect bodyRect() const;
  Rect toolCellRect(int index) const;

  // The Records tab follows the design's document flow (weekly card, month
  // calendar, wave, book breakdown, achievements) which is taller than the
  // panel at 100% and definitely at 125%. The layout is in content space;
  // recordsScroll_ shifts it into the body and every hit test adds it back.
  struct RecordsLayout {
    int x = 0;
    int w = 0;
    // Weekly overview card.
    int overviewY = 0;
    int overviewH = 0;
    int ovLabelY = 0;
    int ovBigY = 0;
    int ovBarsTop = 0;
    int ovBarMaxH = 96;
    int ovBaseline = 0;
    int ovWeekLabelY = 0;
    // Month density: heading row, card, weekday header, grid, day detail bar.
    int densityTitleY = 0;
    int densityCardY = 0;
    int densityCardH = 0;
    // The four-step legend shares the heading row at 100%; at 125% the row
    // cannot hold title + month + legend, so it drops to its own line instead
    // of disappearing (device capture 2026-12-16).
    bool legendInline = true;
    int legendY = 0;
    int calHeaderY = 0;
    int gridY = 0;
    // The mock's 26px cell at the 372->684 css scale is ~48px; the pitch and
    // cell height grow with the UI font so the date never runs into the
    // today dot underneath it.
    int cellPitch = 56;
    int cellSize = 48;
    int cellGap = 8;
    int detailY = 0;
    // Ornament and the two lower cards.
    int waveY = 0;
    int booksTitleY = 0;
    int booksCardY = 0;
    int bookRowH = 112;
    int rows = 0;
    int achY = 0;
    int achH = 96;
    int contentH = 0;
    // Month grid: first day ordinal, day count and Monday-first start slot.
    uint32_t monthFirstOrdinal = 0;
    int monthDays = 30;
    int firstSlot = 0;
  };
  RecordsLayout recordsLayout() const;
  // Books with reading time this month, longest first (at most four rows).
  std::vector<std::pair<uint64_t, const ReadingBookStats*>> monthBooks() const;

  void drawTabs();
  void drawRecords();
  void drawTools();
  void drawWaveLine(int x, int y, int width);

  bool handleTabTouch(int x, int y);
  bool handleRecordTouch(int x, int y);
  bool handleToolTouch(int x, int y);
  void activateTab(Tab tab);
  void openSettingsPage();
  int toolCount() const;
  void openTool(int index);
  void openBookList();

  Tab tab_ = Tab::Records;
  int initialTab_ = -1;
  int toolSelected_ = 0;
  int recordsScroll_ = 0;
  uint32_t selectedDayOrdinal_ = 0;
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  jjwxc_signin::ReminderPopup signInReminder_;
#endif
};
