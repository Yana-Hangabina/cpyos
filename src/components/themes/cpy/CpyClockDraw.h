#pragma once

// The CPY "Songti extra-bold" wall clock used by the standby duck face and the
// sleep screen (design: 页标题/锁屏时间 = 宋体特黑; frame 34 / frame 08 place it
// as a centred HH:MM with a language-neutral date line under it).
//
// Both callers render into their own coordinate space, so the helpers take an
// absolute centre line and top; line heights come from the live renderer so
// C3's non-high-DPI profile stays correct.
#include <GfxRenderer.h>
#include <I18n.h>
#include <time.h>

#include <cstdio>

#include "fontIds.h"

namespace cpy_clock {

inline constexpr int kTimeFont = NOTOSERIF_18_FONT_ID;
inline constexpr int kDateFont = NOTOSERIF_12_FONT_ID;

// The clock reads "21:47" like the mockups; the date row mirrors the title
// band's language-neutral "%d/%d" plus a localised weekday (the almanac
// face's CAL_WEEKDAY keys), e.g. "10/16 · 星期四". Nothing date-like is drawn
// until the clock is plausible, matching the band and the standby faces.
inline bool clockPlausible() { return time(nullptr) > 1700000000; }

// Draws "HH:MM" centred at centerX with its top edge at top. Returns the
// block height (line height) so callers can stack the date under it.
inline int drawTime(const GfxRenderer& renderer, const int centerX, const int top, const unsigned hh, const unsigned mm) {
  char buf[8];
  std::snprintf(buf, sizeof(buf), "%02u:%02u", hh, mm);
  const int width = renderer.getTextWidth(kTimeFont, buf, EpdFontFamily::BOLD);
  renderer.drawText(kTimeFont, centerX - width / 2, top, buf, true, EpdFontFamily::BOLD);
  return renderer.getLineHeight(kTimeFont);
}

// Draws the date row centred at centerX with its top edge at top (no-op until
// the clock is plausible). Returns the drawn height, 0 when skipped.
inline int drawDateLine(const GfxRenderer& renderer, const int centerX, const int top) {
  if (!clockPlausible()) return 0;
  static constexpr StrId kWeekdays[7] = {
      StrId::STR_CAL_WEEKDAY_SUN, StrId::STR_CAL_WEEKDAY_MON, StrId::STR_CAL_WEEKDAY_TUE,
      StrId::STR_CAL_WEEKDAY_WED, StrId::STR_CAL_WEEKDAY_THU, StrId::STR_CAL_WEEKDAY_FRI,
      StrId::STR_CAL_WEEKDAY_SAT,
  };
  struct tm local {};
  const time_t now = time(nullptr);
  localtime_r(&now, &local);
  char buf[48];
  std::snprintf(buf, sizeof(buf), "%d/%d \xc2\xb7 %s", local.tm_mon + 1, local.tm_mday,
                I18N.get(kWeekdays[local.tm_wday % 7]));
  const int width = renderer.getTextWidth(kDateFont, buf);
  renderer.drawText(kDateFont, centerX - width / 2, top, buf);
  return renderer.getLineHeight(kDateFont);
}

}  // namespace cpy_clock
