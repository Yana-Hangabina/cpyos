#pragma once

#include <algorithm>

#include "components/Rect.h"
#include "components/ResponsiveUi.h"

// Geometry for the CPY home dashboard, kept out of the Activity so it can be
// exercised on the host for every panel size. The standard layout reproduces
// the 604 px design byte-for-byte; the compact layout fits the same cards into
// the smaller 480x800 / 552x768 panels by sizing the continue card, the reading
// strip and the recent covers from the available content box instead of fixed
// pixel counts.
namespace home_dashboard {

struct Layout {
  bool compact = false;

  Rect firstCard;
  Rect todayCard;
  Rect recentCard;
  Rect syncRow;
  Rect recentAll;

  // Continue card.
  Rect firstCover;
  int firstTextX = 0;
  int firstTextW = 0;
  int firstHeaderY = 0;
  int firstTitleY = 0;
  int firstAuthorY = 0;
  int firstChapterY = 0;
  bool firstShowChapter = true;
  int firstPillsY = 0;
  int firstPillH = 0;
  int firstActionY = 0;
  int firstActionH = 0;
  int firstWaveY = 0;
  int firstWaveH = 0;

  // Reading strip.
  int todayColumns = 4;
  int todayColW = 0;
  int todayIconY = 0;
  int todayValueY = 0;
  int todayLabelY = 0;
  bool todayShowBars = true;
  int todayBarX = 0;
  int todayBarW = 0;
  int todayBaselineY = 0;

  // Recent covers.
  Rect recentItems[3];
  Rect recentCovers[3];
  int recentHeaderY = 0;
  int recentTitleDY = 0;
  int recentAuthorDY = 0;
  int recentMetaDY = 0;
  bool recentShowAuthor = true;
  Rect recentChevron;

