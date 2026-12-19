#include "ChineseCalendarFace.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <time.h>

#include <algorithm>
#include <cstdio>

#include "ChineseAlmanac.h"
#include "I18nKeys.h"
#include "components/themes/cpy/CpyClockDraw.h"
#include "fontIds.h"
#include "util/TextInk.h"
#include "util/TimeUtils.h"

// CN font-coverage rule (drives every fontId choice in this file):
//
//   8 / 10 / 12 pt  → CN bitmap built from cn_common_chars.txt (~3500 chars).
//   14 / 16 / 18 pt → CN bitmap built from cn_i18n_chars.txt (747 chars from
//                     chinese.yaml + feature requirements). Glyphs absent from
//                     that file render as no-ops (getGlyph returns nullptr →
//                     silent skip).
//
// Every CJK char this face renders that isn't in a chinese.yaml STR_ value is
// therefore listed in lib/EpdFont/scripts/cn_almanac_chars.txt. This keeps the
// 14pt rows and 18pt lunar row complete. When new vocabulary is added, append
// it there and regenerate the CJK fonts. ASCII digits at any size are covered
// because basic Latin (U+0020-007E) is always in the OTF subset.

namespace {

constexpr StrId kWeekdayStrIds[7] = {
    StrId::STR_CAL_WEEKDAY_SUN, StrId::STR_CAL_WEEKDAY_MON, StrId::STR_CAL_WEEKDAY_TUE, StrId::STR_CAL_WEEKDAY_WED,
    StrId::STR_CAL_WEEKDAY_THU, StrId::STR_CAL_WEEKDAY_FRI, StrId::STR_CAL_WEEKDAY_SAT,
};

// U+00B7 middle dot — guaranteed present via the Latin-1 OTF subset.
constexpr const char* kDot = "\xC2\xB7";

// Layout follows the mockup's almanac spread: a left column (year·month, big
// day, weekday·ganzhi·lunar), a right column (time, solar-term badge), a pair
// of 宜/忌 cards mid-page over a double rule, and the footer hairline. All
// positions are ratios of the viewport so C3 and the Plus panel scale with it.
constexpr float kMargin = 36.0f;
constexpr float kTopPad = 44.0f;
constexpr float kHeroWidthRatio = 0.46f;
constexpr float kHeroHeightRatio = 0.22f;
constexpr float kCardsTopRatio = 0.44f;
constexpr float kCardsHeightRatio = 0.24f;
constexpr float kFooterHairlineFromBottom = 110.0f;

// --- Formatting helpers ------------------------------------------------

void formatGanzhiYearLabel(const AlmanacDay& d, char* buf, size_t sz) {
  // "丙午年"
  std::snprintf(buf, sz, "%s%s%s", chinese_almanac::kStemNames[d.yearStemIdx],
                chinese_almanac::kBranchNames[d.yearBranchIdx], "年");
}

void formatLunarFull(const AlmanacDay& d, char* buf, size_t sz) {
  // "闰四月初三" or "四月初三"
  const char* leapPrefix = d.lunarLeap ? "闰" : "";
  std::snprintf(buf, sz, "%s%s%s", leapPrefix, chinese_almanac::kLunarMonthNames[(d.lunarMonth - 1) % 12],
                chinese_almanac::kLunarDayNames[(d.lunarDay - 1) % 30]);
}

// Role slots are the only font ids typography::apply() re-points at a Chinese
// face on every UI-scale change. Raw pack ids (CJK_UI_14, NOTOSANS_14,
// NOTOSERIF_18 …) get unbound when a scale change drops their point size, and
// getTextWidth()/drawText() then silently read/draw nothing.
constexpr int kRowFont = UI_10_FONT_ID;
// Badge labels use the 8pt built-in CJK face: the caption slot resolves to a
// 14pt face at 100% and 18pt at 125% (it overran the disk and lost strokes to
// the threshold), while CJK_UI_8 is a crisp bitmap bound at every scale and
// its 16px glyph is the mock's 15px-in-32px badge ratio.
constexpr int kBadgeFont = CJK_UI_8_FONT_ID;
constexpr int kTimeFont = CONTROL_18_FONT_ID;

// Role faces report getLineHeight() == 0 on the vector pack; the ascender is
// the only reliable row metric.
int lineAdvance(const GfxRenderer& renderer, int fontId) {
  return std::max(renderer.getLineHeight(fontId), renderer.getFontAscenderSize(fontId));
}

// 宜 / 忌 card per the mockup: outlined rounded card with a round badge on top
// (doubled ring for 宜, single for 忌), then three centred item lines. The 忌
// card carries the light dither so the pair reads as two different papers.
//
// Badge labels stay ink on paper: white-on-ink text vanished at 125% UI scale
// in the 2026-12-15 capture, and the doubled ring carries the emphasis anyway.
void drawYiJiCard(const GfxRenderer& renderer, int x, int y, int w, int h, const char* label,
                  const char* const items[4], bool emphasized, bool ditherBg) {
  constexpr int kMinBadge = 40;
  constexpr int kRadius = 11;
  constexpr int kItemFont = kRowFont;
  constexpr int kItemRows = 3;  // the mockup lists three lines per card

  if (ditherBg) {
    // The mockup's dither-light: a sparse dot field. fillRectDither(LightGray)
    // is a 25% pattern that buries the item text at this card size.
    for (int dy = 4; dy < h; dy += 4) {
      for (int dx = 4; dx < w; dx += 4) renderer.drawPixel(x + dx, y + dy, true);
    }
  }
  renderer.drawRoundedRect(x, y, w, h, 1, kRadius, true);

  const int labelW = renderer.getTextWidth(kBadgeFont, label);
  const int labelAsc = renderer.getFontAscenderSize(kBadgeFont);
  // The caption slot resolves to a 14pt Chinese face at 100% and an 18pt one at
  // 125% (measured on device), so a fixed 40px disk let the ink spill out and
  // the item strip overpaint it. Size the disk around the face it really got.
  const int badge = std::max(kMinBadge, std::max(labelW, labelAsc) + kMinBadge / 4);

  const int badgeX = x + (w - badge) / 2;
  const int badgeY = y + 18;
  // The mock's 宜 badge is a solid ink disk with a paper label; 忌 is a paper
  // disk with an ink ring and an ink label (the pair reads white/black at a
  // glance). The paper fill on 忌 is what keeps the ring off the dither.
  renderer.fillRoundedRect(badgeX, badgeY, badge, badge, badge / 2, emphasized ? Color::Black : Color::White);
  if (!emphasized) renderer.drawRoundedRect(badgeX, badgeY, badge, badge, 2, badge / 2, true);
  renderer.drawText(kBadgeFont, badgeX + (badge - labelW) / 2,
                    text_ink::verticallyCenteredY(renderer, kBadgeFont, label, badgeY, badge, EpdFontFamily::BOLD),
                    label, /*black=*/!emphasized, EpdFontFamily::BOLD);

  const int textY0 = badgeY + badge + 18;
  const int lineH = lineAdvance(renderer, kItemFont);
  if (ditherBg) {
    // Paper strip under the item column: the mock sets the text on an
    // 85%-opaque paper backing so the dither never fights the strokes.
    const int stripTop = textY0 - 8;
    const int stripH = kItemRows * (lineH + 10) + 6;
    renderer.fillRoundedRect(x + 12, stripTop, w - 24, stripH, 6, Color::White);
  }
  int textY = textY0;
  for (int i = 0; i < kItemRows; ++i) {
    const int itemW = renderer.getTextWidth(kItemFont, items[i]);
    renderer.drawText(kItemFont, x + (w - itemW) / 2, textY, items[i], /*black=*/true);
    textY += lineH + 10;
  }
}

// Renders the full almanac page within `viewport`. Caller has already
// cleared the screen. `heroStyle`/`heroSeeds` parameterize SloppyDigits
// rendering of the big公历日 digit.
void drawAlmanacPage(GfxRenderer& renderer, const Rect& viewport, const AlmanacDay& day, const sloppy::Style& heroStyle,
                     const sloppy::Seeds& heroSeeds) {
  const int vw = viewport.width;
  const int vh = viewport.height;
  if (vw <= 0 || vh <= 0) return;

  // Native space: the page is laid out in panel pixels and does not rescale
  // with the UI scale, so text must not either.
  const GfxRenderer::ScopedCoordSpace native(renderer, GfxRenderer::CoordSpace::Native);

  const int leftX = viewport.x + static_cast<int>(kMargin);
  const int rightX = viewport.x + vw - static_cast<int>(kMargin);

  // --- Left column: 二〇二六 · 十一月 / big day / 星期三 · 丙午年 十月十六 -----
  int blockTop = viewport.y + static_cast<int>(kTopPad);
  {
    char row[48];
    std::snprintf(row, sizeof(row), "%u %s %u%s", static_cast<unsigned>(day.gregYear), kDot,
                  static_cast<unsigned>(day.gregMonth), tr(STR_CAL_MONTH_SUFFIX));
    renderer.drawText(kRowFont, leftX, blockTop, row);
    blockTop += lineAdvance(renderer, kRowFont) + 8;
  }

  // Hero day digit — SloppyDigits fits to the bounding rect; width-bound.
  {
    const int heroW = static_cast<int>(vw * kHeroWidthRatio);
    const int heroH = static_cast<int>(vh * kHeroHeightRatio);
    char buf[4];
    std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(day.gregDay));
    sloppy::draw(renderer, heroStyle, heroSeeds, buf, sloppy::Bounds{leftX, blockTop, heroW, heroH});
    blockTop += heroH + 8;
  }

