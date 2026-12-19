// Host coverage for the home dashboard geometry (src/components/HomeDashboardLayout.h).
//
// The defect this guards: at 125% with the extra-large UI font the SD pack's CJK
// faces made the continue card's vertical stack taller than the authored 232 px
// card. The "上次读到" header printed across the cover art and the "继续阅读"
// capsule ended on the card's bottom stroke (device capture 2026-12-15).
#include <cstdio>
#include <cstdlib>

#include "components/HomeDashboardLayout.h"

namespace {

int checks = 0;
int failures = 0;

void check(const bool ok, const char* what, const int line) {
  ++checks;
  if (!ok) {
    ++failures;
    std::printf("FAIL line %d: %s\n", line, what);
  }
}
#define CHECK(cond) check((cond), #cond, __LINE__)

// The two real bodies on Read Pico (684x1216 panel).
constexpr Rect kBody100{4, 86, 674, 1017};
constexpr Rect kBody125{4, 86, 539, 792};

// Line heights reported on the simulator/device at the standard scale.
constexpr int kSmall = 24;
constexpr int kBody = 28;
// Extra-large scale: the SD pack's CJK faces measure much taller.
constexpr int kSmallXL = 44;
constexpr int kBodyXL = 48;
// The recent heading is NOTOSERIF 14; its line is taller than a SMALL line and
// is the font the layout must reserve for.
constexpr int kHeader = 34;
constexpr int kHeaderXL = 56;

void checkCardStack(const home_dashboard::Layout& l, const int small, const int body) {
  const int cardBottom = l.firstCard.y + l.firstCard.height;
  // The cover starts below the header's ink instead of under a fixed offset.
  CHECK(l.firstCover.y >= l.firstHeaderY + small);
  CHECK(l.firstCover.y + l.firstCover.height <= cardBottom);
  // Title/author/pills/action live in the text column beside the cover.
  CHECK(l.firstTitleY > l.firstHeaderY);
  CHECK(l.firstAuthorY > l.firstTitleY);
  CHECK(l.firstPillsY >= l.firstAuthorY + std::max(small, 1));
  CHECK(l.firstPillsY + l.firstPillH <= l.firstActionY);
  CHECK(l.firstActionY + l.firstActionH <= cardBottom);
  CHECK(l.firstActionY >= l.firstHeaderY + small);
  (void)body;
}

void testStandardAt100() {
  const auto l = home_dashboard::compute(kBody100, true, kSmall, kBody, kHeader);
  CHECK(!l.compact);
  // Editorial layout: one 257 px hero card, a 104 px hairline strip and a
  // recent grid sized from its 5:7 covers plus the title and meta lines.
  CHECK(l.firstCard.width == 610);
  CHECK(l.firstCard.height == 257);
  CHECK(l.todayCard.height == 104);
  const int itemW = (610 - 18 * 2) / 3;
  const int expectedRecent = 52 + (itemW * 7 / 5 + 11) + kSmall + 8 + kSmall + 6;
  CHECK(l.recentCard.height == expectedRecent);

  // Hero: the cover runs from the card's top padding; the text column holds
  // the pill row, the serif title, the byline, the duck wave and the capsule.
  CHECK(l.firstCover.x == l.firstCard.x + 20);
  CHECK(l.firstCover.y == l.firstCard.y + 20);
  CHECK(l.firstCover.width == 155);
  CHECK(l.firstCover.height == 217);
  CHECK(l.firstTextX == l.firstCover.x + l.firstCover.width + 20);
  CHECK(l.firstTitleY > l.firstHeaderY);
  CHECK(l.firstAuthorY > l.firstTitleY);
  CHECK(l.firstWaveY + l.firstWaveH <= l.firstCard.y + l.firstCard.height);
  CHECK(l.firstWaveY >= l.firstAuthorY + kSmall);
  CHECK(l.firstActionY + l.firstActionH <= l.firstCard.y + l.firstCard.height);
  CHECK(l.firstActionY >= l.firstWaveY + l.firstWaveH);

  // Reading strip: three stat columns and the seven-day micro bars, with the
  // third column ending before the bars' divider.
  CHECK(l.todayColumns == 3);
  CHECK(l.todayColW > 0);
  CHECK(l.todayShowBars);
  CHECK(l.todayBarX + l.todayBarW <= l.todayCard.x + l.todayCard.width);
  CHECK(l.todayCard.x + l.todayColW * 3 + 10 <= l.todayBarX - 10);

  // Recent grid: three equal columns between the heading and the section foot.
  for (int i = 0; i < 3; ++i) {
    CHECK(l.recentItems[i].x + l.recentItems[i].width <= l.recentCard.x + l.recentCard.width);
    CHECK(l.recentCovers[i].y >= l.recentHeaderY + kSmall);
    if (i > 0) CHECK(l.recentItems[i].x >= l.recentItems[i - 1].x + l.recentItems[i - 1].width);
  }
  // Title and meta lines end inside the section.
  CHECK(l.recentCovers[0].y + l.recentMetaDY + kSmall <= l.recentCard.y + l.recentCard.height);

  // The sync band closes the page at the content box's bottom edge.
  CHECK(l.syncRow.y + l.syncRow.height == kBody100.y + kBody100.height);
  CHECK(l.syncRow.y >= l.recentCard.y);
}

// The design floor (12/14/16 pt, Standard scale): the SMALL and title lines are
// taller than the mock's Latin metrics, so the standard 100 % layout must grow
// the hero and reserve the real 16 pt heading line instead of clipping them.
constexpr int kSmallDesign = 36;
constexpr int kBodyDesign = 46;
constexpr int kHeaderDesign = 46;

void testStandardAtDesignFloor() {
  const auto l = home_dashboard::compute(kBody100, true, kSmallDesign, kBodyDesign, kHeaderDesign);
  CHECK(!l.compact);
  CHECK(l.firstCard.height > 257);
  CHECK(l.firstCover.y + l.firstCover.height <= l.firstCard.y + l.firstCard.height);
  CHECK(l.firstPillsY == l.firstHeaderY);
  CHECK(l.firstChapterY == l.firstAuthorY);
  CHECK(l.firstTitleY > l.firstHeaderY);
  CHECK(l.firstAuthorY > l.firstTitleY);
  CHECK(l.firstWaveY >= l.firstAuthorY + kSmallDesign);
  // The percentage rides the wave's 26 px strip with a 12 pt line centred in
  // it: the capsule must clear the full line, not just the strip.
  CHECK(l.firstActionY >= l.firstWaveY + kSmallDesign);
  CHECK(l.firstActionY + l.firstActionH <= l.firstCard.y + l.firstCard.height);
  CHECK(l.firstTitleY >= l.firstHeaderY + l.firstPillH);
  // The recent heading is 16 pt here: covers start below its line box.
  CHECK(l.recentHeaderY + kHeaderDesign <= l.recentCovers[0].y);
  const int itemW = (610 - 18 * 2) / 3;
  const int expectedRecent = kHeaderDesign + 18 + (itemW * 7 / 5 + 11) + kSmallDesign + 8 + kSmallDesign + 6;
  CHECK(l.recentCard.height == expectedRecent);
  CHECK(l.recentCovers[0].y + l.recentMetaDY + kSmallDesign <= l.recentCard.y + l.recentCard.height);
  CHECK(l.syncRow.y >= l.recentCard.y + l.recentCard.height);
  CHECK(l.syncRow.y + l.syncRow.height == kBody100.y + kBody100.height);
}

void testCompactAt125() {
  const auto l = home_dashboard::compute(kBody125, true, kSmall, kBody, kHeader);
  CHECK(l.compact);
  CHECK(l.firstCard.height <= 232);
  // The mock keeps the seven-day bars on every panel; the 125 % content box
  // (539 - 2*20 = 499) must still host them beside the three metric columns.
  CHECK(l.todayShowBars);
  CHECK(l.todayBarX > l.todayCard.x);
  CHECK(l.todayBarX + l.todayBarW <= l.todayCard.x + l.todayCard.width);
  checkCardStack(l, kSmall, kBody);
}

void testCompactAt125ExtraLarge() {
  const auto l = home_dashboard::compute(kBody125, true, kSmallXL, kBodyXL, kHeaderXL);
  CHECK(l.compact);
  // The card grows to host the CJK-sized stack instead of overlapping itself.
  CHECK(l.firstCard.height > 232);
  CHECK(l.firstShowChapter == false);
  checkCardStack(l, kSmallXL, kBodyXL);
  // The recent block's header is a CJK-sized line too: the covers must start
  // under its ink (125% + extra-large capture printed the header across them)
  // and the title/meta lines must end inside the card.
  CHECK(l.recentCovers[0].y >= l.recentHeaderY + kHeaderXL);
  for (int i = 0; i < 3; ++i) {
    CHECK(l.recentCovers[i].y + l.recentCovers[i].height + 6 + 2 * kSmallXL + 2 <=
          l.recentCard.y + l.recentCard.height);
  }
  // The recent block still gets its floor.
  CHECK(l.recentCard.height >= 90);
  // The stack stays inside the body.
  CHECK(l.syncRow.y + l.syncRow.height <= kBody125.y + kBody125.height);
}

}  // namespace

int main() {
  testStandardAt100();
  testStandardAtDesignFloor();
  testCompactAt125();
  testCompactAt125ExtraLarge();
  std::printf("%d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