  // Update row.
  int syncIconSize = 28;
  int syncPillH = 48;
  int syncPad = 24;
};

inline Layout compute(const Rect& content, const bool showSync, const int smallLineH, const int bodyLineH,
                      const int headerLineH) {
  Layout out;
  const int width = std::max(1, content.width);
  // Standard cards need ~852 px (960 with the update row); a panel that cannot
  // fit them uses the compact contract even when it is wide enough for four
  // columns.
  out.compact = responsive_ui::isCompact(width, content.height, showSync);

  if (!out.compact) {
    const int pad = 32;
    const int x = content.x + pad;
    const int w = std::max(1, content.width - pad * 2);
    // The mock's card stack starts at py-3 (12 css = 22 device px).
    // Editorial home: one outlined hero card, then hairline-separated bands.
    // The recent band is sized from its real contents (5:7 covers + title +
    // meta line) instead of a fixed 350: at the extra-large scale the fixed
    // band put the meta rail through the title's descenders.
    const int pillH = std::max(28, smallLineH + 4);
    const int titleTop = 20 + pillH + 4;
    const int authorTop = titleTop + std::max(bodyLineH, 1) + 4;
    const int waveTop = authorTop + std::max(smallLineH, 1) + 8;
    const int actionTop = waveTop + std::max(smallLineH, 1) + 8;
    // At the 12/14/16 pt design floor the hero's stack (pill + serif title +
    // byline + wave + capsule) is taller than the mock's 257 px card. Grow the
    // card so the wave percentage never collides with the capsule; the spare
    // page height is what pays for it.
    const int firstH = std::max(257, actionTop + 50 + 22);
    constexpr int itemTopMin = 52;
    // Reserve the heading's real line height plus air above the covers.
    const int itemTop = std::max(itemTopMin, headerLineH + 18);
    const int itemGap = 18;  // mock gap-2.5 = 10 css ≈ 18 device
    const int itemW = std::max(1, (w - itemGap * 2) / 3);
    // Covers start below the heading's ink (the 14pt serif descends into the
    // band; 40 put the border on the baseline, 52 leaves the design's mb-2 air).
    // The cover caption sits mt-1.5 below the artwork (6 css = 11 device px).
    const int titleDY = itemW * 7 / 5 + 11;
    const int metaDY = titleDY + std::max(smallLineH, 1) + 8;
    const int recentH = itemTop + metaDY + std::max(smallLineH, 1) + 6;
    // justify-between: the mock spreads the spare page height evenly over the
    // three band gaps. Pinning it all above the sync row left a tall blank slab
    // between the recent rail and the update row (4.7" capture 2026-12-16).
    // The hero height must be in naturalH; reading out.firstCard before it is
    // assigned fed 0 into the spare-height division and doubled every gap.
    const int bottomTop = content.y + content.height - 72;
    const int naturalH = firstH + 104 + recentH + 12 * 3;
    const int extra = std::max(0, (bottomTop - (content.y + 22) - naturalH) / 3);
    const int gap = 12 + extra;
    int y0 = content.y + 22;
    out.firstCard = Rect{x, y0, w, firstH};
    y0 += out.firstCard.height + gap;
    out.todayCard = Rect{x, y0, w, 104};  // the today strip (no frame)
    y0 += out.todayCard.height + gap;
    out.recentCard = Rect{x, y0, w, recentH};
    out.recentAll = Rect{x + w - 176, y0, 176, 36};
    const int coverH = itemW * 7 / 5;
    for (int i = 0; i < 3; ++i) {
      out.recentItems[i] = Rect{x + i * (itemW + itemGap), y0 + itemTop, itemW, recentH - itemTop};
      out.recentCovers[i] = Rect{out.recentItems[i].x, y0 + itemTop, itemW, coverH};
    }
    // The sync band closes the page at the bottom edge, as in the design.
    y0 += recentH + gap;
    out.syncRow = Rect{x, std::max(y0, bottomTop), w, 72};

    // Hero: the cover runs from the card's top padding; the text column holds
    // the source pill + 详情 row, the serif title, the byline, the duck wave
    // and the bottom-right capsule.
    out.firstCover = Rect{out.firstCard.x + 20, out.firstCard.y + 20, 155, 217};
    out.firstTextX = out.firstCover.x + out.firstCover.width + 20;
    out.firstTextW = std::max(1, out.firstCard.x + out.firstCard.width - 20 - out.firstTextX);
    out.firstHeaderY = out.firstCard.y + 20;
    out.firstPillH = pillH;
    out.firstTitleY = out.firstCard.y + titleTop;
    out.firstAuthorY = out.firstCard.y + authorTop;
    out.firstChapterY = out.firstAuthorY;  // chapter joins the byline line
    out.firstShowChapter = true;
    out.firstPillsY = out.firstHeaderY;
    // The mock keeps the card's p-3 (12 css ≈ 22 device) of air under the
    // capsule; 10 left it riding the bottom stroke (capture 2026-12-16).
    out.firstActionY = out.firstCard.y + out.firstCard.height - 50 - 22;
    out.firstActionH = 50;
    out.firstWaveY = out.firstCard.y + waveTop;
    // Mock wave strip h-14 css ≈ 26 device (the old 34 flattened the sine).
    out.firstWaveH = 26;

    // Today strip: three stats on hairlines, seven micro bars at the right.
    // The bars keep their own 110 px zone, so the third column cannot run
    // under them (125% capture: the column spanned to the edge).
    out.todayColumns = 3;
    out.todayBarW = 108;
    // Mock: the bar run is flush with the content edge, with only its left
    // border separator in front of it.
    out.todayBarX = out.todayCard.x + w - out.todayBarW;
    out.todayColW = std::max(1, (out.todayBarX - out.todayCard.x - 20) / 3);
    out.todayIconY = out.todayCard.y;
    out.todayLabelY = out.todayCard.y + 8;
    out.todayValueY = std::max(out.todayCard.y + 36, out.todayLabelY + std::max(smallLineH, 1) + 2);
    out.todayShowBars = true;
    out.todayBaselineY = out.todayCard.y + 92;

    out.recentHeaderY = out.recentCard.y + 6;
    out.recentTitleDY = titleDY;
    out.recentAuthorDY = 0;
    out.recentMetaDY = metaDY;
    out.recentShowAuthor = false;
    out.recentChevron = Rect{out.recentCard.x + out.recentCard.width - 14, out.recentHeaderY + 4, 12, 12};

    out.syncIconSize = 26;
    // px-2 py-0.5 pill inside a 72 px band: 8 css ≈ 15 device each side is
    // drawn by the activity; the border must clear the SMALL line height.
    out.syncPillH = 40;
    out.syncPad = 4;
    return out;
  }

  // ---- Compact ------------------------------------------------------------
  const int pad = 20;
  const int x = content.x + pad;
  const int w = std::max(1, content.width - pad * 2);
  const int gap = 10;
  const int cards = showSync ? 4 : 3;
  const int y0 = content.y + 2;

  int firstH = std::clamp(content.height * 34 / 100, 200, 232);
  // The card's header, title, author, pills and action are one vertical stack.
  // At the extra-large font scale the SD pack's CJK faces make that stack taller
  // than the authored 232 px card; grow the card so the header stays off the
  // cover and the action stays off the bottom stroke (125% + extra-large
  // capture). The chapter line is optional and is not part of this minimum.
  {
    const int headerLead = std::max(12, smallLineH / 2);
    const int stackH = headerLead + std::max(smallLineH, 1) + 2 + std::max(bodyLineH, 1) + 2 +
                       std::max(smallLineH, 1) + 6 + 28 + 6 + 44 + 22;
    firstH = std::max(firstH, stackH);
  }
  int todayH = std::clamp(content.height * 15 / 100, 84, 110);
  // Four metrics need an icon row plus the value and label lines; CJK fallback
  // faces can make those lines taller than the Latin design metrics.
  const int minTodayH = 32 + std::max(bodyLineH, 1) + std::max(smallLineH, 1) + 4;
  todayH = std::max(todayH, minTodayH);
  int syncH = showSync ? std::clamp(content.height * 10 / 100, 56, 76) : 0;
  int recentH = content.height - 4 - firstH - todayH - syncH - gap * (cards - 1);
  if (recentH < 150) {
    const int deficit = 150 - recentH;
    const int takeFirst = std::min(deficit, std::max(0, firstH - 180));
    firstH -= takeFirst;
    recentH += takeFirst;
  }
  if (recentH < 150) {
    const int takeToday = std::min(150 - recentH, std::max(0, todayH - minTodayH));
    todayH -= takeToday;
    recentH += takeToday;
  }
  if (recentH < 150 && showSync) {
    const int takeSync = std::min(150 - recentH, std::max(0, syncH - 48));
    syncH -= takeSync;
    recentH += takeSync;
  }
  recentH = std::max(90, recentH);

  // The recent header is the 14 pt serif face, not a SMALL line: at 125 % its
  // ink was taller than the reserved row and printed across the covers. Reserve
  // its real line height plus air.
  const int recentHeaderRow = std::max(34, std::max(headerLineH, 1) + 10);

  // Natural height of the recent block (header + cover + two text lines +
  // foot). A short page at a large UI scale leaves a lot of leftover height, and
  // letting the card absorb all of it drew a mostly empty slab; the spare height
  // stays page background, as on the standard layout.
  {
    constexpr int recentInner = 12;
    constexpr int itemGap = 10;
    constexpr int cols = 3;
    const int naturalCoverW = std::max(1, (w - recentInner * 2 - itemGap * (cols - 1)) / cols);
    const int naturalTextH = std::max(smallLineH, 1) * 2 + 16;
    const int naturalH = recentHeaderRow + naturalCoverW * 7 / 5 + 6 + naturalTextH + 10;
    recentH = std::min(recentH, std::max(90, naturalH));
  }

  int y = y0;
  out.firstCard = Rect{x, y, w, firstH};
  y += firstH + gap;
  out.todayCard = Rect{x, y, w, todayH};
  y += todayH + gap;
  out.recentCard = Rect{x, y, w, recentH};
  y += recentH + gap;
  out.syncRow = Rect{x, y, w, syncH};

  // Continue card: a smaller cover on the left, the same text column on the
  // right. Cover height follows the card instead of a fixed 212 px.
  const int inner = 16;
  // Header label first: the cover starts under the header's ink, not at a fixed
  // 32 px, so a tall CJK fallback line cannot print the label across the
  // artwork (125% + extra-large capture). The cover then takes what the card
  // leaves under it.
  out.firstHeaderY = out.firstCard.y + std::max(12, smallLineH / 2);
  const int coverTop = std::max(out.firstCard.y + 32, out.firstHeaderY + std::max(smallLineH, 1) + 6);
  const int coverRoom = std::max(72, out.firstCard.y + firstH - 12 - coverTop);
  int coverH = std::clamp(std::min(firstH - 64, coverRoom), 72, 150);
  int coverW = coverH * 5 / 7;  // the mock's 5:7 paper cover
  const int maxCoverW = std::max(72, w / 3);
  if (coverW > maxCoverW) {
    coverW = maxCoverW;
    coverH = coverW * 7 / 5;
  }
  out.firstCover = Rect{x + inner, coverTop, coverW, coverH};
  out.firstTextX = out.firstCover.x + coverW + inner;
  out.firstTextW = std::max(1, out.firstCard.x + w - inner - out.firstTextX);
  // The header label is the topmost ink inside the card; +8 put its cap line on
  // the card border once the scaled UI font grew (125% capture), so keep at
  // least half a line of air under the stroke.
  out.firstTitleY = out.firstHeaderY + std::max(smallLineH, 1) + 2;
  out.firstAuthorY = out.firstTitleY + std::max(bodyLineH, 1) + 2;
  out.firstChapterY = out.firstAuthorY + std::max(smallLineH, 1) + 2;
  out.firstPillsY = out.firstChapterY + std::max(bodyLineH, 1) + 4;
  out.firstPillH = 28;
  out.firstActionH = 44;
  // Real CJK fallback line heights can be larger than the design's Latin
  // metrics. If the chapter line, pills and action cannot fit, drop the
  // chapter line first, then shrink the action; never let it leave the card.
  if (out.firstPillsY + out.firstPillH + 6 + out.firstActionH > out.firstCard.y + firstH - 22) {
    out.firstShowChapter = false;
    out.firstChapterY = out.firstAuthorY;
    out.firstPillsY = out.firstAuthorY + std::max(smallLineH, 1) + 4;
  }
  out.firstActionY = out.firstCard.y + firstH - out.firstActionH - 22;
  out.firstActionY = std::max(out.firstActionY, out.firstPillsY + out.firstPillH + 6);
  if (out.firstActionY + out.firstActionH > out.firstCard.y + firstH) {
    out.firstActionH = std::max(32, out.firstCard.y + firstH - out.firstActionY);
  }
  // The wave belongs between the byline and the action capsule, as in the
  // standard card. Parking it at the card's bottom edge printed it across the
  // capsule (125% capture).
  out.firstWaveH = 14;
  const int waveAboveY = (out.firstShowChapter ? out.firstChapterY : out.firstAuthorY) + std::max(smallLineH, 1) + 2;
  out.firstWaveY = waveAboveY;
  if (out.firstWaveY + out.firstWaveH > out.firstActionY - 4) {
    // A very short card cannot host both: keep the action, drop the wave.
    out.firstWaveH = 0;
    out.firstWaveY = out.firstActionY;
  }

  // Reading strip: three metrics, label above value, and the seven-day bars
  // whenever the row is wide enough for both. The old compact contract used a
  // fourth (never drawn) column and dropped the bars even on 684 px panels;
  // the mock keeps the same three metrics at every scale.
  out.todayColumns = 3;
  out.todayIconY = out.todayCard.y + 8;
  out.todayLabelY = out.todayCard.y + 10;
  out.todayValueY = out.todayLabelY + std::max(smallLineH, 1) + 2;
  // The seven-day bars keep their own 108 px zone at every panel wide enough
  // for three CJK metric columns beside it; at 125 % the content box is ~490 px
  // and the old 540 threshold dropped them, though the mock always shows them.
  out.todayShowBars = w >= 460;
  out.todayBaselineY = out.todayCard.y + todayH - 12;
  // The metric columns stop where the seven-day bars start, so the third
  // value never runs under them.
  out.todayColW = std::max(1, (w - 24 - (out.todayShowBars ? 128 : 0)) / 3);
  if (out.todayShowBars) {
    out.todayBarW = 108;
    out.todayBarX = out.todayCard.x + w - 10 - out.todayBarW;
  } else {
    out.todayBarX = 0;
    out.todayBarW = 0;
    out.todayBaselineY = 0;
  }

  // Recent covers: three columns, cover height capped by whatever remains
  // under the card header.
  const int recentInner = 12;
  const int itemGap = 10;
  const int cols = 3;
  int recentCoverW = std::max(1, (w - recentInner * 2 - itemGap * (cols - 1)) / cols);
  int recentCoverH = recentCoverW * 7 / 5;
  const int textH = std::max(smallLineH, 1) * 2 + 16;
  const int maxCoverH = std::max(40, recentH - recentHeaderRow - 6 - textH);
  if (recentCoverH > maxCoverH) recentCoverH = maxCoverH;
  const int itemY = out.recentCard.y + recentHeaderRow;
  for (int i = 0; i < 3; ++i) {
    const int ix = x + recentInner + i * (recentCoverW + itemGap);
    out.recentCovers[i] = Rect{ix, itemY, recentCoverW, recentCoverH};
    out.recentItems[i] = Rect{ix, itemY, recentCoverW, std::max(1, recentH - recentHeaderRow)};
  }
  out.recentHeaderY = out.recentCard.y + 8;
  out.recentTitleDY = recentCoverH + 6;
  out.recentAuthorDY = 0;
  out.recentMetaDY = out.recentTitleDY + std::max(smallLineH, 1) + 6;
  out.recentShowAuthor = false;
  out.recentAll = Rect{x + w - recentInner - 104, out.recentCard.y + 4, 104, 32};
  out.recentChevron = Rect{x + w - recentInner - 12, out.recentHeaderY, 12, 12};

  out.syncIconSize = 24;
  out.syncPillH = 36;
  out.syncPad = 16;
  return out;
}

}  // namespace home_dashboard