  // 星期三 · 丙午年 十月十六
  {
    const uint8_t wi = (day.weekdayIdx < 7) ? day.weekdayIdx : 0;
    char ganzhi[16];
    char lunar[24];
    formatGanzhiYearLabel(day, ganzhi, sizeof(ganzhi));
    formatLunarFull(day, lunar, sizeof(lunar));
    char row[64];
    std::snprintf(row, sizeof(row), "%s %s %s %s", I18n::getInstance().get(kWeekdayStrIds[wi]), kDot, ganzhi, lunar);
    renderer.drawText(kRowFont, leftX, blockTop, row);
    // Mock's hairline-b: the header block is ruled off from the body.
    const int headRuleY = blockTop + lineAdvance(renderer, kRowFont) + 14;
    renderer.drawLine(leftX, headRuleY, rightX, headRuleY, true);
  }

  // --- Right column: time + solar-term badge --------------------------------
  {
    if (cpy_clock::clockPlausible()) {
      struct tm local{};
      const time_t now = time(nullptr);
      localtime_r(&now, &local);
      char timeBuf[8];
      std::snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d", local.tm_hour, local.tm_min);
      const int timeW = renderer.getTextWidth(kTimeFont, timeBuf);
      // +8 clears the battery capsule the activity draws above the face.
      renderer.drawText(kTimeFont, rightX - timeW, viewport.y + static_cast<int>(kTopPad) + 8, timeBuf);
    }

    // 小雪 · 第4日 — solar terms run 15–16 days; 15 - daysToNextTerm is the
    // day inside the current term (clamped for the 16-day terms).
    const char* term = chinese_almanac::kSolarTermNames[day.termCurrentIdx];
    const int elapsed = std::max(0, 15 - static_cast<int>(day.daysToNextTerm));
    char badge[40];
    std::snprintf(badge, sizeof(badge), "%s %s 第%d日", term, kDot, elapsed);
    constexpr int kBadgeH = 34;
    const int badgeW = renderer.getTextWidth(kRowFont, badge) + 24;
    const int badgeX = rightX - badgeW;
    const int badgeY = viewport.y + static_cast<int>(kTopPad) + lineAdvance(renderer, kTimeFont) + 12;
    renderer.drawRoundedRect(badgeX, badgeY, badgeW, kBadgeH, 1, 4, true);
    renderer.drawText(kRowFont, badgeX + 12,
                      text_ink::verticallyCenteredY(renderer, kRowFont, badge, badgeY, kBadgeH), badge);
  }

