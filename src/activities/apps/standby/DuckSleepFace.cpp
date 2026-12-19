#include "DuckSleepFace.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <I18nKeys.h>
#include <time.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#include "ChineseAlmanac.h"
#include "StandbyTime.h"
#include "components/themes/cpy/CpyClockDraw.h"
#include "components/themes/cpy/CpyDuckDraw.h"
#include "fontIds.h"
#include "util/TextInk.h"
#include "util/TimeUtils.h"

// The mockup (cpy_os_ui.html, renderSleepPage → duck branch) lays the page out
// as an editorial spread, not a centred clock: date + clock + lunar line stack
// down the left edge, a crescent moon sits top-right, the duck floats on the
// water band, and the footer carries the power-key hint. The shallow variant
// keeps the clock stack; the deep-sleep variant drops it and stays static.
// StandbyActivity paints the 浅睡/深睡 state capsule at the bottom-left, so
// this face never hardcodes a sleep-stage label. Every CJK glyph drawn here
// must stay in the 12pt common set (cn_common_chars.txt), which the comments
// at the call sites assume; the clock itself is procedural and font-independent.

namespace {
constexpr float kTwoPi = 6.2831853f;

constexpr StrId kWeekdays[7] = {
    StrId::STR_CAL_WEEKDAY_SUN, StrId::STR_CAL_WEEKDAY_MON, StrId::STR_CAL_WEEKDAY_TUE, StrId::STR_CAL_WEEKDAY_WED,
    StrId::STR_CAL_WEEKDAY_THU, StrId::STR_CAL_WEEKDAY_FRI, StrId::STR_CAL_WEEKDAY_SAT,
};

constexpr const char* kDot = "\xC2\xB7";

// Same Beijing-local instant the almanac face uses; false before the clock is
// synced so the lunar line simply doesn't appear.
bool todayAlmanac(AlmanacDay& out) {
  const uint32_t now = TimeUtils::getCurrentValidTimestamp();
  if (!now) return false;
  struct tm local{};
  if (!TimeUtils::getLocalDateTime(now, local)) return false;
  return computeAlmanac(local, out);
}

void formatLunarFull(const AlmanacDay& d, char* buf, size_t sz) {
  const char* leapPrefix = d.lunarLeap ? "闰" : "";
  std::snprintf(buf, sz, "%s%s%s", leapPrefix, chinese_almanac::kLunarMonthNames[(d.lunarMonth - 1) % 12],
                chinese_almanac::kLunarDayNames[(d.lunarDay - 1) % 30]);
}

// Crescent + four-point star + two dots, the mockup's minimal woodcut moon
// (design 08: a 54 CSS px block on the 390-wide mock, drawn here at the panel's
// ~1.75x scale). `right`/`top` anchor the 84px disk; the star hangs off its
// upper-left.
void drawMoonAndStars(const GfxRenderer& renderer, const int right, const int top) {
  constexpr int kMoon = 84;
  const int x = right - kMoon - 24;
  renderer.fillRoundedRect(x, top, kMoon, kMoon, kMoon / 2, Color::Black);
  // White notch offset up-right: what remains is the crescent opening that way.
  renderer.fillRoundedRect(x + kMoon / 2 + 4, top - 14, kMoon / 2 + 12, kMoon / 2 + 12, (kMoon / 2 + 12) / 2,
                           Color::White);

  const int sx = x - 34;
  const int sy = top + 14;
  constexpr int r = 20;
  const int xs[] = {sx, sx + 5, sx + r, sx + 5, sx, sx - 5, sx - r, sx - 5};
  const int ys[] = {sy - r, sy - 5, sy, sy + 5, sy + r, sy + 5, sy, sy - 5};
  renderer.fillPolygon(xs, ys, 8, /*state=*/true);

  // Satellite dot in the notch's mouth, and the mockup's dim second dot below
  // the disk's left shoulder.
  renderer.fillRoundedRect(x + kMoon - 20, top + 18, 6, 6, 3, Color::Black);
  renderer.fillRoundedRect(x + 12, top + kMoon + 8, 5, 5, 2, Color::Black);
}

}  // namespace

void DuckSleepFace::onEnter() {
  startMs_ = millis();
  lastMin_ = -1;
}

void DuckSleepFace::onExit() {}

StandbyFace::TickResult DuckSleepFace::tick() {
  if (!showClock_) return TickResult::None;
  const uint32_t nowMin = standby_time::getMinuteTick(startMs_);
  if (static_cast<int32_t>(nowMin) == lastMin_) return TickResult::None;
  lastMin_ = static_cast<int32_t>(nowMin);

  const uint8_t currentBucket = standby_time::getTenMinuteBucket(startMs_);
  const bool cleanGhosting = standby_time::didTenMinuteBucketChange(lastTenMinuteBucket_, currentBucket);
  lastTenMinuteBucket_ = currentBucket;
  return cleanGhosting ? TickResult::RedrawWithGhostCleanup : TickResult::Redraw;
}

