#include "MyActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "AchievementsStore.h"
#include "AppCatalog.h"
#include "CrossPointSettings.h"
#include "OpdsServerStore.h"
#include "MappedInputManager.h"
#include "ReadingStatsStore.h"
#include "activities/ActivityManager.h"
#include "activities/apps/reading-stats/AchievementsActivity.h"
#include "activities/apps/reading-stats/ReadingDayDetailActivity.h"
#include "activities/settings/SettingsActivity.h"
#include "components/UITheme.h"
#include "components/UiHighDpiProfile.h"
#include "components/icons/inx_apps.h"
#include "components/icons/listIcons48.h"
#include "components/icons/search32.h"
#include "components/themes/cpy/CpyDuckDraw.h"
#ifdef BOARD_HAS_PSRAM
#include "booksource/BookSource.h"
#endif
#include "fontIds.h"
#include "util/ReadingStatsAnalytics.h"
#include "util/TimeUtils.h"

namespace {
constexpr int kMargin = 40;
constexpr int kTabH = 80;
constexpr int kToolH = 120;
constexpr int kToolGap = 16;

void drawMaskIcon(const GfxRenderer& renderer, const freeink::Icon& icon, const int x, const int y, const int size) {
  renderer.drawMaskAA(icon.bits, icon.w, icon.h, x, y, size, size, true, true);
}

void drawChevron(const GfxRenderer& renderer, const int x, const int y) {
  renderer.drawLine(x, y, x + 6, y + 6, true);
  renderer.drawLine(x + 6, y + 6, x, y + 12, true);
}

uint32_t dayOrdinalFor(const time_t now) { return TimeUtils::getLocalDayOrdinal(static_cast<uint32_t>(now)); }

int weekdayOf(const uint32_t ordinal) { return static_cast<int>((ordinal + 4U) % 7U); }  // 0 = Sunday

bool validClock() { return time(nullptr) > 1700000000; }

uint32_t ordinalDaysInMonth(const uint32_t firstOrdinal) {
  static constexpr uint8_t kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  int year = 0;
  unsigned month = 0;
  unsigned day = 0;
  if (!TimeUtils::getDateFromDayOrdinal(firstOrdinal, year, month, day) || month < 1 || month > 12) return 30;
  int days = kDays[month - 1];
  const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
  if (month == 2 && leap) ++days;
  return static_cast<uint32_t>(days);
}

struct MonthGrid {
  uint32_t firstOrdinal = 0;
  int days = 30;
  int firstSlot = 0;  // Monday-first column of day 1
};

MonthGrid monthGridFor(const uint32_t todayOrdinal) {
  MonthGrid grid;
  int year = 0;
  unsigned month = 0;
  unsigned dom = 0;
  if (!TimeUtils::getDateFromDayOrdinal(todayOrdinal, year, month, dom) || dom == 0) return grid;
  grid.firstOrdinal = todayOrdinal - (dom - 1U);
  grid.days = static_cast<int>(ordinalDaysInMonth(grid.firstOrdinal));
  grid.firstSlot = (weekdayOf(grid.firstOrdinal) + 6) % 7;
  return grid;
}

constexpr StrId kWeekdayMondayFirst[7] = {
    StrId::STR_CAL_WEEKDAY_MON, StrId::STR_CAL_WEEKDAY_TUE, StrId::STR_CAL_WEEKDAY_WED,
    StrId::STR_CAL_WEEKDAY_THU, StrId::STR_CAL_WEEKDAY_FRI, StrId::STR_CAL_WEEKDAY_SAT,
    StrId::STR_CAL_WEEKDAY_SUN};

// The calendar header needs one glyph per column. CJK locales spell the day as
// "星期一"; other locales already carry a short form ("Mon"), so they pass
// through unchanged.
const char* shortWeekdayMondayFirst(const int index) {
  const char* full = I18N.get(kWeekdayMondayFirst[std::clamp(index, 0, 6)]);
  if (std::strncmp(full, "星期", 6) == 0) return full + 6;
  return full;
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

const char* sourceLabelForPath(const std::string& path) {
#ifdef BOARD_HAS_PSRAM
  if (booksource::badgeForPath(path.c_str()) != nullptr) return I18N.get(StrId::STR_SOURCE_JJWXC);
#endif
  if (path.rfind("/WeRead/", 0) == 0 || path.rfind("/WEREAD/", 0) == 0) return I18N.get(StrId::STR_SOURCE_WEREAD);
  return I18N.get(StrId::STR_SOURCE_LOCAL);
}

}  // namespace

void MyActivity::onEnter() {
  Activity::onEnter();
  if (initialTab_ >= 0 && initialTab_ < kTabCount) tab_ = static_cast<Tab>(initialTab_);
  initialTab_ = -1;
  toolSelected_ = 0;
#if defined(CROSSPOINT_PLUGIN_RUNTIME)
  // Installed native plugins are part of the tool drawer, not a second launcher.
  app_catalog::refreshPlugins();
#endif
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  signInReminder_.maybeShow(renderer, mappedInput);
#endif
  requestUpdate();
}

void MyActivity::onExit() {
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  signInReminder_.dismiss();
#endif
  Activity::onExit();
}

Rect MyActivity::tabRect(const int index) const {
  const Rect content = pageContentRect();
  // Slot widths follow the measured label (bold when active) instead of a
  // fixed 120 px pitch. The pitch was tuned for 2-3 glyph CJK labels; a
  // proportional script ("Records") is wider and ran into the next tab.
  const char* labels[kChipCount] = {I18N.get(StrId::STR_MY_TAB_RECORDS), I18N.get(StrId::STR_MY_TAB_TOOLS),
                                    I18N.get(StrId::STR_SETTINGS_TITLE)};
  const auto slotWidth = [&](const int i) {
    return renderer.getTextWidth(UI_12_FONT_ID, labels[i], EpdFontFamily::BOLD) + 56;
  };
  // Design 09: the two page chips sit left, and 设置 is pushed to the right
  // edge as its own quiet chip with a trailing chevron.
  if (index == 2) {
    const int slot = slotWidth(2) + 16;
    return Rect{content.x + content.width - kMargin - slot, content.y, slot, kTabH};
  }
  int x = content.x + kMargin;
  for (int i = 0; i < kTabCount; ++i) {
    const int slot = slotWidth(i);
    if (i == index) return Rect{x, content.y, slot, kTabH};
    x += slot;
  }
  return Rect{x, content.y, 110, kTabH};
}

Rect MyActivity::bodyRect() const {
  const Rect content = pageContentRect();
  // The active tab's standing duck straddles the bar's top edge (rect.y - 32)
  // and the wave oscillates above it. Stop the scroll body above that ink so
  // the Records footer cannot paint through the tab bar decoration.
  constexpr int kTabBarOverhang = 34;
  return Rect{content.x, content.y + kTabH, content.width,
              std::max(0, content.height - kTabH - kTabBarOverhang)};
}

MyActivity::RecordsLayout MyActivity::recordsLayout() const {
  const Rect body = bodyRect();
  const uint16_t uiPermille = renderer.uiViewport().scalePermille;
  const auto scaled = [uiPermille](const int value) { return value * uiPermille / 1000; };
  const int lineS = renderer.getLineHeight(SMALL_FONT_ID);
  const int line10 = renderer.getLineHeight(UI_10_FONT_ID);
  const int line12 = renderer.getLineHeight(UI_12_FONT_ID);
  const int line14 = renderer.getLineHeight(NOTOSERIF_14_FONT_ID);
  const int bigLine = renderer.getLineHeight(NOTOSERIF_TITLE_FONT_ID);
  const int vPad = 16;
  const int cardPad = scaled(18);

  RecordsLayout l;
  l.x = body.x + kMargin;
  l.w = body.width - kMargin * 2;
  // The mock screen is 372 css wide against this 684 px panel (~1.84x), so its
  // 26 px date cell is ~48 px here. Both grow with the UI font: the extra-large
  // faces make a fixed cell put the number on top of the today dot.
  l.cellSize = std::max(48, line10 + 22);
  l.cellPitch = l.cellSize + l.cellGap;
  // Cover-driven row (~42 css cover + padding), floored so a wrapped XL text
  // stack keeps its two lines apart.
  l.bookRowH = std::max(112, line12 + lineS + 44);
  l.achH = line10 + line14 + 40;

  const time_t now = time(nullptr);
  const bool clock = validClock();
  const uint32_t today = clock ? dayOrdinalFor(now) : 0;
  MonthGrid grid;
  if (clock) {
    grid = monthGridFor(today);
  } else {
    // Without a valid clock the calendar still gets a deterministic month so
    // the page keeps its shape; the day cells simply carry no entries.
    grid.firstSlot = (weekdayOf(0) + 6) % 7;
  }
  l.monthFirstOrdinal = grid.firstOrdinal;
  l.monthDays = grid.days;
  l.firstSlot = grid.firstSlot;

  int y = 0;

  // 1. Weekly overview card.
  l.ovBarMaxH = 88;
  l.ovLabelY = y + vPad;
  l.ovBigY = l.ovLabelY + lineS + 2;
  l.ovBarsTop = l.ovBigY + bigLine + 6;
  l.ovBaseline = l.ovBarsTop + lineS + 6 + l.ovBarMaxH;
  l.ovWeekLabelY = l.ovBaseline + 4;
  l.overviewY = y;
  l.overviewH = l.ovWeekLabelY + lineS + vPad - y;
  y += l.overviewH + scaled(10);

  // 2. Month density: heading row, card (weekday header, grid, detail bar).
  l.densityTitleY = y;
  {
    int year = 0;
    unsigned month = 0;
    unsigned dom = 0;
    const int titleW =
        renderer.getTextWidth(NOTOSERIF_14_FONT_ID, I18N.get(StrId::STR_READING_HEATMAP), EpdFontFamily::BOLD);
    int monthW = 0;
    if (clock && TimeUtils::getDateFromDayOrdinal(today, year, month, dom)) {
      const std::string monthText = ReadingStatsAnalytics::formatMonthLabel(year, month);
      monthW = renderer.getTextWidth(UI_10_FONT_ID, monthText.c_str()) + 12;
    }
    int legendW = 0;
    int index = 0;
    for (const char* label : {"0", "<30", "30-60", ">60"}) {
      legendW += 16 + 6 + renderer.getTextWidth(UI_10_FONT_ID, label) + (index == 3 ? 0 : 10);
      ++index;
    }
    l.legendInline = l.x + titleW + monthW + 16 + legendW <= l.x + l.w;
  }
  y += line10 + 4;
  l.legendY = l.densityTitleY;
  if (!l.legendInline) {
    l.legendY = y;
    y += line10 + 6;
  }
  l.densityCardY = y;
  l.calHeaderY = l.densityCardY + cardPad;
  l.gridY = l.calHeaderY + line10 + 8;
  const int gridRows = (l.firstSlot + l.monthDays + 6) / 7;
  const int gridBottom = l.gridY + gridRows * l.cellPitch;
  l.detailY = gridBottom + 6;
  l.densityCardH = l.detailY + line10 + cardPad - l.densityCardY;
  y += l.densityCardH + scaled(16);

  // 3. Wave ornament between the month and the book card.
  l.waveY = y;
  y += 10 + scaled(16);

  // 4. Book breakdown: the same month filter the rows read from.
  l.booksTitleY = y;
  y += line10 + 8;
  l.booksCardY = y;
  const int count = static_cast<int>(monthBooks().size());
  l.rows = std::clamp(count, 0, 4);
  const int drawnRows = std::max(1, l.rows);
  y += drawnRows * l.bookRowH + scaled(14);

  // 5. Reading profile and achievements.
  l.achY = y;
  l.contentH = l.achY + l.achH + scaled(12);
  return l;
}

std::vector<std::pair<uint64_t, const ReadingBookStats*>> MyActivity::monthBooks() const {
  std::vector<std::pair<uint64_t, const ReadingBookStats*>> books;
  if (!validClock()) return books;
  const MonthGrid grid = monthGridFor(dayOrdinalFor(time(nullptr)));
  const uint32_t last = grid.firstOrdinal + static_cast<uint32_t>(grid.days) - 1U;
  for (const auto& book : READING_STATS.getBooks()) {
    uint64_t ms = 0;
    for (const auto& day : book.readingDays) {
      if (day.dayOrdinal >= grid.firstOrdinal && day.dayOrdinal <= last) ms += day.readingMs;
    }
    if (ms > 0) books.push_back({ms, &book});
  }
  std::sort(books.begin(), books.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  if (books.size() > 4) books.resize(4);
  return books;
}

Rect MyActivity::toolCellRect(const int index) const {
  const Rect body = bodyRect();
  const int column = index % kToolColumns;
  const int row = index / kToolColumns;
  const int total = toolCount();
  const int rows = (total + kToolColumns - 1) / kToolColumns;
  // A larger UI scale shrinks the logical height while the catalogue keeps
  // growing (18 tiles = six rows). Compress the row pitch instead of letting
  // the last row slide under the tab bar. 100% keeps kToolH (body ~940 px).
  int gap = kToolGap;
  int cellH = kToolH;
  if (rows > 0) {
    const int avail = body.height - 12 - 8;
    int fit = (avail - (rows - 1) * kToolGap) / rows;
    if (fit < kToolH) {
      if (fit < 96) gap = 8;
      fit = (avail - (rows - 1) * gap) / rows;
      cellH = std::clamp(fit, 80, kToolH);
    }
  }
  const int top = body.y + 12 + row * (cellH + gap);
  // Fill the content axis: 4 * 139 + 3 * 16 = 604 was 10 px wider than the
  // 594 px band, so the last column ran under the right margin.
  const int w = (body.width - kMargin * 2 - (kToolColumns - 1) * kToolGap) / kToolColumns;
  return Rect{body.x + kMargin + column * (w + kToolGap), top, w, cellH};
}

int MyActivity::toolCount() const {
  // Join network + file browser + catalog rows. The browser-run JS plugin
  // catalog used to be a trailing tile here that actually opened Settings; it
  // now lives under Settings -> Network & Transfer -> Web plugins.
  return 2 + app_catalog::visibleCount(SETTINGS.hiddenAppsMask, OPDS_STORE.hasServers());
}

void MyActivity::drawTabs() {
  const Rect content = pageContentRect();
  const char* labels[kChipCount] = {I18N.get(StrId::STR_MY_TAB_RECORDS), I18N.get(StrId::STR_MY_TAB_TOOLS),
                                    I18N.get(StrId::STR_SETTINGS_TITLE)};
  // Design 09's chip row: 记录/工具 are page chips (the active one inverts),
  // 设置 sits at the right edge as a quiet outlined chip with a chevron.
  constexpr int16_t chipH = 52;
  const int16_t chipY = static_cast<int16_t>(content.y + (kTabH - chipH) / 2);
  for (int i = 0; i < kChipCount; ++i) {
    const Rect slot = tabRect(i);
    const bool on = static_cast<int>(tab_) == i;
    const bool isPageChip = i < 2;
    const char* label = labels[i];
    const EpdFontFamily::Style style = on ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
    const int textW = renderer.getTextWidth(UI_12_FONT_ID, label, style);
    const int16_t chipW = static_cast<int16_t>(textW + 40 + (isPageChip ? 0 : 16));
    if (on && isPageChip) {
      renderer.fillRoundedRect(slot.x, chipY, chipW, chipH, chipH / 2, Color::Black);
    } else {
      renderer.drawRoundedRect(slot.x, chipY, chipW, chipH, 2, chipH / 2, true);
    }
    const int textY = chipY + (chipH - renderer.getLineHeight(UI_12_FONT_ID)) / 2;
    renderer.drawText(UI_12_FONT_ID, slot.x + 20, textY, label, !(on && isPageChip), style);
    if (!isPageChip) drawChevron(renderer, slot.x + chipW - 22, chipY + chipH / 2 - 6);
  }
}

void MyActivity::drawWaveLine(const int x, const int y, const int width) {
  constexpr float kTwoPi = 6.2831853f;
  for (int px = 0; px + 1 < width; ++px) {
    const int y0 = y + static_cast<int>(std::lround(2.0f * std::sin(static_cast<float>(px) * kTwoPi / 26.0f)));
    const int y1 =
        y + static_cast<int>(std::lround(2.0f * std::sin(static_cast<float>(px + 1) * kTwoPi / 26.0f)));
    renderer.drawLine(x + px, y0, x + px + 1, y1, true);
  }
}

// ---------------------------------------------------------------- Records --
void MyActivity::drawRecords() {
  const Rect body = bodyRect();
  const RecordsLayout layout = recordsLayout();
  const int maxScroll = std::max(0, layout.contentH - body.height);
  recordsScroll_ = std::clamp(recordsScroll_, 0, maxScroll);
  const int top = body.y - recordsScroll_;
  const int x = layout.x;
  const int w = layout.w;
  const int pad = 24;
  const uint16_t uiPermille = renderer.uiViewport().scalePermille;
  const int cardPad = 18 * uiPermille / 1000;
  const int lineS = renderer.getLineHeight(SMALL_FONT_ID);
  const int line10 = renderer.getLineHeight(UI_10_FONT_ID);
  const int line12 = renderer.getLineHeight(UI_12_FONT_ID);
  const int line14 = renderer.getLineHeight(NOTOSERIF_14_FONT_ID);

  GfxRenderer::ClipScope clip(renderer, body.x, body.y, body.width, body.height);

  const bool clock = validClock();
  const uint32_t today = clock ? dayOrdinalFor(time(nullptr)) : 0;
  const uint32_t monday = clock ? today - static_cast<uint32_t>((weekdayOf(today) + 6) % 7) : 0;
  std::array<uint64_t, 7> weekMs{};
  if (clock) {
    for (const auto& day : READING_STATS.getReadingDays()) {
      if (day.dayOrdinal >= monday && day.dayOrdinal <= today) weekMs[day.dayOrdinal - monday] += day.readingMs;
    }
  }
  uint64_t weekTotal = 0;
  uint64_t weekMax = 1;
  for (const uint64_t ms : weekMs) {
    weekTotal += ms;
    weekMax = std::max(weekMax, ms);
  }
  const uint64_t recent14 = READING_STATS.getRecentReadingMs(14);
  const uint64_t prevTotal = recent14 > weekTotal ? recent14 - weekTotal : 0;

  // 1. Weekly overview card: serif duration, delta pill, daily average and the
  // streak on the right, then seven value-labelled bars.
  const Rect overview{x, top + layout.overviewY, w, layout.overviewH};
  GUI.drawCardFrame(renderer, overview, false);
  renderer.drawText(UI_10_FONT_ID, x + pad, top + layout.ovLabelY, I18N.get(StrId::STR_READING_WEEKLY));
  const std::string weekText = ReadingStatsAnalytics::formatDurationHm(weekTotal);
  renderer.drawText(NOTOSERIF_TITLE_FONT_ID, x + pad, top + layout.ovBigY, weekText.c_str(), true,
                    EpdFontFamily::BOLD);

  const std::string avgText =
      std::string(I18N.get(StrId::STR_DASH_AVG)) + " " + ReadingStatsAnalytics::formatDurationHm(weekTotal / 7);
  char streakText[48];
  std::snprintf(streakText, sizeof(streakText), I18N.get(StrId::STR_JJWXC_STREAK_FMT),
                static_cast<int>(READING_STATS.getCurrentStreakDays()));
  const int avgW = renderer.getTextWidth(UI_10_FONT_ID, avgText.c_str());
  const int streakW = renderer.getTextWidth(UI_10_FONT_ID, streakText);
  const int rightColW = std::max(avgW, streakW);
  renderer.drawText(UI_10_FONT_ID, x + w - pad - avgW, top + layout.ovLabelY, avgText.c_str());
  renderer.drawText(UI_10_FONT_ID, x + w - pad - streakW, top + layout.ovLabelY + line10 + 2, streakText);

  if (prevTotal > 0) {
    const int delta = static_cast<int>((static_cast<int64_t>(weekTotal) - static_cast<int64_t>(prevTotal)) * 100 /
                                       static_cast<int64_t>(prevTotal));
    char deltaText[16];
    std::snprintf(deltaText, sizeof(deltaText), "%+d%%", delta);
    const int deltaW = renderer.getTextWidth(UI_10_FONT_ID, deltaText);
    const int pillW = deltaW + 20;
    const int pillH = line10 + 8;
    const int weekW = renderer.getTextWidth(NOTOSERIF_TITLE_FONT_ID, weekText.c_str(), EpdFontFamily::BOLD);
    const int pillX = x + pad + weekW + 14;
    if (pillX + pillW <= x + w - pad - rightColW - 8) {
      const int pillY = top + layout.ovBigY + (renderer.getLineHeight(NOTOSERIF_TITLE_FONT_ID) - pillH) / 2;
      renderer.drawRoundedRect(pillX, pillY, pillW, pillH, 2, pillH / 2, true);
      renderer.drawText(UI_10_FONT_ID, pillX + 10, pillY + (pillH - line10) / 2, deltaText);
    }
  }

  const int colW = (w - pad * 2) / 7;
  const int barW = std::max(10, std::min(33, colW - 14));
  const int trackTop = top + layout.ovBarsTop + lineS + 6;
  const int baseline = trackTop + layout.ovBarMaxH;
  for (int i = 0; i < 7; ++i) {
    const int cx = x + pad + i * colW + colW / 2;
    const uint64_t ms = clock ? weekMs[i] : 0;
    const bool isToday = clock && (monday + static_cast<uint32_t>(i) == today);
    char mins[8];
    std::snprintf(mins, sizeof(mins), "%llu", static_cast<unsigned long long>(ms / 60000));
    const int mw = renderer.getTextWidth(UI_10_FONT_ID, mins);
    renderer.drawText(UI_10_FONT_ID, cx - mw / 2, top + layout.ovBarsTop, mins);
    const int h = ms == 0 ? 6 : std::clamp(static_cast<int>(ms * layout.ovBarMaxH / weekMax), 10, layout.ovBarMaxH);
    const int bx = cx - barW / 2;
    // Mock bars stand on the baseline: only the top corners round (rounded-t),
    // the foot stays square where it meets the day label.
    if (isToday) {
      renderer.fillRoundedRect(bx, baseline - h, barW, h, 3, true, true, false, false, Color::Black);
    } else {
      renderer.fillRoundedRect(bx, baseline - h, barW, h, 3, true, true, false, false, Color::LightGray);
      renderer.drawRoundedRect(bx, baseline - h, barW, h, 2, 3, true, true, false, false, true);
    }
    const char* weekday = shortWeekdayMondayFirst(i);
    const auto style = isToday ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
    const int ww = renderer.getTextWidth(UI_10_FONT_ID, weekday, style);
    renderer.drawText(UI_10_FONT_ID, cx - ww / 2, top + layout.ovWeekLabelY, weekday, true, style);
  }

  // 2. Month density: serif heading + month label, four-step legend, then the
  // full calendar (weekday header, every date cell, today dot, selection ring)
  // and the interactive day bar.
  const int densityTitleY = top + layout.densityTitleY;
  const char* densityTitle = I18N.get(StrId::STR_READING_HEATMAP);
  renderer.drawText(NOTOSERIF_14_FONT_ID, x, densityTitleY, densityTitle, true, EpdFontFamily::BOLD);
  const int densityTitleW = renderer.getTextWidth(NOTOSERIF_14_FONT_ID, densityTitle, EpdFontFamily::BOLD);
  int year = 0;
  unsigned month = 0;
  unsigned dom = 0;
  if (clock && TimeUtils::getDateFromDayOrdinal(today, year, month, dom)) {
    const std::string monthText = ReadingStatsAnalytics::formatMonthLabel(year, month);
    renderer.drawText(UI_10_FONT_ID, x + densityTitleW + 12, densityTitleY + (line14 - line10) - 2, monthText.c_str());
  }

  const char* legendLabels[4] = {"0", "<30", "30-60", ">60"};
  int legendTextW[4] = {};
  int legendW = 0;
  for (int i = 0; i < 4; ++i) {
    legendTextW[i] = renderer.getTextWidth(UI_10_FONT_ID, legendLabels[i]);
    legendW += 16 + 6 + legendTextW[i] + (i == 3 ? 0 : 10);
  }
  // The heading row holds the legend at 100%; at a larger scale it takes its
  // own line (reserved by recordsLayout) instead of being dropped.
  {
    int lx = x + w - legendW;
    const int swatchY = top + layout.legendY + (layout.legendInline ? (line14 - 16) / 2 : (line10 - 16) / 2);
    for (int i = 0; i < 4; ++i) {
      switch (i) {
        case 1: renderer.fillRoundedRect(lx, swatchY, 16, 16, 2, Color::LightGray); break;
        case 2: renderer.fillRoundedRect(lx, swatchY, 16, 16, 2, Color::DarkGray); break;
        case 3: renderer.fillRoundedRect(lx, swatchY, 16, 16, 2, Color::Black); break;
        default: break;
      }
      renderer.drawRoundedRect(lx, swatchY, 16, 16, 2, 2, true);
      renderer.drawText(UI_10_FONT_ID, lx + 22, swatchY + (16 - line10) / 2, legendLabels[i]);
      lx += 16 + 6 + legendTextW[i] + 10;
    }
  }

  const Rect density{x, top + layout.densityCardY, w, layout.densityCardH};
  GUI.drawCardFrame(renderer, density, false);
  const int gridX = x + cardPad;
  const int cellW = (w - cardPad * 2 - layout.cellGap * 6) / 7;
  const int gridWidth = cellW * 7 + layout.cellGap * 6;
  const int headerY = top + layout.calHeaderY;
  for (int i = 0; i < 7; ++i) {
    const char* weekday = shortWeekdayMondayFirst(i);
    const int ww = renderer.getTextWidth(UI_10_FONT_ID, weekday, EpdFontFamily::BOLD);
    renderer.drawText(UI_10_FONT_ID, gridX + i * (cellW + layout.cellGap) + (cellW - ww) / 2, headerY, weekday, true,
                      EpdFontFamily::BOLD);
  }
  const int gridTop = top + layout.gridY;
  renderer.drawLine(gridX, gridTop - 5, gridX + gridWidth, gridTop - 5, true);

  std::vector<uint16_t> dayMinutes(static_cast<size_t>(layout.monthDays), 0);
  if (clock) {
    const uint32_t last = layout.monthFirstOrdinal + static_cast<uint32_t>(layout.monthDays) - 1U;
    for (const auto& day : READING_STATS.getReadingDays()) {
      if (day.dayOrdinal >= layout.monthFirstOrdinal && day.dayOrdinal <= last) {
        const uint64_t minutes = day.readingMs / 60000;
        dayMinutes[day.dayOrdinal - layout.monthFirstOrdinal] =
            static_cast<uint16_t>(std::min<uint64_t>(minutes, 60000));
      }
    }
  }
  uint32_t selected = selectedDayOrdinal_;
  if (selected < layout.monthFirstOrdinal ||
      selected >= layout.monthFirstOrdinal + static_cast<uint32_t>(layout.monthDays)) {
    const bool todayInside = clock && today >= layout.monthFirstOrdinal &&
                             today < layout.monthFirstOrdinal + static_cast<uint32_t>(layout.monthDays);
    selected = todayInside ? today : layout.monthFirstOrdinal;
    selectedDayOrdinal_ = selected;
  }
  for (int d = 0; d < layout.monthDays; ++d) {
    const int slot = layout.firstSlot + d;
    const int cx = gridX + (slot % 7) * (cellW + layout.cellGap);
    const int cy = gridTop + (slot / 7) * layout.cellPitch;
    const uint32_t ordinal = layout.monthFirstOrdinal + static_cast<uint32_t>(d);
    const int minutes = dayMinutes[static_cast<size_t>(d)];
    const bool dense = minutes > 60;
    if (minutes > 0) {
      renderer.fillRoundedRect(cx, cy, cellW, layout.cellSize, 9,
                               minutes < 30 ? Color::LightGray : minutes <= 60 ? Color::DarkGray : Color::Black);
    }
    renderer.drawRoundedRect(cx, cy, cellW, layout.cellSize, dense ? 3 : 2, 9, true);
    char cellText[4];
    std::snprintf(cellText, sizeof(cellText), "%d", d + 1);
    const int cw = renderer.getTextWidth(UI_10_FONT_ID, cellText);
    renderer.drawText(UI_10_FONT_ID, cx + (cellW - cw) / 2, cy + (layout.cellSize - line10) / 2, cellText, !dense);
    if (clock && ordinal == today) {
      // The mock's 4 css dot sits at the cell's bottom edge; sized and inset in
      // px it clears the number's ink instead of melting into the last digit
      // (device capture 2026-12-16: the dot cut through the 6 of "16").
      constexpr int kDot = 8;
      renderer.fillRoundedRect(cx + cellW / 2 - kDot / 2, cy + layout.cellSize - kDot - 3, kDot, kDot, kDot / 2,
                               dense ? Color::White : Color::Black);
    }
    if (ordinal == selected) {
      renderer.drawRoundedRect(cx - 2, cy - 2, cellW + 4, layout.cellSize + 4, 2, 11, true);
    }
  }

  const int detailTop = top + layout.detailY;
  renderer.drawLine(gridX, detailTop, x + w - cardPad, detailTop, true);
  std::string dayText = ReadingStatsAnalytics::formatDayOrdinalLabel(selected);
  if (!dayText.empty()) dayText += " ";
  dayText += I18N.get(kWeekdayMondayFirst[(weekdayOf(selected) + 6) % 7]);
  renderer.drawText(UI_10_FONT_ID, gridX, detailTop + 6, dayText.c_str(), true, EpdFontFamily::BOLD);
  const int dayTextW = renderer.getTextWidth(UI_10_FONT_ID, dayText.c_str(), EpdFontFamily::BOLD);
  const auto dayEntry = ReadingStatsAnalytics::buildTimelineDayEntry(selected);
  std::string dayValue;
  if (dayEntry.totalReadingMs > 0) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s %s · %s %u", I18N.get(StrId::STR_TOTAL_TIME),
                  ReadingStatsAnalytics::formatDurationHm(dayEntry.totalReadingMs).c_str(),
                  I18N.get(StrId::STR_BOOKS_READ), static_cast<unsigned>(dayEntry.booksReadCount));
    dayValue = buf;
  } else {
    dayValue = tr(STR_NO_READING_DAY);
  }
  const int valueRoom = (x + w - cardPad) - (gridX + dayTextW + 12);
  if (valueRoom > 24) {
    const std::string shown = renderer.truncatedText(UI_10_FONT_ID, dayValue.c_str(), valueRoom);
    const int vw = renderer.getTextWidth(UI_10_FONT_ID, shown.c_str());
    renderer.drawText(UI_10_FONT_ID, x + w - cardPad - vw, detailTop + 6, shown.c_str());
  }