  // --- 宜 / 忌 cards + double rule ------------------------------------------
  {
    constexpr int kCardGap = 18;
    const int cardW = (vw - static_cast<int>(kMargin) * 2 - kCardGap) / 2;
    const int cardH = static_cast<int>(vh * kCardsHeightRatio);
    const int cardY = viewport.y + static_cast<int>(vh * kCardsTopRatio);
    drawYiJiCard(renderer, leftX, cardY, cardW, cardH, tr(STR_CAL_YI), chinese_almanac::kYiPool[day.yiIdx % 12],
                 /*filledBadge=*/true, /*ditherBg=*/false);
    drawYiJiCard(renderer, leftX + cardW + kCardGap, cardY, cardW, cardH, tr(STR_CAL_JI),
                 chinese_almanac::kJiPool[day.jiIdx % 12], /*filledBadge=*/false, /*ditherBg=*/true);

    const int ruleY = cardY + cardH + 26;
    renderer.drawLine(leftX, ruleY, rightX, ruleY, 1, true);
    renderer.drawLine(leftX, ruleY + 5, rightX, ruleY + 5, 1, true);

    // The mock's verse under the rule (白居易《问刘十九》). Content, not UI
    // chrome, so it stays a literal; the middle dot stands in for the comma,
    // which is outside the 3,500-glyph pack faces.
    constexpr const char* poem = "晚来天欲雪 · 能饮一杯无";
    const int poemW = renderer.getTextWidth(kRowFont, poem);
    const int footerY = viewport.y + vh - static_cast<int>(kFooterHairlineFromBottom);
    renderer.drawText(kRowFont, viewport.x + (vw - poemW) / 2, (ruleY + footerY) / 2 - lineAdvance(renderer, kRowFont) / 2,
                      poem);
  }