void DuckSleepFace::render(GfxRenderer& renderer, const Rect& viewport) {
  if (viewport.width <= 0 || viewport.height <= 0) return;
  // The face fills the panel and keeps its geometry in native pixels at every
  // UI scale; text must follow or 125% shifts it off the shapes (2026-12-15
  // capture: labels landed outside their pills).
  const GfxRenderer::ScopedCoordSpace native(renderer, GfxRenderer::CoordSpace::Native);

  constexpr int kMargin = 36;
  const int leftX = viewport.x + kMargin;
  const int rightX = viewport.x + viewport.width - kMargin;

  // --- Left column: date / clock / lunar line -------------------------------
  int blockTop = viewport.y + 44;
  if (showClock_) {
    if (cpy_clock::clockPlausible()) {
      struct tm local{};
      const time_t now = time(nullptr);
      localtime_r(&now, &local);
      char dateBuf[48];
      std::snprintf(dateBuf, sizeof(dateBuf), "%d月%d日 %s %s", local.tm_mon + 1, local.tm_mday, kDot,
                    I18N.get(kWeekdays[local.tm_wday % 7]));
      renderer.drawText(cpy_clock::kDateFont, leftX, blockTop, dateBuf);
      blockTop += renderer.getLineHeight(cpy_clock::kDateFont) + 8;
    }

    unsigned hh = 0;
    unsigned mm = 0;
    standby_time::getNowHHMM(startMs_, hh, mm);
    // drawTime() centres the ~338px ink block; kGroupCenter + kBoxW/2 = 169
    // shifts that centre so the ink starts flush with the left margin.
    constexpr int kClockInkHalf = 169;
    const int clockHeight = cpy_clock::drawTime(renderer, leftX + kClockInkHalf, blockTop, hh, mm);
    blockTop += clockHeight + 14;

    // 丙午年 · 十月十六 · 宜静读 — the mockup's small almanac strip. All glyphs
    // are in the 12pt common set; skipped before the clock is synced.
    AlmanacDay day;
    if (todayAlmanac(day)) {
      char lunar[24];
      formatLunarFull(day, lunar, sizeof(lunar));
      char line[64];
      std::snprintf(line, sizeof(line), "%s%s年 %s %s %s 宜静读", chinese_almanac::kStemNames[day.yearStemIdx],
                    chinese_almanac::kBranchNames[day.yearBranchIdx], kDot, lunar, kDot);
      renderer.drawText(cpy_clock::kDateFont, leftX, blockTop, line);
    }
  }

  // --- Top-right woodcut moon ----------------------------------------------
  drawMoonAndStars(renderer, rightX, viewport.y + 64);

  // --- Water band + sleeping duck ------------------------------------------
  const int waterTop = viewport.y + viewport.height * 79 / 100;
  constexpr int bandHeight = 40;
  const auto waveAt = [waterTop](const int x) {
    return waterTop + static_cast<int>(std::lround(3.0f * std::sin(static_cast<float>(x) * kTwoPi / 28.0f)));
  };
  for (int x = 0; x < viewport.width; ++x) {
    const int y0 = waveAt(x);
    renderer.fillRectDither(viewport.x + x, y0 + 1, 1, std::max(1, waterTop + bandHeight - y0 - 1), Color::LightGray);
    if (x + 1 < viewport.width) renderer.drawLine(viewport.x + x, y0, viewport.x + x + 1, waveAt(x + 1), true);
  }

  constexpr int duckSize = 200;
  const int duckX = viewport.x + (viewport.width - duckSize) / 2;
  const int duckY = waterTop - duckSize * 46 / 64;
  cpy_duck::draw(renderer, cpy_duck_sleep_200, duckX, duckY);

  // --- Footer: power-key hint on the state-capsule row ----------------------
  // The 浅睡/深睡 capsule is painted by StandbyActivity at the same bottom row.
  // UI_10 is a role slot: typography::apply() re-points it at a Chinese face on
  // every UI-scale change, while the raw NOTOSANS_12 id is unbound by a runtime
  // scale switch and would leave the hint blank.
  {
    constexpr int kHintH = 36;
    const char* hint = I18N.get(StrId::STR_SHORT_PWR_WAKE);
    const int hintW = renderer.getTextWidth(UI_10_FONT_ID, hint);
    const int hintY = viewport.y + viewport.height - kMargin - kHintH;
    renderer.drawText(UI_10_FONT_ID, rightX - hintW,
                      text_ink::verticallyCenteredY(renderer, UI_10_FONT_ID, hint, hintY, kHintH), hint);
  }
}

StrId DuckSleepFace::titleId() const { return StrId::STR_FACE_DUCK_SLEEP; }

uint32_t DuckSleepFace::secondsUntilNextWake() const {
  if (!showClock_) return 60u;  // static deep-sleep image; poll once a minute
  uint32_t sec;
  if (standby_time::isSynced()) {
    const time_t now = time(nullptr);
    sec = static_cast<uint32_t>(now % 60);
  } else {
    sec = static_cast<uint32_t>(((millis() - startMs_) / 1000u) % 60u);
  }
  const uint32_t remaining = (sec == 0) ? 60u : (60u - sec);
  return remaining < 1u ? 1u : remaining;
}