  // 3. Wave ornament.
  drawWaveLine(x, top + layout.waveY + 5, w);

  // 4. Book breakdown for the current month.
  const int booksTitleY = top + layout.booksTitleY;
  const char* booksTitle = I18N.get(StrId::STR_BOOK_BREAKDOWN);
  renderer.drawText(NOTOSERIF_14_FONT_ID, x, booksTitleY, booksTitle, true, EpdFontFamily::BOLD);
  const auto books = monthBooks();
  const std::string monthCount =
      std::string(" · ") + I18N.get(StrId::STR_HEATMAP_MONTH) + " " + std::to_string(books.size());
  const int booksTitleW = renderer.getTextWidth(NOTOSERIF_14_FONT_ID, booksTitle, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, x + booksTitleW + 4, booksTitleY + (line14 - line10) - 2, monthCount.c_str());

  const int drawnRows = std::max(1, layout.rows);
  const int cardTop = top + layout.booksCardY;
  const Rect booksCard{x, cardTop, w, drawnRows * layout.bookRowH};
  GUI.drawCardFrame(renderer, booksCard, false);
  if (books.empty()) {
    renderer.drawText(UI_10_FONT_ID, x + 20, cardTop + (layout.bookRowH - line10) / 2,
                      I18N.get(StrId::STR_NO_READING_STATS));
  }
  constexpr int kRowPad = 18;
  constexpr int kCoverW = 56;
  constexpr int kCoverH = 78;
  // The mock stacks a title line and a rail line inside the cover's height and
  // centers that pair; a fixed top offset put the rail under the title's
  // descenders at XL.
  const int textBlock = line12 + 8 + line10;
  int rowY = cardTop;
  for (size_t i = 0; i < books.size(); ++i) {
    const ReadingBookStats* book = books[i].second;
    const int coverY = rowY + (layout.bookRowH - kCoverH) / 2;
    renderer.drawRect(x + kRowPad, coverY, kCoverW, kCoverH, 2, true);
    drawMaskIcon(renderer, icon_book_48, x + kRowPad + (kCoverW - 28) / 2, coverY + (kCoverH - 28) / 2, 28);

    const int textX = x + kRowPad + kCoverW + 16;
    const int rowRight = x + w - kRowPad;
    const int titleY = rowY + (layout.bookRowH - textBlock) / 2;
    const std::string duration = ReadingStatsAnalytics::formatDurationHm(books[i].first);
    const int durationW = renderer.getTextWidth(UI_12_FONT_ID, duration.c_str(), EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, rowRight - durationW, titleY, duration.c_str(), true, EpdFontFamily::BOLD);

    const char* source = sourceLabelForPath(book->path);
    const int tagTextW = renderer.getTextWidth(UI_10_FONT_ID, source);
    const int tagW = tagTextW + 12;
    const int tagH = line10 + 4;
    int titleMax = rowRight - durationW - 12 - textX;
    const bool hasTag = tagW + 8 <= titleMax - 48;
    if (hasTag) titleMax -= tagW + 8;
    const std::string title =
        renderer.truncatedText(UI_12_FONT_ID, book->title.c_str(), titleMax, EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, textX, titleY, title.c_str(), true, EpdFontFamily::BOLD);
    if (hasTag) {
      const int titleW = renderer.getTextWidth(UI_12_FONT_ID, title.c_str(), EpdFontFamily::BOLD);
      const int tagX = textX + titleW + 8;
      const int tagY = titleY + (line12 - tagH) / 2;
      renderer.drawRoundedRect(tagX, tagY, tagW, tagH, 2, 2, true);
      renderer.drawText(UI_10_FONT_ID, tagX + 6, tagY + (tagH - line10) / 2, source);
    }

    const int barY = titleY + line12 + 8;
    const std::string meta = std::to_string(book->lastProgressPercent) + "% · " + relativeDayLabel(book->lastReadAt);
    const int metaW = renderer.getTextWidth(UI_10_FONT_ID, meta.c_str());
    const int barRight = rowRight - 18 - metaW - 10;
    const int barW = std::max(40, barRight - textX);
    constexpr int kRailH = 5;
    renderer.fillRoundedRect(textX, barY, barW, kRailH, 2, Color::LightGray);
    const int fillW = barW * std::min<int>(book->lastProgressPercent, 100) / 100;
    if (fillW > 0) renderer.fillRoundedRect(textX, barY, fillW, kRailH, 2, Color::Black);
    renderer.drawText(UI_10_FONT_ID, textX + barW + 10, barY + kRailH / 2 - line10 / 2, meta.c_str());
    drawChevron(renderer, rowRight - 10, barY + kRailH / 2 - 6);

    if (i + 1 < books.size()) {
      renderer.drawLine(x + kRowPad, rowY + layout.bookRowH, x + w - kRowPad, rowY + layout.bookRowH, true);
    }
    rowY += layout.bookRowH;
  }