  // --- Footer: hairline, 传统日历 pill, power-key hint -----------------------
  {
    constexpr int kPillH = 36;
    constexpr int kPillPadX = 18;
    const char* pillLabel = tr(STR_FACE_CHINESE_CALENDAR);
    const int footerLineY = viewport.y + vh - static_cast<int>(kFooterHairlineFromBottom);
    renderer.drawLine(leftX, footerLineY, rightX, footerLineY, true);

    const int pillY = footerLineY + 16;
    const int pillW = renderer.getTextWidth(kRowFont, pillLabel) + kPillPadX * 2;
    renderer.drawRoundedRect(leftX, pillY, pillW, kPillH, 1, kPillH / 2, true);
    renderer.drawText(kRowFont, leftX + kPillPadX,
                      text_ink::verticallyCenteredY(renderer, kRowFont, pillLabel, pillY, kPillH), pillLabel);

    const char* hint = tr(STR_SHORT_PWR_WAKE);
    const int hintW = renderer.getTextWidth(kRowFont, hint);
    renderer.drawText(kRowFont, rightX - hintW,
                      text_ink::verticallyCenteredY(renderer, kRowFont, hint, pillY, kPillH), hint);
  }
}

// =====================================================================
//  ChineseCalendarFace lifecycle helpers
// =====================================================================

// Apply a fixed-day offset without consulting the process-global TZ state.
bool offsetDay(const struct tm& base, int32_t daysOffset, struct tm& out) {
  const int64_t dayOrdinal =
      static_cast<int64_t>(TimeUtils::getDayOrdinalForDate(base.tm_year + 1900, base.tm_mon + 1, base.tm_mday)) +
      daysOffset;
  if (dayOrdinal < 0 || dayOrdinal > UINT32_MAX) return false;

  int year = 0;
  unsigned month = 0;
  unsigned day = 0;
  if (!TimeUtils::getDateFromDayOrdinal(static_cast<uint32_t>(dayOrdinal), year, month, day)) return false;

  out = base;
  out.tm_year = year - 1900;
  out.tm_mon = static_cast<int>(month) - 1;
  out.tm_mday = static_cast<int>(day);
  out.tm_wday = static_cast<int>((dayOrdinal + 4) % 7);  // 1970-01-01 was Thursday.
  out.tm_yday = static_cast<int>(dayOrdinal) - static_cast<int>(TimeUtils::getDayOrdinalForDate(year, 1, 1));
  return true;
}

bool getTodayLocal(struct tm& out) {
  const uint32_t now = TimeUtils::getCurrentValidTimestamp();
  return now && TimeUtils::getLocalDateTime(now, out);
}

}  // namespace

void ChineseCalendarFace::onEnter() {
  heroStyle_ = makeUniqueNoThrow<sloppy::Style>();
  heroSeeds_ = makeUniqueNoThrow<sloppy::Seeds>();
  if (!heroStyle_ || !heroSeeds_) {
    LOG_ERR("STANDBY", "OOM allocating calendar hero state");
    return;
  }

  // Stable Geometric digits — zero jitter, max stroke.
  heroStyle_->alphabet = sloppy::AlphabetId::Geometric;
  heroStyle_->wobble = 0.0f;
  heroStyle_->strokeWidth = 7;
  heroStyle_->slantDeg = 0.0f;
  heroStyle_->digitRotateMax = 0.0f;
  heroStyle_->digitGap = 18;
  heroStyle_->oneIsPlain = false;
  sloppy::prepareSeeds(/*seed=*/1u, *heroStyle_, *heroSeeds_);

  dayOffset_ = 0;
  refreshCachedDay();
}

void ChineseCalendarFace::onExit() {
  heroSeeds_.reset();
  heroStyle_.reset();
  cacheValid_ = false;
}

bool ChineseCalendarFace::refreshCachedDay() {
  struct tm today;
  if (!getTodayLocal(today)) {
    LOG_DBG("STANDBY", "Calendar: trustworthy local date unavailable");
    cacheValid_ = false;
    return false;
  }
  cachedBaseDayKey_ = today.tm_year * 512 + today.tm_yday;  // tracks date wrap

  struct tm targetTm;
  if (!offsetDay(today, dayOffset_, targetTm)) {
    cacheValid_ = false;
    return false;
  }
  if (!computeAlmanac(targetTm, cachedDay_)) {
    LOG_DBG("STANDBY", "Calendar: out-of-range offset=%ld", static_cast<long>(dayOffset_));
    cacheValid_ = false;
    return false;
  }
  cacheValid_ = true;
  return true;
}

void ChineseCalendarFace::onPagePrev() {
  // Up → previous day.
  const int32_t prev = dayOffset_ - 1;
  const int32_t saved = dayOffset_;
  dayOffset_ = prev;
  if (!refreshCachedDay()) {
    dayOffset_ = saved;  // stay on the last valid day
    refreshCachedDay();
    LOG_DBG("STANDBY", "Calendar: hit prev boundary (1900-01-01)");
  }
}

void ChineseCalendarFace::onPageNext() {
  // Down → next day.
  const int32_t next = dayOffset_ + 1;
  const int32_t saved = dayOffset_;
  dayOffset_ = next;
  if (!refreshCachedDay()) {
    dayOffset_ = saved;
    refreshCachedDay();
    LOG_DBG("STANDBY", "Calendar: hit next boundary (2100-12-31)");
  }
}

StandbyFace::TickResult ChineseCalendarFace::tick() {
  // If user is parked on today (offset 0) and the wall clock has crossed
  // midnight, recompute. Otherwise stay put.
  if (dayOffset_ != 0) return TickResult::None;
  struct tm today;
  if (!getTodayLocal(today)) return TickResult::None;
  const int32_t key = today.tm_year * 512 + today.tm_yday;
  if (key == cachedBaseDayKey_) return TickResult::None;
  refreshCachedDay();
  return TickResult::Redraw;
}

StrId ChineseCalendarFace::titleId() const { return StrId::STR_FACE_CHINESE_CALENDAR; }

uint32_t ChineseCalendarFace::secondsUntilNextWake() const {
  // No time-dependent UI inside the page (we only repaint at day crossover).
  // StandbyActivity bounds this interval so USB state is still polled regularly.
  return 3600u;
}

void ChineseCalendarFace::render(GfxRenderer& renderer, const Rect& viewport) {
  if (!heroStyle_ || !heroSeeds_) return;
  if (!cacheValid_) {
    // Compute lazily if onEnter's first attempt failed (e.g. localtime not
    // yet ready). Best-effort: if it still fails, leave the page blank.
    if (!refreshCachedDay()) return;
  }
  drawAlmanacPage(renderer, viewport, cachedDay_, *heroStyle_, *heroSeeds_);
}