  // 5. Reading profile and achievements: a dithered outer card holding a
  // paper panel, per the design's "画像与成就" footer.
  const int achTop = top + layout.achY;
  renderer.fillRoundedRect(x, achTop, w, layout.achH, 22, Color::LightGray);
  constexpr int kInset = 10;
  const int innerX = x + kInset;
  const int innerY = achTop + kInset;
  const int innerW = w - kInset * 2;
  const int innerH = layout.achH - kInset * 2;
  renderer.fillRoundedRect(innerX, innerY, innerW, innerH, 10, Color::White);
  renderer.drawRoundedRect(innerX, innerY, innerW, innerH, 2, 10, true);
  renderer.drawText(UI_10_FONT_ID, innerX + 16, innerY + 8, I18N.get(StrId::STR_READING_PROFILE));
  int unlocked = 0;
  constexpr size_t kAchievementCount = static_cast<size_t>(AchievementId::_COUNT);
  for (size_t i = 0; i < kAchievementCount; ++i) {
    if (ACHIEVEMENTS.getState(static_cast<AchievementId>(i)).unlocked) ++unlocked;
  }
  char badge[64];
  std::snprintf(badge, sizeof(badge), "%s %d/%d", I18N.get(StrId::STR_ACHIEVEMENT_UNLOCKED), unlocked,
                static_cast<int>(kAchievementCount));
  renderer.drawText(NOTOSERIF_14_FONT_ID, innerX + 16, innerY + 8 + line10 + 4, badge, true, EpdFontFamily::BOLD);
  drawChevron(renderer, innerX + innerW - 28, innerY + innerH / 2 - 6);

  if (maxScroll > 0) {
    const int railX = body.x + body.width - 6;
    const int railTop = body.y + 8;
    const int railH = body.height - 16;
    renderer.fillRoundedRect(railX, railTop, 2, railH, 1, Color::LightGray);
    const int thumbH = std::max(28, railH * body.height / layout.contentH);
    const int thumbY = railTop + (recordsScroll_ * (railH - thumbH)) / maxScroll;
    renderer.fillRoundedRect(railX - 2, thumbY, 6, thumbH, 3, Color::Black);
  }
}

// ------------------------------------------------------------------ Tools --
void MyActivity::drawTools() {
  const int visibleApps = app_catalog::visibleCount(SETTINGS.hiddenAppsMask, OPDS_STORE.hasServers());
  const int count = toolCount();
  if (toolSelected_ >= count) toolSelected_ = count > 0 ? count - 1 : 0;
  for (int i = 0; i < count; ++i) {
    const Rect cell = toolCellRect(i);
    const char* title = nullptr;
    UIIcon icon = UIIcon::File;
    const freeink::Icon* maskIcon = nullptr;
    if (i == 0) {
      title = tr(STR_JOIN_NETWORK);
      icon = UIIcon::Wifi;
    } else if (i == 1) {
      title = tr(STR_BROWSE_FILES);
      icon = UIIcon::File;
    } else if (i < 2 + visibleApps) {
      const int appIndex = app_catalog::visibleToAppIndex(SETTINGS.hiddenAppsMask, OPDS_STORE.hasServers(), i - 2);
      if (appIndex < 0) continue;
      title = app_catalog::title(appIndex);
      icon = app_catalog::at(appIndex).icon;
      // InxAppIcons has no UIIcon::Image entry (its switch falls through to
      // nullptr), so a catalog row that asks for the image glyph would draw no
      // icon at all -- the same failure the Wifi/File tiles had. The Lucide
      // 48 px image asset already exists for list rows, so route it through
      // the mask path the plugin tile uses. Only the camera tile uses it.
      if (icon == UIIcon::Image) maskIcon = &icon_image_48;
#if defined(CROSSPOINT_PLUS_PORT)
      // The voice memo tile: UIIcon has no audio glyph and BaseTheme.h is not
      // part of this port's edit scope, so the catalog row borrows the existing
      // Lucide 48 px music note through the same mask path.
      if (app_catalog::at(appIndex).id == appVisibility::AppId::VoiceMemo && maskIcon == nullptr) {
        maskIcon = &icon_music_48;
      }
      // AI voice client: same problem, different asset — the Lucide speaker.
      if (app_catalog::at(appIndex).id == appVisibility::AppId::VoiceClient && maskIcon == nullptr) {
        maskIcon = &icon_volume_2_48;
      }
      // Local audio player: the same Lucide music note as the memo tile.
      if (app_catalog::at(appIndex).id == appVisibility::AppId::Music && maskIcon == nullptr) {
        maskIcon = &icon_music_48;
      }
#endif
    }

    const bool selected = i == toolSelected_;
    constexpr int tileRadius = 20;
    if (selected) {
      // Design 04: the selected tile is the eink-selected wash with a 2 px
      // ink ring and leading ink bar; every other tile is a quiet outlined
      // card on the paper.
      {
        const GfxRenderer::RoundedClipScope tileClip(renderer, cell.x, cell.y, cell.width, cell.height, tileRadius);
        renderer.fillRectDither(cell.x, cell.y, cell.width, cell.height, Color::LightGray);
        renderer.fillRect(cell.x, cell.y + 2, 7, std::max(0, cell.height - 4), true);
      }
      renderer.drawRoundedRect(cell.x, cell.y, cell.width, cell.height, 2, tileRadius, true);
    } else {
      renderer.fillRoundedRect(cell.x, cell.y, cell.width, cell.height, tileRadius, Color::White);
      renderer.drawRoundedRect(cell.x, cell.y, cell.width, cell.height, 1, tileRadius, true);
    }
    // The design's 20 px stroke glyph; at this panel's scale 36 keeps the same
    // proportion to the 11 px label without crowding it.
    constexpr int kIconPx = 36;
    const int ascender = renderer.getFontAscenderSize(UI_10_FONT_ID);
    // Bottom padding is measured from the glyph bottom, not from a fixed y: the
    // UI font is scalable (Compact..XL), so only an ink-relative anchor keeps
    // the label inside the tile.
    const int labelY = cell.y + cell.height - 14 - ascender;
    const int iconY = cell.y + std::max(6, (labelY - cell.y - kIconPx) / 2);
    if (maskIcon != nullptr) {
      drawMaskIcon(renderer, *maskIcon, cell.x + (cell.width - kIconPx) / 2, iconY, kIconPx);
    } else {
      InxAppIcons::drawSized(renderer, icon, cell.x + (cell.width - kIconPx) / 2, iconY, kIconPx, false);
    }
    const std::string label = renderer.truncatedText(UI_10_FONT_ID, title, cell.width - 8);
    const int labelW = renderer.getTextWidth(UI_10_FONT_ID, label.c_str());
    renderer.drawText(UI_10_FONT_ID, cell.x + (cell.width - labelW) / 2, labelY, label.c_str(), true,
                      selected ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
  }
}

// ------------------------------------------------------------------- Loop --
void MyActivity::activateTab(const Tab tab) {
  tab_ = tab;
#if defined(CROSSPOINT_PLUGIN_RUNTIME)
  if (tab == Tab::Tools) app_catalog::refreshPlugins();
#endif
  requestUpdate();
}

void MyActivity::openSettingsPage() {
  // Design 09: 设置 is a link at the chip row's right edge, not a third tab.
  // Opened as a child so the page keeps its back circle and returns here.
  activityManager.pushActivityWith<SettingsActivity>(renderer, mappedInput, 0, true);
}

void MyActivity::openTool(const int index) {
  if (index < 0 || index >= toolCount()) return;
  const int visibleApps = app_catalog::visibleCount(SETTINGS.hiddenAppsMask, OPDS_STORE.hasServers());
  if (index == 0) {
    activityManager.goToJoinNetwork();
    return;
  }
  if (index == 1) {
    activityManager.goToFileBrowser();
    return;
  }
  if (index >= 2 && index < 2 + visibleApps) {
    const int appIndex = app_catalog::visibleToAppIndex(SETTINGS.hiddenAppsMask, OPDS_STORE.hasServers(), index - 2);
    if (appIndex >= 0) app_catalog::activate(appIndex);
  }
}

void MyActivity::openBookList() { activityManager.goToReadingStatsMenu(); }

bool MyActivity::handleTabTouch(const int x, const int y) {
  for (int i = 0; i < kChipCount; ++i) {
    const Rect r = tabRect(i);
    if (x >= r.x - 10 && x < r.x + r.width + 10 && y >= r.y && y < r.y + r.height) {
      if (i >= kTabCount) {
        openSettingsPage();
      } else {
        activateTab(static_cast<Tab>(i));
      }
      return true;
    }
  }
  return false;
}

bool MyActivity::handleRecordTouch(const int x, const int y) {
  const Rect body = bodyRect();
  const RecordsLayout layout = recordsLayout();
  // The page scrolls, so every hit test moves the tap back into content space.
  const int cy = y + recordsScroll_ - body.y;
  const int contentX = layout.x;
  const int contentW = layout.w;
  const int pad = 24;
  const uint16_t uiPermille = renderer.uiViewport().scalePermille;
  const int cardPad = 18 * uiPermille / 1000;
  const int line10 = renderer.getLineHeight(UI_10_FONT_ID);

  // Weekly overview: a bar column opens that day's detail page.
  if (cy >= layout.overviewY && cy <= layout.overviewY + layout.overviewH && x >= contentX &&
      x <= contentX + contentW) {
    if (validClock()) {
      const uint32_t today = dayOrdinalFor(time(nullptr));
      const uint32_t monday = today - static_cast<uint32_t>((weekdayOf(today) + 6) % 7);
      const int colW = (contentW - pad * 2) / 7;
      const int col = std::clamp((x - (contentX + pad)) / std::max(1, colW), 0, 6);
      const uint32_t ordinal = monday + static_cast<uint32_t>(col);
      if (ordinal <= today) {
        activityManager.pushActivity(std::make_unique<ReadingDayDetailActivity>(renderer, mappedInput, ordinal));
      }
    }
    return true;
  }

  // Calendar matrix: a date cell becomes the selected day (the detail bar below
  // then shows it); the bar itself opens the day page.
  const int cellW = (contentW - cardPad * 2 - layout.cellGap * 6) / 7;
  const int gridX = contentX + cardPad;
  const int gridWidth = cellW * 7 + layout.cellGap * 6;
  const int gridRows = (layout.firstSlot + layout.monthDays + 6) / 7;
  if (cy >= layout.gridY - 4 && cy <= layout.gridY + gridRows * layout.cellPitch && x >= gridX &&
      x < gridX + gridWidth) {
    const int col = (x - gridX) / std::max(1, cellW + layout.cellGap);
    const int row = (cy - layout.gridY) / std::max(1, layout.cellPitch);
    const int day = row * 7 + col - layout.firstSlot;
    if (day >= 0 && day < layout.monthDays) {
      selectedDayOrdinal_ = layout.monthFirstOrdinal + static_cast<uint32_t>(day);
      requestUpdate();
    }
    return true;
  }
  if (cy >= layout.detailY && cy <= layout.detailY + line10 + cardPad && x >= contentX &&
      x <= contentX + contentW) {
    uint32_t selected = selectedDayOrdinal_;
    if (selected < layout.monthFirstOrdinal ||
        selected >= layout.monthFirstOrdinal + static_cast<uint32_t>(layout.monthDays)) {
      selected = layout.monthFirstOrdinal;
    }
    activityManager.pushActivity(std::make_unique<ReadingDayDetailActivity>(renderer, mappedInput, selected));
    return true;
  }

  // Book rows open the stats hub; the profile card opens the badge page.
  const int drawnRows = std::max(1, layout.rows);
  if (cy >= layout.booksCardY && cy <= layout.booksCardY + drawnRows * layout.bookRowH) {
    openBookList();
    return true;
  }
  if (cy >= layout.achY && cy <= layout.achY + layout.achH) {
    activityManager.pushActivityWith<AchievementsActivity>(renderer, mappedInput);
    return true;
  }
  return false;
}

bool MyActivity::handleToolTouch(const int x, const int y) {
  const int count = toolCount();
  for (int i = 0; i < count; ++i) {
    const Rect cell = toolCellRect(i);
    if (x >= cell.x && x < cell.x + cell.width && y >= cell.y && y < cell.y + cell.height) {
      toolSelected_ = i;
      openTool(i);
      return true;
    }
  }
  return false;
}

void MyActivity::debugSelect(const int index) {
  tab_ = Tab::Tools;
  const int count = toolCount();
  if (count > 0) toolSelected_ = std::clamp(index, 0, count - 1);
  requestUpdate();
}

void MyActivity::debugScroll(const int delta) {
  if (tab_ != Tab::Records || delta == 0) return;
  const Rect body = bodyRect();
  const RecordsLayout layout = recordsLayout();
  const int maxScroll = std::max(0, layout.contentH - body.height);
  recordsScroll_ = std::clamp(recordsScroll_ + delta, 0, maxScroll);
  requestUpdate();
}

void MyActivity::debugMoveRing(const int delta) {
  if (delta == 0) return;
  if (tab_ != Tab::Tools) {
    tab_ = Tab::Tools;
  } else {
    const int count = toolCount();
    toolSelected_ = ((toolSelected_ + delta) % count + count) % count;
  }
  requestUpdate();
}

void MyActivity::debugConfirm() {
  switch (tab_) {
    case Tab::Tools:
      openTool(toolSelected_);
      break;
    case Tab::Records:
      // The chart's "achievements and profile" row opens the reading-stats hub.
      openBookList();
      break;
  }
}

void MyActivity::loop() {
#if defined(CROSSPOINT_PLUGIN_RUNTIME)
  // Installing/removing through the plugin manager marks the catalog stale.
  // Pop back into this page does not call onEnter(), so refresh here before a
  // render can use the old row count.
  if (tab_ == Tab::Tools && app_catalog::pluginsDirty()) {
    app_catalog::refreshPlugins();
    requestUpdate();
  }
#endif
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  if (signInReminder_.handleInput(mappedInput, [this] { requestUpdate(); })) return;
#endif
  int x = 0;
  int y = 0;
  if (mappedInput.wasScreenTapped(x, y)) {
    if (handleTabTouch(x, y)) return;
    if (tab_ == Tab::Records && handleRecordTouch(x, y)) return;
    if (tab_ == Tab::Tools && handleToolTouch(x, y)) return;
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (tab_ != Tab::Records) {
      activateTab(Tab::Records);
    } else {
      activityManager.goHome();
    }
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Left)) {
    activateTab(static_cast<Tab>((static_cast<int>(tab_) + kTabCount - 1) % kTabCount));
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Right)) {
    activateTab(static_cast<Tab>((static_cast<int>(tab_) + 1) % kTabCount));
    return;
  }
  if (tab_ == Tab::Records) {
    // The records page is a document taller than the body: side buttons and
    // vertical swipes page it instead of switching tabs.
    const Rect body = bodyRect();
    const RecordsLayout layout = recordsLayout();
    const int maxScroll = std::max(0, layout.contentH - body.height);
    if (maxScroll > 0) {
      const int pageStep = std::max(120, body.height * 2 / 3);
      int delta = 0;
      if (mappedInput.wasReleased(MappedInputManager::Button::Down)) delta = pageStep;
      if (mappedInput.wasReleased(MappedInputManager::Button::Up)) delta = -pageStep;
      const auto swipe = mappedInput.wasSwipe();
      if (swipe == MappedInputManager::SwipeDir::Up) delta = pageStep;
      if (swipe == MappedInputManager::SwipeDir::Down) delta = -pageStep;
      if (delta != 0) {
        recordsScroll_ = std::clamp(recordsScroll_ + delta, 0, maxScroll);
        requestUpdate();
        return;
      }
    }
  }
  if (tab_ == Tab::Tools) {
    if (mappedInput.wasReleased(MappedInputManager::Button::NavNext)) {
      toolSelected_ = (toolSelected_ + 1) % toolCount();
      requestUpdate();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::NavPrevious)) {
      toolSelected_ = (toolSelected_ + toolCount() - 1) % toolCount();
      requestUpdate();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      openTool(toolSelected_);
      return;
    }
  }
}

void MyActivity::render(RenderLock&&) {
  // 16-level canvas: the same rule as Home and the shelf. A gray page left behind
  // by Home would otherwise force a whole-screen GC16 on the way here (a visible
  // flash), and the tabs must be able to trade places without one.
  const bool gray = renderer.beginGrayscale16();
  if (gray) {
    // The gray canvas is retained between pages: without this fill, a page that
    // came from another activity keeps the previous layout's lines in the gaps
    // My never paints (seen after a UI-scale change left the settings list's
    // row dividers crossing the dashboard labels).
    renderer.fillRect(0, 0, renderer.getScreenWidth(), renderer.getScreenHeight(), false);
    // fillRect's nibble fast path does not always bring the 1-bit proxy along;
    // the proxy is what overlays and screenshot dumps read, and it kept the
    // previous scale's icons. Clear it explicitly after the white fill.
    renderer.clearScreen();
  } else {
    renderer.clearScreen();
  }
  const auto& metrics = UITheme::getInstance().getMetrics();
  drawPageHeader(Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight}, tr(STR_MINE));
  drawTabs();
  switch (tab_) {
    case Tab::Records: drawRecords(); break;
    case Tab::Tools: drawTools(); break;
  }
  if (gray) {
    renderer.commitGrayscale16(false);
  } else {
    renderer.displayBuffer();
  }
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  if (signInReminder_.processRender(renderer, mappedInput)) return;
#endif
}
